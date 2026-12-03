// SPDX-License-Identifier: MIT
#include "../DirListerBackend.h"
#include "../Paths.h"

#include <QWinEventNotifier>

#include <windows.h>

namespace platform {

namespace {

QString withSlash(const QString &path)
{
    return path.endsWith(u'/') ? path : path + u'/';
}

FileEntry toEntry(const WIN32_FIND_DATAW &fd, const QString &base)
{
    FileEntry e;
    e.name = QString::fromWCharArray(fd.cFileName);
    e.url = QUrl::fromLocalFile(base + e.name);
    e.isDir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    e.isLink = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
    e.isHidden = (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) || e.name.startsWith(u'.');
    e.size = e.isDir ? 0 : qint64(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow;
    // FILETIME counts 100 ns ticks since 1601-01-01.
    const qint64 ticks = qint64(fd.ftLastWriteTime.dwHighDateTime) << 32 | fd.ftLastWriteTime.dwLowDateTime;
    e.mtime = ticks / 10000000 - 11644473600;
    return e;
}

HANDLE findFirst(const QString &pattern, WIN32_FIND_DATAW &fd)
{
    // Basic info skips the 8.3 names, and the large fetch asks for big batches: everything comes without a stat per file.
    const QString native = paths::toLongPath(pattern);
    return FindFirstFileExW(reinterpret_cast<const wchar_t *>(native.utf16()), FindExInfoBasic, &fd,
                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
}

// shortcut: the watched folder being moved is not reported (its handle follows it), only its deletion; also watch the
// parent if users hit it.
class ChangesWatch final : public DirWatch
{
public:
    ChangesWatch(HANDLE dir, std::function<void()> ready)
        : m_dir(dir)
        , m_event(CreateEventW(nullptr, TRUE, FALSE, nullptr))
        , m_notifier(m_event)
    {
        m_ov.hEvent = m_event;
        QObject::connect(&m_notifier, &QWinEventNotifier::activated, &m_notifier, [this, ready = std::move(ready)] {
            m_notifier.setEnabled(false);
            ready();
        });
        arm();
    }

    ~ChangesWatch() override
    {
        m_notifier.setEnabled(false);
        if (m_armed && CancelIoEx(m_dir, &m_ov)) {
            DWORD n;
            GetOverlappedResult(m_dir, &m_ov, &n, TRUE); // the kernel writes into m_buf until the cancel lands
        }
        CloseHandle(m_dir);
        CloseHandle(m_event);
    }

    bool armed() const { return m_armed; }

    // Quiet until here: the system keeps gathering changes for the handle between two reads.
    DirChanges take() override
    {
        DirChanges c;
        DWORD n = 0;
        if (!GetOverlappedResult(m_dir, &m_ov, &n, FALSE)) {
            if (GetLastError() == ERROR_IO_INCOMPLETE) {
                m_notifier.setEnabled(true);
                return c;
            }
            m_armed = false;
            c.gone = true; // ERROR_ACCESS_DENIED once the folder is deleted
            return c;
        }
        if (n == 0)
            c.relist = true; // the system's buffer overflowed
        QString renamedFrom;
        for (const char *p = reinterpret_cast<const char *>(m_buf); n;) {
            const auto *info = reinterpret_cast<const FILE_NOTIFY_INFORMATION *>(p);
            const QString name = QString::fromWCharArray(info->FileName, int(info->FileNameLength / sizeof(wchar_t)));
            c.names.insert(name);
            if (info->Action == FILE_ACTION_RENAMED_OLD_NAME)
                renamedFrom = name;
            else if (info->Action == FILE_ACTION_RENAMED_NEW_NAME && !renamedFrom.isEmpty())
                c.renames.append({std::exchange(renamedFrom, {}), name});
            if (!info->NextEntryOffset)
                break;
            p += info->NextEntryOffset;
        }
        if (!arm())
            c.gone = true;
        return c;
    }

private:
    bool arm()
    {
        constexpr DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
            | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
        ResetEvent(m_event);
        m_armed = ReadDirectoryChangesW(m_dir, m_buf, sizeof m_buf, FALSE, filter, nullptr, &m_ov, nullptr);
        m_notifier.setEnabled(m_armed);
        return m_armed;
    }

    HANDLE m_dir;
    HANDLE m_event;
    OVERLAPPED m_ov{};
    QWinEventNotifier m_notifier;
    bool m_armed = false;
    DWORD m_buf[16 * 1024]; // 64 KiB, the most a network share returns, DWORD-aligned as the records need
};

}

int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    const QString base = withSlash(path);
    WIN32_FIND_DATAW fd;
    const HANDLE h = findFirst(base + u'*', fd);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? 0 : int(err); // an empty drive root has no entries at all
    }
    do {
        if (canceled.load(std::memory_order_relaxed))
            break;
        if (const wchar_t *n = fd.cFileName; n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
            continue;
        add(toEntry(fd, base));
    } while (FindNextFileW(h, &fd));
    const DWORD err = canceled.load(std::memory_order_relaxed) ? ERROR_NO_MORE_FILES : GetLastError();
    FindClose(h);
    return err == ERROR_NO_MORE_FILES ? 0 : int(err);
}

bool statLocalEntry(const QString &path, const QString &name, FileEntry &e)
{
    const QString base = withSlash(path);
    WIN32_FIND_DATAW fd;
    const HANDLE h = findFirst(base + name, fd);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FindClose(h);
    e = toEntry(fd, base);
    return true;
}

std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready)
{
    const QString native = paths::toLongPath(path);
    const HANDLE dir = CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()), FILE_LIST_DIRECTORY,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE)
        return nullptr;
    auto w = std::make_unique<ChangesWatch>(dir, std::move(ready));
    return w->armed() ? std::move(w) : nullptr;
}

}
