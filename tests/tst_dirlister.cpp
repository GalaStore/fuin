// SPDX-License-Identifier: MIT
// The native lister of local folders (KIO, when built in, only serves other URLs).
#include "platform/DirLister.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

using namespace Qt::StringLiterals;
using platform::DirLister;
using platform::FileEntry;

namespace {
constexpr int kTimeout = 10000;

void writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("cannot write %s", qPrintable(path));
}

void setMtime(const QString &path, qint64 secs)
{
    const utimbuf t{secs, secs};
    utime(QFile::encodeName(path).constData(), &t);
}

struct Recorder {
    explicit Recorder(DirLister &l)
    {
        QObject::connect(&l, &DirLister::itemsAdded, &l, [this](const QList<FileEntry> &items) {
            for (const FileEntry &e : items)
                added.insert(e.name, e);
        });
        QObject::connect(&l, &DirLister::itemsDeleted, &l, [this](const QList<QUrl> &urls) { deleted += urls; });
        QObject::connect(&l, &DirLister::itemsChanged, &l, [this](const QList<QPair<QUrl, FileEntry>> &items) { changed += items; });
    }
    void clear()
    {
        added.clear();
        deleted.clear();
        changed.clear();
    }

    QHash<QString, FileEntry> added;
    QList<QUrl> deleted;
    QList<QPair<QUrl, FileEntry>> changed;
};
}

class TestDirLister : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void entries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(u"file"_s), "abc");
        setMtime(dir.filePath(u"file"_s), 1600000000);
        QVERIFY(QDir(dir.path()).mkdir(u"sub"_s));
        writeFile(dir.filePath(u".hidden"_s), {});
        QVERIFY(QFile::link(dir.filePath(u"sub"_s), dir.filePath(u"toSub"_s)));
        QVERIFY(QFile::link(dir.filePath(u"missing"_s), dir.filePath(u"broken"_s)));

        DirLister l;
        Recorder r(l);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));

        QCOMPARE(QSet<QString>(r.added.keyBegin(), r.added.keyEnd()),
                 (QSet<QString>{u"file"_s, u"sub"_s, u".hidden"_s, u"toSub"_s, u"broken"_s}));
        const FileEntry file = r.added.value(u"file"_s);
        QCOMPARE(file.url, QUrl::fromLocalFile(dir.filePath(u"file"_s)));
        QCOMPARE(file.size, qint64(3));
        QCOMPARE(file.mtime, qint64(1600000000));
        QVERIFY(!file.isDir && !file.isLink && !file.isHidden);
        QVERIFY(file.mimeType.isEmpty());
        QVERIFY(r.added.value(u"sub"_s).isDir);
        QVERIFY(r.added.value(u".hidden"_s).isHidden);
        QVERIFY(r.added.value(u"toSub"_s).isDir && r.added.value(u"toSub"_s).isLink);
        QVERIFY(!r.added.value(u"broken"_s).isDir && r.added.value(u"broken"_s).isLink);
    }

    void updateReportsTheDifference()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &n : {u"keep"_s, u"gone"_s, u"grows"_s})
            writeFile(dir.filePath(n), "x");
        DirLister l;
        Recorder r(l);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));
        QCOMPARE(r.added.size(), 3);

        r.clear();
        QVERIFY(QFile::remove(dir.filePath(u"gone"_s)));
        writeFile(dir.filePath(u"grows"_s), "xyz");
        writeFile(dir.filePath(u"new"_s), {});
        l.update(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));
        QCOMPARE(r.added.keys(), QStringList{u"new"_s});
        QCOMPARE(r.deleted, QList<QUrl>{QUrl::fromLocalFile(dir.filePath(u"gone"_s))});
        QCOMPARE(r.changed.size(), 1);
        QCOMPARE(r.changed.first().first, QUrl::fromLocalFile(dir.filePath(u"grows"_s)));
        QCOMPARE(r.changed.first().second.size, qint64(3));

        r.clear();
        l.update(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));
        QVERIFY(r.added.isEmpty() && r.deleted.isEmpty() && r.changed.isEmpty());
    }

    void openCancelsTheRunningListing()
    {
        QTemporaryDir big, small;
        QVERIFY(big.isValid() && small.isValid());
        for (int i = 0; i < 5000; ++i)
            writeFile(big.filePath(u"b"_s + QString::number(i)), {});
        writeFile(small.filePath(u"s"_s), {});
        DirLister l;
        Recorder r(l);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(big.path()));
        l.open(QUrl::fromLocalFile(small.path()));
        QVERIFY(done.wait(kTimeout));
        QTest::qWait(100); // room for a stray batch of the first listing
        QCOMPARE(done.size(), 1);
        QCOMPARE(r.added.keys(), QStringList{u"s"_s});
    }

    void errors()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DirLister l;
        QSignalSpy failed(&l, &DirLister::failed);
        l.open(QUrl::fromLocalFile(dir.filePath(u"missing"_s)));
        QVERIFY(failed.wait(kTimeout));

        if (geteuid() == 0)
            QSKIP("root reads any folder");
        const QString locked = dir.filePath(u"locked"_s);
        QVERIFY(QDir(dir.path()).mkdir(u"locked"_s));
        QVERIFY(::chmod(QFile::encodeName(locked).constData(), 0) == 0);
        l.open(QUrl::fromLocalFile(locked));
        QVERIFY(failed.wait(kTimeout));
        QVERIFY(failed.last().first().toString().startsWith(locked));
        ::chmod(QFile::encodeName(locked).constData(), 0700);
    }
};

QTEST_GUILESS_MAIN(TestDirLister)
#include "tst_dirlister.moc"
