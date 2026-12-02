// SPDX-License-Identifier: MIT
#include "../Clipboard.h"

#include <KIO/Paste>
#include <KUrlMimeData>

namespace platform::Clipboard {

void setUrls(QMimeData *md, const QList<QUrl> &urls, bool cut)
{
    KUrlMimeData::setUrls(urls, urls, md);
    KIO::setClipboardDataCut(md, cut);
}

QList<QUrl> urls(const QMimeData *md)
{
    return KUrlMimeData::urlsFromMimeData(md);
}

bool isCut(const QMimeData *md)
{
    return KIO::isClipboardDataCut(md);
}

}
