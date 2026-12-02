// SPDX-License-Identifier: MIT
// shortcut: listings still carry KIO's KFileItem, so FolderModel needs FUIN_WITH_KIO; #17 replaces it with an own FileEntry.
#pragma once

#include <KFileItem>
#include <KIO/UDSEntry>

#include <QDateTime>
#include <QFileInfo>

#include <sys/stat.h>

namespace platform {

using FileItem = KFileItem;
using FileItemList = KFileItemList;

// Reads the raw field: time() builds a QDateTime per call, which made sorting by date ~40x slower.
inline qint64 mtimeSecs(const FileItem &it)
{
    return it.entry().numberValue(KIO::UDSEntry::UDS_MODIFICATION_TIME);
}

inline FileItem localFileItem(const QString &path)
{
    const QFileInfo fi(path);
    KIO::UDSEntry e;
    e.fastInsert(KIO::UDSEntry::UDS_NAME, fi.fileName());
    e.fastInsert(KIO::UDSEntry::UDS_LOCAL_PATH, fi.absoluteFilePath());
    e.fastInsert(KIO::UDSEntry::UDS_FILE_TYPE, fi.isDir() ? S_IFDIR : S_IFREG);
    e.fastInsert(KIO::UDSEntry::UDS_SIZE, fi.isDir() ? 0 : fi.size());
    e.fastInsert(KIO::UDSEntry::UDS_MODIFICATION_TIME, fi.lastModified().toSecsSinceEpoch());
    e.fastInsert(KIO::UDSEntry::UDS_ACCESS, 0644);
    if (fi.isSymLink())
        e.fastInsert(KIO::UDSEntry::UDS_LINK_DEST, fi.symLinkTarget());
    return KFileItem(e, QUrl::fromLocalFile(fi.absoluteFilePath()));
}

}
