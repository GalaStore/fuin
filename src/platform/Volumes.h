// SPDX-License-Identifier: MIT
// Mountable storage: drives, partitions, removable media and network shares.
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
    static void unmount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error)> done);

Q_SIGNALS:
    void changed(); // a device appeared or disappeared

private:
    using QObject::QObject;
};

}
