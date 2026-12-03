// SPDX-License-Identifier: MIT
#include "PlacesModel.h"
#include "../app/Config.h"
#include "../app/Format.h"
#include "../platform/DirWatch.h"
#include "../platform/Volumes.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>

PlacesModel::PlacesModel(QObject *parent)
    : QAbstractListModel(parent)
{
    connect(platform::Volumes::instance(), &platform::Volumes::changed, this, &PlacesModel::reload);
    m_usageTimer.setInterval(30000);
    connect(&m_usageTimer, &QTimer::timeout, this, &PlacesModel::reload);
    connect(Config::instance(), &Config::placesChanged, this, &PlacesModel::reload);
    m_usageTimer.start();
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    connect(&m_settle, &QTimer::timeout, this, &PlacesModel::checkPlaces);
    reload();
}

PlacesModel::~PlacesModel() = default;

int PlacesModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_entries.size());
}

QHash<int, QByteArray> PlacesModel::roleNames() const
{
    return {{SectionRole, "section"}, {NameRole, "name"},       {UrlRole, "url"},         {IconRole, "icon"},  {UsageRole, "usage"},
            {DetailRole, "detail"},   {MountedRole, "mounted"}, {RemovableRole, "removable"}, {UdiRole, "udi"}};
}

QVariant PlacesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_entries.size())
        return {};
    const Entry &e = m_entries.at(index.row());
    switch (role) {
    case SectionRole: return e.section;
    case NameRole: return e.name;
    case UrlRole: return e.url;
    case IconRole: return e.icon;
    case UsageRole: return e.usage;
    case DetailRole: return e.detail;
    case MountedRole: return e.mounted;
    case RemovableRole: return e.removable;
    case UdiRole: return e.udi;
    }
    return {};
}

void PlacesModel::reload()
{
    QList<Entry> out;
    auto place = [&out](const QString &section, const QString &name, const QString &path, const QString &icon) {
        Entry e;
        e.section = section;
        e.name = name;
        e.url = path.contains(QLatin1String(":/")) ? path : QUrl::fromLocalFile(path).toString();
        e.icon = icon;
        out << e;
    };
    const QString home = QDir::homePath();
    const QString places = tr("Places");
    place(places, tr("Home"), home, QStringLiteral("home"));
    struct Std {
        QStandardPaths::StandardLocation loc;
        const char *name;
        const char *icon;
    };
    const Std stds[] = {
        {QStandardPaths::DesktopLocation, QT_TR_NOOP("Desktop"), "desktop_windows"}, {QStandardPaths::DownloadLocation, QT_TR_NOOP("Downloads"), "download"},
        {QStandardPaths::DocumentsLocation, QT_TR_NOOP("Documents"), "description"}, {QStandardPaths::PicturesLocation, QT_TR_NOOP("Pictures"), "image"},
        {QStandardPaths::MusicLocation, QT_TR_NOOP("Music"), "music_note"},         {QStandardPaths::MoviesLocation, QT_TR_NOOP("Videos"), "movie"},
    };
    QStringList folders = Config::instance()->placeFolders();
    for (const Std &s : stds) {
        const QString p = QStandardPaths::writableLocation(s.loc);
        if (p.isEmpty() || p == home)
            continue;
        folders << p;
        if (QFileInfo(p).isDir())
            place(places, tr(s.name), p, QString::fromLatin1(s.icon));
    }
    watchPlaces(folders);
    if (Config::instance()->recentEnabled())
        place(places, tr("Recent"), QStringLiteral("recent:/"), QStringLiteral("schedule"));
    for (const QVariant &v : Config::instance()->extraPlaces()) {
        const QVariantMap m = v.toMap();
        place(places, m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("path")).toString(),
              m.value(QStringLiteral("icon")).toString());
    }
    const QStringList projects = Config::instance()->projectDirs();
    for (const QString &p : projects)
        place(tr("Projects"), projects.size() == 1 ? tr("Projects") : QFileInfo(p).fileName(), p, QStringLiteral("terminal"));

    // ---- drives
    {
        Entry root;
        root.section = tr("Drives");
        root.name = tr("System");
        root.url = QUrl::fromLocalFile(QStringLiteral("/")).toString();
        root.icon = QStringLiteral("hard_drive");
        const QStorageInfo si(QStringLiteral("/"));
        if (si.bytesTotal() > 0) {
            root.usage = 1.0 - qreal(si.bytesAvailable()) / qreal(si.bytesTotal());
            root.detail = tr("%1 free of %2").arg(Format::dataSize(si.bytesAvailable()), Format::dataSize(si.bytesTotal()));
        }
        out << root;
    }
    for (const platform::Volume &v : platform::Volumes::list()) {
        const QString &mp = v.mountPoint;
        if (mp == QLatin1String("/") || mp.startsWith(QLatin1String("/boot")) || mp == home || mp == QLatin1String("/home")
            || mp.startsWith(QLatin1String("/var")) || mp.startsWith(QLatin1String("/.snapshots")))
            continue;
        Entry e;
        e.section = tr("Drives");
        e.udi = v.id;
        e.name = v.name;
        e.mounted = v.mounted;
        e.url = e.mounted ? QUrl::fromLocalFile(mp).toString() : QString();
        e.removable = v.removable;
        e.icon = e.removable ? QStringLiteral("usb") : QStringLiteral("storage");
        if (v.size >= 0)
            e.detail = Format::dataSize(v.size) + QStringLiteral(" · ") + v.fsType;
        if (e.mounted) {
            const QStorageInfo si(mp);
            if (si.bytesTotal() > 0) {
                e.usage = 1.0 - qreal(si.bytesAvailable()) / qreal(si.bytesTotal());
                e.detail = tr("%1 free of %2").arg(Format::dataSize(si.bytesAvailable()), Format::dataSize(si.bytesTotal()));
            }
        }
        out << e;
    }
    place(tr("Network"), tr("Network"), QStringLiteral("remote:/"), QStringLiteral("lan"));
    place(tr("Other"), tr("Trash"), QStringLiteral("trash:/"), QStringLiteral("delete"));

    beginResetModel();
    m_entries = out;
    endResetModel();
    Q_EMIT countChanged();
}

void PlacesModel::watchPlaces(const QStringList &folders)
{
    std::map<QString, QSet<QString>> want;
    for (const QString &f : folders) {
        const QFileInfo fi(QDir::cleanPath(f));
        want[fi.absolutePath()].insert(fi.fileName());
    }
    std::erase_if(m_watches, [&](const auto &w) { return !want.contains(w.first); });
    for (auto &[parent, names] : want) {
        Watched &w = m_watches[parent];
        w.names = std::move(names);
        if (!w.watch) // retried on each reload while the parent is missing
            w.watch = platform::watchLocalDir(parent, [this] {
                if (!m_settle.isActive())
                    m_settle.start();
            });
    }
}

void PlacesModel::checkPlaces()
{
    bool changed = false;
    for (auto &[parent, w] : m_watches) {
        if (!w.watch)
            continue;
        const platform::DirChanges c = w.watch->take();
        changed |= c.relist || c.gone || c.names.intersects(w.names);
        if (c.gone)
            w.watch.reset();
    }
    if (changed)
        reload();
}

void PlacesModel::mount(const QString &udi)
{
    platform::Volumes::mount(udi, this, [this](bool ok, const QString &error, const QString &mountPoint) {
        if (!ok) {
            Q_EMIT message(tr("Could not mount: %1").arg(error), QStringLiteral("error"));
            return;
        }
        reload();
        Q_EMIT mounted(QUrl::fromLocalFile(mountPoint).toString());
    });
}

void PlacesModel::unmount(const QString &udi)
{
    platform::Volumes::unmount(udi, this, [this](bool ok, const QString &error) {
        if (!ok)
            Q_EMIT message(tr("Could not eject: %1").arg(error), QStringLiteral("error"));
        else
            Q_EMIT message(tr("Ejected. You can now remove it."), QStringLiteral("ok"));
        reload();
    });
}
