// SPDX-License-Identifier: MIT
#include "DirLister.h"
#include "DirListerBackend.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QThreadPool>

namespace platform {

struct DirLister::Job {
    std::atomic_bool canceled = false;
    DirLister *owner = nullptr; // read and cleared on the UI thread only
};

DirLister::DirLister(QObject *parent)
    : QObject(parent)
{
#ifdef FUIN_WITH_KIO
    m_kio = newKioLister(this);
#endif
}

DirLister::~DirLister()
{
    stop();
}

// shortcut: without KIO an open local folder is not watched, so only update() shows changes until #19.
void DirLister::open(const QUrl &url)
{
    stop();
    m_entries.clear();
#ifdef FUIN_WITH_KIO
    kioOpen(m_kio, url);
    if (!url.isLocalFile())
        return;
#endif
    Q_EMIT cleared();
    list(url);
}

void DirLister::update(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!url.isLocalFile())
        return kioUpdate(m_kio, url);
#endif
    stop();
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

void DirLister::stop()
{
    if (!m_job)
        return;
    m_job->canceled = true;
    m_job->owner = nullptr;
    m_job.reset();
}

void DirLister::list(const QUrl &url)
{
    if (!url.isLocalFile()) {
        Q_EMIT failed(url.toDisplayString() + QStringLiteral(": not a local folder"));
        return;
    }
    auto job = std::make_shared<Job>();
    job->owner = this;
    m_job = job;
    Q_EMIT started();
    // Diffs against what was already reported, so open() (nothing reported yet) and update() share one path.
    QThreadPool::globalInstance()->start([job, path = url.toLocalFile(), old = m_entries] {
        // Queued on the application object, which outlives every DirLister; the worker never touches one.
        const auto post = [&job](auto f) {
            if (job->canceled)
                return;
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [job, f = std::move(f)] {
                    if (job->owner)
                        f(job->owner);
                },
                Qt::QueuedConnection);
        };
        QHash<QString, qsizetype> index;
        index.reserve(old.size());
        for (qsizetype i = 0; i < old.size(); ++i)
            index.insert(old.at(i).name, i);
        QList<bool> seen(old.size(), false);
        QList<FileEntry> next, batch;
        QList<QPair<QUrl, FileEntry>> changed;
        QElapsedTimer sinceFlush;
        sinceFlush.start();
        const auto flush = [&] {
            post([b = std::exchange(batch, {})](DirLister *q) {
                q->m_entries += b;
                Q_EMIT q->itemsAdded(b);
            });
            sinceFlush.restart();
        };
        const int err = listLocalDir(path, job->canceled, [&](FileEntry &&e) {
            if (const auto it = index.constFind(e.name); it != index.cend()) {
                seen[*it] = true;
                const FileEntry &o = old.at(*it);
                if (e.mtime != o.mtime || e.size != o.size || e.isDir != o.isDir || e.isLink != o.isLink)
                    changed.append({o.url, e});
                next.append(std::move(e));
                return;
            }
            next.append(e);
            batch.append(std::move(e));
            // Few, big batches: each one costs the model a sorted merge. The timer keeps slow disks showing progress.
            if (batch.size() >= 4096 || sinceFlush.hasExpired(100))
                flush();
        });
        if (job->canceled)
            return;
        if (!batch.isEmpty())
            flush();
        if (err) {
            post([path, err](DirLister *q) {
                q->m_job.reset();
                Q_EMIT q->failed(path + QStringLiteral(": ") + qt_error_string(err));
            });
            return;
        }
        QList<QUrl> deleted;
        for (qsizetype i = 0; i < old.size(); ++i)
            if (!seen.at(i))
                deleted.append(old.at(i).url);
        post([next = std::move(next), deleted = std::move(deleted), changed = std::move(changed)](DirLister *q) {
            q->m_job.reset();
            q->m_entries = next;
            if (!deleted.isEmpty())
                Q_EMIT q->itemsDeleted(deleted);
            if (!changed.isEmpty())
                Q_EMIT q->itemsChanged(changed);
            Q_EMIT q->completed();
        });
    });
}

}
