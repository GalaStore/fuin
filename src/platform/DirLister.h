// SPDX-License-Identifier: MIT
// Lists one folder and keeps reporting its changes until another folder is opened.
#pragma once

#include "FileEntry.h"

#include <QHash>
#include <QObject>
#include <QTimer>

#include <memory>

namespace platform {

class DirWatch;

class DirLister : public QObject
{
    Q_OBJECT
public:
    explicit DirLister(QObject *parent = nullptr);
    ~DirLister() override;

    // Every item is reported, hidden ones included, so toggling hidden files needs no relisting.
    // A local folder is then watched: changes from other programs arrive as the signals below, without update().
    // Remote folders RemoteFs serves are listed natively too, unwatched. trash:/ lists the native trash in builds
    // without KIO, recent:/ the history of Recents in every build; smb:// redirects to where the OS mounts the share on
    // Windows and macOS.
    void open(const QUrl &url);
    void update(const QUrl &url);

    static QUrl upUrl(const QUrl &url);
    // Listers showing one of these remote folders update it: Fūin's own jobs changed them.
    static void remoteChanged(const QList<QUrl> &folders);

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
    struct Job;
    void list(const QUrl &url);
    void listView(bool recent); // trash:/ or recent:/
    void mountShare(const QUrl &url);
    void stop();
    void watch();
    void finishJob();
    void applyChanges();

    std::shared_ptr<Job> m_job;          // the running native listing or change check
    QHash<QString, FileEntry> m_entries; // by name: what was reported for the open local folder
    QUrl m_watched;
    QUrl m_remote; // the open remote folder
    std::unique_ptr<DirWatch> m_watch;
    QTimer m_settle; // gathers a burst of changes into one check
    QObject *m_kio = nullptr; // KIO builds: non-local URLs
};

}
