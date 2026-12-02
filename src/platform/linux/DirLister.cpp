// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QFile>
#include <QSocketNotifier>

#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace platform {

namespace {

constexpr unsigned kMask = STATX_TYPE | STATX_SIZE | STATX_MTIME;

// name is relative to dirfd. False once it no longer exists.
bool fill(int dirfd, const char *name, mode_t type, const QString &base, FileEntry &e)
{
    // AT_STATX_DONT_SYNC: take a network file system's cached attributes instead of asking the server per file.
    struct statx st{};
    if (statx(dirfd, name, AT_SYMLINK_NOFOLLOW | AT_STATX_DONT_SYNC, kMask, &st) != 0) {
        if (errno == ENOENT)
            return false;
        st.stx_mode = type; // no search permission on the folder: the name and type only
    }
    e.isLink = S_ISLNK(st.stx_mode);
    // A link shows its target's type, size and time; a broken one keeps its own.
    if (struct statx target{}; e.isLink && statx(dirfd, name, AT_STATX_DONT_SYNC, kMask, &target) == 0)
        st = target;
    e.name = QFile::decodeName(name);
    // QUrl::fromLocalFile without its Windows drive and UNC checks, a sixth of the listing time.
    e.url.setScheme(QStringLiteral("file"));
    e.url.setPath(base + e.name, QUrl::DecodedMode);
    e.isDir = S_ISDIR(st.stx_mode);
    e.size = e.isDir ? 0 : qint64(st.stx_size);
    e.mtime = st.stx_mtime.tv_sec;
    e.isHidden = name[0] == '.';
    return true;
}

QString withSlash(const QString &path)
{
    return path.endsWith(u'/') ? path : path + u'/';
}

class InotifyWatch final : public DirWatch
{
public:
    InotifyWatch(int fd, std::function<void()> ready)
        : m_fd(fd)
        , m_notifier(fd, QSocketNotifier::Read)
    {
        // Quiet until take(): unread identical events merge in the kernel, so a file written nonstop wakes us once.
        QObject::connect(&m_notifier, &QSocketNotifier::activated, &m_notifier, [this, ready = std::move(ready)] {
            m_notifier.setEnabled(false);
            ready();
        });
    }

    ~InotifyWatch() override
    {
        m_notifier.setEnabled(false);
        ::close(m_fd);
    }

    DirChanges take() override
    {
        DirChanges c;
        alignas(inotify_event) char buf[64 * 1024];
        std::pair<uint32_t, QString> movedFrom;
        for (ssize_t n; (n = ::read(m_fd, buf, sizeof buf)) > 0;) {
            for (const char *p = buf; p < buf + n;) {
                const auto *ev = reinterpret_cast<const inotify_event *>(p);
                p += sizeof(inotify_event) + ev->len;
                if (ev->mask & IN_Q_OVERFLOW)
                    c.relist = true;
                if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED))
                    c.gone = true;
                if (!ev->len)
                    continue;
                const QString name = QFile::decodeName(ev->name);
                c.names.insert(name);
                if (ev->mask & IN_MOVED_FROM)
                    movedFrom = {ev->cookie, name};
                else if (ev->mask & IN_MOVED_TO && ev->cookie == movedFrom.first && !movedFrom.second.isEmpty())
                    c.renames.append({std::exchange(movedFrom, {}).second, name});
            }
        }
        m_notifier.setEnabled(true);
        return c;
    }

private:
    int m_fd;
    QSocketNotifier m_notifier;
};

}

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    const QString base = withSlash(path);
    constexpr size_t kBufSize = 256 * 1024;
    const std::unique_ptr<char[]> buf(new char[kBufSize]);
    int err = 0;
    while (!canceled.load(std::memory_order_relaxed)) {
        const ssize_t n = getdents64(fd, buf.get(), kBufSize);
        if (n <= 0) {
            err = n < 0 ? errno : 0;
            break;
        }
        for (ssize_t off = 0; off < n && !canceled.load(std::memory_order_relaxed);) {
            const auto *d = reinterpret_cast<const dirent64 *>(buf.get() + off);
            off += d->d_reclen;
            const char *name = d->d_name;
            if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
                continue;
            if (FileEntry e; fill(fd, name, DTTOIF(d->d_type), base, e)) // false: removed since getdents64
                add(std::move(e));
        }
    }
    ::close(fd);
    return err;
}

bool statLocalEntry(const QString &path, const QString &name, FileEntry &e)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool exists = fill(fd, QFile::encodeName(name).constData(), 0, withSlash(path), e);
    ::close(fd);
    return exists;
}

// shortcut: one inotify instance per open folder (the per-user default is 128 or 1024); share one if tabs hit it.
std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready)
{
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0)
        return nullptr;
    constexpr uint32_t mask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO
        | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_EXCL_UNLINK;
    if (inotify_add_watch(fd, QFile::encodeName(path).constData(), mask) < 0) {
        ::close(fd);
        return nullptr;
    }
    return std::make_unique<InotifyWatch>(fd, std::move(ready));
}

}
