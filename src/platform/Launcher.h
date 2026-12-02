// SPDX-License-Identifier: MIT
// Opens files with their default or a chosen application.
#pragma once

#include <QList>
#include <QUrl>

#include <functional>

class QObject;

namespace platform::Launcher {
// onError is not called when the user cancels.
void open(const QUrl &url, QObject *context, std::function<void(const QString &mimeType)> onMimeType,
          std::function<void(const QString &error)> onError);
bool openWith(const QString &appId, const QList<QUrl> &urls);
void openWithDialog(const QList<QUrl> &urls);
// Terminal that runs applications marked as terminal ones (vim, htop, ...).
QString terminal();
// Keeps a working configured terminal unless replace is set.
void setTerminal(const QString &terminal, bool replace);
}
