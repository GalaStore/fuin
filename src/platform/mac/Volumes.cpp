// SPDX-License-Identifier: MIT
// Volumes are mounted while present. DiskArbitration tells when a disk comes, goes or is mounted elsewhere, and
// unmounts and ejects one as Finder does.
#include "../Volumes.h"

#include <QCoreApplication>
#include <QFile>
#include <QPointer>

#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>

namespace platform {
namespace {

DASessionRef session()
{
    static const DASessionRef s = [] {
        const DASessionRef s = DASessionCreate(kCFAllocatorDefault);
        DASessionScheduleWithRunLoop(s, CFRunLoopGetMain(), kCFRunLoopCommonModes);
        return s;
    }();
    return s;
}

DADiskRef disk(const QString &mountPoint)
{
    const QByteArray path = QFile::encodeName(mountPoint);
    const CFURLRef url = CFURLCreateFromFileSystemRepresentation(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(path.constData()), path.size(), true);
    if (!url)
        return nullptr;
    const DADiskRef d = DADiskCreateFromVolumePath(kCFAllocatorDefault, session(), url);
    CFRelease(url);
    return d;
}

// Removable or ejectable media, and any disk that is not built in (USB, Thunderbolt, network).
bool removable(const QString &mountPoint)
{
    const DADiskRef d = disk(mountPoint);
    if (!d)
        return false;
    bool out = false;
    if (const CFDictionaryRef desc = DADiskCopyDescription(d)) {
        auto flag = [desc](CFStringRef key) {
            const void *v = CFDictionaryGetValue(desc, key);
            return v && CFBooleanGetValue(static_cast<CFBooleanRef>(v));
        };
        out = flag(kDADiskDescriptionMediaRemovableKey) || flag(kDADiskDescriptionMediaEjectableKey) || !flag(kDADiskDescriptionDeviceInternalKey);
        CFRelease(desc);
    }
    CFRelease(d);
    return out;
}

struct Pending {
    QPointer<QObject> context;
    std::function<void(bool ok, const QString &error)> done;

    void finish(DADissenterRef dissenter)
    {
        QString error;
        if (dissenter) {
            const CFStringRef s = DADissenterGetStatusString(dissenter);
            error = s                                                     ? QString::fromCFString(s)
                : DADissenterGetStatus(dissenter) == kDAReturnBusy ? QCoreApplication::translate("platform::Volumes", "it is in use")
                                                                   : QStringLiteral("0x%1").arg(uint(DADissenterGetStatus(dissenter)), 0, 16);
        }
        if (context)
            done(!dissenter, error);
        delete this;
    }
};

}

Volumes *Volumes::instance()
{
    static Volumes *self = [] {
        auto *v = new Volumes(QCoreApplication::instance());
        auto changed = [](DADiskRef, void *v) { static_cast<Volumes *>(v)->notify(); };
        DARegisterDiskAppearedCallback(session(), nullptr, changed, v);
        DARegisterDiskDisappearedCallback(session(), nullptr, changed, v);
        DARegisterDiskDescriptionChangedCallback(session(), nullptr, kDADiskDescriptionWatchVolumePath,
                                                 [](DADiskRef, CFArrayRef, void *v) { static_cast<Volumes *>(v)->notify(); }, v);
        return v;
    }();
    return self;
}

QList<Volume> Volumes::list()
{
    QList<Volume> out;
    for (Volume &v : mountedVolumes()) {
        // The parts of the system volume group, and its swap.
        if (v.mountPoint.startsWith(QLatin1String("/System/Volumes/")) || v.mountPoint.startsWith(QLatin1String("/private/var/vm")))
            continue;
        v.removable = removable(v.mountPoint);
        out << v;
    }
    return out;
}

void Volumes::mount(const QString &id, QObject *, std::function<void(bool ok, const QString &error, const QString &mountPoint)> done)
{
    done(true, {}, id);
}

void Volumes::unmount(const QString &id, QObject *context, std::function<void(bool ok, const QString &error)> done)
{
    const DADiskRef d = disk(id);
    if (!d) {
        done(false, QCoreApplication::translate("platform::Volumes", "it is no longer there"));
        return;
    }
    DADiskUnmount(
        d, kDADiskUnmountOptionWhole,
        [](DADiskRef d, DADissenterRef dissenter, void *p) {
            auto *job = static_cast<Pending *>(p);
            const DADiskRef whole = dissenter ? nullptr : DADiskCopyWholeDisk(d);
            if (!whole)
                return job->finish(dissenter); // a network share has no disk to eject
            DADiskEject(whole, kDADiskEjectOptionDefault, [](DADiskRef, DADissenterRef dissenter, void *p) { static_cast<Pending *>(p)->finish(dissenter); }, p);
            CFRelease(whole);
        },
        new Pending{context, std::move(done)});
    CFRelease(d);
}

}
