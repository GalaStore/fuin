// SPDX-License-Identifier: MIT
#pragma once

#include "FileJobRunner.h"

#include <QImage>

#include <functional>

namespace platform::Thumbnailer {
// GUI thread only. done gets a null image when there is no thumbnail; it is not called after cancel().
Job *request(const QUrl &url, const QSize &size, std::function<void(const QImage &)> done);
}
