// SPDX-License-Identifier: MIT
// The freedesktop.org MIME applications spec: applications are the .desktop files in $XDG_DATA_HOME/applications and
// each $XDG_DATA_DIRS/applications, associations and defaults come from every mimeapps.list in the spec's order, and a
// default chosen in Fūin goes to $XDG_CONFIG_HOME/mimeapps.list, where GLib, KDE and xdg-utils read it as well.
#include "../DefaultApps.h"
#include "../Launcher.h"
#include "../RemoteFs.h"
#include "../Terminal.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QMimeDatabase>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>

namespace platform {
namespace {

using Group = QHash<QString, QString>;

const QString kDefault = QStringLiteral("Default Applications");
const QString kAdded = QStringLiteral("Added Associations");
const QString kRemoved = QStringLiteral("Removed Associations");

// The groups of a desktop entry or mimeapps.list with their raw values, or only the group named only.
QHash<QString, Group> readGroups(const QString &path, const QString &only = {})
{
    QHash<QString, Group> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return out;
    QString group;
    bool in = false;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(u'[') && line.endsWith(u']')) {
            if (in && !only.isEmpty())
                break;
            group = line.mid(1, line.size() - 2);
            in = only.isEmpty() || group == only;
        } else if (const qsizetype eq = line.indexOf(u'='); in && eq > 0 && !line.startsWith(u'#')) {
            const QString key = line.left(eq).trimmed();
            if (!out[group].contains(key))
                out[group].insert(key, line.mid(eq + 1).trimmed());
        }
    }
    return out;
}

// A value with the escapes \s \n \t \r \\ resolved; a list is split at each ';' not escaped as \;.
QStringList strings(const QString &value, bool list = true)
{
    QStringList out;
    QString cur;
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c == u'\\' && i + 1 < value.size()) {
            const QChar e = value.at(++i);
            cur += e == u's' ? QChar(u' ') : e == u'n' ? QChar(u'\n') : e == u't' ? QChar(u'\t') : e == u'r' ? QChar(u'\r') : e;
        } else if (c == u';' && list) {
            if (!cur.isEmpty())
                out << cur;
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.isEmpty() || !list)
        out << cur;
    return out;
}

QString string(const Group &g, const QString &key)
{
    return strings(g.value(key), false).value(0);
}

QString localized(const Group &g, const QString &key)
{
    const QString locale = QLocale().name(); // lang_COUNTRY
    for (const QString &l : {locale, locale.section(u'_', 0, 0)})
        if (const auto it = g.constFind(key + u'[' + l + u']'); it != g.cend())
            return strings(*it, false).value(0);
    return string(g, key);
}

QString canonical(const QMimeDatabase &db, const QString &mimeType)
{
    const QMimeType t = db.mimeTypeForName(mimeType);
    return t.isValid() ? t.name() : mimeType;
}

struct Entry {
    App app;
    QString file;
    QString exec;
    QString workDir;
    QStringList mimeTypes;
};

// One mimeapps.list, then the applications of the folder it is in when it is the last list there; all by canonical
// MIME type.
struct Level {
    QHash<QString, QStringList> defaults, added, removed, declared;
};

struct Index {
    QHash<QString, Entry> apps; // by desktop file id
    QList<Level> levels;        // highest precedence first
    QStringList watched;        // lists and application folders, whose times tell when to read everything again
    QList<qint64> stamps;
};

QList<qint64> stamps(const QStringList &paths)
{
    QList<qint64> out;
    for (const QString &p : paths) {
        const QFileInfo fi(p);
        out << (fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1) << fi.size();
    }
    return out;
}

std::optional<Entry> readEntry(const QMimeDatabase &db, const QString &file, const QString &id)
{
    const QString name = QStringLiteral("Desktop Entry");
    const Group g = readGroups(file, name).value(name);
    if (string(g, QStringLiteral("Type")) != QLatin1String("Application") || string(g, QStringLiteral("Hidden")) == QLatin1String("true"))
        return std::nullopt;
    Entry e;
    e.exec = string(g, QStringLiteral("Exec"));
    const QString tryExec = string(g, QStringLiteral("TryExec"));
    if (e.exec.isEmpty() || (!tryExec.isEmpty() && QStandardPaths::findExecutable(tryExec).isEmpty()))
        return std::nullopt;
    e.app = {id, localized(g, QStringLiteral("Name")), localized(g, QStringLiteral("GenericName")), string(g, QStringLiteral("Icon")),
             string(g, QStringLiteral("Terminal")) == QLatin1String("true")};
    e.file = file;
    e.workDir = string(g, QStringLiteral("Path"));
    for (const QString &m : strings(g.value(QStringLiteral("MimeType"))))
        e.mimeTypes << canonical(db, m);
    return e;
}

Index build()
{
    Index ix;
    const QMimeDatabase db;
    const QStringList desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower().split(u':', Qt::SkipEmptyParts);
    // The $desktop-mimeapps.list files of dir, then its mimeapps.list, whose level is returned.
    const auto addLists = [&](const QString &dir) -> Level & {
        QStringList files;
        for (const QString &d : desktops)
            files << dir + u'/' + d + QStringLiteral("-mimeapps.list");
        files << dir + QStringLiteral("/mimeapps.list");
        for (const QString &file : std::as_const(files)) {
            Level level;
            const QHash<QString, Group> groups = readGroups(file);
            for (auto [name, ids] : {std::pair{kDefault, &level.defaults}, std::pair{kAdded, &level.added}, std::pair{kRemoved, &level.removed}}) {
                const Group g = groups.value(name);
                for (auto it = g.cbegin(); it != g.cend(); ++it)
                    (*ids)[canonical(db, it.key())] << strings(it.value());
            }
            ix.levels << level;
            ix.watched << file;
        }
        return ix.levels.last();
    };

    for (const QString &dir : QStandardPaths::standardLocations(QStandardPaths::GenericConfigLocation))
        addLists(dir);
    QSet<QString> seen; // an id in a folder of higher precedence hides the same id further down, even when hidden
    for (const QString &data : QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation)) {
        const QString dir = data + QStringLiteral("/applications");
        Level &level = addLists(dir);
        QSet<QString> folders{dir};
        QStringList ids;
        QDirIterator it(dir, {QStringLiteral("*.desktop")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            folders.insert(it.fileInfo().path());
            const QString id = file.mid(dir.size() + 1).replace(u'/', u'-');
            if (seen.contains(id))
                continue;
            seen.insert(id);
            if (auto e = readEntry(db, file, id)) {
                ix.apps.insert(id, *e);
                ids << id;
            }
        }
        ids.sort();
        for (const QString &id : std::as_const(ids))
            for (const QString &m : std::as_const(ix.apps[id].mimeTypes))
                level.declared[m] << id;
        ix.watched << folders.values();
    }
    ix.stamps = stamps(ix.watched);
    return ix;
}

bool stale = true;

// Read again at most once a second, when a list or an application folder changed.
const Index &index(bool check = false)
{
    static Index ix;
    static QElapsedTimer checked;
    if (stale || check || !checked.isValid() || checked.hasExpired(1000)) {
        checked.start();
        if (stale || stamps(ix.watched) != ix.stamps)
            ix = build();
        stale = false;
    }
    return ix;
}

// mimeType and its ancestors, canonical names.
QStringList chain(const QString &mimeType, bool withParents)
{
    const QMimeType t = QMimeDatabase().mimeTypeForName(mimeType);
    if (!t.isValid())
        return {mimeType};
    QStringList out{t.name()};
    if (withParents)
        out << t.allAncestors();
    return out;
}

// The spec's association order: per list, its added applications, then its removed ones are blocked for every list
// and folder of lower precedence, then the applications of its folder that declare the type.
QStringList associated(const Index &ix, const QStringList &types)
{
    QStringList out;
    QSet<QString> blocked;
    const auto add = [&](const QString &id) {
        if (ix.apps.contains(id) && !blocked.contains(id) && !out.contains(id))
            out << id;
    };
    for (const QString &t : types)
        for (const Level &l : ix.levels) {
            for (const QString &id : l.added.value(t))
                add(id);
            for (const QString &id : l.removed.value(t))
                blocked.insert(id);
            for (const QString &id : l.declared.value(t))
                add(id);
        }
    return out;
}

// The first installed default in precedence order, not removed by the same or a higher list, else the most preferred
// associated application.
QString defaultId(const Index &ix, const QStringList &types)
{
    for (const QString &t : types) {
        QSet<QString> blocked;
        for (const Level &l : ix.levels) {
            for (const QString &id : l.removed.value(t))
                blocked.insert(id);
            for (const QString &id : l.defaults.value(t))
                if (ix.apps.contains(id) && !blocked.contains(id))
                    return id;
        }
    }
    return associated(ix, types).value(0);
}

// Sets key in [group] of a file's lines, or removes it when value is empty, keeping every other line as it is.
void setKey(QStringList &lines, const QString &group, const QString &key, const QString &value)
{
    const QString header = u'[' + group + u']';
    const qsizetype start = std::find_if(lines.cbegin(), lines.cend(), [&](const QString &l) { return l.trimmed() == header; }) - lines.cbegin();
    if (start == lines.size()) {
        if (value.isEmpty())
            return;
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
            lines << QString();
        lines << header << key + u'=' + value;
        return;
    }
    bool set = false;
    qsizetype last = start; // the group's last line that is not blank
    for (qsizetype i = start + 1; i < lines.size() && !lines.at(i).trimmed().startsWith(u'[');) {
        const QString line = lines.at(i).trimmed();
        if (line.contains(u'=') && line.section(u'=', 0, 0).trimmed() == key) {
            if (set || value.isEmpty()) {
                lines.removeAt(i);
                continue;
            }
            lines[i] = key + u'=' + value;
            set = true;
        }
        if (!line.isEmpty())
            last = i;
        ++i;
    }
    if (!set && !value.isEmpty())
        lines.insert(last + 1, key + u'=' + value);
}

// Splits an Exec value into arguments: a double-quoted one may hold spaces and escapes ", `, $ and \ with a backslash.
QStringList splitExec(const QString &exec)
{
    QStringList args;
    QString cur;
    bool quoted = false, any = false;
    for (qsizetype i = 0; i < exec.size(); ++i) {
        const QChar c = exec.at(i);
        if (quoted) {
            if (c == u'"')
                quoted = false;
            else
                cur += c == u'\\' && i + 1 < exec.size() ? exec.at(++i) : c;
        } else if (c == u'"') {
            quoted = any = true;
        } else if (c == u' ' || c == u'\t') {
            if (any)
                args << cur;
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        args << cur;
    return args;
}

QString argument(const QUrl &url)
{
    return url.isLocalFile() ? url.toLocalFile() : url.toString(QUrl::FullyEncoded);
}

// The command lines that open urls: one per file when the Exec line takes a single one (%f, %u), else one for all.
QList<QStringList> commands(const Entry &e, const QList<QUrl> &urls)
{
    const QStringList args = splitExec(e.exec);
    const bool single = std::any_of(args.cbegin(), args.cend(), [](const QString &a) { return a.contains(QLatin1String("%f")) || a.contains(QLatin1String("%u")); });
    QList<QList<QUrl>> runs;
    if (single && urls.size() > 1)
        for (const QUrl &u : urls)
            runs << QList<QUrl>{u};
    else
        runs << urls;
    QList<QStringList> out;
    for (const QList<QUrl> &files : std::as_const(runs)) {
        QStringList cmd;
        for (const QString &a : args) {
            if (a == QLatin1String("%F") || a == QLatin1String("%U")) {
                for (const QUrl &u : files)
                    cmd << argument(u);
                continue;
            }
            if (a == QLatin1String("%i")) {
                if (!e.app.icon.isEmpty())
                    cmd << QStringLiteral("--icon") << e.app.icon;
                continue;
            }
            QString expanded;
            for (qsizetype i = 0; i < a.size(); ++i) {
                if (a.at(i) != u'%' || i + 1 == a.size()) {
                    expanded += a.at(i);
                    continue;
                }
                switch (a.at(++i).unicode()) {
                case u'f':
                case u'u':
                    if (!files.isEmpty())
                        expanded += argument(files.first());
                    break;
                case u'c':
                    expanded += e.app.name;
                    break;
                case u'k':
                    expanded += e.file;
                    break;
                case u'%':
                    expanded += u'%';
                    break;
                default: // deprecated or unknown field codes expand to nothing
                    break;
                }
            }
            if (!expanded.isEmpty() || a.isEmpty())
                cmd << expanded;
        }
        if (!cmd.isEmpty())
            out << cmd;
    }
    return out;
}

QString launchError(const QString &app, const QString &why)
{
    return QCoreApplication::translate("Launcher", "Could not start %1: %2").arg(app, why);
}

void launch(const Entry &e, const QList<QUrl> &urls, const std::function<void(const QString &)> &onError)
{
    for (QStringList cmd : commands(e, urls)) {
        QString dir = e.workDir;
        if (e.app.terminal) {
            const QString terminal = Launcher::terminal();
            if (terminal.isEmpty()) {
                onError(launchError(e.app.name, QCoreApplication::translate("Launcher", "it runs in a terminal and none is set")));
                return;
            }
            const Terminal::Launch t = Terminal::launch(terminal, dir.isEmpty() ? QDir::homePath() : dir, cmd);
            cmd = QStringList{t.program} + t.args;
            dir = t.workingDirectory;
        }
        const QString program = cmd.takeFirst();
        if (!QProcess::startDetached(program, cmd, dir)) {
            onError(launchError(e.app.name, QCoreApplication::translate("Launcher", "«%1» was not found").arg(program)));
            return;
        }
    }
}

}

namespace DefaultApps {

void sync()
{
    index(true);
}

QList<App> forMimeType(const QString &mimeType, bool declaredOnly)
{
    const Index &ix = index();
    QList<App> out;
    for (const QString &id : associated(ix, chain(mimeType, !declaredOnly)))
        out << ix.apps.value(id).app;
    return out;
}

std::optional<App> preferred(const QString &mimeType)
{
    const Index &ix = index();
    const QString id = defaultId(ix, chain(mimeType, true));
    return id.isEmpty() ? std::nullopt : std::optional(ix.apps.value(id).app);
}

std::optional<App> find(const QString &id)
{
    const Index &ix = index();
    const auto it = ix.apps.constFind(id);
    return it == ix.apps.cend() ? std::nullopt : std::optional(it->app);
}

// As GLib and KDE do: the default, and the application first among the added associations, no longer removed.
void setPreferred(const QString &mimeType, const QString &id, QObject *context, std::function<void()> done)
{
    Q_UNUSED(context);
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QFileInfo info(dir + QStringLiteral("/mimeapps.list"));
    const QString file = info.exists() ? info.canonicalFilePath() : info.filePath(); // write through a symlink, keep it
    QStringList lines;
    if (QFile in(file); in.open(QIODevice::ReadOnly))
        lines = QString::fromUtf8(in.readAll()).split(u'\n');
    if (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    const QString type = chain(mimeType, false).first();
    const QHash<QString, Group> groups = readGroups(file);
    QStringList added = strings(groups.value(kAdded).value(type));
    QStringList removed = strings(groups.value(kRemoved).value(type));
    added.removeAll(id);
    added.prepend(id);
    removed.removeAll(id);
    const auto list = [](const QStringList &ids) { return ids.isEmpty() ? QString() : ids.join(u';') + u';'; };
    setKey(lines, kDefault, type, id + u';');
    setKey(lines, kAdded, type, list(added));
    setKey(lines, kRemoved, type, list(removed));
    QDir().mkpath(QFileInfo(file).path());
    QSaveFile out(file);
    if (out.open(QIODevice::WriteOnly)) {
        out.write((lines.join(u'\n') + u'\n').toUtf8());
        out.commit();
    }
    stale = true;
    done();
}

}

void Launcher::openWith(const QString &appId, const QList<QUrl> &urls, QObject *context, std::function<void(const QString &error)> onError)
{
    const Index &ix = index();
    const auto it = ix.apps.constFind(appId);
    if (it == ix.apps.cend()) {
        onError(QCoreApplication::translate("Launcher", "Application «%1» not found").arg(appId));
        return;
    }
    const Entry e = *it;
    if (e.exec.contains(QLatin1String("%u")) || e.exec.contains(QLatin1String("%U"))) {
        launch(e, urls, onError);
        return;
    }
    localCopies(urls, context, [e, onError](const QList<QUrl> &files, const QString &error) {
        if (error.isEmpty())
            launch(e, files, onError);
        else
            onError(launchError(e.app.name, error));
    });
}

#ifndef FUIN_WITH_KIO
// shortcut: ignores the terminal configured in Fūin; the app builds only with KIO, which keeps its own, until #19-#26.
QString Launcher::terminal()
{
    return Terminal::detect();
}
#endif

}
