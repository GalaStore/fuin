// SPDX-License-Identifier: MIT
#include "AppInfo.h"
#include "../platform/DirLister.h"

#include <QImage>
#include <QQuickWindow>

#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#include <QUrl>

static bool has(const char *exe)
{
    return !QStandardPaths::findExecutable(QString::fromLatin1(exe)).isEmpty();
}

QString AppInfo::version() const { return QCoreApplication::applicationVersion(); }
QString AppInfo::executable() const
{
    // Prefer the name on $PATH so snippets survive reinstalls.
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("fuin"));
    if (!onPath.isEmpty())
        return QStringLiteral("fuin");
#if defined(Q_OS_WIN)
    return QCoreApplication::applicationDirPath() + QStringLiteral("/fuin.exe"); // the console command next to this GUI
#elif defined(Q_OS_MACOS)
    return QCoreApplication::applicationDirPath() + QStringLiteral("/fuin"); // Finder starts the GUI without the command
#else
    return QCoreApplication::arguments().constFirst(); // the fuin command, not fuin-gui
#endif
}
bool AppInfo::hasDuckdb() const { return has("duckdb"); }
bool AppInfo::hasOllama() const { return has("ollama"); }
bool AppInfo::hasClaude() const { return has("claude"); }
bool AppInfo::hasGit() const { return has("git"); }
QString AppInfo::homePath() const { return QDir::homePath(); }

QString AppInfo::claudeCommand() const
{
    return QStringLiteral("claude mcp add --scope user fuin -- %1 --mcp").arg(executable());
}

QString AppInfo::mcpJson() const
{
    return QStringLiteral("{\n  \"mcpServers\": {\n    \"fuin\": {\n      \"command\": \"%1\",\n      \"args\": [\"--mcp\"]\n    }\n  }\n}").arg(executable());
}

QString AppInfo::prettyPath(const QString &urlOrPath) const
{
    QUrl u(urlOrPath);
    QString p = urlOrPath;
    if (u.isLocalFile())
        p = u.toLocalFile();
    else if (!u.scheme().isEmpty() && u.scheme().size() > 1)
        return u.toDisplayString();
    const QString home = QDir::homePath();
    if (p == home)
        return QStringLiteral("~");
    if (p.startsWith(home + QLatin1Char('/')))
        return QDir::toNativeSeparators(QLatin1Char('~') + p.mid(home.size()));
    return QDir::toNativeSeparators(p);
}

QString AppInfo::toLocal(const QString &url) const
{
    const QUrl u(url);
    return u.isLocalFile() ? u.toLocalFile() : url;
}

QString AppInfo::toUrl(const QString &path) const
{
    const QUrl u(path);
    if (!u.scheme().isEmpty() && u.scheme().size() > 1)
        return path;
    return QUrl::fromLocalFile(path).toString();
}

QString AppInfo::parentUrl(const QString &url) const { return platform::DirLister::upUrl(QUrl(url)).toString(); }

QString AppInfo::completePath(const QString &text) const
{
    QString full = QDir::fromNativeSeparators(text);
    if (full.startsWith(QLatin1Char('~')))
        full.replace(0, 1, homePath());
    const qsizetype slash = full.lastIndexOf(QLatin1Char('/'));
    if (slash < 0)
        return {};
    const QString dir = full.left(slash + 1), prefix = full.mid(slash + 1);
    const QStringList names = QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot | (prefix.startsWith(QLatin1Char('.')) ? QDir::Hidden : QDir::Filters()), QDir::Name);
    QString common;
    int matches = 0;
    for (const QString &n : names) {
        if (!n.startsWith(prefix))
            continue;
        if (matches++ == 0) {
            common = n;
            continue;
        }
        qsizetype i = 0;
        while (i < common.size() && i < n.size() && common[i] == n[i])
            ++i;
        common.truncate(i);
    }
    if (!matches)
        return {};
    return prettyPath(dir + common + (matches == 1 ? QStringLiteral("/") : QString()));
}

bool AppInfo::grabWindow(QObject *window, const QString &path) const
{
    auto *w = qobject_cast<QQuickWindow *>(window);
    return w && w->grabWindow().save(path);
}
