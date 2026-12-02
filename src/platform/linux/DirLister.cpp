// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QFile>
#include <QHash>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>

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

class InotifyWatch;

// One inotify instance for the process, with a watch descriptor per folder: the per-user limit on instances is small
// (128 on many distributions), the one on watches large. Lives on the UI thread and is never destroyed.
struct Inotify {
    explicit Inotify(int fd)
        : fd(fd)
        , notifier(fd, QSocketNotifier::Read)
    {
        // Reading at most every 50 ms leaves the rest queued in the kernel, which merges identical unread events:
        // a file written to nonstop wakes the UI thread 20 times a second instead of once per write.
        pause.setSingleShot(true);
        pause.setInterval(50);
        QObject::connect(&notifier, &QSocketNotifier::activated, &notifier, [this] { read(); });
        QObject::connect(&pause, &QTimer::timeout, &notifier, [this] { notifier.setEnabled(true); });
    }

    static Inotify *instance()
    {
        static Inotify *const self = [] {
            const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
            return fd < 0 ? nullptr : new Inotify(fd);
        }();
        return self;
    }

    void read();

    int fd;
    QSocketNotifier notifier;
    QTimer pause;
    QHash<int, QList<InotifyWatch *>> watches; // by descriptor, which watchers of the same folder share
};

class InotifyWatch final : public DirWatch
{
public:
    InotifyWatch(int wd, std::function<void()> ready)
        : wd(wd)
        , m_ready(std::move(ready))
    {
    }

    ~InotifyWatch() override
    {
        Inotify *in = Inotify::instance();
        const auto it = in->watches.find(wd); // none once the kernel dropped the descriptor
        if (it == in->watches.end())
            return;
        it->removeOne(this);
        if (it->isEmpty()) {
            inotify_rm_watch(in->fd, wd);
            in->watches.erase(it);
        }
    }

    DirChanges take() override
    {
        m_signaled = false;
        return std::exchange(changes, {});
    }

    void notify()
    {
        if (!std::exchange(m_signaled, true))
            m_ready();
    }

    const int wd;
    DirChanges changes;

private:
    std::function<void()> m_ready;
    bool m_signaled = false;
};

void Inotify::read()
{
    notifier.setEnabled(false);
    pause.start();
    QSet<InotifyWatch *> touched;
    struct {
        int wd = -1;
        uint32_t cookie = 0;
        QString name;
    } movedFrom;
    alignas(inotify_event) char buf[64 * 1024];
    for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) > 0;) {
        for (const char *p = buf; p < buf + n;) {
            const auto *ev = reinterpret_cast<const inotify_event *>(p);
            p += sizeof(inotify_event) + ev->len;
            if (ev->mask & IN_Q_OVERFLOW) {
                for (const QList<InotifyWatch *> &list : std::as_const(watches))
                    for (InotifyWatch *w : list) {
                        w->changes.relist = true;
                        touched.insert(w);
                    }
                continue;
            }
            const auto it = watches.find(ev->wd);
            if (it == watches.end())
                continue; // removed since
            const QString name = ev->len ? QFile::decodeName(ev->name) : QString();
            const bool renamed = ev->mask & IN_MOVED_TO && movedFrom.wd == ev->wd && movedFrom.cookie == ev->cookie;
            for (InotifyWatch *w : std::as_const(*it)) {
                touched.insert(w);
                if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED))
                    w->changes.gone = true;
                if (!name.isEmpty())
                    w->changes.names.insert(name);
                if (renamed)
                    w->changes.renames.append({movedFrom.name, name});
            }
            if (ev->mask & IN_MOVED_FROM)
                movedFrom = {ev->wd, ev->cookie, name};
            if (ev->mask & IN_IGNORED) // the kernel dropped the descriptor, and may hand its number out again
                watches.erase(it);
        }
    }
    for (InotifyWatch *w : std::as_const(touched))
        w->notify();
}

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

std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready)
{
    Inotify *in = Inotify::instance();
    if (!in)
        return nullptr;
    constexpr uint32_t mask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO
        | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_EXCL_UNLINK;
    const int wd = inotify_add_watch(in->fd, QFile::encodeName(path).constData(), mask);
    if (wd < 0) {
        if (static bool warned = false; errno == ENOSPC && !std::exchange(warned, true))
            qWarning("No inotify watches left (fs.inotify.max_user_watches): folders such as %s show changes only "
                     "when refreshed",
                     qPrintable(path));
        return nullptr;
    }
    auto w = std::make_unique<InotifyWatch>(wd, std::move(ready));
    in->watches[wd].append(w.get());
    return w;
}

}
