// SPDX-License-Identifier: MIT
#include "../DirLister.h"

#include <KCoreDirLister>
#include <KIO/Global>
#include <KIO/Job>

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

}

DirLister::DirLister(QObject *parent)
    : QObject(parent)
{
    auto *l = new KCoreDirLister(this);
    m_impl = l;
    l->setAutoErrorHandlingEnabled(false);
    l->setDelayedMimeTypes(true);
    l->setShowHiddenFiles(true);
    connect(l, &KCoreDirLister::started, this, &DirLister::started);
    connect(l, &KCoreDirLister::completed, this, &DirLister::completed);
    connect(l, &KCoreDirLister::canceled, this, &DirLister::canceled);
    connect(l, &KCoreDirLister::clear, this, &DirLister::cleared);
    connect(l, &KCoreDirLister::newItems, this, [this](const KFileItemList &items) {
        QList<FileEntry> out;
        out.reserve(items.size());
        for (const KFileItem &it : items)
            out.append(toEntry(it));
        Q_EMIT itemsAdded(out);
    });
    connect(l, &KCoreDirLister::itemsDeleted, this, [this](const KFileItemList &items) {
        Q_EMIT itemsDeleted(items.urlList());
    });
    connect(l, &KCoreDirLister::refreshItems, this, [this](const QList<QPair<KFileItem, KFileItem>> &items) {
        QList<QPair<QUrl, FileEntry>> out;
        out.reserve(items.size());
        for (const auto &[before, after] : items)
            out.append({before.url(), toEntry(after)});
        Q_EMIT itemsChanged(out);
    });
    connect(l, &KCoreDirLister::redirection, this, [this](const QUrl &, const QUrl &newUrl) {
        Q_EMIT redirected(newUrl);
    });
    connect(l, &KCoreDirLister::jobError, this, [this](KIO::Job *job) {
        Q_EMIT failed(job->errorString());
    });
}

void DirLister::open(const QUrl &url)
{
    static_cast<KCoreDirLister *>(m_impl)->openUrl(url);
}

void DirLister::update(const QUrl &url)
{
    static_cast<KCoreDirLister *>(m_impl)->updateDirectory(url);
}

QUrl DirLister::upUrl(const QUrl &url)
{
    return KIO::upUrl(url);
}

}
