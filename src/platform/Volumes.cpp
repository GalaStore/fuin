// SPDX-License-Identifier: MIT
#include "Volumes.h"

#include <QDir>
#include <QStorageInfo>
#include <QTimer>

namespace platform {

void Volumes::notify()
{
    if (m_pending)
        return;
    m_pending = true;
    QTimer::singleShot(100, this, [this] {
        m_pending = false;
        Q_EMIT changed();
    });
}

QList<Volume> mountedVolumes()
{
    QList<Volume> out;
    for (const QStorageInfo &si : QStorageInfo::mountedVolumes()) {
        if (!si.isValid() || !si.isReady())
            continue;
        Volume v;
        v.id = v.mountPoint = si.rootPath();
        v.name = si.displayName() == si.rootPath() ? QDir::toNativeSeparators(si.rootPath()) : si.displayName();
        v.fsType = QString::fromUtf8(si.fileSystemType());
        v.size = si.bytesTotal();
        v.mounted = true;
        out << v;
    }
    return out;
}

}
