// SPDX-License-Identifier: MIT
// The macOS trash: ~/.Trash, and /Volumes/<name>/.Trashes/<uid> on other volumes. Finder keeps where each item came
// from ("Put Back") in the trash folder's .DS_Store, as the ptbL (folder, from the volume root) and ptbN (name) records.
#include "../TrashBackend.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QStorageInfo>
#include <QtEndian>

#include <unistd.h>

namespace platform {

namespace {

struct PutBack {
    QString folder, name;
};

// A .DS_Store is a buddy-allocated file of blocks holding a B-tree of (file name, code, typed value) records, all
// big-endian. Every offset in it is from byte 4.
class DsStore
{
public:
    explicit DsStore(const QString &path)
    {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly))
            m_d = f.readAll();
    }

    QHash<QString, PutBack> putBack()
    {
        m_at = 4;
        if (u32() != 0x42756431) // "Bud1"
            return {};
        m_at = qsizetype(u32()) + 4;
        const quint32 count = u32();
        u32();
        for (quint32 i = 0; i < count && m_ok; ++i)
            m_blocks.append(u32());
        m_at += qsizetype((256 - count % 256) % 256) * 4; // the address table is padded to 256 entries
        quint32 dsdb = 0xffffffff;
        for (quint32 dirs = u32(), i = 0; i < dirs && m_ok; ++i) {
            const QByteArray len = bytes(1);
            const QByteArray name = bytes(m_ok ? quint8(len[0]) : 0);
            const quint32 id = u32();
            if (name == "DSDB")
                dsdb = id;
        }
        seek(dsdb);
        const quint32 root = u32();
        m_budget = m_blocks.size();
        node(root);
        return m_ok ? m_out : QHash<QString, PutBack>();
    }

private:
    quint32 u32()
    {
        const QByteArray b = bytes(4);
        return m_ok ? qFromBigEndian<quint32>(b.constData()) : 0;
    }

    QByteArray bytes(qint64 n)
    {
        if (!m_ok || n < 0 || n > m_d.size() - m_at) {
            m_ok = false;
            return {};
        }
        m_at += n;
        return m_d.mid(m_at - n, n);
    }

    QString utf16(quint32 units)
    {
        const QByteArray b = bytes(qint64(units) * 2);
        QString s(b.size() / 2, Qt::Uninitialized);
        for (qsizetype i = 0; i < s.size(); ++i)
            s[i] = QChar(qFromBigEndian<quint16>(b.constData() + 2 * i));
        return s;
    }

    void seek(quint32 block)
    {
        if (block >= quint32(m_blocks.size()))
            m_ok = false;
        else
            m_at = qsizetype(m_blocks[block] & ~0x1fu) + 4;
    }

    // A node: its type (0 for a leaf, else its last child), the record count, and the records, each after its child
    // block in an inner node.
    void node(quint32 block)
    {
        if (m_budget-- <= 0)
            m_ok = false; // a loop between blocks
        if (!m_ok)
            return;
        seek(block);
        const quint32 last = u32(), count = u32();
        for (quint32 i = 0; i < count && m_ok; ++i) {
            if (last) {
                const quint32 child = u32();
                const qsizetype back = m_at;
                node(child);
                m_at = back;
            }
            record();
        }
        if (last)
            node(last);
    }

    void record()
    {
        const QString file = utf16(u32());
        const QByteArray code = bytes(4), type = bytes(4);
        QString value;
        if (type == "ustr")
            value = utf16(u32());
        else if (type == "blob")
            bytes(u32());
        else if (type == "bool")
            bytes(1);
        else if (type == "long" || type == "shor" || type == "type")
            bytes(4);
        else if (type == "comp" || type == "dutc")
            bytes(8);
        else
            m_ok = false;
        if (code == "ptbL")
            m_out[file].folder = value;
        else if (code == "ptbN")
            m_out[file].name = value;
    }

    QByteArray m_d;
    qsizetype m_at = 0;
    bool m_ok = true;
    QList<quint32> m_blocks;
    qsizetype m_budget = 0;
    QHash<QString, PutBack> m_out;
};

// ptbL is relative to the root of the trash's volume: / for ~/.Trash, /Volumes/<name> for <name>'s .Trashes.
QString origin(const QString &trash, const QString &name, const QHash<QString, PutBack> &records)
{
    const auto it = records.constFind(name);
    if (it == records.cend() || it->folder.isEmpty())
        return {};
    const QString root = trash.startsWith(QLatin1String("/Volumes/")) ? trash.section(u'/', 0, 2) : QString();
    return QDir::cleanPath(root + u'/' + it->folder + u'/' + (it->name.isEmpty() ? name : it->name));
}

}

QStringList trashDirs()
{
    QStringList dirs{QDir::homePath() + QStringLiteral("/.Trash")};
    const QString uid = QString::number(getuid());
    for (const QStorageInfo &v : QStorageInfo::mountedVolumes())
        if (const QString d = v.rootPath() + QStringLiteral("/.Trashes/") + uid; v.rootPath().startsWith(QLatin1String("/Volumes/")) && QFileInfo(d).isDir())
            dirs << d;
    return dirs;
}

void listTrash(const QStringList &dirs, const std::atomic_bool &canceled, const std::function<void(FileEntry &&)> &add)
{
    for (const QString &trash : dirs) {
        const QDir d(trash);
        const QHash<QString, PutBack> records = DsStore(d.filePath(QStringLiteral(".DS_Store"))).putBack();
        for (const QString &name : d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (canceled)
                return;
            if (name == QLatin1String(".DS_Store") || name == QLatin1String(".localized"))
                continue;
            FileEntry e = FileEntry::fromLocalFile(d.filePath(name));
            e.origPath = origin(trash, name, records);
            if (!e.origPath.isEmpty())
                e.name = QFileInfo(e.origPath).fileName();
            e.sniffMime = false;
            // shortcut: the status change time stands in for the deletion date, which the trash does not record; read
            // ATTR_CMNEXT_ADDEDTIME (the date added to the trash folder) if it proves wrong.
            e.deletedAt = QFileInfo(d.filePath(name)).metadataChangeTime().toSecsSinceEpoch();
            add(std::move(e));
        }
    }
}

QString trashOrigin(const QString &path)
{
    const QFileInfo fi(path);
    return origin(fi.path(), fi.fileName(), DsStore(fi.path() + QStringLiteral("/.DS_Store")).putBack());
}

void forgetTrashed(const QString &)
{
    // Finder drops the .DS_Store records of items no longer in the trash.
}

QStringList trashContents(const QStringList &dirs)
{
    QStringList out;
    for (const QString &trash : dirs) {
        const QDir d(trash);
        for (const QString &name : d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
            if (name != QLatin1String(".DS_Store") && name != QLatin1String(".localized"))
                out << d.filePath(name);
    }
    return out;
}

}
