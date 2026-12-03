// SPDX-License-Identifier: MIT
#include "Recents.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <atomic>

namespace platform::Recents {

namespace {

struct Entry {
    qint64 msecs;
    QString path;
};

QMutex mutex; // guards the file
std::atomic_bool enabled = true;
std::atomic<bool (*)(const QString &)> excludedName = nullptr;

bool excluded(const QString &path)
{
    const auto f = excludedName.load();
    return f && f(QFileInfo(path).fileName());
}

QList<Entry> read()
{
    QFile f(file());
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QList<Entry> out;
    for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array()) {
        const QJsonObject o = v.toObject();
        const QString path = o.value(QLatin1String("path")).toString();
        if (!path.isEmpty())
            out.append({qint64(o.value(QLatin1String("time")).toDouble()), path});
    }
    return out;
}

void write(const QList<Entry> &entries)
{
    QJsonArray a;
    for (const Entry &e : entries)
        a.append(QJsonObject{{QLatin1String("path"), e.path}, {QLatin1String("time"), double(e.msecs)}});
    QDir().mkpath(QFileInfo(file()).path());
    QSaveFile f(file());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(a).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

}

void setEnabled(bool on)
{
    enabled = on;
}

void setExcluded(bool (*isExcluded)(const QString &fileName))
{
    excludedName = isExcluded;
}

void add(const QString &path)
{
    if (!enabled || path.isEmpty() || excluded(path))
        return;
    const QString clean = QDir::cleanPath(path);
    QMutexLocker lock(&mutex);
    QList<Entry> entries = read();
    entries.removeIf([&](const Entry &e) { return e.path == clean; });
    entries.prepend({QDateTime::currentMSecsSinceEpoch(), clean});
    write(entries.mid(0, limit));
}

void clear()
{
    QMutexLocker lock(&mutex);
    QFile::remove(file());
}

QStringList list()
{
    if (!enabled)
        return {};
    QList<Entry> all;
    {
        QMutexLocker lock(&mutex);
        all = read();
    }
    osRecents([&](const QString &path, qint64 msecs) { all.append({msecs, QDir::cleanPath(path)}); });
    std::stable_sort(all.begin(), all.end(), [](const Entry &a, const Entry &b) { return a.msecs > b.msecs; });
    QStringList out;
    QSet<QString> seen;
    for (const Entry &e : std::as_const(all)) {
        if (out.size() == limit)
            break;
        if (!seen.contains(e.path) && !excluded(e.path)) {
            seen.insert(e.path);
            out.append(e.path);
        }
    }
    return out;
}

QString file()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/fuin/recent.json");
}

}
