// SPDX-License-Identifier: MIT
#include "../FileJobsBackend.h"
#include "KioJob.h"

#include <KIO/CopyJob>
#include <KIO/DeleteJob>
#include <KIO/JobUiDelegate>
#include <KIO/JobUiDelegateFactory>
#include <KIO/MkdirJob>
#include <KIO/RestoreJob>
#include <KIO/SimpleJob>
#include <KIO/StoredTransferJob>

#include <QFileInfo>

namespace platform {

namespace {

class KioJob final : public Job
{
public:
    KioJob(KJob *kjob, std::function<UrlPairs()> doneOnSuccess)
        : Job(kjob)
        , m_kjob(kjob)
        , m_doneOnSuccess(std::move(doneOnSuccess))
    {
        connect(kjob, &KJob::percentChanged, this, [this](KJob *, unsigned long p) {
            m_percent = int(p);
            Q_EMIT percentChanged();
        });
        connect(kjob, &KJob::speed, this, [this](KJob *, unsigned long bps) {
            const qint64 left = qint64(m_kjob->totalAmount(KJob::Bytes)) - qint64(m_kjob->processedAmount(KJob::Bytes));
            Q_EMIT speed(qint64(bps), bps ? std::max<qint64>(0, left) / qint64(bps) : -1);
        });
        connect(kjob, &KJob::result, this, [this] {
            const int err = m_kjob->error();
            if (!err && m_doneOnSuccess)
                m_done = m_doneOnSuccess();
            Q_EMIT finished(!err, err && err != KJob::KilledJobError ? m_kjob->errorString() : QString());
        });
    }

    void cancel() override { m_kjob->kill(KJob::EmitResult); }
    void setPaused(bool paused) override { paused ? m_kjob->suspend() : m_kjob->resume(); }

    void addDone(const QUrl &src, const QUrl &result) { m_done.append({src, result}); }

private:
    KJob *m_kjob;
    std::function<UrlPairs()> m_doneOnSuccess;
};

KioJob *wrapCopy(KIO::CopyJob *cj, const QList<QUrl> &src, const QUrl &destDir)
{
    withUi(cj);
    auto *job = static_cast<KioJob *>(wrap(cj));
    QObject::connect(cj, &KIO::CopyJob::copying, job, [job](KIO::Job *, const QUrl &s, const QUrl &) { Q_EMIT job->processing(s); });
    QObject::connect(cj, &KIO::CopyJob::moving, job, [job](KIO::Job *, const QUrl &s, const QUrl &) { Q_EMIT job->processing(s); });
    // Undo removes or moves back what is recorded, so a folder written into is left out. Only a local destination can
    // be checked for that; elsewhere folders are not recorded.
    QSet<QString> existed;
    for (const QUrl &u : src)
        if (destDir.isLocalFile() && QFileInfo::exists(destDir.toLocalFile() + u'/' + u.fileName()))
            existed.insert(u.fileName());
    const auto done = [job, src, existed](const QUrl &from, const QUrl &to, bool directory) {
        if (src.contains(from) && !existed.contains(to.fileName()) && (!directory || to.isLocalFile()))
            job->addDone(from, to);
    };
    QObject::connect(cj, &KIO::CopyJob::copyingDone, job, [done](KIO::Job *, const QUrl &from, const QUrl &to, const QDateTime &, bool dir, bool renamed) {
        done(from, to, dir && !renamed);
    });
    QObject::connect(cj, &KIO::CopyJob::copyingLinkDone, job, [done](KIO::Job *, const QUrl &from, const QString &, const QUrl &to) {
        done(from, to, false);
    });
    return job;
}

Job *withDone(KJob *kjob, const UrlPairs &done)
{
    withUi(kjob);
    return wrap(kjob, [done] { return done; });
}

}

Job *wrap(KJob *kjob, std::function<UrlPairs()> doneOnSuccess)
{
    return new KioJob(kjob, std::move(doneOnSuccess));
}

void withUi(KJob *job)
{
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoWarningHandlingEnabled, nullptr));
}

Job *kioCopy(const QList<QUrl> &src, const QUrl &destDir)
{
    Job *job = wrapCopy(KIO::copy(src, destDir), src, destDir);
    UndoStack::instance()->record(UndoStack::Copy, job);
    return job;
}

Job *kioMove(const QList<QUrl> &src, const QUrl &destDir)
{
    Job *job = wrapCopy(KIO::move(src, destDir), src, destDir);
    UndoStack::instance()->record(UndoStack::Move, job);
    return job;
}

Job *kioDel(const QList<QUrl> &urls)
{
    auto *kjob = KIO::del(urls);
    withUi(kjob);
    return wrap(kjob);
}

Job *kioMkdir(const QUrl &url)
{
    Job *job = withDone(KIO::mkdir(url), {{url, url}});
    UndoStack::instance()->record(UndoStack::Mkdir, job);
    return job;
}

Job *kioNewFile(const QUrl &url)
{
    Job *job = withDone(KIO::storedPut(QByteArray(), url, -1, KIO::HideProgressInfo), {{url, url}});
    UndoStack::instance()->record(UndoStack::NewFile, job);
    return job;
}

Job *kioRename(const QUrl &src, const QUrl &dst)
{
    Job *job = withDone(KIO::moveAs(src, dst, KIO::HideProgressInfo), {{src, dst}});
    UndoStack::instance()->record(UndoStack::Rename, job);
    return job;
}

Job *kioUndo(UndoStack::Kind kind, const UrlPairs &done)
{
    QList<QUrl> results;
    for (const auto &[src, result] : done)
        results.append(result);
    const auto plain = [](KJob *kjob) {
        withUi(kjob);
        return wrap(kjob);
    };
    switch (kind) {
    case UndoStack::Copy:
    case UndoStack::NewFile:
        return plain(KIO::del(results));
    case UndoStack::Mkdir:
        return plain(KIO::rmdir(results.first()));
    case UndoStack::Move:
    case UndoStack::Rename:
        if (done.size() == 1)
            return plain(KIO::moveAs(results.first(), done.first().first));
        // shortcut: assumes the items came from one folder, as every move started in a folder view does.
        return plain(KIO::move(results, done.first().first.adjusted(QUrl::RemoveFilename)));
    case UndoStack::Trash:
        return plain(KIO::restoreFromTrash(results));
    }
    return nullptr;
}

}
