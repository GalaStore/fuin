// SPDX-License-Identifier: MIT
#include "../Thumbnailer.h"
#include "KioJob.h"

#include <KFileItem>
#include <KIO/PreviewJob>

namespace platform::Thumbnailer {

Job *request(const QUrl &url, const QSize &size, std::function<void(const QImage &)> done)
{
    auto *job = KIO::filePreview(KFileItemList{KFileItem(url)}, size);
    job->setScaleType(KIO::PreviewJob::ScaledAndCached);
    job->setIgnoreMaximumSize(false);
    QObject::connect(job, &KIO::PreviewJob::generated, job, [done](const KFileItem &, const QImage &img) {
        done(img);
    });
    QObject::connect(job, &KIO::PreviewJob::failed, job, [done](const KFileItem &) {
        done(QImage());
    });
    QObject::connect(job, &KJob::result, job, [job, done] {
        if (job->error() && job->error() != KJob::KilledJobError)
            done(QImage());
    });
    return wrap(job);
}

}
