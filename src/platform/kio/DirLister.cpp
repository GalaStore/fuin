// SPDX-License-Identifier: MIT
#include "../DirLister.h"
#include "../DirListerBackend.h"

#include <KCoreDirLister>
#include <KIO/Job>

#include <QDateTime>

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
    if (e.url.scheme() == QLatin1String("trash")) {
        // The trash worker's extra fields.
        e.origPath = it.entry().stringValue(KIO::UDSEntry::UDS_EXTRA);
        if (const QDateTime t = QDateTime::fromString(it.entry().stringValue(KIO::UDSEntry::UDS_EXTRA + 1), Qt::ISODate); t.isValid())
            e.deletedAt = t.toSecsSinceEpoch();
    }
    return e;
}

struct KioLister : QObject {
    explicit KioLister(DirLister *q)
        : QObject(q)
        , lister(new KCoreDirLister(this))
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
    }

    KCoreDirLister *lister;
};

}

QObject *newKioLister(DirLister *q)
{
    return new KioLister(q);
}

void kioOpen(QObject *kio, const QUrl &url)
{
    auto *k = static_cast<KioLister *>(kio);
    if (!url.isLocalFile()) {
        k->lister->openUrl(url);
        return;
    }
    if (const QUrl last = k->lister->url(); !last.isEmpty()) {
        k->lister->stop();
        k->lister->forgetDirs(last);
    }
}

void kioUpdate(QObject *kio, const QUrl &url)
{
    static_cast<KioLister *>(kio)->lister->updateDirectory(url);
}

}
