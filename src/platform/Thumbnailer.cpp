// SPDX-License-Identifier: MIT
#include "Thumbnailer.h"
#include "RemoteFs.h"
#include "ThumbnailerBackend.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QImageReader>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrentTask>

#include <atomic>

namespace platform::Thumbnailer {
namespace {

constexpr qint64 kMaxRemoteSize = 16 << 20;

QThreadPool *pool()
{
    static QThreadPool *p = [] {
        auto *threads = new QThreadPool(QCoreApplication::instance());
        threads->setMaxThreadCount(qMax(1, QThread::idealThreadCount() - 1)); // a core stays free for the UI
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, threads, &QThreadPool::clear);
        return threads;
    }();
    return p;
}

QImage remote(const QUrl &url, const QSize &size)
{
    QString error;
    const auto fs = RemoteFs::get(url, error);
    const QString path = url.path(QUrl::FullyDecoded);
    RemoteFs::Stat st;
    if (!fs || fs->lstat(path, st) || st.size > kMaxRemoteSize)
        return {};
    QTemporaryDir dir;
    QString local;
    bool fetched = false;
    return generate(url, st.mtime, [&] {
        if (!fetched && dir.isValid()) {
            fetched = true;
            const QString file = dir.filePath(QFileInfo(path).fileName()); // the name keeps the MIME type
            if (!download(*fs, path, file, [](qint64) { return true; }))
                local = file;
        }
        return local;
    }, size);
}

QImage thumbnail(const QUrl &url, const QSize &size)
{
    QImage img;
    if (url.isLocalFile()) {
        const QFileInfo fi(url.toLocalFile());
        if (fi.isFile())
            img = generate(url, fi.lastModified().toSecsSinceEpoch(), [&] { return fi.filePath(); }, size);
    } else if (RemoteFs::handles(url)) {
        img = remote(url, size);
    }
    if (img.width() > size.width() || img.height() > size.height())
        img = img.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return img;
}

}

QImage readImage(const QString &path, const QSize &size)
{
    QImageReader r(path);
    r.setAutoTransform(true);
    if (!r.canRead())
        return {};
    const QSize full = r.size();
    if (full.width() > size.width() || full.height() > size.height())
        r.setScaledSize(full.scaled(size, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
    return r.read();
}

QFuture<QImage> request(const QUrl &url, const QSize &size)
{
    static std::atomic_int next = 0;
    return QtConcurrent::task([url, size] { return thumbnail(url, size); }).onThreadPool(*pool()).withPriority(next++).spawn();
}

}
