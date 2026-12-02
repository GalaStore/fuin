// SPDX-License-Identifier: MIT
#include "../DirLister.h"
#include "../DirListerBackend.h"

#include <KCoreDirLister>
#include <KDirWatch>
#include <KIO/Job>

#include <QTimer>

namespace platform {

namespace {

FileEntry toEntry(const KFileItem &it)
{
    FileEntry e;
    e.url = it.url();
    e.name = it.text();
    if (!e.url.isLocalFile())
        e.localPath = it.localPath();
    e.mimeType = it.entry().stringValue(KIO::UDSEntry::UDS_MIME_TYPE);
    e.size = qint64(it.size());
    // The raw field: time() builds a QDateTime per call.
    e.mtime = it.entry().numberValue(KIO::UDSEntry::UDS_MODIFICATION_TIME, 0);
    e.isDir = it.isDir();
    e.isHidden = it.isHidden();
    e.isLink = it.isLink();
    return e;
}

struct KioLister : QObject {
    explicit KioLister(DirLister *q)
        : QObject(q)
        , lister(new KCoreDirLister(this))
        , watch(new KDirWatch(this))
    {
        lister->setAutoErrorHandlingEnabled(false);
        lister->setDelayedMimeTypes(true);
        lister->setShowHiddenFiles(true);
        connect(lister, &KCoreDirLister::started, q, &DirLister::started);
        connect(lister, &KCoreDirLister::completed, q, &DirLister::completed);
        connect(lister, &KCoreDirLister::canceled, q, &DirLister::canceled);
        connect(lister, &KCoreDirLister::clear, q, &DirLister::cleared);
        connect(lister, &KCoreDirLister::newItems, q, [q](const KFileItemList &items) {
            QList<FileEntry> out;
            out.reserve(items.size());
            for (const KFileItem &it : items)
                out.append(toEntry(it));
            Q_EMIT q->itemsAdded(out);
        });
        connect(lister, &KCoreDirLister::itemsDeleted, q, [q](const KFileItemList &items) {
            Q_EMIT q->itemsDeleted(items.urlList());
        });
        connect(lister, &KCoreDirLister::refreshItems, q, [q](const QList<QPair<KFileItem, KFileItem>> &items) {
            QList<QPair<QUrl, FileEntry>> out;
            out.reserve(items.size());
            for (const auto &[before, after] : items)
                out.append({before.url(), toEntry(after)});
            Q_EMIT q->itemsChanged(out);
        });
        connect(lister, &KCoreDirLister::redirection, q, [q](const QUrl &, const QUrl &newUrl) {
            Q_EMIT q->redirected(newUrl);
        });
        connect(lister, &KCoreDirLister::jobError, q, [q](KIO::Job *job) {
            Q_EMIT q->failed(job->errorString());
        });

        // shortcut: KDirWatch and a full native relist per burst of changes, until #19 applies watcher events itself.
        relist.setSingleShot(true);
        relist.setInterval(100);
        connect(&relist, &QTimer::timeout, q, [this, q] { q->update(QUrl::fromLocalFile(watched)); });
        connect(watch, &KDirWatch::dirty, this, [this] {
            if (!relist.isActive())
                relist.start();
        });
    }

    KCoreDirLister *lister;
    KDirWatch *watch;
    QTimer relist;
    QString watched;
};

}

QObject *newKioLister(DirLister *q)
{
    return new KioLister(q);
}

void kioOpen(QObject *kio, const QUrl &url)
{
    auto *k = static_cast<KioLister *>(kio);
    k->relist.stop();
    if (!k->watched.isEmpty())
        k->watch->removeDir(std::exchange(k->watched, {}));
    if (!url.isLocalFile()) {
        k->lister->openUrl(url);
        return;
    }
    if (const QUrl last = k->lister->url(); !last.isEmpty()) {
        k->lister->stop();
        k->lister->forgetDirs(last);
    }
    k->watched = url.toLocalFile();
    k->watch->addDir(k->watched);
}

void kioUpdate(QObject *kio, const QUrl &url)
{
    static_cast<KioLister *>(kio)->lister->updateDirectory(url);
}

}
