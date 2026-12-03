// SPDX-License-Identifier: MIT
// UDisks2 on the system bus lists every file system, mounted or not, tells when one comes, goes or is mounted, and
// mounts, unmounts and ejects them as the user, with polkit deciding. Without UDisks2 the mounted file systems are
// listed and hot-plugging shows on the next refresh.
#include "../Volumes.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QFile>
#include <QLocale>

using Interfaces = QMap<QString, QVariantMap>;
using Objects = QMap<QDBusObjectPath, Interfaces>;

namespace platform {
namespace {

const QString service = QStringLiteral("org.freedesktop.UDisks2");
const QString blockIface = QStringLiteral("org.freedesktop.UDisks2.Block");
const QString fsIface = QStringLiteral("org.freedesktop.UDisks2.Filesystem");
const QString driveIface = QStringLiteral("org.freedesktop.UDisks2.Drive");
const QString managerPath = QStringLiteral("/org/freedesktop/UDisks2");
const QString objectManager = QStringLiteral("org.freedesktop.DBus.ObjectManager");

QDBusConnection bus()
{
    return QDBusConnection::systemBus();
}

// Empty when UDisks2 is not there: it always has at least its Manager object.
Objects objects()
{
    static const bool registered = [] {
        qDBusRegisterMetaType<Interfaces>();
        qDBusRegisterMetaType<Objects>();
        qDBusRegisterMetaType<QByteArrayList>();
        return true;
    }();
    Q_UNUSED(registered)
    const QDBusMessage call = QDBusMessage::createMethodCall(service, managerPath, objectManager, QStringLiteral("GetManagedObjects"));
    const QDBusMessage reply = bus().call(call, QDBus::Block, 2000);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return {};
    return qdbus_cast<Objects>(reply.arguments().constFirst());
}

QStringList mountPoints(const QVariantMap &fs)
{
    QStringList out;
    for (const QByteArray &p : qdbus_cast<QByteArrayList>(fs.value(QStringLiteral("MountPoints"))))
        out << QFile::decodeName(p.constData()); // NUL-terminated
    return out;
}

// The drive under a block device; an unlocked encrypted device sits on another block device on the drive.
QDBusObjectPath driveOf(const Objects &all, const QVariantMap &block)
{
    QDBusObjectPath drive = block.value(QStringLiteral("Drive")).value<QDBusObjectPath>();
    if (drive.path() == QLatin1String("/"))
        drive = all.value(block.value(QStringLiteral("CryptoBackingDevice")).value<QDBusObjectPath>())
                    .value(blockIface)
                    .value(QStringLiteral("Drive"))
                    .value<QDBusObjectPath>();
    return drive;
}

// A reply arrives on context's thread and is dropped when context is gone first. Polkit may be asking for a password.
void call(const QString &path, const QString &iface, const QString &method, QObject *context, std::function<void(const QDBusMessage &)> done)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, path, iface, method);
    m << QVariantMap();
    auto *w = new QDBusPendingCallWatcher(bus().asyncCall(m, 5 * 60 * 1000), context);
    QObject::connect(w, &QDBusPendingCallWatcher::finished, context, [w, done = std::move(done)] {
        w->deleteLater();
        done(w->reply());
    });
}

bool failed(const QDBusMessage &reply)
{
    return reply.type() != QDBusMessage::ReplyMessage;
}

}

Volumes *Volumes::instance()
{
    static Volumes *self = [] {
        auto *v = new Volumes(QCoreApplication::instance());
        bus().connect(service, managerPath, objectManager, QStringLiteral("InterfacesAdded"), v, SLOT(notify()));
        bus().connect(service, managerPath, objectManager, QStringLiteral("InterfacesRemoved"), v, SLOT(notify()));
        bus().connect(service, QString(), QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"), v, SLOT(notify()));
        return v;
    }();
    return self;
}

QList<Volume> Volumes::list()
{
    const Objects all = objects();
    if (all.isEmpty())
        return mountedVolumes();
    QList<Volume> out;
    QStringList seen;
    for (auto it = all.cbegin(); it != all.cend(); ++it) {
        const QVariantMap block = it->value(blockIface);
        if (!it->contains(fsIface) || block.value(QStringLiteral("HintIgnore")).toBool())
            continue;
        const QVariantMap drive = all.value(driveOf(all, block)).value(driveIface);
        const QStringList points = mountPoints(it->value(fsIface));
        Volume v;
        v.id = it.key().path();
        v.mountPoint = points.value(0);
        v.mounted = !points.isEmpty();
        v.fsType = block.value(QStringLiteral("IdType")).toString();
        v.size = block.value(QStringLiteral("Size")).toLongLong();
        v.removable = drive.value(QStringLiteral("Removable")).toBool() || drive.value(QStringLiteral("MediaRemovable")).toBool();
        v.name = block.value(QStringLiteral("IdLabel")).toString();
        if (v.name.isEmpty())
            v.name = block.value(QStringLiteral("HintName")).toString();
        if (v.name.isEmpty())
            v.name = QCoreApplication::translate("platform::Volumes", "%1 Volume").arg(QLocale().formattedDataSize(v.size, 1));
        seen << points;
        out << v;
    }
    // Network shares are mounted outside UDisks2.
    static const QStringList network{QStringLiteral("nfs"),   QStringLiteral("nfs4"),       QStringLiteral("cifs"),  QStringLiteral("smb3"),
                                     QStringLiteral("smbfs"), QStringLiteral("fuse.sshfs"), QStringLiteral("davfs"), QStringLiteral("fuse.rclone")};
    for (const Volume &v : mountedVolumes())
        if (network.contains(v.fsType) && !seen.contains(v.mountPoint))
            out << v;
    return out;
}

void Volumes::mount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error, const QString &mountPoint)> done)
{
    call(id, fsIface, QStringLiteral("Mount"), context, [done = std::move(done)](const QDBusMessage &r) {
        if (failed(r))
            done(false, r.errorMessage(), {});
        else
            done(true, {}, r.arguments().value(0).toString());
    });
}

void Volumes::unmount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error)> done)
{
    const Objects all = objects();
    const QDBusObjectPath drive = driveOf(all, all.value(QDBusObjectPath(id)).value(blockIface));
    bool alone = true;
    for (auto it = all.cbegin(); it != all.cend(); ++it)
        if (it.key().path() != id && it->contains(fsIface) && !mountPoints(it->value(fsIface)).isEmpty() && driveOf(all, it->value(blockIface)) == drive)
            alone = false;
    const QVariantMap d = all.value(drive).value(driveIface);
    // Eject for removable media, power off for a USB disk: either way it can be pulled out.
    const QString eject = !alone                                              ? QString()
        : d.value(QStringLiteral("Ejectable")).toBool()   ? QStringLiteral("Eject")
        : d.value(QStringLiteral("CanPowerOff")).toBool() ? QStringLiteral("PowerOff")
                                                          : QString();
    call(id, fsIface, QStringLiteral("Unmount"), context, [=, drivePath = drive.path()](const QDBusMessage &r) {
        if (failed(r) || eject.isEmpty())
            return done(!failed(r), r.errorMessage());
        call(drivePath, driveIface, eject, context, [done](const QDBusMessage &r) { done(!failed(r), r.errorMessage()); });
    });
}

}
