// SPDX-License-Identifier: MIT
// File operations as cancellable jobs with progress, and the undo history they feed.
// Local files go through the native engine on a worker thread; other URLs through KIO in KIO builds.
#pragma once

#include <QList>
#include <QObject>
#include <QPair>
#include <QUrl>

namespace platform {

using UrlPairs = QList<QPair<QUrl, QUrl>>;

// Created by the backend; it deletes itself after finished().
class Job : public QObject
{
    Q_OBJECT
public:
    enum Resolution { Overwrite, Skip, KeepBoth };

    using QObject::QObject;
    int percent() const { return m_percent; }
    virtual void cancel() = 0; // finished(false, {}) follows
    virtual void setPaused(bool paused) = 0;
    // Answers conflict(). Overwrite merges a folder into an existing folder; KeepBoth picks a free name.
    virtual void resolve(Resolution, bool /*forAll*/) { }
    // (source, result) of the top-level items done so far whose result did not exist before.
    const UrlPairs &done() const { return m_done; }

Q_SIGNALS:
    void percentChanged();
    void speed(qint64 bytesPerSecond, qint64 secondsLeft); // secondsLeft < 0 when unknown
    void processing(const QUrl &src);                       // item being copied or moved
    void conflict(const QUrl &src, const QUrl &dst);        // dst exists: the job waits for resolve() or cancel()
    void finished(bool ok, const QString &error);           // error is empty when canceled

protected:
    int m_percent = 0;
    UrlPairs m_done;
};

// Copy, move and the creating operations are recorded in UndoStack.
namespace FileJobRunner {
Job *copy(const QList<QUrl> &src, const QUrl &destDir);
Job *move(const QList<QUrl> &src, const QUrl &destDir);
Job *del(const QList<QUrl> &urls);
Job *mkdir(const QUrl &url);
Job *newFile(const QUrl &url);
Job *rename(const QUrl &src, const QUrl &dst);
}

class UndoStack : public QObject
{
    Q_OBJECT
public:
    enum Kind { Copy, Move, Rename, Mkdir, NewFile, Trash };

    static UndoStack *instance();
    bool canUndo() const { return !m_entries.isEmpty(); }
    Kind kind() const { return m_entries.last().first; } // of the next undo
    // Pushes what job did once it finishes, if anything.
    void record(Kind kind, Job *job);
    // Pops the last entry and starts the job reverting it; nullptr when there is nothing to undo.
    Job *undo();

Q_SIGNALS:
    void changed();

private:
    using QObject::QObject;
    QList<QPair<Kind, UrlPairs>> m_entries;
};

}
