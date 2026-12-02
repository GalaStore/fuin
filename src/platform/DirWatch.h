// SPDX-License-Identifier: MIT
// Native change notifications for one local folder: inotify, ReadDirectoryChangesW or FSEvents.
#pragma once

#include <QList>
#include <QPair>
#include <QSet>
#include <QString>

#include <functional>
#include <memory>

namespace platform {

// What a folder watcher saw. Names are hints: the caller checks each one for its current state.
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

// Null when the OS refuses (a missing folder, no watches left): the caller then only sees changes when it looks again.
std::unique_ptr<DirWatch> watchLocalDir(const QString &path, std::function<void()> ready);

}
