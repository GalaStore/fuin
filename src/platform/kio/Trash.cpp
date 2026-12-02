// SPDX-License-Identifier: MIT
#include "../Trash.h"
#include "KioJob.h"

#include <KIO/CopyJob>
#include <KIO/EmptyTrashJob>
#include <KIO/RestoreJob>

namespace platform::Trash {

Job *trash(const QList<QUrl> &urls)
{
    auto *kjob = KIO::trash(urls);
    withUi(kjob);
    // The trash worker reports where each item went as "trashURL-<path>" metadata.
    Job *job = wrap(kjob, [kjob] {
        UrlPairs done;
        const KIO::MetaData meta = kjob->metaData();
        for (auto it = meta.cbegin(); it != meta.cend(); ++it)
            if (it.key().startsWith(QLatin1String("trashURL-")))
                done.append({QUrl::fromLocalFile(it.key().mid(9)), QUrl(it.value())});
        return done;
    });
    UndoStack::instance()->record(UndoStack::Trash, job);
    return job;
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
