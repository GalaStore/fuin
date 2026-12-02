// SPDX-License-Identifier: MIT
// Backends behind DirLister: the build's native lister and watcher for local folders, KIO for other URLs.
#pragma once

#include "FileEntry.h"

#include <QSet>

#include <atomic>
#include <functional>
#include <memory>

class QObject;

namespace platform {

class DirLister;

// Runs on a worker thread and returns early once canceled is set. Returns 0 or the OS error code (errno, GetLastError).
// Entries come without mimeType: FileEntry::mime() fills it on the UI thread.
int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add);

// Fills e as listLocalDir would for the child name of the folder at path. False when it no longer exists.
bool statLocalEntry(const QString &path, const QString &name, FileEntry &e);

// What a folder watcher saw. Names are hints: DirLister stats each one for its current state.
struct DirChanges {
    QSet<QString> names;
    QList<QPair<QString, QString>> renames; // (from, to) inside the folder, both in names
    bool relist = false;                    // events were lost
    bool gone = false;                      // the folder itself was deleted, moved or unmounted
};

// Watches one local folder on the UI thread. ready() runs once changes wait and not again until take() collects
// them, so a folder written to nonstop wakes the UI thread once per take() instead of once per write.
class DirWatch
{
public:
    virtual ~DirWatch() = default;
    virtual DirChanges take() = 0;
};

// Null when the OS refuses (a missing folder, no watches left): the folder then only changes on update().
std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready);

#ifdef FUIN_WITH_KIO
// A child of q forwarding a KCoreDirLister's signals to q.
QObject *newKioLister(DirLister *q);
// Lists a non-local URL through KIO, or with a local one stops the KIO listing.
void kioOpen(QObject *kio, const QUrl &url);
void kioUpdate(QObject *kio, const QUrl &url);
#endif

}
