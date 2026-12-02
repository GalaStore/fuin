// SPDX-License-Identifier: MIT
#include "../DefaultApps.h"

#include <KApplicationTrader>
#include <KService>
#include <KSycoca>

#include <QProcess>
#include <QStandardPaths>

namespace platform::DefaultApps {

namespace {
App toApp(const KService::Ptr &s)
{
    return {s->storageId(), s->name(), s->genericName(), s->icon(), s->terminal()};
}
}

void sync()
{
    KSycoca::self()->ensureCacheValid();
}

QList<App> forMimeType(const QString &mimeType, bool declaredOnly)
{
    QList<App> out;
    for (const KService::Ptr &s : KApplicationTrader::queryByMimeType(mimeType))
        if (!declaredOnly || s->mimeTypes().contains(mimeType))
            out << toApp(s);
    return out;
}

std::optional<App> preferred(const QString &mimeType)
{
    const KService::Ptr s = KApplicationTrader::preferredService(mimeType);
    return s ? std::optional(toApp(s)) : std::nullopt;
}

std::optional<App> find(const QString &id)
{
    const KService::Ptr s = KService::serviceByStorageId(id);
    return s && s->isValid() ? std::optional(toApp(s)) : std::nullopt;
}

void setPreferred(const QString &mimeType, const QString &id, QObject *context, std::function<void()> done)
{
    const auto finish = [done] {
        sync();
        done();
    };
    const KService::Ptr service = KService::serviceByStorageId(id);
    if (!service) {
        finish();
        return;
    }
    // Writes [Default Applications] in ~/.config/mimeapps.list (shared with every XDG app).
    KApplicationTrader::setPreferredService(mimeType, service);
    const QString kbuildsycoca = QStandardPaths::findExecutable(QStringLiteral("kbuildsycoca6"));
    if (kbuildsycoca.isEmpty()) {
        finish(); // ensureCacheValid() rebuilds in-process
        return;
    }
    // Rebuild the user's KSycoca out of process so the UI stays responsive.
    auto *proc = new QProcess(context);
    QObject::connect(proc, &QProcess::finished, context, [proc, finish] {
        proc->deleteLater();
        finish();
    });
    QObject::connect(proc, &QProcess::errorOccurred, context, [proc, finish](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart)
            return;
        proc->deleteLater();
        finish();
    });
    proc->start(kbuildsycoca, {});
}

}
