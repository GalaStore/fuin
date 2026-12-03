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
// Remote files go to applications that take URLs as they are and to the others as local copies (RemoteFs).
void openWith(const QString &appId, const QList<QUrl> &urls, QObject *context, std::function<void(const QString &error)> onError);
void openWithDialog(const QList<QUrl> &urls);
// Terminal that runs applications marked as terminal ones (vim, htop, ...).
QString terminal();
// Keeps a working configured terminal unless replace is set.
void setTerminal(const QString &terminal, bool replace);
}
