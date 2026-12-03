// SPDX-License-Identifier: MIT
#include "RemoteFs.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaMethod>
#include <QPointer>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <cerrno>

namespace sfs = std::filesystem;

namespace platform {

#ifdef FUIN_WITH_SFTP
std::shared_ptr<RemoteFs> sftpGet(const QUrl &url, QString &error);
void sftpDisconnectAll();
#endif

namespace {

std::error_code lastError()
{
    return errno ? std::error_code(errno, std::generic_category()) : std::make_error_code(std::errc::io_error);
}

}

bool RemoteFs::handles(const QUrl &url)
{
#ifdef FUIN_WITH_SFTP
    return url.scheme() == QLatin1String("sftp");
#else
    Q_UNUSED(url);
    return false;
#endif
}

std::shared_ptr<RemoteFs> RemoteFs::get(const QUrl &url, QString &error)
{
#ifdef FUIN_WITH_SFTP
    if (handles(url))
        return sftpGet(url, error);
#endif
    error = QCoreApplication::translate("RemoteFs", "%1: locations are not supported in this build").arg(url.scheme());
    return nullptr;
}

void RemoteFs::disconnectAll()
{
#ifdef FUIN_WITH_SFTP
    sftpDisconnectAll();
#endif
}

QUrl RemoteFs::url(const QString &path) const
{
    QUrl u = m_url;
    u.setPath(path, QUrl::DecodedMode);
    return u;
}

std::error_code download(RemoteFs &fs, const QString &path, const QString &localPath, const std::function<bool(qint64)> &progress)
{
    RemoteFs::Stat st;
    if (const std::error_code ec = fs.lstat(path, st))
        return ec;
    QFile out(localPath);
    errno = 0;
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return out.exists() ? std::make_error_code(std::errc::file_exists) : lastError();
    qint64 done = 0;
    std::error_code writeError;
    std::error_code ec = fs.read(path, [&](const char *data, qint64 size) {
        errno = 0;
        if (out.write(data, size) != size) {
            writeError = lastError();
            return false;
        }
        done += size;
        return progress(done);
    });
    if (writeError)
        ec = writeError;
    errno = 0;
    if (!ec && !out.flush())
        ec = lastError();
    if (ec)
        return ec;
    progress(done);
    // Kept where the local file system allows.
    out.setFileTime(QDateTime::fromSecsSinceEpoch(st.mtime), QFileDevice::FileModificationTime);
    out.close();
    std::error_code e;
    sfs::permissions(sfs::path(localPath.toStdU16String()), st.status.permissions(), e);
    return {};
}

std::error_code upload(const QString &localPath, RemoteFs &fs, const QString &path, const std::function<bool(qint64)> &progress)
{
    QFile in(localPath);
    errno = 0;
    if (!in.open(QIODevice::ReadOnly))
        return lastError();
    std::error_code ec;
    sfs::perms perms = sfs::status(sfs::path(localPath.toStdU16String()), ec).permissions();
    if (ec)
        perms = sfs::perms::owner_read | sfs::perms::owner_write;
    const qint64 mtime = QFileInfo(in).lastModified().toSecsSinceEpoch();
    qint64 done = 0;
    std::error_code readError;
    ec = fs.write(path, sfs::perms::owner_read | sfs::perms::owner_write, [&](char *data, qint64 size) -> qint64 {
        if (!progress(done))
            return -1;
        errno = 0;
        const qint64 n = in.read(data, size);
        if (n < 0) {
            readError = lastError();
            return -1;
        }
        done += n;
        return n;
    });
    if (readError)
        ec = readError;
    if (!ec && done != in.size()) // it changed while being copied
        ec = std::make_error_code(std::errc::io_error);
    if (ec)
        return ec;
    progress(done);
    return fs.setAttributes(path, perms, mtime);
}

void localCopies(const QList<QUrl> &urls, QObject *context, std::function<void(const QList<QUrl> &files, const QString &error)> done)
{
    if (std::all_of(urls.cbegin(), urls.cend(), [](const QUrl &u) { return u.isLocalFile(); })) {
        done(urls, {});
        return;
    }
    QThreadPool::globalInstance()->start([urls, guard = QPointer<QObject>(context), done = std::move(done)] {
        static const QTemporaryDir copies;
        static std::atomic_int next = 0;
        QList<QUrl> files;
        QString error;
        for (const QUrl &url : urls) {
            if (url.isLocalFile()) {
                files << url;
                continue;
            }
            const auto fs = RemoteFs::get(url, error);
            const QString dir = copies.filePath(QString::number(next++));
            const QString file = dir + u'/' + url.fileName(QUrl::FullyDecoded);
            std::error_code ec = std::make_error_code(std::errc::io_error);
            if (fs && QDir().mkpath(dir))
                ec = download(*fs, url.path(QUrl::FullyDecoded), file, [](qint64) { return true; });
            if (ec) {
                if (fs)
                    error = QString::fromLocal8Bit(ec.message());
                error = QCoreApplication::translate("RemoteFs", "«%1»: %2").arg(url.toDisplayString(), error);
                files.clear();
                break;
            }
            files << QUrl::fromLocalFile(file);
        }
        // Queued on the application object, which outlives every context.
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [guard, done, files, error] {
                if (guard)
                    done(files, error);
            },
            Qt::QueuedConnection);
    });
}

RemoteAuth *RemoteAuth::instance()
{
    // Created on whichever thread asks first, but lives on the UI thread, where the answers come from.
    static RemoteAuth *self = [] {
        auto *q = new RemoteAuth;
        q->moveToThread(QCoreApplication::instance()->thread());
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, q, &RemoteAuth::cancelAll);
        return q;
    }();
    return self;
}

std::optional<QString> RemoteAuth::ask(std::function<void(int id)> emit)
{
    Q_ASSERT(QThread::currentThread() != thread());
    std::future<std::optional<QString>> answer;
    int id = 0;
    {
        const std::lock_guard lock(m_mutex);
        if (m_quitting)
            return std::nullopt;
        id = ++m_next;
        answer = m_pending[id].get_future();
    }
    QMetaObject::invokeMethod(this, [emit = std::move(emit), id] { emit(id); }, Qt::QueuedConnection);
    return answer.get();
}

bool RemoteAuth::trust(const QString &host, const QString &keyType, const QString &fingerprint, bool changed)
{
    RemoteAuth *q = instance();
    return q
        ->ask([=](int id) {
            if (!q->isSignalConnected(QMetaMethod::fromSignal(&RemoteAuth::trustRequested)))
                return q->answer(id, false);
            Q_EMIT q->trustRequested(id, host, keyType, fingerprint, changed);
        })
        .has_value();
}

std::optional<QString> RemoteAuth::secret(const QString &host, const QString &prompt)
{
    RemoteAuth *q = instance();
    return q->ask([=](int id) {
        if (!q->isSignalConnected(QMetaMethod::fromSignal(&RemoteAuth::secretRequested)))
            return q->answer(id, false);
        Q_EMIT q->secretRequested(id, host, prompt);
    });
}

void RemoteAuth::answer(int id, bool yes, const QString &secret)
{
    const std::lock_guard lock(m_mutex);
    if (const auto it = m_pending.find(id); it != m_pending.end()) {
        it->second.set_value(yes ? std::optional(secret) : std::nullopt);
        m_pending.erase(it);
    }
}

// Workers waiting for an answer would keep the thread pool, and with it the app, from quitting.
void RemoteAuth::cancelAll()
{
    const std::lock_guard lock(m_mutex);
    m_quitting = true;
    for (auto &[id, answer] : m_pending)
        answer.set_value(std::nullopt);
    m_pending.clear();
}

}
