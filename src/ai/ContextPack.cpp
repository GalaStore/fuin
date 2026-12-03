// SPDX-License-Identifier: MIT
#include "ContextPack.h"

#include <QApplication>
#include <QClipboard>
#include <QFutureWatcher>
#include <QtConcurrent>

ContextPack::ContextPack(QObject *parent)
    : QObject(parent)
{
}

void ContextPack::build(const QStringList &pathsOrUrls, const QString &format, bool copy)
{
    if (m_busy || pathsOrUrls.isEmpty())
        return;
    m_busy = true;
    Q_EMIT busyChanged();
    auto *w = new QFutureWatcher<ContextPacker::Result>(this);
    connect(w, &QFutureWatcher<ContextPacker::Result>::finished, this, [this, w, copy] {
        w->deleteLater();
        const ContextPacker::Result r = w->result();
        m_text = r.text;
        m_last = r.summary();
        m_busy = false;
        Q_EMIT busyChanged();
        Q_EMIT lastChanged();
        if (copy)
            copyLast();
    });
    w->setFuture(QtConcurrent::run([pathsOrUrls, format] { return ContextPacker::build(pathsOrUrls, format); }));
}

void ContextPack::copyLast()
{
    if (m_text.isEmpty())
        return;
    QApplication::clipboard()->setText(m_text);
    Q_EMIT copied(m_last);
}
