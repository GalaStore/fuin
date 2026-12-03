// SPDX-License-Identifier: MIT
#include "DirLister.h"
#include "DirListerBackend.h"
#include "Recents.h"
#include "RemoteFs.h"
#include "TrashBackend.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThreadPool>

namespace platform {

struct DirLister::Job {
    std::atomic_bool canceled = false;
    DirLister *owner = nullptr; // read and cleared on the UI thread only
};

namespace {

bool isRecent(const QUrl &url)
{
    return url.scheme() == QLatin1String("recent");
}

bool sameState(const FileEntry &a, const FileEntry &b)
{
    return a.mtime == b.mtime && a.size == b.size && a.isDir == b.isDir && a.isLink == b.isLink;
}

QList<DirLister *> &listers() // UI thread only
{
    static QList<DirLister *> all;
    return all;
}

// Queued on the application object, which outlives every DirLister; the worker never touches one.
template<typename Job, typename F>
void post(const std::shared_ptr<Job> &job, F f)
{
    if (job->canceled)
        return;
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [job, f = std::move(f)] {
            if (job->owner)
                f(job->owner);
        },
        Qt::QueuedConnection);
}

}

DirLister::DirLister(QObject *parent)
    : QObject(parent)
{
#ifdef FUIN_WITH_KIO
    m_kio = newKioLister(this);
#endif
    listers().append(this);
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    connect(&m_settle, &QTimer::timeout, this, &DirLister::applyChanges);
}

DirLister::~DirLister()
{
    listers().removeOne(this);
    stop();
}

void DirLister::open(const QUrl &url)
{
    stop();
    m_entries.clear();
    m_watch.reset();
    m_settle.stop();
    m_watched.clear();
    m_remote.clear();
#ifdef FUIN_WITH_KIO
    const bool native = url.isLocalFile() || RemoteFs::handles(url) || isRecent(url);
    kioOpen(m_kio, native ? QUrl() : url);
    if (!native)
        return;
#endif
    Q_EMIT cleared();
    if (url.isLocalFile()) {
        // Watching first: whatever changes while the listing runs is checked once it completes.
        m_watched = url;
        watch();
    } else if (RemoteFs::handles(url)) {
        m_remote = url;
    }
    list(url);
}

void DirLister::update(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!url.isLocalFile() && !RemoteFs::handles(url) && !isRecent(url))
        return kioUpdate(m_kio, url);
#endif
    stop();
    if (!m_watch && url == m_watched) // it was gone when last checked
        watch();
    list(url);
}

QUrl DirLister::upUrl(const QUrl &url)
{
    // KIO::upUrl's rules: a query (a search) goes up to the URL without it.
    if (!url.isValid() || url.isRelative())
        return {};
    if (url.hasQuery())
        return url.adjusted(QUrl::RemoveQuery);
    return url.adjusted(QUrl::RemoveFragment | QUrl::StripTrailingSlash).adjusted(QUrl::RemoveFilename);
}

void DirLister::remoteChanged(const QList<QUrl> &folders)
{
    for (DirLister *q : std::as_const(listers()))
        if (!q->m_remote.isEmpty() && folders.contains(q->m_remote.adjusted(QUrl::StripTrailingSlash)))
            q->update(q->m_remote);
}

void DirLister::stop()
{
    if (!m_job)
        return;
    m_job->canceled = true;
    m_job->owner = nullptr;
    m_job.reset();
}

void DirLister::watch()
{
    m_watch = watchLocalDir(m_watched.toLocalFile(), [this] {
        if (!m_settle.isActive())
            m_settle.start();
    });
}

void DirLister::finishJob()
{
    m_job.reset();
    // Changes that came in meanwhile waited for this job (a no-op when there were none).
    if (m_watch && !m_settle.isActive())
        m_settle.start();
}

void DirLister::list(const QUrl &url)
{
    if (url.scheme() == QLatin1String("trash") || isRecent(url))
        return listView(isRecent(url));
#if !defined(FUIN_WITH_KIO) && (defined(Q_OS_WIN) || defined(Q_OS_MACOS))
    if (url.scheme() == QLatin1String("smb"))
        return mountShare(url);
#endif
    if (!url.isLocalFile() && !RemoteFs::handles(url)) {
        Q_EMIT failed(url.toDisplayString() + QStringLiteral(": not a local folder"));
        return;
    }
    auto job = std::make_shared<Job>();
    job->owner = this;
    m_job = job;
    Q_EMIT started();
    // Diffs against what was already reported, so open() (nothing reported yet) and update() share one path.
    QThreadPool::globalInstance()->start([job, url, old = m_entries] {
        QSet<QString> seen; // of old: new items reach m_entries with their batch
        seen.reserve(old.size());
        QList<FileEntry> batch;
        QList<QPair<QUrl, FileEntry>> changed;
        QElapsedTimer sinceFlush;
        sinceFlush.start();
        const auto flush = [&] {
            post(job, [b = std::exchange(batch, {})](DirLister *q) {
                for (const FileEntry &e : b)
                    q->m_entries.insert(e.name, e);
                Q_EMIT q->itemsAdded(b);
            });
            sinceFlush.restart();
        };
        const auto add = [&](FileEntry &&e) {
            if (const auto o = old.constFind(e.name); o != old.cend()) {
                seen.insert(e.name);
                if (!sameState(*o, e))
                    changed.append({o->url, std::move(e)});
                return;
            }
            batch.append(std::move(e));
            // Few, big batches: each one costs the model a sorted merge. The timer keeps slow disks showing progress.
            if (batch.size() >= 4096 || sinceFlush.hasExpired(100))
                flush();
        };
        QString error;
        bool gone = false;
        if (url.isLocalFile()) {
            const QString path = url.toLocalFile();
            if (const int err = listLocalDir(path, job->canceled, add)) {
                error = path + QStringLiteral(": ") + qt_error_string(err);
                gone = !QFileInfo(path).isDir();
            }
        } else {
            const QString path = url.path(QUrl::FullyDecoded);
            if (const auto fs = RemoteFs::get(url, error))
                if (const std::error_code ec = fs->list(path.isEmpty() ? QStringLiteral("/") : path, job->canceled, add))
                    error = QString::fromLocal8Bit(ec.message());
            if (!error.isEmpty())
                error = url.toDisplayString() + QStringLiteral(": ") + error;
        }
        if (job->canceled)
            return;
        if (!batch.isEmpty())
            flush();
        if (!error.isEmpty()) {
            // A folder deleted or replaced under us empties, as KIO reported it; other errors keep what was shown.
            QList<QUrl> deleted;
            if (gone)
                for (const FileEntry &e : old)
                    deleted.append(e.url);
            post(job, [error, deleted = std::move(deleted)](DirLister *q) {
                q->finishJob();
                if (!deleted.isEmpty()) {
                    q->m_entries.clear();
                    Q_EMIT q->itemsDeleted(deleted);
                }
                Q_EMIT q->failed(error);
            });
            return;
        }
        QList<QUrl> deleted;
        for (const FileEntry &e : old)
            if (!seen.contains(e.name))
                deleted.append(e.url);
        post(job, [deleted = std::move(deleted), changed = std::move(changed)](DirLister *q) {
            q->finishJob();
            for (const QUrl &url : deleted)
                q->m_entries.remove(url.fileName());
            for (const auto &[before, e] : changed)
                q->m_entries.insert(e.name, e);
            if (!deleted.isEmpty())
                Q_EMIT q->itemsDeleted(deleted);
            if (!changed.isEmpty())
                Q_EMIT q->itemsChanged(changed);
            Q_EMIT q->completed();
        });
    });
}

// shortcut: relists the whole trash or history, unwatched, as a fresh listing (the selection goes); diff by URL and
// watch the trash folders once the app shows the native trash view.
void DirLister::listView(bool recent)
{
    auto job = std::make_shared<Job>();
    job->owner = this;
    m_job = job;
    Q_EMIT started();
    QThreadPool::globalInstance()->start([job, recent] {
        QList<FileEntry> items;
        if (recent) {
            for (const QString &path : Recents::list()) {
                const QFileInfo fi(path);
                if (FileEntry e; !job->canceled && statLocalEntry(fi.path(), fi.fileName(), e))
                    items.append(std::move(e));
            }
        } else {
            listTrash(trashDirs(), job->canceled, [&](FileEntry &&e) { items.append(std::move(e)); });
        }
        post(job, [items = std::move(items)](DirLister *q) {
            q->finishJob();
            Q_EMIT q->cleared();
            if (!items.isEmpty())
                Q_EMIT q->itemsAdded(items);
            Q_EMIT q->completed();
        });
    });
}

#if !defined(FUIN_WITH_KIO) && (defined(Q_OS_WIN) || defined(Q_OS_MACOS))
// The OS connects or mounts the share, asking for credentials its own way; the folder then opens where it is mounted.
void DirLister::mountShare(const QUrl &url)
{
    auto job = std::make_shared<Job>();
    job->owner = this;
    m_job = job;
    Q_EMIT started();
    QThreadPool::globalInstance()->start([job, url] {
        QString error;
        const QUrl local = mountSmb(url, error);
        post(job, [url, local, error](DirLister *q) {
            q->finishJob();
            if (local.isEmpty())
                return Q_EMIT q->failed(url.toDisplayString() + QStringLiteral(": ") + error);
            Q_EMIT q->redirected(local);
            q->open(local);
        });
    });
}
#endif

void DirLister::applyChanges()
{
    if (m_job || !m_watch)
        return; // finishJob() comes back
    DirChanges c = m_watch->take();
    if (c.gone) // the path may hold a new folder: watch that one, and let the listing tell
        watch();
    if (c.relist || c.gone)
        return update(m_watched);
    if (c.names.isEmpty())
        return;

    QHash<QString, FileEntry> known;
    for (const QString &name : std::as_const(c.names))
        if (const auto it = m_entries.constFind(name); it != m_entries.cend())
            known.insert(name, *it);
    auto job = std::make_shared<Job>();
    job->owner = this;
    m_job = job;
    const QString path = m_watched.toLocalFile();
    QThreadPool::globalInstance()->start([job, path, c = std::move(c), known = std::move(known)] {
        QHash<QString, FileEntry> added;
        QHash<QString, QUrl> deleted;
        QList<QPair<QUrl, FileEntry>> changed;
        for (const QString &name : c.names) {
            if (job->canceled)
                return;
            FileEntry e;
            const bool exists = statLocalEntry(path, name, e);
            if (const auto o = known.constFind(name); o == known.cend()) {
                if (exists)
                    added.insert(name, std::move(e));
            } else if (!exists) {
                deleted.insert(name, o->url);
            } else if (!sameState(*o, e)) {
                changed.append({o->url, std::move(e)});
            }
        }
        // A rename keeps the item, and with it the selection, instead of deleting and adding it.
        for (const auto &[from, to] : c.renames)
            if (deleted.contains(from) && added.contains(to))
                changed.append({deleted.take(from), added.take(to)});
        post(job, [added = added.values(), deleted = deleted.values(), changed = std::move(changed)](DirLister *q) {
            q->finishJob();
            for (const QUrl &url : deleted)
                q->m_entries.remove(url.fileName());
            for (const auto &[before, e] : changed) {
                q->m_entries.remove(before.fileName());
                q->m_entries.insert(e.name, e);
            }
            for (const FileEntry &e : added)
                q->m_entries.insert(e.name, e);
            if (!deleted.isEmpty())
                Q_EMIT q->itemsDeleted(deleted);
            if (!changed.isEmpty())
                Q_EMIT q->itemsChanged(changed);
            if (!added.isEmpty())
                Q_EMIT q->itemsAdded(added);
        });
    });
}

}
