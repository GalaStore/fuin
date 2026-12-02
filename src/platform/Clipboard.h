// SPDX-License-Identifier: MIT
// URL lists on the clipboard and in drags, in the format other file managers read (cut or copy).
#pragma once

#include <QList>
#include <QUrl>

class QMimeData;

namespace platform::Clipboard {
void setUrls(QMimeData *md, const QList<QUrl> &urls, bool cut);
QList<QUrl> urls(const QMimeData *md);
bool isCut(const QMimeData *md);
}
