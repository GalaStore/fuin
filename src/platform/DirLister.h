// SPDX-License-Identifier: MIT
// Lists one folder and keeps reporting its changes until another folder is opened.
#pragma once

#include "FileEntry.h"

#include <QObject>

namespace platform {

class DirLister : public QObject
{
    Q_OBJECT
public:
    explicit DirLister(QObject *parent = nullptr);

    // Every item is reported, hidden ones included, so toggling hidden files needs no relisting.
    void open(const QUrl &url);
    void update(const QUrl &url);

    static QUrl upUrl(const QUrl &url);

Q_SIGNALS:
    void started();
    void completed();
    void canceled();
    void cleared();
    void itemsAdded(const QList<platform::FileEntry> &items); // never repeats an item; changes come through itemsChanged
    void itemsDeleted(const QList<QUrl> &urls);
    void itemsChanged(const QList<QPair<QUrl, platform::FileEntry>> &items); // (URL before, entry after)
    void redirected(const QUrl &url);
    void failed(const QString &error);

private:
    QObject *m_impl;
};

}
