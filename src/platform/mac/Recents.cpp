// SPDX-License-Identifier: MIT
#include "../Recents.h"

#include <QDir>

#include <CoreServices/CoreServices.h>

namespace platform::Recents {

void osRecents(const std::function<void(const QString &path, qint64 msecs)> &add)
{
    MDQueryRef q = MDQueryCreate(kCFAllocatorDefault, CFSTR("kMDItemLastUsedDate >= $time.today(-30)"), nullptr, nullptr);
    if (!q)
        return;
    // Files under the home folder, as Finder's Recents: not the applications and system files used today.
    const CFStringRef home = QDir::homePath().toCFString();
    const void *scope[] = {home};
    const CFArrayRef scopes = CFArrayCreate(nullptr, scope, 1, &kCFTypeArrayCallBacks);
    MDQuerySetSearchScope(q, scopes, 0);
    CFRelease(scopes);
    CFRelease(home);
    if (MDQueryExecute(q, kMDQuerySynchronous)) {
        for (CFIndex i = 0, n = MDQueryGetResultCount(q); i < n; ++i) {
            auto item = static_cast<MDItemRef>(const_cast<void *>(MDQueryGetResultAtIndex(q, i)));
            const auto path = static_cast<CFStringRef>(MDItemCopyAttribute(item, kMDItemPath));
            const auto used = static_cast<CFDateRef>(MDItemCopyAttribute(item, kMDItemLastUsedDate));
            if (path && used)
                add(QString::fromCFString(path), qint64((CFDateGetAbsoluteTime(used) + kCFAbsoluteTimeIntervalSince1970) * 1000));
            if (path)
                CFRelease(path);
            if (used)
                CFRelease(used);
        }
    }
    CFRelease(q);
}

}
