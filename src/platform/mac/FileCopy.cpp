// SPDX-License-Identifier: MIT
// Not compiled on Linux: checked only by the macOS build.
#include "../FileJobsBackend.h"

#include <cerrno>
#include <cstdio>

#include <copyfile.h>

namespace platform {

namespace {

struct Progress {
    const std::function<bool(qint64)> &report;
    bool canceled = false;
};

int status(int what, int stage, copyfile_state_t state, const char *, const char *, void *ctx)
{
    auto *p = static_cast<Progress *>(ctx);
    if (what == COPYFILE_COPY_DATA && stage == COPYFILE_PROGRESS) {
        off_t copied = 0;
        copyfile_state_get(state, COPYFILE_STATE_COPIED, &copied);
        if (!p->report(qint64(copied))) {
            p->canceled = true;
            return COPYFILE_QUIT;
        }
    }
    return COPYFILE_CONTINUE;
}

}

std::error_code copyFile(const std::filesystem::path &src, const std::filesystem::path &dst, const std::function<bool(qint64)> &progress)
{
    // COPYFILE_CLONE clones on APFS and copies elsewhere; COPYFILE_ALL brings permissions, times, xattrs and ACLs.
    Progress p{progress};
    copyfile_state_t state = copyfile_state_alloc();
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, reinterpret_cast<const void *>(&status));
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &p);
    const int r = copyfile(src.c_str(), dst.c_str(), state, COPYFILE_ALL | COPYFILE_CLONE | COPYFILE_EXCL);
    const int err = errno;
    copyfile_state_free(state);
    if (p.canceled)
        return std::make_error_code(std::errc::operation_canceled);
    return r == 0 ? std::error_code() : std::error_code(err, std::generic_category());
}

std::error_code renameNoReplace(const std::filesystem::path &src, const std::filesystem::path &dst)
{
    return renamex_np(src.c_str(), dst.c_str(), RENAME_EXCL) == 0 ? std::error_code() : std::error_code(errno, std::generic_category());
}

}
