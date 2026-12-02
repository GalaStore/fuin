// SPDX-License-Identifier: MIT
#include "../Trash.h"
#include "KioJob.h"

#include <KIO/CopyJob>
#include <KIO/EmptyTrashJob>
#include <KIO/FileUndoManager>
#include <KIO/RestoreJob>

namespace platform::Trash {

Job *trash(const QList<QUrl> &urls)
{
    auto *job = KIO::trash(urls);
    withUi(job);
    KIO::FileUndoManager::self()->recordJob(KIO::FileUndoManager::Trash, urls, QUrl(QStringLiteral("trash:/")), job);
    return wrap(job);
}

Job *restore(const QList<QUrl> &trashUrls)
{
    auto *job = KIO::restoreFromTrash(trashUrls);
    withUi(job);
    return wrap(job);
}

Job *empty()
{
    auto *job = KIO::emptyTrash();
    withUi(job);
    return wrap(job);
}

}
