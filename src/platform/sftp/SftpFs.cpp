// SPDX-License-Identifier: MIT
// SFTP through libssh. The server's key is checked against known_hosts and the user asked about one that is unknown or
// changed; then the agent, the key files and a password are tried, as ssh does. Passwords stay in memory only for the
// attempt and are wiped after it.
#include "../RemoteFs.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

#include <fcntl.h>

namespace sfs = std::filesystem;

namespace platform {

namespace {

// Requests sent before waiting for the first answer: one round trip per chunk would crawl on a distant server.
constexpr size_t kInFlight = 16;
constexpr uint64_t kMaxChunk = 256 * 1024;

QString tr(const char *text)
{
    return QCoreApplication::translate("platform::SftpFs", text); // the context lupdate gives the calls in SftpFs
}

void wipe(QByteArray &b)
{
    b.fill('\0');
    b.clear();
}

void wipe(QString &s)
{
    s.fill(u'\0');
    s.clear();
}

std::error_code errc(std::errc e)
{
    return std::make_error_code(e);
}

sfs::file_type fileType(uint8_t type)
{
    switch (type) {
    case SSH_FILEXFER_TYPE_REGULAR:
        return sfs::file_type::regular;
    case SSH_FILEXFER_TYPE_DIRECTORY:
        return sfs::file_type::directory;
    case SSH_FILEXFER_TYPE_SYMLINK:
        return sfs::file_type::symlink;
    default:
        return sfs::file_type::unknown;
    }
}

class SftpFs final : public RemoteFs
{
public:
    ~SftpFs() override
    {
        if (m_sftp)
            sftp_free(m_sftp);
        if (m_ssh) {
            ssh_disconnect(m_ssh);
            ssh_free(m_ssh);
        }
    }

    // Returns an error, empty once connected.
    QString connect(const QUrl &url)
    {
        m_url.setScheme(url.scheme());
        m_url.setUserName(url.userName());
        m_url.setHost(url.host());
        m_url.setPort(url.port());
        if (!(m_ssh = ssh_new()))
            return tr("out of memory");
        // libssh finds the home folder through the password database. Every file is named here instead, under $HOME as
        // in the rest of Fūin: a config parsed explicitly replaces libssh's own, and keys are tried by keyAuth().
        const QByteArray sshDir = QFile::encodeName(QDir::homePath() + QStringLiteral("/.ssh"));
        const QByteArray knownHosts = sshDir + "/known_hosts";
        const long timeout = 20;
        ssh_options_set(m_ssh, SSH_OPTIONS_SSH_DIR, sshDir.constData());
        ssh_options_set(m_ssh, SSH_OPTIONS_KNOWNHOSTS, knownHosts.constData());
        ssh_options_set(m_ssh, SSH_OPTIONS_HOST, url.host().toUtf8().constData());
        const int noDelay = 1; // requests are small and wait for their answer: Nagle would hold each one back
        ssh_options_set(m_ssh, SSH_OPTIONS_TIMEOUT, &timeout);
        ssh_options_set(m_ssh, SSH_OPTIONS_NODELAY, &noDelay);
        // ~/.ssh/config may name the host, user, port and keys; what the URL says wins.
        ssh_options_parse_config(m_ssh, (sshDir + "/config").constData());
        // libssh's defaults (%d/.ssh/id_*) and the config's IdentityFile entries, unexpanded until connecting.
        QStringList keys;
        for (char *id = nullptr; ssh_options_get(m_ssh, SSH_OPTIONS_NEXT_IDENTITY, &id) == SSH_OK; ssh_string_free_char(id)) {
            QString key = QString::fromUtf8(id);
            if (key.startsWith(QLatin1String("%d/")) || key.startsWith(QLatin1String("~/")))
                key.replace(0, key.indexOf(u'/'), QDir::homePath());
            keys.append(key);
        }
        if (!url.userName().isEmpty())
            ssh_options_set(m_ssh, SSH_OPTIONS_USER, url.userName().toUtf8().constData());
        if (const unsigned int port = url.port(); url.port() > 0)
            ssh_options_set(m_ssh, SSH_OPTIONS_PORT, &port);
        char *user = nullptr;
        ssh_options_get(m_ssh, SSH_OPTIONS_USER, &user);
        m_who = QString::fromUtf8(user) + u'@' + url.host() + (url.port() > 0 ? u':' + QString::number(url.port()) : QString());
        ssh_string_free_char(user);

        if (ssh_connect(m_ssh) != SSH_OK)
            return sshError();
        if (QString e = checkHost(); !e.isEmpty())
            return e;
        if (QString e = authenticate(url.password(), keys); !e.isEmpty())
            return e;
        m_sftp = sftp_new(m_ssh);
        if (!m_sftp || sftp_init(m_sftp) != SSH_OK)
            return tr("SFTP is not available on this server: %1").arg(sshError());
        m_readSize = m_writeSize = 32 * 1024; // what every server takes
        if (sftp_limits_t l = sftp_limits(m_sftp)) {
            m_readSize = size_t(std::clamp<uint64_t>(l->max_read_length, m_readSize, kMaxChunk));
            m_writeSize = size_t(std::clamp<uint64_t>(l->max_write_length, m_writeSize, kMaxChunk));
            sftp_limits_free(l);
        }
        return {};
    }

    bool connected()
    {
        const std::lock_guard lock(m_mutex);
        return ssh_is_connected(m_ssh);
    }

    std::error_code list(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add) override
    {
        const std::lock_guard lock(m_mutex);
        sftp_dir dir = sftp_opendir(m_sftp, path.toUtf8().constData());
        if (!dir)
            return error();
        const QString base = path.endsWith(u'/') ? path : path + u'/';
        std::error_code ec;
        while (!canceled) {
            sftp_attributes a = sftp_readdir(m_sftp, dir);
            if (!a) {
                if (!sftp_dir_eof(dir))
                    ec = error();
                break;
            }
            FileEntry e;
            e.name = QString::fromUtf8(a->name);
            if (e.name != QLatin1String(".") && e.name != QLatin1String("..")) {
                e.url = url(base + e.name);
                e.isHidden = e.name.startsWith(u'.');
                e.isLink = a->type == SSH_FILEXFER_TYPE_SYMLINK;
                // A broken link keeps its own attributes.
                sftp_attributes target = e.isLink ? sftp_stat(m_sftp, (base + e.name).toUtf8().constData()) : nullptr;
                const sftp_attributes s = target ? target : a;
                e.isDir = s->type == SSH_FILEXFER_TYPE_DIRECTORY;
                e.size = e.isDir ? 0 : qint64(s->size);
                e.mtime = qint64(s->mtime);
                if (target)
                    sftp_attributes_free(target);
                add(std::move(e));
            }
            sftp_attributes_free(a);
        }
        sftp_closedir(dir);
        return ec;
    }

    std::error_code lstat(const QString &path, Stat &st) override
    {
        const std::lock_guard lock(m_mutex);
        return statLocked(path, st);
    }

    std::error_code mkdir(const QString &path) override
    {
        const std::lock_guard lock(m_mutex);
        return sftp_mkdir(m_sftp, path.toUtf8().constData(), 0777) == 0 ? std::error_code() : existsOr(path, error());
    }

    std::error_code remove(const QString &path) override
    {
        const std::lock_guard lock(m_mutex);
        Stat st;
        if (const std::error_code ec = statLocked(path, st))
            return ec;
        const QByteArray p = path.toUtf8();
        return (sfs::is_directory(st.status) ? sftp_rmdir(m_sftp, p.constData()) : sftp_unlink(m_sftp, p.constData())) == 0 ? std::error_code() : error();
    }

    std::error_code rename(const QString &from, const QString &to) override
    {
        const std::lock_guard lock(m_mutex);
        // shortcut: a racy check, as for local file systems without RENAME_NOREPLACE; SFTP v3 cannot refuse to replace.
        Stat st;
        if (const std::error_code ec = statLocked(to, st); ec != std::errc::no_such_file_or_directory)
            return ec ? ec : errc(std::errc::file_exists);
        return sftp_rename(m_sftp, from.toUtf8().constData(), to.toUtf8().constData()) == 0 ? std::error_code() : error();
    }

    std::error_code readLink(const QString &path, QString &target) override
    {
        const std::lock_guard lock(m_mutex);
        char *t = sftp_readlink(m_sftp, path.toUtf8().constData());
        if (!t)
            return error();
        target = QString::fromUtf8(t);
        ssh_string_free_char(t);
        return {};
    }

    std::error_code symlink(const QString &target, const QString &path) override
    {
        const std::lock_guard lock(m_mutex);
        return sftp_symlink(m_sftp, target.toUtf8().constData(), path.toUtf8().constData()) == 0 ? std::error_code() : existsOr(path, error());
    }

    std::error_code setAttributes(const QString &path, sfs::perms perms, qint64 mtime) override
    {
        const std::lock_guard lock(m_mutex);
        sftp_attributes_struct a{};
        a.flags = SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME;
        a.permissions = uint32_t(perms) & 07777;
        a.atime = a.mtime = uint32_t(mtime);
        a.atime64 = a.mtime64 = uint64_t(mtime);
        return sftp_setstat(m_sftp, path.toUtf8().constData(), &a) == 0 ? std::error_code() : error();
    }

    std::error_code read(const QString &path, const Sink &sink) override
    {
        sftp_file file = nullptr;
        qint64 size = 0;
        {
            const std::lock_guard lock(m_mutex);
            if (!(file = sftp_open(m_sftp, path.toUtf8().constData(), O_RDONLY, 0)))
                return error();
            sftp_attributes a = sftp_fstat(file);
            if (!a) {
                const std::error_code ec = error();
                sftp_close(file);
                return ec;
            }
            size = qint64(a->size);
            sftp_attributes_free(a);
        }
        // The lock is taken per request, so that listing the same server goes on during a long copy.
        std::deque<sftp_aio> queue;
        std::vector<char> buffer(m_readSize);
        qint64 requested = 0, done = 0;
        std::error_code ec;
        bool sending = true, canceled = false;
        for (;;) {
            while (sending && requested < size && queue.size() < kInFlight) {
                const std::lock_guard lock(m_mutex);
                sftp_aio aio = nullptr;
                const ssize_t n = sftp_aio_begin_read(file, size_t(std::min<qint64>(qint64(m_readSize), size - requested)), &aio);
                if (n < 0) {
                    ec = error();
                    sending = false;
                } else {
                    requested += n;
                    queue.push_back(aio);
                }
            }
            if (queue.empty())
                break;
            ssize_t n = 0;
            {
                const std::lock_guard lock(m_mutex);
                n = sftp_aio_wait_read(&queue.front(), buffer.data(), buffer.size());
                if (n < 0 && !ec)
                    ec = error();
            }
            queue.pop_front();
            if (n <= 0)
                sending = false; // an error, or the file got shorter
            else if (sending && !ec && !canceled) {
                if (sink(buffer.data(), n))
                    done += n;
                else
                    canceled = true, sending = false;
            }
        }
        const std::lock_guard lock(m_mutex);
        sftp_close(file);
        if (ec || canceled)
            return ec ? ec : errc(std::errc::operation_canceled);
        return done == size ? std::error_code() : errc(std::errc::io_error); // it changed while being read
    }

    std::error_code write(const QString &path, sfs::perms perms, const Source &source) override
    {
        sftp_file file = nullptr;
        {
            const std::lock_guard lock(m_mutex);
            if (!(file = sftp_open(m_sftp, path.toUtf8().constData(), O_WRONLY | O_CREAT | O_EXCL, mode_t(perms) & 07777)))
                return existsOr(path, error());
        }
        std::deque<sftp_aio> queue;
        std::vector<char> buffer(m_writeSize);
        std::error_code ec;
        bool more = true, canceled = false;
        while (more || !queue.empty()) {
            if (more && queue.size() < kInFlight) {
                const qint64 n = source(buffer.data(), qint64(buffer.size()));
                if (n <= 0) {
                    canceled = n < 0;
                    more = false;
                    continue;
                }
                const std::lock_guard lock(m_mutex);
                sftp_aio aio = nullptr;
                if (sftp_aio_begin_write(file, buffer.data(), size_t(n), &aio) != n) {
                    if (aio)
                        queue.push_back(aio);
                    ec = error();
                    more = false;
                } else {
                    queue.push_back(aio);
                }
                continue;
            }
            const std::lock_guard lock(m_mutex);
            if (sftp_aio_wait_write(&queue.front()) < 0 && !ec) {
                ec = error();
                more = false;
            }
            queue.pop_front();
        }
        const std::lock_guard lock(m_mutex);
        if (sftp_close(file) != 0 && !ec)
            ec = error();
        if (ec || canceled)
            return ec ? ec : errc(std::errc::operation_canceled);
        return {};
    }

private:
    struct Unlock {
        SftpFs *self;
        QString key;
        bool asked = false, wrong = false, canceled = false;
    };

    static int askPassphrase(const char *, char *buf, size_t len, int, int, void *userdata)
    {
        auto *u = static_cast<Unlock *>(userdata);
        u->asked = true;
        const QString key = QDir::toNativeSeparators(u->key);
        std::optional<QString> answer = RemoteAuth::secret(u->self->m_who, u->wrong ? tr("Wrong passphrase for %1, try again:").arg(key) : tr("Passphrase for %1:").arg(key));
        if (!answer) {
            u->canceled = true;
            return -1;
        }
        QByteArray b = answer->toUtf8();
        wipe(*answer);
        const bool fits = size_t(b.size()) < len;
        if (fits)
            std::memcpy(buf, b.constData(), size_t(b.size()) + 1);
        wipe(b);
        return fits ? 0 : -1;
    }

    // Offers the public key first, so that only a private key the server accepts asks for its passphrase.
    int keyAuth(const QString &path)
    {
        const QByteArray file = QFile::encodeName(path);
        if (!QFile::exists(path))
            return SSH_AUTH_DENIED;
        if (ssh_key pub = nullptr; ssh_pki_import_pubkey_file((file + ".pub").constData(), &pub) == SSH_OK) {
            const int offer = ssh_userauth_try_publickey(m_ssh, nullptr, pub);
            ssh_key_free(pub);
            if (offer != SSH_AUTH_SUCCESS)
                return offer;
        }
        Unlock unlock{this, path};
        for (int attempt = 0; attempt < 3 && !unlock.canceled; ++attempt) {
            ssh_key key = nullptr;
            if (ssh_pki_import_privkey_file(file.constData(), nullptr, askPassphrase, &unlock, &key) == SSH_OK) {
                const int rc = ssh_userauth_publickey(m_ssh, nullptr, key);
                ssh_key_free(key);
                return rc;
            }
            if (!unlock.asked)
                break; // not a passphrase problem
            unlock.asked = false;
            unlock.wrong = true;
        }
        return SSH_AUTH_DENIED;
    }

    QString sshError() const
    {
        return QString::fromUtf8(ssh_get_error(m_ssh));
    }

    QString checkHost()
    {
        ssh_key key = nullptr;
        if (ssh_get_server_publickey(m_ssh, &key) != SSH_OK)
            return sshError();
        unsigned char *hash = nullptr;
        size_t len = 0;
        const int rc = ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &len);
        const QString type = QString::fromLatin1(ssh_key_type_to_char(ssh_key_type(key)));
        ssh_key_free(key);
        if (rc != 0)
            return sshError();
        char *fp = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, len);
        ssh_clean_pubkey_hash(&hash);
        const QString fingerprint = QString::fromLatin1(fp);
        ssh_string_free_char(fp);

        switch (ssh_session_is_known_server(m_ssh)) {
        case SSH_KNOWN_HOSTS_OK:
            return {};
        case SSH_KNOWN_HOSTS_CHANGED:
        case SSH_KNOWN_HOSTS_OTHER:
            // Trusted for this connection only: known_hosts keeps the old key, so the warning comes back next time.
            return RemoteAuth::trust(m_who, type, fingerprint, true) ? QString() : tr("the server's key has changed and was not trusted");
        case SSH_KNOWN_HOSTS_UNKNOWN:
        case SSH_KNOWN_HOSTS_NOT_FOUND:
            if (!RemoteAuth::trust(m_who, type, fingerprint, false))
                return tr("the server's key was not trusted");
            if (ssh_session_update_known_hosts(m_ssh) != SSH_OK)
                qWarning("fuin: could not add the server's key to known_hosts: %s", ssh_get_error(m_ssh));
            return {};
        case SSH_KNOWN_HOSTS_ERROR:
            break;
        }
        return sshError();
    }

    QString authenticate(QString password, const QStringList &keys)
    {
        int rc = ssh_userauth_none(m_ssh, nullptr);
        if (rc == SSH_AUTH_SUCCESS)
            return {};
        if (rc == SSH_AUTH_ERROR)
            return sshError();
        const int methods = ssh_userauth_list(m_ssh, nullptr);
        if (methods & SSH_AUTH_METHOD_PUBLICKEY) {
            if (ssh_userauth_agent(m_ssh, nullptr) == SSH_AUTH_SUCCESS)
                return {};
            for (const QString &key : keys)
                if ((rc = keyAuth(key)) == SSH_AUTH_SUCCESS)
                    return {};
            if (!ssh_is_connected(m_ssh))
                return sshError();
        }
        if (!(methods & (SSH_AUTH_METHOD_PASSWORD | SSH_AUTH_METHOD_INTERACTIVE)))
            return tr("the server accepted none of the keys");
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (password.isEmpty()) {
                std::optional<QString> answer = RemoteAuth::secret(m_who, attempt ? tr("Wrong password, try again:") : tr("Password:"));
                if (!answer)
                    return tr("authentication canceled");
                password = std::move(*answer);
            }
            rc = passwordAuth(password, methods);
            wipe(password);
            if (rc == SSH_AUTH_SUCCESS)
                return {};
            if (rc == SSH_AUTH_ERROR)
                return sshError();
        }
        return tr("authentication failed");
    }

    int passwordAuth(const QString &password, int methods)
    {
        QByteArray pw = password.toUtf8();
        int rc = SSH_AUTH_DENIED;
        if (methods & SSH_AUTH_METHOD_PASSWORD)
            rc = ssh_userauth_password(m_ssh, nullptr, pw.constData());
        if (rc == SSH_AUTH_DENIED && (methods & SSH_AUTH_METHOD_INTERACTIVE)) {
            // Servers behind PAM often take a password only this way: it answers every hidden prompt.
            for (int round = 0; round < 4 && (rc = ssh_userauth_kbdint(m_ssh, nullptr, nullptr)) == SSH_AUTH_INFO; ++round) {
                for (int i = 0, n = ssh_userauth_kbdint_getnprompts(m_ssh); i < n; ++i) {
                    char echo = 0;
                    ssh_userauth_kbdint_getprompt(m_ssh, unsigned(i), &echo);
                    ssh_userauth_kbdint_setanswer(m_ssh, unsigned(i), echo ? "" : pw.constData());
                }
            }
        }
        wipe(pw);
        return rc == SSH_AUTH_INFO ? SSH_AUTH_DENIED : rc;
    }

    // With the lock held: the last call's error.
    std::error_code error() const
    {
        if (!ssh_is_connected(m_ssh))
            return errc(std::errc::connection_aborted);
        switch (sftp_get_error(m_sftp)) {
        case SSH_FX_NO_SUCH_FILE:
        case SSH_FX_NO_SUCH_PATH:
            return errc(std::errc::no_such_file_or_directory);
        case SSH_FX_PERMISSION_DENIED:
            return errc(std::errc::permission_denied);
        case SSH_FX_FILE_ALREADY_EXISTS:
            return errc(std::errc::file_exists);
        case SSH_FX_WRITE_PROTECT:
            return errc(std::errc::read_only_file_system);
        case SSH_FX_OP_UNSUPPORTED:
            return errc(std::errc::not_supported);
        case SSH_FX_NO_CONNECTION:
        case SSH_FX_CONNECTION_LOST:
            return errc(std::errc::connection_aborted);
        default:
            return errc(std::errc::io_error);
        }
    }

    // SFTP v3 servers report an existing target as a plain failure.
    std::error_code existsOr(const QString &path, std::error_code ec)
    {
        Stat st;
        return ec == std::errc::io_error && !statLocked(path, st) ? errc(std::errc::file_exists) : ec;
    }

    std::error_code statLocked(const QString &path, Stat &st)
    {
        st = {};
        sftp_attributes a = sftp_lstat(m_sftp, path.toUtf8().constData());
        if (!a) {
            const std::error_code ec = error();
            st.status = sfs::file_status(ec == std::errc::no_such_file_or_directory ? sfs::file_type::not_found : sfs::file_type::none);
            return ec;
        }
        st.status = sfs::file_status(fileType(a->type), sfs::perms(a->permissions & 07777));
        st.size = qint64(a->size);
        st.mtime = qint64(a->mtime);
        sftp_attributes_free(a);
        return {};
    }

    std::mutex m_mutex; // libssh sessions take one call at a time
    ssh_session m_ssh = nullptr;
    sftp_session m_sftp = nullptr;
    QString m_who; // user@host[:port], for the questions
    size_t m_readSize = 0, m_writeSize = 0;
};

// Never freed: closing sessions while the app exits would only wait on the network.
std::mutex &poolMutex()
{
    static auto *m = new std::mutex;
    return *m;
}

QHash<QString, std::shared_ptr<SftpFs>> &pool()
{
    static auto *p = new QHash<QString, std::shared_ptr<SftpFs>>;
    return *p;
}

}

std::shared_ptr<RemoteFs> sftpGet(const QUrl &url, QString &error)
{
    // shortcut: connects one server at a time, so one server's questions are never asked twice; a server that
    // waits for an answer holds back the others until then.
    const std::lock_guard lock(poolMutex());
    const QString key = url.userName() + u'@' + url.host() + u':' + QString::number(url.port());
    if (const auto it = pool().constFind(key); it != pool().cend()) {
        if ((*it)->connected())
            return *it;
        pool().erase(it);
    }
    auto fs = std::make_shared<SftpFs>();
    if (error = fs->connect(url); !error.isEmpty())
        return nullptr;
    pool().insert(key, fs);
    return fs;
}

void sftpDisconnectAll()
{
    const std::lock_guard lock(poolMutex());
    pool().clear();
}

}
