// SPDX-License-Identifier: MIT
#pragma once

#include "ContextPacker.h"

#include <QObject>

// QML wrapper: async build + copy to clipboard.
class ContextPack : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QVariantMap last READ last NOTIFY lastChanged)
public:
    explicit ContextPack(QObject *parent = nullptr);
    bool busy() const { return m_busy; }
    QVariantMap last() const { return m_last; }
    // Builds the pack in a worker thread; copies it to the clipboard when `copy` is true.
    Q_INVOKABLE void build(const QStringList &pathsOrUrls, const QString &format, bool copy);
    Q_INVOKABLE void copyLast();
    Q_INVOKABLE QString lastText() const { return m_text; }

Q_SIGNALS:
    void busyChanged();
    void lastChanged();
    void copied(const QVariantMap &summary);

private:
    bool m_busy = false;
    QVariantMap m_last;
    QString m_text;
};
