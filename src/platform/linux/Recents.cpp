// SPDX-License-Identifier: MIT
#include "../Recents.h"

#include <QDateTime>
#include <QFile>
#include <QStandardPaths>
#include <QUrl>
#include <QXmlStreamReader>

namespace platform::Recents {

void osRecents(const std::function<void(const QString &path, qint64 msecs)> &add)
{
    QFile f(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/recently-used.xbel"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    QXmlStreamReader xml(&f);
    while (xml.readNextStartElement()) {
        if (xml.name() == QLatin1String("xbel"))
            continue;
        if (xml.name() == QLatin1String("bookmark")) {
            const QXmlStreamAttributes a = xml.attributes();
            const QUrl url(a.value(QLatin1String("href")).toString());
            qint64 msecs = 0;
            for (const char *attr : {"added", "modified", "visited"})
                if (const QDateTime t = QDateTime::fromString(a.value(QLatin1String(attr)).toString(), Qt::ISODate); t.isValid())
                    msecs = qMax(msecs, t.toMSecsSinceEpoch());
            if (url.isLocalFile())
                add(url.toLocalFile(), msecs);
        }
        xml.skipCurrentElement();
    }
}

}
