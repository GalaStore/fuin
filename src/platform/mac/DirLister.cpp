// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QObject>

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>

#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <unistd.h>

namespace platform {

namespace {
template<typename T>
T take(const char *&p)
{
    T v;
    std::memcpy(&v, p, sizeof v);
    p += sizeof v;
    return v;
}

QString withSlash(const QString &path)
{
    return path.endsWith(u'/') ? path : path + u'/';
}

// FSEvents reports whole paths for the folder's subtree; only the folder's own children count. Its events come on a
// queue of their own, since Qt's event loop drains the main dispatch queue only with the Cocoa platform plugin.
class FsEventsWatch final : public DirWatch
{
public:
    FsEventsWatch(const QString &path, std::function<void()> ready)
        : m_base(withSlash(QFileInfo(path).canonicalFilePath())) // events carry resolved paths (/private/var)
        , m_ready(std::move(ready))
    {
        const CFStringRef dir = path.toCFString();
        const void *values[] = {dir};
        const CFArrayRef paths = CFArrayCreate(nullptr, values, 1, &kCFTypeArrayCallBacks);
        FSEventStreamContext ctx{0, this, nullptr, nullptr, nullptr};
        // 50 ms of latency lets FSEvents merge a burst before DirLister's own settling.
        m_stream = FSEventStreamCreate(nullptr, &FsEventsWatch::callback, &ctx, paths, kFSEventStreamEventIdSinceNow,
                                       0.05, kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot);
        CFRelease(paths);
        CFRelease(dir);
        FSEventStreamSetDispatchQueue(m_stream, m_queue);
        m_started = FSEventStreamStart(m_stream);
    }

    ~FsEventsWatch() override
    {
        if (m_started)
            FSEventStreamStop(m_stream);
        FSEventStreamInvalidate(m_stream);
        FSEventStreamRelease(m_stream);
        dispatch_sync_f(m_queue, nullptr, [](void *) {}); // waits for a callback still running with this
        dispatch_release(m_queue);
    }

    bool started() const { return m_started; }

    DirChanges take() override
    {
        const QMutexLocker lock(&m_mutex);
        m_signaled = false;
        return std::exchange(m_changes, {});
    }

private:
    static void callback(ConstFSEventStreamRef, void *info, size_t count, void *eventPaths,
                         const FSEventStreamEventFlags flags[], const FSEventStreamEventId ids[])
    {
        auto *w = static_cast<FsEventsWatch *>(info);
        const QMutexLocker lock(&w->m_mutex);
        DirChanges &c = w->m_changes;
        const auto *paths = static_cast<char **>(eventPaths);
        QString renamed; // a rename arrives as two consecutive renamed events, the old path first
        for (size_t i = 0; i < count; ++i) {
            const FSEventStreamEventFlags f = flags[i];
            if (f & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped
                     | kFSEventStreamEventFlagKernelDropped))
                c.relist = true;
            if (f & (kFSEventStreamEventFlagRootChanged | kFSEventStreamEventFlagUnmount))
                c.gone = true;
            const QString path = QFile::decodeName(paths[i]);
            if (!path.startsWith(w->m_base))
                continue;
            const QString name = path.mid(w->m_base.size());
            if (name.isEmpty() || name.contains(u'/'))
                continue;
            c.names.insert(name);
            if (!(f & kFSEventStreamEventFlagItemRenamed))
                renamed.clear();
            else if (renamed.isEmpty() || ids[i] != ids[i - 1] + 1)
                renamed = name;
            else
                c.renames.append({std::exchange(renamed, {}), name}); // DirLister keeps it only if the stats agree
        }
        if (!w->m_signaled && (c.relist || c.gone || !c.names.isEmpty())) {
            w->m_signaled = true;
            // Deleting m_context with this watch drops the call when it has not run yet.
            QMetaObject::invokeMethod(&w->m_context, [w] { w->m_ready(); }, Qt::QueuedConnection);
        }
    }

    QString m_base;
    std::function<void()> m_ready;
    QObject m_context; // lives on the watching thread
    QMutex m_mutex;
    dispatch_queue_t m_queue = dispatch_queue_create("fuin.dirwatch", DISPATCH_QUEUE_SERIAL);
    FSEventStreamRef m_stream = nullptr;
    DirChanges m_changes;
    bool m_started = false;
    bool m_signaled = false;
};

}

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    const QString base = withSlash(path);
    // Each record holds the requested attributes in this bit order, after the returned set and the error.
    attrlist req{};
    req.bitmapcount = ATTR_BIT_MAP_COUNT;
    req.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_ERROR | ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME | ATTR_CMN_FLAGS;
    req.fileattr = ATTR_FILE_DATALENGTH;
    constexpr size_t kBufSize = 256 * 1024;
    const std::unique_ptr<char[]> buf(new char[kBufSize]);
    int err = 0;
    while (!canceled.load(std::memory_order_relaxed)) {
        const int count = getattrlistbulk(fd, &req, buf.get(), kBufSize, 0);
        if (count <= 0) {
            err = count < 0 ? errno : 0;
            break;
        }
        const char *rec = buf.get();
        for (int i = 0; i < count; ++i) {
            const char *p = rec;
            rec += take<uint32_t>(p);
            const auto returned = take<attribute_set_t>(p);
            if (returned.commonattr & ATTR_CMN_ERROR)
                p += sizeof(uint32_t); // the attributes that failed are simply not in returned
            const char *nameField = p;
            const char *name = nameField + take<attrreference_t>(p).attr_dataoffset;
            const auto type = returned.commonattr & ATTR_CMN_OBJTYPE ? take<fsobj_type_t>(p) : VNON;
            const auto mtime = returned.commonattr & ATTR_CMN_MODTIME ? take<timespec>(p) : timespec{};
            const auto flags = returned.commonattr & ATTR_CMN_FLAGS ? take<uint32_t>(p) : 0u;
            const auto size = returned.fileattr & ATTR_FILE_DATALENGTH ? take<off_t>(p) : off_t(0);

            FileEntry e;
            e.name = QFile::decodeName(name);
            e.url = QUrl::fromLocalFile(base + e.name);
            e.isLink = type == VLNK;
            e.isDir = type == VDIR;
            e.size = size;
            e.mtime = mtime.tv_sec;
            // A link shows its target's type, size and time; a broken one keeps its own.
            if (struct stat st; e.isLink && fstatat(fd, name, &st, 0) == 0) {
                e.isDir = S_ISDIR(st.st_mode);
                e.size = st.st_size;
                e.mtime = st.st_mtimespec.tv_sec;
            }
            if (e.isDir)
                e.size = 0;
            e.isHidden = name[0] == '.' || (flags & UF_HIDDEN);
            add(std::move(e));
        }
    }
    ::close(fd);
    return err;
}

bool statLocalEntry(const QString &path, const QString &name, FileEntry &e)
{
    const QString base = withSlash(path);
    const QByteArray full = QFile::encodeName(base + name);
    struct stat own;
    if (::lstat(full.constData(), &own) != 0)
        return false;
    e.name = name;
    e.url = QUrl::fromLocalFile(base + name);
    e.isLink = S_ISLNK(own.st_mode);
    // A link shows its target's type, size and time; a broken one keeps its own.
    struct stat st = own;
    if (struct stat target; e.isLink && ::stat(full.constData(), &target) == 0)
        st = target;
    e.isDir = S_ISDIR(st.st_mode);
    e.size = e.isDir ? 0 : st.st_size;
    e.mtime = st.st_mtimespec.tv_sec;
    e.isHidden = name.startsWith(u'.') || (own.st_flags & UF_HIDDEN);
    return true;
}

std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready)
{
    if (!QFileInfo(path).isDir())
        return nullptr;
    auto w = std::make_unique<FsEventsWatch>(path, std::move(ready));
    return w->started() ? std::move(w) : nullptr;
}

}
