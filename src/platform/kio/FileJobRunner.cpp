// SPDX-License-Identifier: MIT
#include "KioJob.h"

#include <KIO/CopyJob>
#include <KIO/DeleteJob>
#include <KIO/FileUndoManager>
#include <KIO/JobUiDelegate>
#include <KIO/JobUiDelegateFactory>
#include <KIO/MkdirJob>
#include <KIO/SimpleJob>
#include <KIO/StoredTransferJob>

#include <QCoreApplication>

namespace platform {

Job *wrap(KJob *kjob)
{
    auto *job = new Job(kjob);
    QObject::connect(kjob, &KJob::percentChanged, job, &Job::percentChanged);
    QObject::connect(kjob, &KJob::speed, job, [job](KJob *, unsigned long bps) {
        Q_EMIT job->speed(qint64(bps));
    });
    if (auto *cj = qobject_cast<KIO::CopyJob *>(kjob)) {
        QObject::connect(cj, &KIO::CopyJob::copying, job, [job](KIO::Job *, const QUrl &src, const QUrl &) {
            Q_EMIT job->processing(src);
        });
        QObject::connect(cj, &KIO::CopyJob::moving, job, [job](KIO::Job *, const QUrl &src, const QUrl &) {
            Q_EMIT job->processing(src);
        });
    }
    QObject::connect(kjob, &KJob::result, job, [job, kjob] {
        const bool failed = kjob->error() && kjob->error() != KJob::KilledJobError;
        Q_EMIT job->finished(!kjob->error(), failed ? kjob->errorString() : QString());
    });
    return job;
}

void withUi(KJob *job)
{
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoWarningHandlingEnabled, nullptr));
}

int Job::percent() const
{
    return int(static_cast<KJob *>(parent())->percent());
}

void Job::cancel()
{
    static_cast<KJob *>(parent())->kill(KJob::EmitResult);
}

namespace FileJobRunner {

Job *copy(const QList<QUrl> &src, const QUrl &destDir)
{
    auto *job = KIO::copy(src, destDir);
    withUi(job);
    KIO::FileUndoManager::self()->recordCopyJob(job);
    return wrap(job);
}

Job *move(const QList<QUrl> &src, const QUrl &destDir)
{
    auto *job = KIO::move(src, destDir);
    withUi(job);
    KIO::FileUndoManager::self()->recordCopyJob(job);
    return wrap(job);
}

Job *del(const QList<QUrl> &urls)
{
    auto *job = KIO::del(urls);
    withUi(job);
    return wrap(job);
}

Job *mkdir(const QUrl &url)
{
    auto *job = KIO::mkdir(url);
    withUi(job);
    KIO::FileUndoManager::self()->recordJob(KIO::FileUndoManager::Mkdir, {}, url, job);
    return wrap(job);
}

Job *newFile(const QUrl &url)
{
    auto *job = KIO::storedPut(QByteArray(), url, -1, KIO::HideProgressInfo);
    withUi(job);
    KIO::FileUndoManager::self()->recordJob(KIO::FileUndoManager::Put, {}, url, job);
    return wrap(job);
}

Job *rename(const QUrl &src, const QUrl &dst)
{
    auto *job = KIO::moveAs(src, dst, KIO::HideProgressInfo);
    withUi(job);
    KIO::FileUndoManager::self()->recordJob(KIO::FileUndoManager::Rename, {src}, dst, job);
    return wrap(job);
}

}

UndoStack *UndoStack::instance()
{
    static UndoStack *self = [] {
        auto *s = new UndoStack(QCoreApplication::instance());
        auto *undo = KIO::FileUndoManager::self();
        connect(undo, &KIO::FileUndoManager::undoAvailable, s, &UndoStack::changed);
        connect(undo, &KIO::FileUndoManager::undoTextChanged, s, &UndoStack::changed);
        connect(undo, &KIO::FileUndoManager::undoJobFinished, s, &UndoStack::undone);
        return s;
    }();
    return self;
}

bool UndoStack::canUndo() const { return KIO::FileUndoManager::self()->isUndoAvailable(); }
QString UndoStack::text() const { return KIO::FileUndoManager::self()->undoText(); }
void UndoStack::undo() { KIO::FileUndoManager::self()->undo(); }

}
