// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"

#include <QDir>

#include <windows.h>

namespace platform {

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const QString base = path.endsWith(u'/') ? path : path + u'/';
    const QString pattern = QDir::toNativeSeparators(base) + u'*';
    // Basic info skips the 8.3 names, and the large fetch asks for big batches: everything comes without a stat per file.
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileExW(reinterpret_cast<const wchar_t *>(pattern.utf16()), FindExInfoBasic, &fd,
                                      FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? 0 : int(err); // an empty drive root has no entries at all
    }
    do {
        if (canceled.load(std::memory_order_relaxed))
            break;
        FileEntry e;
        e.name = QString::fromWCharArray(fd.cFileName);
        if (e.name == u"." || e.name == u"..")
            continue;
        e.url = QUrl::fromLocalFile(base + e.name);
        e.isDir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        e.isLink = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
        e.isHidden = (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) || e.name.startsWith(u'.');
        e.size = e.isDir ? 0 : qint64(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow;
        // FILETIME counts 100 ns ticks since 1601-01-01.
        const qint64 ticks = qint64(fd.ftLastWriteTime.dwHighDateTime) << 32 | fd.ftLastWriteTime.dwLowDateTime;
        e.mtime = ticks / 10000000 - 11644473600;
        add(std::move(e));
    } while (FindNextFileW(h, &fd));
    const DWORD err = canceled.load(std::memory_order_relaxed) ? ERROR_NO_MORE_FILES : GetLastError();
    FindClose(h);
    return err == ERROR_NO_MORE_FILES ? 0 : int(err);
}

}
