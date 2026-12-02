// SPDX-License-Identifier: MIT
#include "../Volumes.h"

#include <Solid/Device>
#include <Solid/DeviceNotifier>
#include <Solid/StorageAccess>
#include <Solid/StorageDrive>
#include <Solid/StorageVolume>

#include <QCoreApplication>

namespace platform {

Volumes *Volumes::instance()
{
    static Volumes *self = [] {
        auto *v = new Volumes(QCoreApplication::instance());
        auto *n = Solid::DeviceNotifier::instance();
        connect(n, &Solid::DeviceNotifier::deviceAdded, v, &Volumes::changed);
        connect(n, &Solid::DeviceNotifier::deviceRemoved, v, &Volumes::changed);
        return v;
    }();
    return self;
}

QList<Volume> Volumes::list()
{
    QList<Volume> out;
    const auto devices = Solid::Device::listFromType(Solid::DeviceInterface::StorageAccess);
    for (const Solid::Device &d : devices) {
        const auto *acc = d.as<Solid::StorageAccess>();
        if (!acc || acc->isIgnored())
            continue;
        Volume v;
        v.id = d.udi();
        v.name = d.description().isEmpty() ? d.product() : d.description();
        v.mountPoint = acc->filePath();
        v.mounted = acc->isAccessible();
        Solid::Device drive = d;
        while (drive.isValid() && !drive.is<Solid::StorageDrive>())
            drive = drive.parent();
        if (drive.isValid()) {
            const auto *sd = drive.as<Solid::StorageDrive>();
            v.removable = sd->isRemovable() || sd->isHotpluggable();
        }
        if (const auto *vol = d.as<Solid::StorageVolume>()) {
            v.size = qint64(vol->size());
            v.fsType = vol->fsType();
        }
        out << v;
    }
    return out;
}

void Volumes::mount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error, const QString &mountPoint)> done)
{
    Solid::Device d(id);
    auto *acc = d.as<Solid::StorageAccess>();
    if (!acc)
        return;
    connect(acc, &Solid::StorageAccess::setupDone, context,
            [acc, done](Solid::ErrorType err, const QVariant &data, const QString &) {
                done(err == Solid::NoError, data.toString(), acc->filePath());
            },
            Qt::SingleShotConnection);
    acc->setup();
}

void Volumes::unmount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error)> done)
{
    Solid::Device d(id);
    auto *acc = d.as<Solid::StorageAccess>();
    if (!acc)
        return;
    connect(acc, &Solid::StorageAccess::teardownDone, context,
            [done](Solid::ErrorType err, const QVariant &data, const QString &) {
                done(err == Solid::NoError, data.toString());
            },
            Qt::SingleShotConnection);
    acc->teardown();
}

}
