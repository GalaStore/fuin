// SPDX-License-Identifier: MIT
#pragma once

#include <QImage>
#include <QUrl>

#include <functional>

namespace platform::Thumbnailer {
// One per OS, on a worker thread: url's thumbnail, modified at mtime (seconds since the epoch), at about size.
// localFile() gives a local file with url's content, or nothing; a remote file is downloaded on the first call only.
QImage generate(const QUrl &url, qint64 mtime, const std::function<QString()> &localFile, const QSize &size);
// path decoded by Qt at no more than size (JPEG decodes at that size directly); null when Qt cannot read it.
QImage readImage(const QString &path, const QSize &size);
}
