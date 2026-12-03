// SPDX-License-Identifier: MIT
// Drives through UDisks2 and the sidebar, against a fake UDisks2. The system bus is pointed at the session bus
// (dbus-run-session gives the tests a private one), so no real device is ever listed, mounted or ejected.
#include "app/Config.h"
#include "fs/PlacesModel.h"
#include "platform/Volumes.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QMutex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

using namespace Qt::StringLiterals;

using Interfaces = QMap<QString, QVariantMap>;
using Objects = QMap<QDBusObjectPath, Interfaces>;

namespace {
constexpr int kHotplug = 1000; // the issue's bound for a drive to show up
const QString root = u"/org/freedesktop/UDisks2"_s;
const QString blockIface = u"org.freedesktop.UDisks2.Block"_s;
const QString fsIface = u"org.freedesktop.UDisks2.Filesystem"_s;
const QString driveIface = u"org.freedesktop.UDisks2.Drive"_s;

QDBusObjectPath path(const QString &name)
{
    return QDBusObjectPath(root + u'/' + name);
}

QVariant points(const QStringList &l)
{
    QByteArrayList out;
    for (const QString &p : l)
        out << p.toUtf8() + '\0';
    return QVariant::fromValue(out);
}

Interfaces drive(bool removable, bool ejectable, bool canPowerOff)
{
    return {{driveIface, {{u"Removable"_s, removable}, {u"MediaRemovable"_s, false}, {u"Ejectable"_s, ejectable}, {u"CanPowerOff"_s, canPowerOff}}}};
}

Interfaces filesystem(const QString &drive, const QString &type, const QString &label, const QStringList &mountPoints = {}, bool ignore = false)
{
    return {{blockIface,
             {{u"Drive"_s, QVariant::fromValue(path(drive))},
              {u"CryptoBackingDevice"_s, QVariant::fromValue(QDBusObjectPath(u"/"_s))},
              {u"IdType"_s, type},
              {u"IdLabel"_s, label},
              {u"HintName"_s, QString()},
              {u"HintIgnore"_s, ignore},
              {u"Size"_s, quint64(8) << 30}}},
            {fsIface, {{u"MountPoints"_s, points(mountPoints)}}}};
}

// The fake runs on its own thread: the code under test blocks the main thread on its calls.
class FakeUDisks : public QDBusVirtualObject
{
public:
    QMutex lock;
    Objects objects;
    QStringList calls;
    QString mountError;

    QString introspect(const QString &) const override { return {}; }
    bool handleMessage(const QDBusMessage &m, const QDBusConnection &bus) override
    {
        QMutexLocker l(&lock);
        const QDBusObjectPath at(m.path());
        QDBusMessage reply = m.createReply();
        if (m.member() == "GetManagedObjects"_L1) {
            reply = m.createReply(QVariant::fromValue(objects));
        } else {
            calls << m.member() + u' ' + m.path().section(u'/', -1);
            if (m.member() == "Mount"_L1 && !mountError.isEmpty()) {
                reply = m.createErrorReply(u"org.freedesktop.UDisks2.Error.NotAuthorizedCanObtain"_s, mountError);
            } else if (m.member() == "Mount"_L1) {
                const QString mp = u"/run/media/fuin/"_s + objects[at][blockIface].value(u"IdLabel"_s).toString();
                objects[at][fsIface][u"MountPoints"_s] = points({mp});
                reply = m.createReply(mp);
            } else if (m.member() == "Unmount"_L1) {
                objects[at][fsIface][u"MountPoints"_s] = points({});
            }
        }
        bus.send(reply);
        return true;
    }

    void set(const QString &name, const Interfaces &i)
    {
        QMutexLocker l(&lock);
        objects[path(name)] = i;
    }
};

QDBusConnection bus()
{
    return QDBusConnection::sessionBus();
}

int rowOf(const PlacesModel &m, const QString &name)
{
    for (int i = 0; i < m.rowCount(); ++i)
        if (m.data(m.index(i), PlacesModel::NameRole).toString() == name)
            return i;
    return -1;
}

QVariant role(const PlacesModel &m, const QString &name, int role)
{
    const int row = rowOf(m, name);
    return row < 0 ? QVariant() : m.data(m.index(row), role);
}
}

class TestVolumes : public QObject
{
    Q_OBJECT
    QTemporaryDir m_home;
    QThread m_thread;
    FakeUDisks m_fake;

    void plug(const QString &name, const Interfaces &i)
    {
        m_fake.set(name, i);
        bus().send(QDBusMessage::createSignal(root, u"org.freedesktop.DBus.ObjectManager"_s, u"InterfacesAdded"_s)
                   << QVariant::fromValue(path(name)) << QVariant::fromValue(i));
    }

    QStringList takeCalls()
    {
        QMutexLocker l(&m_fake.lock);
        return std::exchange(m_fake.calls, {});
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("HOME", QFile::encodeName(m_home.path()));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_home.filePath(u"config"_s)));
        qputenv("XDG_DATA_HOME", QFile::encodeName(m_home.filePath(u"share"_s)));
        if (qEnvironmentVariableIsEmpty("DBUS_SESSION_BUS_ADDRESS") || !bus().isConnected())
            QSKIP("no session bus: run the tests under dbus-run-session");
        qDBusRegisterMetaType<Interfaces>();
        qDBusRegisterMetaType<Objects>();
        qDBusRegisterMetaType<QByteArrayList>();
        m_fake.set(u"drives/Internal"_s, drive(false, false, false));
        m_fake.set(u"block_devices/sda1"_s, filesystem(u"drives/Internal"_s, u"btrfs"_s, QString(), {u"/"_s, u"/home"_s}));
        m_fake.set(u"block_devices/sda2"_s, filesystem(u"drives/Internal"_s, u"ntfs"_s, QString()));
        m_fake.set(u"block_devices/sda3"_s, filesystem(u"drives/Internal"_s, u"vfat"_s, QString(), {}, true));
        m_fake.set(u"block_devices/sda4"_s, {{blockIface, {{u"IdType"_s, u"swap"_s}}}});
        QVERIFY(bus().registerVirtualObject(root, &m_fake, QDBusConnection::SubPath));
        m_fake.moveToThread(&m_thread);
        m_thread.start();
        QVERIFY2(bus().registerService(u"org.freedesktop.UDisks2"_s), "the bus already has a UDisks2: not a private bus");
        // The first call only gets through once the event loop has run; the code under test then blocks on its calls.
        QDBusPendingCallWatcher ping(QDBusConnection::systemBus().asyncCall(
            QDBusMessage::createMethodCall(u"org.freedesktop.UDisks2"_s, root, u"org.freedesktop.DBus.ObjectManager"_s, u"GetManagedObjects"_s)));
        QTRY_VERIFY(ping.isFinished());
        QVERIFY(!ping.isError());
    }

    void cleanupTestCase()
    {
        bus().unregisterObject(root);
        m_thread.quit();
        m_thread.wait();
    }

    void listsFileSystems()
    {
        const QList<platform::Volume> l = platform::Volumes::list();
        QCOMPARE(l.size(), 2); // the ignored partition and the swap are left out
        const platform::Volume &system = l.at(0), &data = l.at(1);
        QCOMPARE(system.id, path(u"block_devices/sda1"_s).path());
        QCOMPARE(system.mountPoint, u"/"_s);
        QVERIFY(system.mounted);
        QCOMPARE(system.fsType, u"btrfs"_s);
        QVERIFY(!data.mounted);
        QVERIFY(data.mountPoint.isEmpty());
        QVERIFY(!data.removable);
        QCOMPARE(data.size, qint64(8) << 30);
        QVERIFY2(data.name.endsWith(u" Volume"_s), qPrintable(data.name));
    }

    void hotplugShowsInSidebar()
    {
        PlacesModel m;
        QCOMPARE(rowOf(m, u"STICK"_s), -1);
        QElapsedTimer t;
        t.start();
        plug(u"drives/Stick"_s, drive(true, true, true));
        plug(u"block_devices/sdb1"_s, filesystem(u"drives/Stick"_s, u"vfat"_s, u"STICK"_s));
        QTRY_VERIFY_WITH_TIMEOUT(rowOf(m, u"STICK"_s) >= 0, kHotplug);
        qInfo("hot-plugged drive in the sidebar after %lld ms", t.elapsed());
        QVERIFY(role(m, u"STICK"_s, PlacesModel::RemovableRole).toBool());
        QVERIFY(!role(m, u"STICK"_s, PlacesModel::MountedRole).toBool());

        // Mounted by someone else, such as the desktop's automounter.
        m_fake.set(u"block_devices/sdb1"_s, filesystem(u"drives/Stick"_s, u"vfat"_s, u"STICK"_s, {u"/run/media/fuin/STICK"_s}));
        bus().send(QDBusMessage::createSignal(path(u"block_devices/sdb1"_s).path(), u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s)
                   << fsIface << QVariantMap{{u"MountPoints"_s, points({u"/run/media/fuin/STICK"_s})}} << QStringList());
        QTRY_VERIFY_WITH_TIMEOUT(role(m, u"STICK"_s, PlacesModel::MountedRole).toBool(), kHotplug);
    }

    void mountAndEject()
    {
        PlacesModel m;
        QSignalSpy mounted(&m, &PlacesModel::mounted);
        QSignalSpy message(&m, &PlacesModel::message);
        const QString udi = role(m, u"STICK"_s, PlacesModel::UdiRole).toString();
        QCOMPARE(udi, path(u"block_devices/sdb1"_s).path());

        m.unmount(udi);
        QTRY_COMPARE(message.count(), 1);
        QCOMPARE(message.at(0).at(1).toString(), u"ok"_s);
        QCOMPARE(takeCalls(), (QStringList{u"Unmount sdb1"_s, u"Eject Stick"_s}));

        m.mount(udi);
        QTRY_COMPARE(mounted.count(), 1);
        QCOMPARE(mounted.at(0).at(0).toString(), u"file:///run/media/fuin/STICK"_s);
        QCOMPARE(takeCalls(), QStringList{u"Mount sdb1"_s});
        QVERIFY(role(m, u"STICK"_s, PlacesModel::MountedRole).toBool());

        // Another partition of the drive stays mounted: no eject. A disk that cannot eject is powered off.
        m_fake.set(u"block_devices/sdb2"_s, filesystem(u"drives/Stick"_s, u"ext4"_s, u"MORE"_s, {u"/run/media/fuin/MORE"_s}));
        m.unmount(udi);
        QTRY_COMPARE(message.count(), 2);
        QCOMPARE(takeCalls(), QStringList{u"Unmount sdb1"_s});
        m_fake.set(u"drives/Stick"_s, drive(true, false, true));
        m.unmount(path(u"block_devices/sdb2"_s).path());
        QTRY_COMPARE(message.count(), 3);
        QCOMPARE(takeCalls(), (QStringList{u"Unmount sdb2"_s, u"PowerOff Stick"_s}));
    }

    void mountErrorIsShown()
    {
        PlacesModel m;
        QSignalSpy message(&m, &PlacesModel::message);
        m_fake.mountError = u"Not authorized to perform operation"_s;
        m.mount(path(u"block_devices/sdb1"_s).path());
        QTRY_COMPARE(message.count(), 1);
        QCOMPARE(message.at(0).at(1).toString(), u"error"_s);
        QVERIFY(message.at(0).at(0).toString().contains(u"Not authorized"_s));
        m_fake.mountError.clear();
        takeCalls();
    }

    void unplugLeavesSidebar()
    {
        PlacesModel m;
        QVERIFY(rowOf(m, u"STICK"_s) >= 0);
        {
            QMutexLocker l(&m_fake.lock);
            m_fake.objects.remove(path(u"block_devices/sdb1"_s));
        }
        bus().send(QDBusMessage::createSignal(root, u"org.freedesktop.DBus.ObjectManager"_s, u"InterfacesRemoved"_s)
                   << QVariant::fromValue(path(u"block_devices/sdb1"_s)) << QStringList{blockIface, fsIface});
        QTRY_VERIFY_WITH_TIMEOUT(rowOf(m, u"STICK"_s) < 0, kHotplug);
    }
};

int main(int argc, char **argv)
{
    // Before anything connects to a bus: whatever asks for the system bus gets the session bus and the fake.
    const QByteArray session = qgetenv("DBUS_SESSION_BUS_ADDRESS");
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", session.isEmpty() ? QByteArray("unix:path=/nonexistent") : session);
    QCoreApplication app(argc, argv);
    TestVolumes t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_volumes.moc"
