// SPDX-License-Identifier: MIT
// LaunchServices by Uniform Type Identifier: an application's id is its bundle identifier, and the default for a type
// is the one Finder's "Change All…" sets.
#include "../DefaultApps.h"
#include "../Launcher.h"
#include "../RemoteFs.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QProcess>
#include <QUrl>

#include <CoreServices/CoreServices.h>

// shortcut: the LS*RoleHandler*ForContentType and UTTypeCreatePreferredIdentifierForTag calls are deprecated since
// macOS 12 but still work; move to NSWorkspace and UTType (Objective-C++) when they stop.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

namespace platform {
namespace {

CFStringRef createUti(CFStringRef tagClass, const QString &tag)
{
    const CFStringRef t = tag.toCFString();
    const CFStringRef uti = UTTypeCreatePreferredIdentifierForTag(tagClass, t, nullptr);
    CFRelease(t);
    return uti;
}

// The type's UTI from its MIME type, or from its extension when macOS does not know the MIME type.
CFStringRef createUti(const QString &mimeType)
{
    CFStringRef uti = createUti(kUTTagClassMIMEType, mimeType);
    if (uti && !CFStringHasPrefix(uti, CFSTR("dyn.")))
        return uti;
    const QString suffix = QMimeDatabase().mimeTypeForName(mimeType).preferredSuffix();
    if (suffix.isEmpty())
        return uti;
    if (uti)
        CFRelease(uti);
    return createUti(kUTTagClassFilenameExtension, suffix);
}

std::optional<App> app(CFStringRef bundleId)
{
    const CFArrayRef urls = LSCopyApplicationURLsForBundleIdentifier(bundleId, nullptr);
    if (!urls)
        return std::nullopt;
    const QString path = CFArrayGetCount(urls) ? QUrl::fromCFURL(static_cast<CFURLRef>(CFArrayGetValueAtIndex(urls, 0))).toLocalFile() : QString();
    CFRelease(urls);
    if (path.isEmpty())
        return std::nullopt;
    return App{QString::fromCFString(bundleId), QFileInfo(path).completeBaseName(), {}, path, false};
}

}

namespace DefaultApps {

void sync()
{
}

QList<App> forMimeType(const QString &mimeType, bool declaredOnly)
{
    Q_UNUSED(declaredOnly); // LaunchServices resolves conformance itself
    QList<App> out;
    const CFStringRef uti = createUti(mimeType);
    if (!uti)
        return out;
    if (const CFArrayRef ids = LSCopyAllRoleHandlersForContentType(uti, kLSRolesAll)) {
        for (CFIndex i = 0, n = CFArrayGetCount(ids); i < n; ++i)
            if (const auto a = app(static_cast<CFStringRef>(CFArrayGetValueAtIndex(ids, i))))
                out << *a;
        CFRelease(ids);
    }
    CFRelease(uti);
    return out;
}

std::optional<App> preferred(const QString &mimeType)
{
    const CFStringRef uti = createUti(mimeType);
    if (!uti)
        return std::nullopt;
    const CFStringRef id = LSCopyDefaultRoleHandlerForContentType(uti, kLSRolesAll);
    CFRelease(uti);
    if (!id)
        return std::nullopt;
    const auto a = app(id);
    CFRelease(id);
    return a;
}

std::optional<App> find(const QString &id)
{
    const CFStringRef bundleId = id.toCFString();
    const auto a = app(bundleId);
    CFRelease(bundleId);
    return a;
}

void setPreferred(const QString &mimeType, const QString &id, QObject *context, std::function<void()> done)
{
    Q_UNUSED(context);
    if (const CFStringRef uti = createUti(mimeType)) {
        const CFStringRef bundleId = id.toCFString();
        LSSetDefaultRoleHandlerForContentType(uti, kLSRolesAll, bundleId);
        CFRelease(bundleId);
        CFRelease(uti);
    }
    done();
}

}

void Launcher::openWith(const QString &appId, const QList<QUrl> &urls, QObject *context, std::function<void(const QString &error)> onError)
{
    localCopies(urls, context, [appId, onError](const QList<QUrl> &files, const QString &error) {
        if (!error.isEmpty()) {
            onError(error);
            return;
        }
        QStringList args{QStringLiteral("-b"), appId};
        for (const QUrl &f : files)
            args << f.toLocalFile();
        if (!QProcess::startDetached(QStringLiteral("open"), args))
            onError(QCoreApplication::translate("Launcher", "Could not start %1: %2")
                        .arg(appId, QCoreApplication::translate("Launcher", "«%1» was not found").arg(QStringLiteral("open"))));
    });
}

}
