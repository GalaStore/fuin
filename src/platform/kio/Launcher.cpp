// SPDX-License-Identifier: MIT
#include "../Launcher.h"

#include <KConfig>
#include <KConfigGroup>
#include <KIO/ApplicationLauncherJob>
#include <KIO/JobUiDelegate>
#include <KIO/JobUiDelegateFactory>
#include <KIO/OpenUrlJob>
#include <KService>
#include <KSharedConfig>

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

namespace platform::Launcher {

void open(const QUrl &url, QObject *context, std::function<void(const QString &mimeType)> onMimeType,
          std::function<void(const QString &error)> onError)
{
    auto *job = new KIO::OpenUrlJob(url);
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoHandlingEnabled, nullptr));
    job->setRunExecutables(false);
    job->setShowOpenOrExecuteDialog(true);
    QObject::connect(job, &KIO::OpenUrlJob::mimeTypeFound, context, onMimeType);
    QObject::connect(job, &KJob::result, context, [job, onError] {
        if (job->error() && job->error() != KJob::KilledJobError)
            onError(job->errorString());
    });
    job->start();
}

bool openWith(const QString &appId, const QList<QUrl> &urls)
{
    const KService::Ptr service = KService::serviceByStorageId(appId);
    if (!service)
        return false;
    auto *job = new KIO::ApplicationLauncherJob(service);
    job->setUrls(urls);
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoHandlingEnabled, nullptr));
    job->start();
    return true;
}

void openWithDialog(const QList<QUrl> &urls)
{
    // An ApplicationLauncherJob without a service shows KIO's "Open With" dialog.
    auto *job = new KIO::ApplicationLauncherJob();
    job->setUrls(urls);
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoHandlingEnabled, nullptr));
    job->start();
}

QString terminal()
{
    const KConfigGroup general(KSharedConfig::openConfig(), QStringLiteral("General"));
    return QProcess::splitCommand(general.readPathEntry("TerminalApplication", QStringLiteral("konsole"))).value(0);
}

// KIO runs Terminal=true applications through [General] TerminalApplication of the application's
// cascading config (fuinrc -> kdeglobals), defaulting to "konsole". Outside Plasma that key is usually
// unset or names a terminal that is not installed, so opening a text file whose default app is vim
// fails. The write goes to Fūin's own ~/.config/fuinrc and never to kdeglobals, which belongs to the desktop.
void setTerminal(const QString &terminal, bool replace)
{
    const KConfigGroup effective(KSharedConfig::openConfig(), QStringLiteral("General"));
    const QString configured = QProcess::splitCommand(effective.readPathEntry("TerminalApplication", QString())).value(0);
    if (!replace && !configured.isEmpty() && !QStandardPaths::findExecutable(configured).isEmpty())
        return;
    if (terminal.isEmpty())
        return;

    KConfig local(QStringLiteral("fuinrc"), KConfig::SimpleConfig); // app-local file only, no kdeglobals cascade
    KConfigGroup general(&local, QStringLiteral("General"));
    general.writePathEntry("TerminalApplication", terminal);
    // KTerminalLauncherJob prefers TerminalService (a desktop file id) when it is set.
    const KService::Ptr service = KService::serviceByDesktopName(QFileInfo(terminal).fileName());
    if (service && service->isApplication())
        general.writeEntry("TerminalService", service->storageId());
    else
        general.deleteEntry("TerminalService");
    local.sync();
    KSharedConfig::openConfig()->reparseConfiguration();
}

}
