// SPDX-License-Identifier: MIT
#include "FileEntry.h"

#include <QDateTime>
#include <QFileInfo>
#include <QMimeDatabase>

namespace platform {

QString FileEntry::mime() const
{
    if (mimeType.isEmpty()) {
        const QMimeDatabase db;
        mimeType = isDir   ? QStringLiteral("inode/directory")
            : sniffMime ? db.mimeTypeForFile(url.toLocalFile()).name()
                        : db.mimeTypeForFile(name, QMimeDatabase::MatchExtension).name();
    }
    return mimeType;
}

FileEntry FileEntry::fromLocalFile(const QString &path)
{
    const QFileInfo fi(path);
    FileEntry e;
    e.url = QUrl::fromLocalFile(fi.absoluteFilePath());
    e.name = fi.fileName();
    e.isDir = fi.isDir();
    e.size = e.isDir ? 0 : fi.size();
    e.mtime = fi.lastModified().toSecsSinceEpoch();
    e.isHidden = e.name.size() > 1 && e.name.startsWith(u'.');
    e.isLink = fi.isSymLink();
    e.sniffMime = true;
    return e;
}

}
