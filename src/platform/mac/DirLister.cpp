// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QFile>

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
}

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    const QString base = path.endsWith(u'/') ? path : path + u'/';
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

}
