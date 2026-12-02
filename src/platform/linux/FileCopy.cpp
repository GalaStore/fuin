// SPDX-License-Identifier: MIT
#include "../FileJobsBackend.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace platform {

namespace {

std::error_code lastError()
{
    return {errno, std::generic_category()};
}

struct Fd {
    int fd;
    ~Fd()
    {
        if (fd >= 0)
            ::close(fd);
    }
};

// They hold ACLs and SELinux labels too. Failures (a file system without them, a label we may not set) are ignored.
void copyXattrs(int in, int out)
{
    std::string names(size_t(std::max<ssize_t>(0, flistxattr(in, nullptr, 0))), '\0');
    const ssize_t len = names.empty() ? 0 : flistxattr(in, names.data(), names.size());
    std::string value;
    for (const char *n = names.data(); n < names.data() + std::max<ssize_t>(0, len); n += std::strlen(n) + 1) {
        const ssize_t size = fgetxattr(in, n, nullptr, 0);
        if (size < 0)
            continue;
        value.resize(size_t(size));
        if (const ssize_t got = fgetxattr(in, n, value.data(), value.size()); got >= 0)
            fsetxattr(out, n, value.data(), size_t(got), 0);
    }
}

// read and write, for file systems without copy_file_range between them.
ssize_t copyChunk(int in, int out, size_t size, std::unique_ptr<char[]> &buffer)
{
    constexpr size_t kBuffer = 1 << 20;
    if (!buffer)
        buffer = std::make_unique<char[]>(kBuffer);
    const ssize_t n = ::read(in, buffer.get(), std::min(size, kBuffer));
    for (ssize_t written = 0; n > 0 && written < n;) {
        const ssize_t w = ::write(out, buffer.get() + written, size_t(n - written));
        if (w < 0 && errno != EINTR)
            return -1;
        written += std::max<ssize_t>(0, w);
    }
    return n;
}

}

std::error_code copyFile(const std::filesystem::path &src, const std::filesystem::path &dst, const std::function<bool(qint64)> &progress)
{
    const Fd in{::open(src.c_str(), O_RDONLY | O_CLOEXEC)};
    struct stat st{};
    if (in.fd < 0 || fstat(in.fd, &st) != 0)
        return lastError();
    Fd out{::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
    if (out.fd < 0)
        return lastError();

    // A reflink shares the data (btrfs, XFS, bcachefs…); copy_file_range copies it in the kernel, or server side on NFS.
    if (st.st_size > 0 && ioctl(out.fd, FICLONE, in.fd) != 0) {
        constexpr off_t kChunk = 16 << 20; // the steps progress and cancel come in
        std::unique_ptr<char[]> buffer;
        off_t done = 0;
        while (done < st.st_size) {
            if (!progress(done))
                return std::make_error_code(std::errc::operation_canceled);
            const size_t size = size_t(std::min(st.st_size - done, kChunk));
            ssize_t n = buffer ? -1 : copy_file_range(in.fd, nullptr, out.fd, nullptr, size, 0);
            if (n < 0 && (buffer || errno == EXDEV || errno == EINVAL || errno == EOPNOTSUPP || errno == ENOSYS))
                n = copyChunk(in.fd, out.fd, size, buffer);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                return lastError();
            if (n == 0)
                break;
            done += n;
        }
        if (done != st.st_size) // it changed while being copied
            return std::make_error_code(std::errc::io_error);
    }
    progress(st.st_size);

    copyXattrs(in.fd, out.fd);
    const timespec times[2] = {st.st_atim, st.st_mtim};
    if (fchmod(out.fd, st.st_mode & 07777) != 0 || futimens(out.fd, times) != 0)
        return lastError();
    // close reports late write errors on network file systems.
    if (::close(std::exchange(out.fd, -1)) != 0)
        return lastError();
    return {};
}

std::error_code renameNoReplace(const std::filesystem::path &src, const std::filesystem::path &dst)
{
    if (renameat2(AT_FDCWD, src.c_str(), AT_FDCWD, dst.c_str(), RENAME_NOREPLACE) == 0)
        return {};
    if (errno != EINVAL)
        return lastError();
    // shortcut: file systems without RENAME_NOREPLACE (some FUSE and network ones) get a racy check, as cp and mv do.
    if (struct stat st{}; lstat(dst.c_str(), &st) == 0)
        return std::make_error_code(std::errc::file_exists);
    return ::rename(src.c_str(), dst.c_str()) == 0 ? std::error_code() : lastError();
}

}
