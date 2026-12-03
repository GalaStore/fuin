// SPDX-License-Identifier: MIT
// Local path and file name rules per OS: roots (/, C:/, //server/share), breadcrumbs, valid names and Win32 long
// paths. Pure string logic, so every rule set is tested on every OS; paths are in Qt's form ('/' separators).
#pragma once

#include <QList>
#include <QString>

namespace platform::paths {

enum class Style { Posix, Windows };
#ifdef Q_OS_WIN
inline constexpr Style native = Style::Windows;
#else
inline constexpr Style native = Style::Posix;
#endif

struct Crumb {
    QString label;
    QString path;
};

// The root of an absolute path: "/", "C:/" or "//server/share"; empty for a relative one.
QString root(const QString &path, Style style = native);
// Also true for "C:" and "//server/share/", which name the same roots.
bool isRoot(const QString &path, Style style = native);
// The root as the OS writes it ("/", "C:", "\\server\share"), or home when path is inside it, then one per folder.
QList<Crumb> crumbs(const QString &path, const QString &home, Style style = native);
// Why name cannot be a file or folder name, or empty when it can.
QString nameError(const QString &name, Style style = native);
// The Win32 form past MAX_PATH: "\\?\C:\…" or "\\?\UNC\server\share\…"; other paths only get backslashes.
QString toLongPath(const QString &path);
// Qt's form of a Win32 path, with or without that prefix.
QString fromLongPath(const QString &path);

}
