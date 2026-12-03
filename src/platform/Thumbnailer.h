// SPDX-License-Identifier: MIT
// Thumbnails of local and remote (RemoteFs) files, made on a bounded worker pool: on Linux through the
// freedesktop.org thumbnail cache shared with other file managers, on Windows and macOS through the OS.
#pragma once

#include <QFuture>
#include <QImage>
#include <QUrl>

namespace platform::Thumbnailer {
// From any thread. The newest request runs first, so the items in view, asked for last, come before the ones
// scrolled past; canceling the future drops a request that has not started. A null image when there is none.
QFuture<QImage> request(const QUrl &url, const QSize &size);
}
