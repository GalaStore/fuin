// SPDX-License-Identifier: MIT
// Installed applications per MIME type and the system's default application for each type: the XDG MIME applications
// spec on Linux (ids are desktop file ids), the shell's handlers on Windows (ids are handler names, usually the
// executable's path) and LaunchServices on macOS (ids are bundle identifiers). GUI thread only.
#pragma once

#include <QList>
#include <QString>

#include <functional>
#include <optional>

class QObject;

namespace platform {

struct App {
    QString id;
    QString name;
    QString genericName;
    QString icon;
    bool terminal = false;
};

namespace DefaultApps {
void sync(); // picks up applications installed or changed since the last call
// declaredOnly: only applications associated with mimeType itself, not with one of its parent types.
QList<App> forMimeType(const QString &mimeType, bool declaredOnly = false);
std::optional<App> preferred(const QString &mimeType);
std::optional<App> find(const QString &id);
// Writes the default where every other application reads it; done runs once preferred() reflects it. Windows lets
// only the user change a default: this opens the system's "Open with" dialog for the type instead.
void setPreferred(const QString &mimeType, const QString &id, QObject *context, std::function<void()> done);
}

}
