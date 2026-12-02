// SPDX-License-Identifier: MIT
// Backends behind DirLister: the build's native lister for local folders, KIO for other URLs.
#pragma once

#include "FileEntry.h"

#include <atomic>
#include <functional>

class QObject;

namespace platform {

class DirLister;

// Runs on a worker thread and returns early once canceled is set. Returns 0 or the OS error code (errno, GetLastError).
// Entries come without mimeType: FileEntry::mime() fills it on the UI thread.
int listLocalDir(const QString &path, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add);

#ifdef FUIN_WITH_KIO
// A child of q forwarding a KCoreDirLister's signals to q, and calling q->update() when the open local folder changes.
QObject *newKioLister(DirLister *q);
// Lists a non-local URL through KIO, or with a local one stops the KIO listing and watches that folder instead.
void kioOpen(QObject *kio, const QUrl &url);
void kioUpdate(QObject *kio, const QUrl &url);
#endif

}
