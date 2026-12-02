// SPDX-License-Identifier: MIT
#pragma once

#include "FileJobRunner.h"

namespace platform::Trash {
Job *trash(const QList<QUrl> &urls); // recorded in UndoStack
Job *restore(const QList<QUrl> &trashUrls);
Job *empty();
}
