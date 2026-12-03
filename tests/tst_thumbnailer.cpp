// SPDX-License-Identifier: MIT
// Native thumbnails on Linux (freedesktop.org thumbnail managing standard). HOME and every XDG folder point to a
// temporary folder, so the user's ~/.cache/thumbnails is never read or written and only a fake thumbnailer runs.
#include "platform/Thumbnailer.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;

class TestThumbnailer : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;

    QString path(const QString &rel) const { return m_tmp.filePath(rel); }
    QString cache(const QString &rel) const { return path(u"cache/thumbnails/"_s + rel); }

    static QString md5(const QString &file)
    {
        const QByteArray uri = QUrl::fromLocalFile(file).toEncoded();
        return QString::fromLatin1(QCryptographicHash::hash(uri, QCryptographicHash::Md5).toHex()) + u".png"_s;
    }

    static void image(const QString &file, QSize size, QColor color)
    {
        QImage img(size, QImage::Format_RGB32);
        img.fill(color);
        QDir().mkpath(QFileInfo(file).path());
        QVERIFY(img.save(file));
    }

    static QImage thumb(const QString &file, QSize size = {128, 128})
    {
        return platform::Thumbnailer::request(QUrl::fromLocalFile(file), size).result();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_tmp.isValid());
        // Only the system's MIME database stays visible, not its thumbnailers.
        const QString mime = QStandardPaths::locate(QStandardPaths::GenericDataLocation, u"mime"_s, QStandardPaths::LocateDirectory);
        QVERIFY(QDir().mkpath(path(u"datadirs"_s)));
        QVERIFY(QFile::link(mime, path(u"datadirs/mime"_s)));
        qputenv("HOME", path(u"home"_s).toUtf8());
        qputenv("XDG_CACHE_HOME", path(u"cache"_s).toUtf8());
        qputenv("XDG_CONFIG_HOME", path(u"config"_s).toUtf8());
        qputenv("XDG_DATA_HOME", path(u"data"_s).toUtf8());
        qputenv("XDG_DATA_DIRS", path(u"datadirs"_s).toUtf8());
        // A thumbnailer for videos that copies a blue image and logs its input and size.
        image(path(u"blue.png"_s), {300, 200}, Qt::blue);
        QDir().mkpath(path(u"data/thumbnailers"_s));
        QDir().mkpath(path(u"pics"_s));
        QFile script(path(u"thumbnailer.sh"_s));
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("cp '" + path(u"blue.png"_s).toUtf8() + "' \"$2\" && echo \"$1 $3\" > '" + path(u"log"_s).toUtf8() + "'\n");
        script.close();
        QFile entry(path(u"data/thumbnailers/fake.thumbnailer"_s));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Thumbnailer Entry]\nTryExec=sh\nExec=sh " + script.fileName().toUtf8() + " %i %o %s\nMimeType=video/mp4;\n");
    }

    void imageIsCachedPerSpec()
    {
        const QString file = path(u"pics/wide photo.png"_s);
        image(file, {1000, 500}, Qt::red);
        const QImage img = thumb(file);
        QCOMPARE(img.size(), QSize(128, 64));
        QCOMPARE(img.pixelColor(10, 10), QColor(Qt::red));

        const QImage cached(cache(u"normal/"_s + md5(file)));
        QCOMPARE(cached.text(u"Thumb::URI"_s), QString::fromLatin1(QUrl::fromLocalFile(file).toEncoded()));
        QVERIFY(cached.text(u"Thumb::URI"_s).contains(u"wide%20photo.png"_s));
        QCOMPARE(cached.text(u"Thumb::MTime"_s).toLongLong(), QFileInfo(file).lastModified().toSecsSinceEpoch());
        QCOMPARE(cached.size(), QSize(128, 64));
        const auto mode = [](const QString &f) { return QFile::permissions(f) & QFile::Permissions::fromInt(0x7077); };
        QCOMPARE(mode(cache(u"normal/"_s + md5(file))), QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(mode(cache(u"normal"_s)), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QCOMPARE(thumb(file, {256, 256}).size(), QSize(256, 128));
        QVERIFY(QFile::exists(cache(u"large/"_s + md5(file))));
        QCOMPARE(thumb(file, {64, 64}).size(), QSize(64, 32)); // from normal, scaled down
    }

    void cacheIsReusedUntilTheFileChanges()
    {
        const QString file = path(u"pics/reuse.png"_s);
        image(file, {400, 400}, Qt::red);
        QCOMPARE(thumb(file).pixelColor(0, 0), QColor(Qt::red));

        // Another file manager's (or an earlier run's) thumbnail is used as it is.
        QImage green(128, 128, QImage::Format_RGB32);
        green.fill(Qt::green);
        green.setText(u"Thumb::URI"_s, QString::fromLatin1(QUrl::fromLocalFile(file).toEncoded()));
        green.setText(u"Thumb::MTime"_s, QString::number(QFileInfo(file).lastModified().toSecsSinceEpoch()));
        QVERIFY(green.save(cache(u"normal/"_s + md5(file))));
        QCOMPARE(thumb(file).pixelColor(0, 0), QColor(Qt::green));

        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QFileInfo(file).lastModified().addSecs(100), QFileDevice::FileModificationTime));
        f.close();
        QCOMPARE(thumb(file).pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(QImage(cache(u"normal/"_s + md5(file))).text(u"Thumb::MTime"_s).toLongLong(),
                 QFileInfo(file).lastModified().toSecsSinceEpoch());
    }

    void failureIsRecorded()
    {
        const QString file = path(u"pics/broken.png"_s);
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not a png");
        f.close();
        QVERIFY(thumb(file).isNull());
        const QString mark = cache(u"fail/fuin-" FUIN_VERSION "/"_s + md5(file));
        QVERIFY(QFile::exists(mark));
        QCOMPARE(QImage(mark).text(u"Thumb::URI"_s), QString::fromLatin1(QUrl::fromLocalFile(file).toEncoded()));

        // A file nothing can thumbnail records nothing.
        const QString text = path(u"pics/notes.mp3"_s);
        QVERIFY(QFile(text).open(QIODevice::WriteOnly));
        QVERIFY(thumb(text).isNull());
        QVERIFY(!QFile::exists(cache(u"fail/fuin-" FUIN_VERSION "/"_s + md5(text))));

        // Fixed: tried again since the modification time differs.
        image(file, {50, 50}, Qt::red);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QFileInfo(file).lastModified().addSecs(100), QFileDevice::FileModificationTime));
        f.close();
        QCOMPARE(thumb(file).size(), QSize(50, 50));
    }

    void thumbnailerRunsForOtherFormats()
    {
        const QString file = path(u"pics/clip.mp4"_s);
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not really a video");
        f.close();
        const QImage img = thumb(file, {200, 200});
        QCOMPARE(img.width(), 200);
        QCOMPARE(img.pixelColor(10, 10), QColor(Qt::blue));
        QFile log(path(u"log"_s));
        QVERIFY(log.open(QIODevice::ReadOnly));
        QCOMPARE(log.readAll().trimmed(), file.toUtf8() + " 256");
        QVERIFY(QFile::exists(cache(u"large/"_s + md5(file))));
    }

    void cacheFilesAreNotThumbnailed()
    {
        const QString file = cache(u"normal/own.png"_s);
        image(file, {300, 300}, Qt::red);
        QCOMPARE(thumb(file).size(), QSize(128, 128));
        QVERIFY(!QFile::exists(cache(u"normal/"_s + md5(file))));
    }

    void missingFileHasNone()
    {
        QVERIFY(thumb(path(u"pics/gone.png"_s)).isNull());
        QVERIFY(platform::Thumbnailer::request(QUrl(u"https://example.com/a.png"_s), {128, 128}).result().isNull());
    }
};

QTEST_GUILESS_MAIN(TestThumbnailer)
#include "tst_thumbnailer.moc"
