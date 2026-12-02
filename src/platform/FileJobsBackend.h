// SPDX-License-Identifier: MIT
// Backends behind FileJobRunner: the build's file copy and rename primitives for the native engine, KIO for other URLs.
#pragma once

#include "FileJobRunner.h"

#include <QtGlobal>

#include <filesystem>
#include <functional>
#include <system_error>

namespace platform {

// Creates dst, which must not exist (file_exists otherwise), as a copy of the regular file src with its permissions,
// times and, where the OS has them, extended attributes, cloning the data when the file system can. progress gets the
// bytes copied so far and returns false to stop with operation_canceled. On other errors dst may be left partial.
std::error_code copyFile(const std::filesystem::path &src, const std::filesystem::path &dst, const std::function<bool(qint64)> &progress);

// Renames src to dst unless dst exists (file_exists); cross_device_link when they are on different volumes.
std::error_code renameNoReplace(const std::filesystem::path &src, const std::filesystem::path &dst);

#ifdef FUIN_WITH_KIO
Job *kioCopy(const QList<QUrl> &src, const QUrl &destDir);
Job *kioMove(const QList<QUrl> &src, const QUrl &destDir);
Job *kioDel(const QList<QUrl> &urls);
Job *kioMkdir(const QUrl &url);
Job *kioNewFile(const QUrl &url);
Job *kioRename(const QUrl &src, const QUrl &dst);
// Reverts an UndoStack entry that has non-local URLs.
Job *kioUndo(UndoStack::Kind kind, const UrlPairs &done);
#endif

}
