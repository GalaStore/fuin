// SPDX-License-Identifier: MIT
// Lists one folder and keeps reporting its changes until another folder is opened.
#pragma once

#include "kio/FileItem.h"

#include <QObject>
#include <QUrl>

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
    void itemsAdded(const platform::FileItemList &items); // never repeats an item; changes come through itemsChanged
    void itemsDeleted(const platform::FileItemList &items);
    void itemsChanged(const QList<QPair<platform::FileItem, platform::FileItem>> &items); // (before, after)
    void redirected(const QUrl &url);
    void failed(const QString &error);

private:
    QObject *m_impl;
};

}
