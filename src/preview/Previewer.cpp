// SPDX-License-Identifier: MIT
#include "Previewer.h"
#include "Inspector.h"
#include "../platform/RemoteFs.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPointer>
#include <QTemporaryDir>
#include <QUrl>
#include <QtConcurrent>

namespace {

constexpr qint64 kMaxDownload = 32 * 1024 * 1024;

QVariantMap failure(const QString &msg)
{
    return {{QStringLiteral("kind"), QStringLiteral("error")}, {QStringLiteral("msg"), msg}};
}

Inspector::Options previewOptions()
{
    Inspector::Options o;
    o.parquetRows = false;
    return o;
}

// A remote file is inspected from a local copy, kept until the app quits as localUrl; a folder is only counted.
QVariantMap inspectRemote(const QUrl &url)
{
    QString error;
    const auto fs = platform::RemoteFs::get(url, error);
    if (!fs)
        return failure(error);
    const QString path = url.path(QUrl::FullyDecoded);
    platform::RemoteFs::Stat st;
    if (const std::error_code ec = fs->lstat(path, st))
        return failure(QString::fromLocal8Bit(ec.message()));
    if (std::filesystem::is_directory(st.status)) {
        int dirs = 0, files = 0;
        double bytes = 0;
        const std::atomic_bool never = false;
        fs->list(path, never, [&](platform::FileEntry &&e) {
            if (e.isDir)
                ++dirs;
            else
                ++files, bytes += double(e.size);
        });
        return {{QStringLiteral("kind"), QStringLiteral("folder")}, {QStringLiteral("dirs"), dirs}, {QStringLiteral("files"), files},
                {QStringLiteral("bytes"), bytes}};
    }
    if (st.size > kMaxDownload)
        return failure(Previewer::tr("Larger than %1 MiB: not downloaded for a preview").arg(kMaxDownload >> 20));
    static const QTemporaryDir cache;
    const QByteArray key = url.toEncoded() + ' ' + QByteArray::number(st.mtime) + ' ' + QByteArray::number(st.size);
    const QString dir = cache.filePath(QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex()));
    const QString copy = dir + u'/' + url.fileName(QUrl::FullyDecoded);
    if (!QFile::exists(copy)) {
        const QString part = dir + QStringLiteral("/.part");
        QDir().mkpath(dir);
        QFile::remove(part);
        if (const std::error_code ec = platform::download(*fs, path, part, [](qint64) { return true; })) {
            QFile::remove(part);
            return failure(QString::fromLocal8Bit(ec.message()));
        }
        QFile::rename(part, copy);
    }
    QVariantMap r = Inspector::inspect(copy, previewOptions());
    r.insert(QStringLiteral("localUrl"), QUrl::fromLocalFile(copy).toString());
    return r;
}

}

Previewer::Previewer(QObject *parent)
    : QObject(parent)
{
}

void Previewer::setSource(const QString &s)
{
    if (s == m_source)
        return;
    m_source = s;
    Q_EMIT sourceChanged();
    reload();
}

void Previewer::reload()
{
    ++m_generation;
    m_result.clear();
    Q_EMIT resultChanged();
    QString path = m_source;
    const QUrl u(m_source);
    const bool remote = platform::RemoteFs::handles(u);
    if (u.isLocalFile())
        path = u.toLocalFile();
    if (!remote && (path.isEmpty() || !QFileInfo(path).isAbsolute())) { // other remote URLs: no inspection
        if (m_busy) {
            m_busy = false;
            Q_EMIT busyChanged();
        }
        return;
    }
    run(QtConcurrent::run([path, u, remote] { return remote ? inspectRemote(u) : Inspector::inspect(path, previewOptions()); }), false);
}

void Previewer::loadRows()
{
    if (m_busy || m_result.value(QStringLiteral("format")).toString() != QLatin1String("parquet") || m_result.contains(QStringLiteral("rows"))
        || m_result.contains(QStringLiteral("rowsNote")))
        return;
    QString path = m_source;
    if (const QUrl u(m_result.value(QStringLiteral("localUrl"), m_source).toString()); u.isLocalFile())
        path = u.toLocalFile();
    run(QtConcurrent::run([path] { return Inspector::parquetRows(path, {}); }), true);
}

void Previewer::run(const QFuture<QVariantMap> &future, bool merge)
{
    m_busy = true;
    Q_EMIT busyChanged();
    auto *w = new QFutureWatcher<QVariantMap>(this);
    connect(w, &QFutureWatcher<QVariantMap>::finished, this, [this, w, merge, gen = m_generation] {
        w->deleteLater();
        if (gen != m_generation)
            return;
        if (merge)
            m_result.insert(w->result());
        else
            m_result = w->result();
        m_busy = false;
        Q_EMIT resultChanged();
        Q_EMIT busyChanged();
    });
    w->setFuture(future);
}

QString Previewer::duckdbSql(const QString &path) const
{
    QString p = path;
    const QUrl u(path);
    if (u.isLocalFile())
        p = u.toLocalFile();
    p.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString lower = p.toLower();
    QString fn = QStringLiteral("read_csv_auto");
    if (lower.endsWith(QLatin1String(".parquet")))
        fn = QStringLiteral("read_parquet");
    else if (lower.endsWith(QLatin1String(".json")) || lower.endsWith(QLatin1String(".jsonl")) || lower.endsWith(QLatin1String(".ndjson")))
        fn = QStringLiteral("read_json_auto");
    return QStringLiteral("SELECT * FROM %1('%2') LIMIT 100;").arg(fn, p);
}
