// SPDX-License-Identifier: MIT
// One listed file, holding only what the views use. Measured on 20 000 local files: about 440 heap bytes per
// entry (URL and name included, MIME filled), against about 1 080 per KFileItem held by KCoreDirLister.
#pragma once

#include <QString>
#include <QUrl>

namespace platform {

struct FileEntry {
    QUrl url;
    QString name;             // display name
    QString localPath;        // set only when a non-local URL is backed by a local file (trash:/)
    QString origPath;         // an item in the trash: where it was before
    mutable QString mimeType; // from the backend if it knows it, else filled by mime()
    qint64 size = 0;
    qint64 mtime = 0;     // seconds since the epoch
    qint64 deletedAt = 0; // an item in the trash: when it went there, in seconds since the epoch
    bool isDir = false;
    bool isHidden = false;
    bool isLink = false;
    bool sniffMime = false; // mime() may read a local file's content when its name is not enough

    // Guessed from the name, like KIO's delayed MIME types: sniffing every file would stall large folders.
    QString mime() const;

    // Sets sniffMime, as KIO did for single files.
    static FileEntry fromLocalFile(const QString &path);
};

}

Q_DECLARE_TYPEINFO(platform::FileEntry, Q_RELOCATABLE_TYPE);
