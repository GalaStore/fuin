// SPDX-License-Identifier: MIT
#include "../Recents.h"

#include <QDateTime>
#include <QDir>

namespace platform::Recents {

void osRecents(const std::function<void(const QString &path, qint64 msecs)> &add)
{
    const QDir recent(qEnvironmentVariable("APPDATA") + QStringLiteral("/Microsoft/Windows/Recent"));
    for (const QFileInfo &lnk : recent.entryInfoList({QStringLiteral("*.lnk")}, QDir::Files)) {
        const QString target = lnk.symLinkTarget(); // resolves the shortcut
        if (!target.isEmpty())
            add(target, lnk.lastModified().toMSecsSinceEpoch());
    }
}

}
