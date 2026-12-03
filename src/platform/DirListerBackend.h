// SPDX-License-Identifier: MIT
// Backends behind DirLister: the build's native lister and watcher for local folders, KIO for other URLs.
#pragma once

#include "DirWatch.h"
#include "FileEntry.h"

#include <atomic>
#include <functional>

class QObject;

namespace platform {

class DirLister;

// Runs on a worker thread and returns early once canceled is set. Returns 0 or the OS error code (errno, GetLastError).
// Entries come without mimeType: FileEntry::mime() fills it on the UI thread.
int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add);

// Fills e as listLocalDir would for the child name of the folder at path. False when it no longer exists.
bool statLocalEntry(const QString &path, const QString &name, FileEntry &e);

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
// Connects (Windows) or mounts (macOS) the share of an smb:// URL through the OS, which asks for credentials when it
// needs them, and returns the local URL of the same folder; empty with error set when it fails. Blocks: worker only.
QUrl mountSmb(const QUrl &url, QString &error);
#endif

#ifdef FUIN_WITH_KIO
// A child of q forwarding a KCoreDirLister's signals to q.
QObject *newKioLister(DirLister *q);
// Lists a URL through KIO, or with an empty one stops the KIO listing.
void kioOpen(QObject *kio, const QUrl &url);
void kioUpdate(QObject *kio, const QUrl &url);
#endif

}
