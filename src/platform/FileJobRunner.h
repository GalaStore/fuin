// SPDX-License-Identifier: MIT
// File operations as cancellable jobs with progress, and the undo history they feed.
#pragma once

#include <QList>
#include <QObject>
#include <QUrl>

namespace platform {

// Created by the backend; it deletes itself after finished().
class Job : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    int percent() const;
    void cancel(); // finished(false, {}) follows

Q_SIGNALS:
    void percentChanged();
    void speed(qint64 bytesPerSecond);
    void processing(const QUrl &src);             // item being copied or moved
    void finished(bool ok, const QString &error); // error is empty when canceled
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
    static UndoStack *instance();
    bool canUndo() const;
    QString text() const;
    void undo();

Q_SIGNALS:
    void changed();
    void undone();

private:
    using QObject::QObject;
};

}
