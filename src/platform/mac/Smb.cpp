// SPDX-License-Identifier: MIT
// smb:// shares are mounted under /Volumes by NetFS, which asks for credentials in the system's own dialog.
#include "../DirListerBackend.h"

#include <QCoreApplication>

#include <CoreFoundation/CoreFoundation.h>
#include <NetFS/NetFS.h>

#include <cerrno>
#include <sys/mount.h>
#include <sys/param.h>

namespace platform {

namespace {

// NetFS answers EEXIST, without the mount point, for a share mounted already.
QString mountedAt(const QString &host, const QString &share)
{
    struct statfs *mounts = nullptr;
    const int n = getmntinfo(&mounts, MNT_NOWAIT);
    const QString tail = (host + u'/' + share).toLower();
    for (int i = 0; i < n; ++i) {
        if (qstrcmp(mounts[i].f_fstypename, "smbfs") != 0)
            continue;
        // //[user@]host/share
        const QString from = QUrl::fromPercentEncoding(mounts[i].f_mntfromname).toLower();
        if (from.endsWith(u'/' + tail) || from.endsWith(u'@' + tail))
            return QString::fromUtf8(mounts[i].f_mntonname);
    }
    return {};
}

}

QUrl mountSmb(const QUrl &url, QString &error)
{
    const QStringList parts = url.path(QUrl::FullyDecoded).split(u'/', Qt::SkipEmptyParts);
    if (url.host().isEmpty() || parts.isEmpty()) {
        error = QCoreApplication::translate("Smb", "name a share, as in smb://server/share");
        return {};
    }
    QUrl share = url;
    share.setPath(u'/' + parts.first(), QUrl::DecodedMode);
    CFURLRef cfShare = share.toCFURL();
    CFMutableDictionaryRef open = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(open, kNAUIOptionKey, kNAUIOptionAllowUI);
    CFArrayRef points = nullptr;
    const int r = NetFSMountURLSync(cfShare, nullptr, nullptr, nullptr, open, nullptr, &points);
    CFRelease(open);
    CFRelease(cfShare);
    QString at;
    if (r == 0 && points && CFArrayGetCount(points) > 0)
        at = QString::fromCFString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(points, 0)));
    if (points)
        CFRelease(points);
    if (r == EEXIST)
        at = mountedAt(url.host(), parts.first());
    if (at.isEmpty()) {
        error = r ? qt_error_string(r) : QCoreApplication::translate("Smb", "the share was not mounted");
        return {};
    }
    return QUrl::fromLocalFile((QStringList{at} + parts.mid(1)).join(u'/'));
}

}
