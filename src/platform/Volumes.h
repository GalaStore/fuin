// SPDX-License-Identifier: MIT
// Mountable storage: drives, partitions, removable media and network shares. UDisks2 on Linux (QStorageInfo without
// it), drive letters on Windows, DiskArbitration on macOS. Mounting and ejecting never need root: polkit or the OS
// decides.
#pragma once

#include <QList>
#include <QObject>

#include <functional>

namespace platform {

struct Volume {
    QString id;
    QString name;
    QString mountPoint;
    QString fsType;
    qint64 size = -1; // -1 when the device is not a volume (e.g. a network share)
    bool mounted = false;
    bool removable = false;
};

class Volumes : public QObject
{
    Q_OBJECT
public:
    static Volumes *instance(); // only needed for changed()
    static QList<Volume> list();
    static void mount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error, const QString &mountPoint)> done);
    // Unmounts it and ejects its drive when nothing else on the drive stays mounted (macOS unmounts the whole drive,
    // as Finder does).
    static void unmount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error)> done);

public Q_SLOTS:
    // Backends call this on every device event; a burst of them becomes one changed().
    void notify();

Q_SIGNALS:
    void changed(); // a device appeared, disappeared, was mounted or unmounted

private:
    using QObject::QObject;
    bool m_pending = false;
};

// The mounted file systems QStorageInfo sees, keyed by their mount point; the backends add what only the OS knows.
QList<Volume> mountedVolumes();

}
