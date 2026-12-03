// SPDX-License-Identifier: MIT
#include "Config.h"
#include "../platform/Recents.h"
#include "../platform/Terminal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace {
// One-time migration from the project's pre-release name ("archivos"): move the settings file
// and the optional colours file, and drop Qt's regenerable per-app caches under the old name.
void migrateLegacyState()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    const QString legacy = QStringLiteral("archivos"); // former name, only used here
    const QString cfg = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString oldConf = cfg + u'/' + legacy + u'/' + legacy + QStringLiteral(".conf");
    const QString newConf = cfg + QStringLiteral("/fuin/fuin.conf");
    if (QFile::exists(oldConf) && !QFile::exists(newConf) && QDir().mkpath(cfg + QStringLiteral("/fuin")) && QFile::rename(oldConf, newConf))
        QDir().rmdir(cfg + u'/' + legacy);

    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    const QString oldColors = cache + u'/' + legacy + QStringLiteral("/colors.json");
    const QString newColors = cache + QStringLiteral("/fuin/colors.json");
    if (QFile::exists(oldColors) && !QFile::exists(newColors) && QDir().mkpath(cache + QStringLiteral("/fuin")))
        QFile::rename(oldColors, newColors);
    QDir oldCache(cache + u'/' + legacy);
    if (oldCache.exists()) {
        const QStringList qtCaches = oldCache.entryList({QStringLiteral("qmlcache"), QStringLiteral("qtpipelinecache-*"), QStringLiteral("qtshadercache-*")},
                                                        QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &d : qtCaches)
            QDir(oldCache.filePath(d)).removeRecursively();
        QDir().rmdir(oldCache.absolutePath()); // only succeeds if nothing else is left
    }
}

QString configPath()
{
    migrateLegacyState();
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/fuin/fuin.conf");
}


const QStringList &defaultProjects()
{
    static const QStringList l{QStringLiteral("~/Dev"), QStringLiteral("~/Projects"), QStringLiteral("~/src"), QStringLiteral("~/code")};
    return l;
}

const QStringList &defaultExtraPlaces()
{
    static const QStringList l{QStringLiteral("Fondos|~/Wallpapers|wallpaper"), QStringLiteral("Fondos|~/Pictures/Wallpapers|wallpaper"),
                               QStringLiteral("Modelos IA|~/.cache/huggingface/hub|neurology"),
                               QStringLiteral("Modelos Ollama|~/.ollama/models|neurology")};
    return l;
}

const QStringList &defaultMcpRoots()
{
    static const QStringList l{QStringLiteral("~")};
    return l;
}

QStringList nonEmpty(const QStringList &l)
{
    QStringList out;
    for (const QString &s : l)
        if (!s.trimmed().isEmpty())
            out << s.trimmed();
    return out;
}
}

Config *Config::instance()
{
    static Config *s = new Config;
    return s;
}

Config::Config(QObject *parent)
    : QObject(parent)
    , m_settings(configPath(), QSettings::IniFormat)
{
    platform::Recents::setEnabled(recentEnabled());
}

QString Config::homePath()
{
    return QDir::homePath();
}

QString Config::expand(const QString &path)
{
    QString p = path.trimmed();
    if (p == QLatin1String("~"))
        return homePath();
    if (p.startsWith(QLatin1String("~/")))
        return homePath() + p.mid(1);
    if (p.startsWith(QLatin1String("$HOME")))
        return homePath() + p.mid(5);
    return p;
}

QString Config::socketPath()
{
#ifdef Q_OS_WIN
    return QStringLiteral("fuin-") + qEnvironmentVariable("USERNAME", QStringLiteral("user"));
#else
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath();
    return dir + QStringLiteral("/fuin.sock");
#endif
}

QVariant Config::value(const QString &key, const QVariant &def) const
{
    return m_settings.value(key, def);
}

void Config::set(const QString &key, const QVariant &v)
{
    if (m_settings.value(key) == v)
        return;
    m_settings.setValue(key, v);
    Q_EMIT changed();
}

void Config::setText(const QString &key, const QString &v)
{
    const QString t = v.trimmed();
    if (t.isEmpty()) {
        resetToDefault(key);
        return;
    }
    if (m_settings.value(key).toString() == t)
        return;
    m_settings.setValue(key, t);
    m_settings.sync();
    notifyKey(key);
}

void Config::setList(const QString &key, const QStringList &v)
{
    const QStringList l = nonEmpty(v);
    if (m_settings.contains(key) && nonEmpty(m_settings.value(key).toStringList()) == l)
        return;
    // An empty list is kept as an empty value: "none" is a valid choice, unlike a missing key.
    m_settings.setValue(key, l.isEmpty() ? QVariant(QString()) : QVariant(l));
    m_settings.sync();
    notifyKey(key);
}

void Config::resetToDefault(const QString &key)
{
    if (!m_settings.contains(key))
        return;
    m_settings.remove(key);
    m_settings.sync();
    notifyKey(key);
}

void Config::notifyKey(const QString &key)
{
    if (key.startsWith(QLatin1String("places/")))
        Q_EMIT placesChanged();
    else if (key.startsWith(QLatin1String("theme/")))
        Q_EMIT themeFilesChanged();
    else if (key == QLatin1String("apps/terminal"))
        Q_EMIT terminalChanged();
    Q_EMIT changed();
}

void Config::sync()
{
    m_settings.sync();
    Q_EMIT changed();
}

QString Config::viewMode() const { return value(QStringLiteral("view/mode"), QStringLiteral("grid")).toString(); }
void Config::setViewMode(const QString &v) { set(QStringLiteral("view/mode"), v); }
bool Config::showHidden() const { return value(QStringLiteral("view/showHidden"), false).toBool(); }
void Config::setShowHidden(bool v) { set(QStringLiteral("view/showHidden"), v); }
bool Config::showPreview() const { return value(QStringLiteral("view/showPreview"), true).toBool(); }
void Config::setShowPreview(bool v) { set(QStringLiteral("view/showPreview"), v); }
QString Config::sortField() const { return value(QStringLiteral("view/sortField"), QStringLiteral("name")).toString(); }
void Config::setSortField(const QString &v) { set(QStringLiteral("view/sortField"), v); }
bool Config::sortReversed() const { return value(QStringLiteral("view/sortReversed"), false).toBool(); }
void Config::setSortReversed(bool v) { set(QStringLiteral("view/sortReversed"), v); }
int Config::iconSize() const { return value(QStringLiteral("view/iconSize"), 96).toInt(); }
void Config::setIconSize(int v) { set(QStringLiteral("view/iconSize"), qBound(48, v, 192)); }

bool Config::mcpAllowWrite() const
{
    // Re-read from disk: the MCP process and the GUI are different processes.
    QSettings fresh(configPath(), QSettings::IniFormat);
    return fresh.value(QStringLiteral("mcp/allowWrite"), false).toBool();
}
void Config::setMcpAllowWrite(bool v)
{
    set(QStringLiteral("mcp/allowWrite"), v);
    m_settings.sync();
}
QString Config::contextFormat() const { return value(QStringLiteral("ai/contextFormat"), QStringLiteral("markdown")).toString(); }
void Config::setContextFormat(const QString &v) { set(QStringLiteral("ai/contextFormat"), v); }
QString Config::ollamaUrl() const { return value(QStringLiteral("ai/ollamaUrl"), QStringLiteral("http://127.0.0.1:11434")).toString(); }

QStringList Config::mcpRoots() const
{
    QSettings fresh(configPath(), QSettings::IniFormat);
    const QStringList raw = fresh.value(QStringLiteral("mcp/roots"), defaultMcpRoots()).toStringList();
    QStringList out;
    for (const QString &r : raw) {
        const QString p = QDir::cleanPath(expand(r));
        if (!p.isEmpty())
            out << p;
    }
    return out;
}

QString Config::configFile() const { return m_settings.fileName(); }

QStringList Config::openedMimeTypes() const { return value(QStringLiteral("apps/openedTypes"), QStringList()).toStringList(); }

void Config::noteOpenedMimeType(const QString &mimeType)
{
    if (mimeType.isEmpty())
        return;
    QStringList list = openedMimeTypes();
    if (!list.isEmpty() && list.first() == mimeType)
        return;
    list.removeAll(mimeType);
    list.prepend(mimeType);
    // Not a view preference: stored without emitting changed() to avoid re-evaluating QML bindings.
    m_settings.setValue(QStringLiteral("apps/openedTypes"), list.mid(0, 24));
}

bool Config::recentEnabled() const { return value(QStringLiteral("places/recent"), true).toBool(); }

void Config::setRecentEnabled(bool on)
{
    if (on == recentEnabled())
        return;
    platform::Recents::setEnabled(on);
    m_settings.setValue(QStringLiteral("places/recent"), on);
    m_settings.sync();
    notifyKey(QStringLiteral("places/recent")); // the sidebar shows or hides Recent
}

void Config::clearRecent() { platform::Recents::clear(); }

QString Config::colorsFile() const
{
    // 1. explicit setting, 2. env, 3. own cache file, 4. the common Quickshell/matugen location.
    const QString set = value(QStringLiteral("theme/colorsFile"), QString()).toString();
    if (!set.isEmpty())
        return expand(set);
    const QString env = qEnvironmentVariable("FUIN_COLORS");
    if (!env.isEmpty())
        return expand(env);
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    const QString own = cache + QStringLiteral("/fuin/colors.json");
    if (QFileInfo::exists(own))
        return own;
    return cache + QStringLiteral("/qs/colors.json");
}

QString Config::shellSettingsFile() const
{
    const QString set = value(QStringLiteral("theme/shellSettingsFile"), QString()).toString();
    if (!set.isEmpty())
        return expand(set);
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/rice/settings.json");
}

QString Config::shellApp(const QString &key) const
{
    QFile f(shellSettingsFile());
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const auto apps = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("apps")).toObject();
    return apps.value(key).toString();
}

static QString firstInPath(const QStringList &candidates)
{
    for (const QString &c : candidates)
        if (!c.isEmpty() && !QStandardPaths::findExecutable(c).isEmpty())
            return c;
    return {};
}

QString Config::terminal() const
{
    const QString set = terminalSetting();
    return set.isEmpty() ? terminalDetected() : set;
}

QString Config::terminalDetected() const
{
    // Explicit choice from the desktop-shell settings first, then what the platform offers.
    const QString fromShell = firstInPath({shellApp(QStringLiteral("terminal"))});
    return fromShell.isEmpty() ? Terminal::detect() : fromShell;
}

QString Config::editor() const
{
    const QString set = editorSetting();
    return set.isEmpty() ? editorDetected() : set;
}

QString Config::editorDetected() const
{
    return firstInPath({shellApp(QStringLiteral("editor")), QStringLiteral("cursor"), QStringLiteral("code"), QStringLiteral("codium"), QStringLiteral("zed"),
                        QStringLiteral("kate")});
}

QStringList Config::projectDirs() const
{
    const QStringList raw = value(QStringLiteral("places/projects"), defaultProjects()).toStringList();
    QStringList out;
    for (const QString &r : raw) {
        const QString p = expand(r);
        if (QFileInfo(p).isDir())
            out << p;
    }
    return out;
}

QVariantList Config::extraPlaces() const
{
    // name|path|icon entries; only existing folders are shown.
    const QStringList raw = value(QStringLiteral("places/extra"), defaultExtraPlaces()).toStringList();
    QVariantList out;
    QStringList seenNames;
    for (const QString &r : raw) {
        const QStringList f = r.split(QLatin1Char('|'));
        if (f.size() < 2)
            continue;
        const QString p = expand(f.at(1));
        if (!QFileInfo(p).isDir() || seenNames.contains(f.at(0)))
            continue;
        seenNames << f.at(0);
        out << QVariantMap{{QStringLiteral("name"), f.at(0)}, {QStringLiteral("path"), p},
                           {QStringLiteral("icon"), f.size() > 2 ? f.at(2) : QStringLiteral("folder")}};
    }
    return out;
}

QStringList Config::placeFolders() const
{
    QStringList out;
    for (const QString &r : value(QStringLiteral("places/projects"), defaultProjects()).toStringList())
        out << expand(r);
    for (const QString &r : value(QStringLiteral("places/extra"), defaultExtraPlaces()).toStringList())
        if (const QStringList f = r.split(QLatin1Char('|')); f.size() >= 2)
            out << expand(f.at(1));
    return out;
}

QString Config::terminalSetting() const { return value(QStringLiteral("apps/terminal"), QString()).toString(); }
void Config::setTerminalSetting(const QString &v) { setText(QStringLiteral("apps/terminal"), v); }
QString Config::editorSetting() const { return value(QStringLiteral("apps/editor"), QString()).toString(); }
void Config::setEditorSetting(const QString &v) { setText(QStringLiteral("apps/editor"), v); }
QStringList Config::projectsSetting() const { return nonEmpty(value(QStringLiteral("places/projects"), defaultProjects()).toStringList()); }
void Config::setProjectsSetting(const QStringList &v) { setList(QStringLiteral("places/projects"), v); }
QStringList Config::extraPlacesSetting() const { return nonEmpty(value(QStringLiteral("places/extra"), defaultExtraPlaces()).toStringList()); }
void Config::setExtraPlacesSetting(const QStringList &v) { setList(QStringLiteral("places/extra"), v); }
QStringList Config::mcpRootsSetting() const { return nonEmpty(value(QStringLiteral("mcp/roots"), defaultMcpRoots()).toStringList()); }
void Config::setMcpRootsSetting(const QStringList &v) { setList(QStringLiteral("mcp/roots"), v); }
QString Config::colorsFileSetting() const { return value(QStringLiteral("theme/colorsFile"), QString()).toString(); }
void Config::setColorsFileSetting(const QString &v) { setText(QStringLiteral("theme/colorsFile"), v); }
QString Config::shellSettingsFileSetting() const { return value(QStringLiteral("theme/shellSettingsFile"), QString()).toString(); }
void Config::setShellSettingsFileSetting(const QString &v) { setText(QStringLiteral("theme/shellSettingsFile"), v); }

bool Config::motionOverridden() const
{
    return m_settings.contains(QStringLiteral("appearance/animations")) || m_settings.contains(QStringLiteral("appearance/animationSpeed"));
}

void Config::setAnimations(bool on)
{
    set(QStringLiteral("appearance/animations"), on);
    m_settings.sync();
}

void Config::setAnimationSpeed(qreal speed)
{
    set(QStringLiteral("appearance/animationSpeed"), qBound<qreal>(0.1, speed, 5.0));
    m_settings.sync();
}

bool Config::isDir(const QString &path) const { return QFileInfo(expand(path)).isDir(); }
bool Config::isFile(const QString &path) const { return QFileInfo(expand(path)).isFile(); }

bool Config::hasProgram(const QString &program) const
{
    const QString p = expand(program);
    return !p.isEmpty() && !QStandardPaths::findExecutable(p).isEmpty();
}
