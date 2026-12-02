// SPDX-License-Identifier: MIT
// The Recycle Bin: X:\$Recycle.Bin\<user SID>\ on each drive. An item is a $R<id><ext> file or folder, and its record
// the $I<id><ext> file next to it: where it came from and when it was deleted, as Explorer reads them.
#include "../TrashBackend.h"

#include <QDir>
#include <QFile>
#include <QStorageInfo>
#include <QtEndian>

#include <cstring>
#include <optional>

#include <windows.h>
#include <sddl.h>

namespace platform {

namespace {

QString userSid()
{
    static const QString sid = [] {
        QString s;
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return s;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        QByteArray buf(qsizetype(size), 0);
        LPWSTR str = nullptr;
        if (GetTokenInformation(token, TokenUser, buf.data(), size, &size)
            && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid, &str)) {
            s = QString::fromWCharArray(str);
            LocalFree(str);
        }
        CloseHandle(token);
        return s;
    }();
    return sid;
}

struct Record {
    QString path;
    qint64 deletedAt = 0;
};

QString recordPath(const QString &trashed)
{
    const QFileInfo fi(trashed);
    return fi.fileName().startsWith(QLatin1String("$R")) ? fi.path() + QStringLiteral("/$I") + fi.fileName().mid(2) : QString();
}

// $I layout, little-endian: version (8 bytes), size (8), deletion FILETIME (8), then the path: 260 UTF-16 units in
// version 1 (Vista to 8.1), a 4-byte length and that many units in version 2 (Windows 10 on).
std::optional<Record> readRecord(const QString &trashed)
{
    QFile f(recordPath(trashed));
    if (f.fileName().isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};
    const QByteArray d = f.readAll();
    if (d.size() < 28)
        return {};
    const quint64 version = qFromLittleEndian<quint64>(d.constData());
    qsizetype at = 24, units = 260;
    if (version == 2) {
        units = qFromLittleEndian<quint32>(d.constData() + 24);
        at = 28;
    } else if (version != 1) {
        return {};
    }
    if (units > (d.size() - at) / 2)
        return {};
    QString path(units, Qt::Uninitialized);
    std::memcpy(path.data(), d.constData() + at, size_t(units) * 2);
    if (const qsizetype nul = path.indexOf(QChar(0)); nul >= 0)
        path.truncate(nul);
    if (path.isEmpty())
        return {};
    Record r;
    r.path = QDir::fromNativeSeparators(path);
    // FILETIME counts 100 ns since 1601.
    r.deletedAt = qint64(qFromLittleEndian<quint64>(d.constData() + 16) / 10000000) - 11644473600LL;
    return r;
}

}

QStringList trashDirs()
{
    QStringList dirs;
    const QString sid = userSid();
    if (sid.isEmpty())
        return dirs;
    for (const QStorageInfo &v : QStorageInfo::mountedVolumes())
        if (const QString d = v.rootPath() + QStringLiteral("$Recycle.Bin/") + sid; v.isValid() && v.isReady() && QFileInfo(d).isDir())
            dirs << d;
    return dirs;
}

void listTrash(const QStringList &dirs, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    for (const QString &trash : dirs) {
        const QDir d(trash);
        for (const QString &name : d.entryList({QStringLiteral("$R*")}, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (canceled)
                return;
            const QString path = d.filePath(name);
            const std::optional<Record> r = readRecord(path);
            if (!r)
                continue;
            FileEntry e = FileEntry::fromLocalFile(path);
            e.name = QFileInfo(r->path).fileName();
            e.isHidden = false;
            e.sniffMime = false;
            e.origPath = r->path;
            e.deletedAt = r->deletedAt;
            add(std::move(e));
        }
    }
}

QString trashOrigin(const QString &path)
{
    const std::optional<Record> r = readRecord(path);
    return r ? r->path : QString();
}

void forgetTrashed(const QString &path)
{
    if (const QString record = recordPath(path); !record.isEmpty())
        QFile::remove(record);
}

QStringList trashContents(const QStringList &dirs)
{
    QStringList out;
    constexpr auto all = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
    for (const QString &trash : dirs) {
        const QDir d(trash);
        for (const QString &pattern : {QStringLiteral("$R*"), QStringLiteral("$I*")})
            for (const QString &name : d.entryList({pattern}, all))
                out << d.filePath(name);
    }
    return out;
}

}
