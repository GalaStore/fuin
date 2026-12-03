// SPDX-License-Identifier: MIT
// File systems on other machines that Fūin reaches by itself, in every build: SFTP through libssh (FUIN_WITH_SFTP).
// Every call blocks on the network, so they run on worker threads only. Paths are the server's, '/' separated.
#pragma once

#include "FileEntry.h"

#include <QObject>

#include <atomic>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <unordered_map>

namespace platform {

class RemoteFs
{
public:
    struct Stat {
        std::filesystem::file_status status; // file_type::not_found when the path does not exist
        qint64 size = 0;
        qint64 mtime = 0; // seconds since the epoch
    };
    // Gets the data in order; returns false to stop with operation_canceled.
    using Sink = std::function<bool(const char *data, qint64 size)>;
    // Fills up to size bytes and returns how many: 0 at the end, -1 to stop with operation_canceled.
    using Source = std::function<qint64(char *data, qint64 size)>;

    virtual ~RemoteFs() = default;

    static bool handles(const QUrl &url);
    // The session open for url's server, port and user, or a new one, which may ask through RemoteAuth.
    // Null with error set when it cannot connect.
    static std::shared_ptr<RemoteFs> get(const QUrl &url, QString &error);
    // Closes every idle session: the next get() connects again.
    static void disconnectAll();

    // The session's URL with path in it. A URL's path for these calls is url.path(QUrl::FullyDecoded).
    QUrl url(const QString &path) const;

    // Entries come without mimeType; a symlink's isDir, size and mtime are its target's.
    virtual std::error_code list(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add) = 0;
    virtual std::error_code lstat(const QString &path, Stat &st) = 0;
    virtual std::error_code mkdir(const QString &path) = 0;                     // file_exists when path exists
    virtual std::error_code remove(const QString &path) = 0;                    // a file, a symlink or an empty folder
    virtual std::error_code rename(const QString &from, const QString &to) = 0; // file_exists when to exists
    virtual std::error_code readLink(const QString &path, QString &target) = 0;
    virtual std::error_code symlink(const QString &target, const QString &path) = 0;
    virtual std::error_code setAttributes(const QString &path, std::filesystem::perms perms, qint64 mtime) = 0;
    virtual std::error_code read(const QString &path, const Sink &sink) = 0;
    // Creates path, which must not exist (file_exists otherwise), with the data from source.
    virtual std::error_code write(const QString &path, std::filesystem::perms perms, const Source &source) = 0;

protected:
    QUrl m_url; // scheme, user, host and port
};

// Copies a remote file to localPath, which must not exist, or a local file to a remote path, with permissions and
// modification time. progress gets the bytes copied so far and returns false to stop with operation_canceled.
// A partial copy is left for the caller to remove.
std::error_code download(RemoteFs &fs, const QString &path, const QString &localPath, const std::function<bool(qint64)> &progress);
std::error_code upload(const QString &localPath, RemoteFs &fs, const QString &path, const std::function<bool(qint64)> &progress);
// Local files for urls, downloading the remote ones on a worker thread into a folder removed when Fūin quits. done
// runs on the GUI thread, unless context is gone, with the files in order, or with an error and none.
void localCopies(const QList<QUrl> &urls, QObject *context, std::function<void(const QList<QUrl> &files, const QString &error)> done);

// What connecting sessions ask the user: the app answers on the UI thread while the session waits.
// A question nothing is connected to is answered no.
class RemoteAuth : public QObject
{
    Q_OBJECT
public:
    static RemoteAuth *instance();

    // From a worker thread. changed: the server's key differs from the one known_hosts has for it.
    static bool trust(const QString &host, const QString &keyType, const QString &fingerprint, bool changed);
    // A password or a key's passphrase; nullopt when the user cancels.
    static std::optional<QString> secret(const QString &host, const QString &prompt);

    Q_INVOKABLE void answer(int id, bool yes, const QString &secret = {});

Q_SIGNALS:
    void trustRequested(int id, const QString &host, const QString &keyType, const QString &fingerprint, bool changed);
    void secretRequested(int id, const QString &host, const QString &prompt);

private:
    RemoteAuth() = default;
    std::optional<QString> ask(std::function<void(int id)> emit);
    void cancelAll();

    std::mutex m_mutex;
    std::unordered_map<int, std::promise<std::optional<QString>>> m_pending;
    int m_next = 0;
    bool m_quitting = false;
};

}
