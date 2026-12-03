// SPDX-License-Identifier: MIT
// NSWorkspace: files open in their default application, or in one the user picks in an open panel.
#include "../Launcher.h"
#include "../RemoteFs.h"
#include "../Terminal.h"

#include <QCoreApplication>
#include <QMimeDatabase>
#include <QPointer>

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

namespace platform {

static QString g_terminal;

void Launcher::open(const QUrl &url, QObject *context, std::function<void(const QString &mimeType)> onMimeType,
                    std::function<void(const QString &error)> onError)
{
    localCopies({url}, context, [context, onMimeType, onError](const QList<QUrl> &files, const QString &error) {
        if (!error.isEmpty() || files.isEmpty()) {
            onError(error);
            return;
        }
        onMimeType(QMimeDatabase().mimeTypeForFile(files.first().toLocalFile()).name());
        const QPointer<QObject> guard(context);
        // The handler runs on a queue of NSWorkspace's, so the error goes back to the main thread.
        [[NSWorkspace sharedWorkspace] openURL:files.first().toNSURL()
                                 configuration:[NSWorkspaceOpenConfiguration configuration]
                             completionHandler:^(NSRunningApplication *, NSError *e) {
                                 if (!e || ([e.domain isEqualToString:NSCocoaErrorDomain] && e.code == NSUserCancelledError))
                                     return;
                                 const QString message = QString::fromNSString(e.localizedDescription);
                                 QMetaObject::invokeMethod(qApp, [guard, onError, message] {
                                     if (guard)
                                         onError(message);
                                 });
                             }];
    });
}

// shortcut: local files only, as on Windows; remote ones need localCopies() and a context to report errors to.
void Launcher::openWithDialog(const QList<QUrl> &urls)
{
    @autoreleasepool {
        NSMutableArray<NSURL *> *files = [NSMutableArray array];
        for (const QUrl &url : urls)
            if (url.isLocalFile())
                [files addObject:url.toNSURL()];
        if (files.count == 0)
            return;
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.directoryURL = [NSURL fileURLWithPath:@"/Applications" isDirectory:YES];
        panel.allowedContentTypes = @[UTTypeApplicationBundle];
        if ([panel runModal] != NSModalResponseOK)
            return;
        [[NSWorkspace sharedWorkspace] openURLs:files
                           withApplicationAtURL:panel.URL
                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                              completionHandler:nil];
    }
}

QString Launcher::terminal()
{
    return g_terminal.isEmpty() ? Terminal::detect() : g_terminal;
}

// macOS has no system-wide terminal setting to keep, so Fūin's own always applies.
void Launcher::setTerminal(const QString &terminal, bool replace)
{
    Q_UNUSED(replace);
    g_terminal = terminal;
}

}
