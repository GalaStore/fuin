// SPDX-License-Identifier: MIT
// Fūin's own history of opened files and visited folders, stored in the file "recent" next to fuin.conf and merged
// with the OS's recent documents for the recent:/ view. Local paths only.
#pragma once

#include <QStringList>

#include <functional>

namespace platform::Recents {

inline constexpr int limit = 200;

// Off: nothing is recorded or listed; turning it off does not clear what was recorded.
void setEnabled(bool on);
// Names for which this returns true are neither recorded nor listed (credentials).
void setExcluded(bool (*isExcluded)(const QString &fileName));
// Moves path to the top, dropping the oldest entries beyond the limit.
void add(const QString &path);
void clear();
// Fūin's entries and the OS's, newest first, at most limit; paths may no longer exist. Any thread.
QStringList list();
QString file();

// The OS's recent documents with their last use in milliseconds since the epoch: recently-used.xbel on Linux, the
// Recent folder's shortcuts on Windows, Spotlight's last-used date on macOS.
void osRecents(const std::function<void(const QString &path, qint64 msecs)> &add);

}
