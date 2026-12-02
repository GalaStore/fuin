// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QFile>

#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace platform {

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    const QString base = path.endsWith(u'/') ? path : path + u'/';
    constexpr size_t kBufSize = 256 * 1024;
    const std::unique_ptr<char[]> buf(new char[kBufSize]);
    constexpr unsigned kMask = STATX_TYPE | STATX_SIZE | STATX_MTIME;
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
            // AT_STATX_DONT_SYNC: take a network file system's cached attributes instead of asking the server per file.
            struct statx st{};
            if (statx(fd, name, AT_SYMLINK_NOFOLLOW | AT_STATX_DONT_SYNC, kMask, &st) != 0) {
                if (errno == ENOENT)
                    continue; // removed since getdents64
                st.stx_mode = DTTOIF(d->d_type); // no search permission on the folder: list the name and type only
            }
            FileEntry e;
            e.isLink = S_ISLNK(st.stx_mode);
            // A link shows its target's type, size and time; a broken one keeps its own.
            if (struct statx target{}; e.isLink && statx(fd, name, AT_STATX_DONT_SYNC, kMask, &target) == 0)
                st = target;
            e.name = QFile::decodeName(name);
            // QUrl::fromLocalFile without its Windows drive and UNC checks, a sixth of the listing time.
            e.url.setScheme(QStringLiteral("file"));
            e.url.setPath(base + e.name, QUrl::DecodedMode);
            e.isDir = S_ISDIR(st.stx_mode);
            e.size = e.isDir ? 0 : qint64(st.stx_size);
            e.mtime = st.stx_mtime.tv_sec;
            e.isHidden = name[0] == '.';
            add(std::move(e));
        }
    }
    ::close(fd);
    return err;
}

}
