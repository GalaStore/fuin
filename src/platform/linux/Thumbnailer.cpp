// SPDX-License-Identifier: MIT
// The freedesktop.org thumbnail managing standard: thumbnails are PNGs named after the MD5 of the file's URI in
// $XDG_CACHE_HOME/thumbnails/{normal,large,x-large,xx-large} (128 to 1024 pixels), valid while their Thumb::URI and
// Thumb::MTime match the file, and shared with other file managers; files that could not be thumbnailed are recorded
// under fail/fuin-<version>. Formats Qt cannot read go to the thumbnailers in $XDG_DATA_DIRS/thumbnailers
// (ffmpegthumbnailer, evince-thumbnailer…), as GNOME and Xfce do.
#include "../ThumbnailerBackend.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMimeDatabase>
#include <QMutex>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace platform::Thumbnailer {
namespace {

constexpr auto kPrivate = QFile::ReadOwner | QFile::WriteOwner;
constexpr int kTimeoutMs = 10000;

struct Flavor {
    int size;
    const char *dir;
};
constexpr Flavor kFlavors[] = {{128, "normal"}, {256, "large"}, {512, "x-large"}, {1024, "xx-large"}};

QStringList thumbnailerDirs()
{
    QStringList out;
    for (const QString &d : QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation))
        out << d + QStringLiteral("/thumbnailers");
    return out;
}

QList<qint64> stamps(const QStringList &dirs)
{
    QList<qint64> out;
    for (const QString &d : dirs) {
        const QFileInfo fi(d);
        out << (fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1);
    }
    return out;
}

// MIME type -> Exec line of the first .thumbnailer that claims it and whose TryExec is installed.
QHash<QString, QString> readThumbnailers(const QStringList &dirs)
{
    QHash<QString, QString> out;
    for (const QString &dir : dirs) {
        for (const QFileInfo &fi : QDir(dir).entryInfoList({QStringLiteral("*.thumbnailer")}, QDir::Files, QDir::Name)) {
            QFile f(fi.filePath());
            if (!f.open(QIODevice::ReadOnly))
                continue;
            QHash<QString, QString> keys;
            bool in = false;
            while (!f.atEnd()) {
                const QString line = QString::fromUtf8(f.readLine()).trimmed();
                if (line.startsWith(u'['))
                    in = line == QLatin1String("[Thumbnailer Entry]");
                else if (const qsizetype eq = line.indexOf(u'='); in && eq > 0 && !line.startsWith(u'#'))
                    keys.insert(line.left(eq).trimmed(), line.mid(eq + 1).trimmed());
            }
            const QString exec = keys.value(QStringLiteral("Exec"));
            const QString tryExec = keys.value(QStringLiteral("TryExec"));
            if (exec.isEmpty() || (!tryExec.isEmpty() && QStandardPaths::findExecutable(tryExec).isEmpty()))
                continue;
            for (const QString &mime : keys.value(QStringLiteral("MimeType")).split(u';', Qt::SkipEmptyParts))
                if (!out.contains(mime))
                    out.insert(mime, exec);
        }
    }
    return out;
}

// Read again when a thumbnailers folder changes, checked at most once a second.
QString thumbnailerFor(const QMimeType &mime)
{
    static QMutex mutex;
    static QStringList dirs;
    static QList<qint64> seen;
    static QHash<QString, QString> map;
    static QElapsedTimer checked;
    QMutexLocker lock(&mutex);
    if (!checked.isValid() || checked.hasExpired(1000)) {
        checked.start();
        const QStringList now = thumbnailerDirs();
        if (const QList<qint64> s = stamps(now); now != dirs || s != seen) {
            dirs = now;
            seen = s;
            map = readThumbnailers(dirs);
        }
    }
    for (const QString &name : QStringList{mime.name()} + mime.aliases())
        if (const auto it = map.constFind(name); it != map.cend())
            return *it;
    return {};
}

// %i, %u, %o and %s in each argument of exec; a missing or failing program, or one running too long, gives null.
QImage runThumbnailer(const QString &exec, const QString &path, int size)
{
    QTemporaryDir tmp;
    QStringList args = QProcess::splitCommand(exec);
    if (!tmp.isValid() || args.isEmpty())
        return {};
    const QString out = tmp.filePath(QStringLiteral("thumbnail.png"));
    for (QString &a : args) {
        QString r;
        for (qsizetype i = 0; i < a.size(); ++i) {
            if (a.at(i) != u'%' || i + 1 == a.size()) {
                r += a.at(i);
                continue;
            }
            switch (a.at(++i).unicode()) {
            case 'i': r += path; break;
            case 'u': r += QString::fromLatin1(QUrl::fromLocalFile(path).toEncoded()); break;
            case 'o': r += out; break;
            case 's': r += QString::number(size); break;
            case '%': r += u'%'; break;
            }
        }
        a = r;
    }
    QProcess p;
    p.setProgram(args.takeFirst());
    p.setArguments(args);
    p.setStandardInputFile(QProcess::nullDevice());
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start();
    if (!p.waitForFinished(kTimeoutMs)) {
        p.kill();
        p.waitForFinished();
        return {};
    }
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0 ? readImage(out, QSize(size, size)) : QImage();
}

// QImageReader::text() splits keys at ':', so the keys are read from the decoded image (a small PNG).
bool matches(const QImage &img, const QString &uri, qint64 mtime)
{
    return img.text(QStringLiteral("Thumb::URI")) == uri && img.text(QStringLiteral("Thumb::MTime")).toLongLong() == mtime;
}

// Atomically, with the folders 0700 and the file 0600 as the spec asks.
void store(const QString &root, const QString &rel, QImage img, const QString &uri, qint64 mtime)
{
    QDir().mkpath(QFileInfo(root).path());
    QString dir = root;
    QDir().mkdir(dir, kPrivate | QFile::ExeOwner);
    for (const QString &part : QFileInfo(rel).path().split(u'/'))
        QDir().mkdir(dir += u'/' + part, kPrivate | QFile::ExeOwner);
    img.setText(QStringLiteral("Thumb::URI"), uri);
    img.setText(QStringLiteral("Thumb::MTime"), QString::number(mtime));
    QSaveFile f(root + u'/' + rel);
    if (f.open(QIODevice::WriteOnly) && f.setPermissions(kPrivate) && img.save(&f, "PNG"))
        f.commit();
}

}

QImage generate(const QUrl &url, qint64 mtime, const std::function<QString()> &localFile, const QSize &size)
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/thumbnails");
    const QString uri = QString::fromLatin1(url.toEncoded(QUrl::RemovePassword));
    const QString name = QString::fromLatin1(QCryptographicHash::hash(uri.toLatin1(), QCryptographicHash::Md5).toHex()) + QStringLiteral(".png");
    const QString fail = QStringLiteral("fail/fuin-" FUIN_VERSION "/") + name;

    const int want = qMax(size.width(), size.height());
    const Flavor *flavor = std::begin(kFlavors);
    while (flavor + 1 != std::end(kFlavors) && flavor->size < want)
        ++flavor;
    // A bigger flavor another program made serves as well.
    for (const Flavor *f = flavor; f != std::end(kFlavors); ++f)
        if (const QImage img(root + u'/' + QLatin1String(f->dir) + u'/' + name, "png"); matches(img, uri, mtime))
            return img;
    if (matches(QImage(root + u'/' + fail, "png"), uri, mtime))
        return {};

    const QString path = localFile();
    if (path.isEmpty())
        return {};
    const QSize box(flavor->size, flavor->size);
    QImage img = readImage(path, box);
    bool canTry = !img.isNull();
    if (img.isNull()) {
        const QMimeType mime = QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchExtension); // as the view decides
        canTry = QImageReader::supportedMimeTypes().contains(mime.name().toLatin1());
        if (const QString exec = thumbnailerFor(mime); !exec.isEmpty()) {
            canTry = true;
            img = runThumbnailer(exec, path, flavor->size);
        }
    }
    // Nothing is stored for the cache's own files, nor a failure when nothing could have made a thumbnail.
    if (!canTry || path.startsWith(root + u'/'))
        return img;
    if (img.isNull()) {
        QImage mark(1, 1, QImage::Format_ARGB32);
        mark.fill(Qt::transparent);
        store(root, fail, mark, uri, mtime);
    } else {
        store(root, QLatin1String(flavor->dir) + u'/' + name, img, uri, mtime);
    }
    return img;
}

}
