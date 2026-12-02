// SPDX-License-Identifier: MIT
// Backends behind Trash: the OS trash's folders and records for the native engine, KIO for trash:/ URLs.
// QFile::moveToTrash puts items in the trash on every OS; these find them again, put them back and empty the trash.
#pragma once

#include "FileEntry.h"
#include "FileJobRunner.h"

#include <QStringList>

#include <atomic>
#include <functional>

namespace platform {

// The user's trash folders, on every mounted volume that has one.
QStringList trashDirs();

// Every item in the trash folders dirs: url is the trashed item itself, name its original name, with origPath and
// deletedAt as the trash recorded them (empty and 0 when it did not). Runs on a worker thread.
void listTrash(const QStringList &dirs, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add);

// Where the trashed item at path came from; empty when the trash has no record of it.
QString trashOrigin(const QString &path);

// Drops the trash's record of the item that was at path, once it has left the trash.
void forgetTrashed(const QString &path);

// What emptying the trash folders dirs deletes, each item before its record.
QStringList trashContents(const QStringList &dirs);

// Deletes everything in the trash folders dirs.
Job *emptyTrashDirs(const QStringList &dirs);

#ifdef FUIN_WITH_KIO
Job *kioTrash(const QList<QUrl> &urls);
Job *kioRestore(const QList<QUrl> &trashUrls);
Job *kioEmptyTrash();
// Tells KIO's trash:/ listings that the trash changed under them.
void kioTrashChanged();
#endif

}
