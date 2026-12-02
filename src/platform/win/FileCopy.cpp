// SPDX-License-Identifier: MIT
// Not compiled on Linux: checked only by the Windows build.
#include "../FileJobsBackend.h"

#include <windows.h>

namespace platform {

namespace {

DWORD CALLBACK status(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID ctx)
{
    return (*static_cast<const std::function<bool(qint64)> *>(ctx))(transferred.QuadPart) ? PROGRESS_CONTINUE : PROGRESS_CANCEL;
}

std::error_code lastError()
{
    const DWORD err = GetLastError();
    if (err == ERROR_REQUEST_ABORTED)
        return std::make_error_code(std::errc::operation_canceled);
    return {int(err), std::system_category()};
}

}

std::error_code copyFile(const std::filesystem::path &src, const std::filesystem::path &dst, const std::function<bool(qint64)> &progress)
{
    // Keeps attributes and times, and clones blocks on ReFS (Dev Drive, Windows Server) where it can.
    const auto ctx = const_cast<void *>(static_cast<const void *>(&progress));
    return CopyFileExW(src.c_str(), dst.c_str(), status, ctx, nullptr, COPY_FILE_FAIL_IF_EXISTS) ? std::error_code() : lastError();
}

std::error_code renameNoReplace(const std::filesystem::path &src, const std::filesystem::path &dst)
{
    // Without MOVEFILE_COPY_ALLOWED another volume fails with ERROR_NOT_SAME_DEVICE (cross_device_link).
    return MoveFileExW(src.c_str(), dst.c_str(), 0) ? std::error_code() : lastError();
}

}
