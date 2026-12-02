// SPDX-License-Identifier: MIT
// The freedesktop.org trash: $XDG_DATA_HOME/Trash, and $topdir/.Trash/$uid or $topdir/.Trash-$uid on other volumes.
// Each holds files/<name> and its record info/<name>.trashinfo, plus a directorysizes cache.
#include "../TrashBackend.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>

#include <optional>

#include <sys/stat.h>
#include <unistd.h>

namespace platform {

namespace {

// A real folder, not a symlink: sticky for $topdir/.Trash, the user's own for the rest, as the spec requires.
bool usable(const QString &path, bool sticky = false)
{
    struct stat st{};
    if (lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    return sticky ? (st.st_mode & S_ISVTX) != 0 : st.st_uid == getuid();
}

struct Record {
    QString path;
    qint64 deletedAt = 0;
};

// trash/files/name → (trash, name); empty for a path outside a files folder.
std::pair<QString, QString> split(const QString &trashed)
{
    const QFileInfo fi(trashed);
    const QString files = fi.path();
    if (!files.endsWith(QLatin1String("/files")))
        return {};
    return {files.chopped(6), fi.fileName()};
}

std::optional<Record> readRecord(const QString &trash, const QString &name)
{
    QFile f(trash + QStringLiteral("/info/") + name + QStringLiteral(".trashinfo"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    Record r;
    bool inSection = false;
    for (QByteArray line : f.readAll().split('\n')) {
        line = line.trimmed();
        if (line.startsWith('['))
            inSection = line == "[Trash Info]";
        else if (inSection && line.startsWith("Path="))
            r.path = QFile::decodeName(QByteArray::fromPercentEncoding(line.mid(5)));
        else if (inSection && line.startsWith("DeletionDate="))
            if (const QDateTime t = QDateTime::fromString(QString::fromLatin1(line.mid(13)), Qt::ISODate); t.isValid())
                r.deletedAt = t.toSecsSinceEpoch();
    }
    if (r.path.isEmpty())
        return {};
    if (QDir::isRelativePath(r.path)) {
        // Relative to the volume's top folder: the parent of .Trash-$uid, or of .Trash for .Trash/$uid.
        QString top = QFileInfo(trash).path();
        if (top.endsWith(QLatin1String("/.Trash")))
            top.chop(7);
        r.path = top + u'/' + r.path;
    }
    r.path = QDir::cleanPath(r.path);
    return r;
}

}

QStringList trashDirs()
{
    QStringList dirs{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash")};
    const QString uid = QString::number(getuid());
    for (const QStorageInfo &v : QStorageInfo::mountedVolumes()) {
        if (!v.isValid() || !v.isReady())
            continue;
        const QString top = v.rootPath() == u'/' ? QString() : v.rootPath();
        if (const QString d = top + QStringLiteral("/.Trash/") + uid; usable(top + QStringLiteral("/.Trash"), true) && usable(d))
            dirs << d;
        if (const QString d = top + QStringLiteral("/.Trash-") + uid; usable(d))
            dirs << d;
    }
    return dirs;
}

void listTrash(const QStringList &dirs, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    for (const QString &trash : dirs) {
        const QStringList infos = QDir(trash + QStringLiteral("/info")).entryList({QStringLiteral("*.trashinfo")}, QDir::Files | QDir::Hidden);
        for (const QString &info : infos) {
            if (canceled)
                return;
            const QString name = info.chopped(10);
            const QString path = trash + QStringLiteral("/files/") + name;
            const std::optional<Record> r = readRecord(trash, name);
            if (const QFileInfo fi(path); !r || (!fi.exists() && !fi.isSymLink()))
                continue; // a record left behind by an interrupted operation
            FileEntry e = FileEntry::fromLocalFile(path);
            e.name = QFileInfo(r->path).fileName();
            e.isHidden = e.name.startsWith(u'.');
            e.sniffMime = false;
            e.origPath = r->path;
            e.deletedAt = r->deletedAt;
            add(std::move(e));
        }
    }
}

QString trashOrigin(const QString &path)
{
    const auto [trash, name] = split(path);
    if (trash.isEmpty())
        return {};
    const std::optional<Record> r = readRecord(trash, name);
    return r ? r->path : QString();
}

void forgetTrashed(const QString &path)
{
    const auto [trash, name] = split(path);
    if (trash.isEmpty())
        return;
    QFile::remove(trash + QStringLiteral("/info/") + name + QStringLiteral(".trashinfo"));
    // directorysizes: "<size> <mtime> <percent-encoded name>" per trashed folder.
    QFile sizes(trash + QStringLiteral("/directorysizes"));
    if (!sizes.open(QIODevice::ReadOnly))
        return;
    QByteArray kept;
    bool found = false;
    for (const QByteArray &line : sizes.readAll().split('\n')) {
        if (line.isEmpty())
            continue;
        if (QFile::decodeName(QByteArray::fromPercentEncoding(line.mid(line.indexOf(' ', line.indexOf(' ') + 1) + 1))) == name)
            found = true;
        else
            kept += line + '\n';
    }
    sizes.close();
    QSaveFile out(sizes.fileName());
    if (found && out.open(QIODevice::WriteOnly) && out.write(kept) == kept.size())
        out.commit();
}

QStringList trashContents(const QStringList &dirs)
{
    QStringList out;
    constexpr auto all = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
    for (const QString &trash : dirs) {
        for (const QString &sub : {QStringLiteral("/files"), QStringLiteral("/info")}) {
            const QDir d(trash + sub);
            for (const QString &name : d.entryList(all))
                out << d.filePath(name);
        }
        if (const QString sizes = trash + QStringLiteral("/directorysizes"); QFile::exists(sizes))
            out << sizes;
    }
    return out;
}

}
