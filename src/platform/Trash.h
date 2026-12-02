// SPDX-License-Identifier: MIT
// Local items go to the OS trash natively (QFile::moveToTrash) and come back through the native engine, which also
// undoes trashing. KIO builds keep KIO for trash:/ URLs and for emptying the trash.
#pragma once

#include "FileJobRunner.h"

namespace platform::Trash {
Job *trash(const QList<QUrl> &urls); // recorded in UndoStack
Job *restore(const QList<QUrl> &trashUrls);
Job *empty();
}
