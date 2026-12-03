// SPDX-License-Identifier: MIT
// Without KIO: Qt's URL list, with the cut marks KDE file managers and Explorer read.
#include "Clipboard.h"

#include <QMimeData>

namespace platform::Clipboard {
namespace {
const QString kKdeCut = QStringLiteral("application/x-kde-cutselection");
#ifdef Q_OS_WIN
// A little-endian DWORD: DROPEFFECT_MOVE (2) for a cut, DROPEFFECT_COPY | DROPEFFECT_LINK (5) for a copy.
const QString kDropEffect = QStringLiteral("application/x-qt-windows-mime;value=\"Preferred DropEffect\"");
#endif
}

void setUrls(QMimeData *md, const QList<QUrl> &urls, bool cut)
{
    md->setUrls(urls);
    md->setData(kKdeCut, cut ? "1" : "0");
#ifdef Q_OS_WIN
    md->setData(kDropEffect, QByteArray(cut ? "\x02\0\0\0" : "\x05\0\0\0", 4));
#endif
}

QList<QUrl> urls(const QMimeData *md)
{
    return md->urls();
}

bool isCut(const QMimeData *md)
{
#ifdef Q_OS_WIN
    if (const QByteArray effect = md->data(kDropEffect); !effect.isEmpty())
        return effect.at(0) & 2;
#endif
    return md->data(kKdeCut) == "1";
}

}
