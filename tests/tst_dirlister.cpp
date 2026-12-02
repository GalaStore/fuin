// SPDX-License-Identifier: MIT
// The native lister of local folders (KIO, when built in, only serves other URLs).
#include "platform/DirLister.h"

#include <QDir>
#include <QElapsedTimer>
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

void append(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::Append) || f.write(data) != data.size())
        qFatal("cannot append to %s", qPrintable(path));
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

    bool idle() const { return added.isEmpty() && deleted.isEmpty() && changed.isEmpty(); }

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

    void watchesChanges()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &n : {u"keep"_s, u"gone 100%#1"_s, u"grows"_s, u"old"_s})
            writeFile(dir.filePath(n), "x");
        DirLister l;
        Recorder r(l);
        QSignalSpy started(&l, &DirLister::started);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));

        r.clear();
        started.clear();
        writeFile(dir.filePath(u"new"_s), {});
        QVERIFY(QFile::remove(dir.filePath(u"gone 100%#1"_s)));
        append(dir.filePath(u"grows"_s), "yz");
        QVERIFY(QFile::rename(dir.filePath(u"old"_s), dir.filePath(u"renamed"_s)));
        QTRY_VERIFY_WITH_TIMEOUT(r.changed.size() == 2 && !r.added.isEmpty() && !r.deleted.isEmpty(), kTimeout);
        QCOMPARE(r.added.keys(), QStringList{u"new"_s});
        QCOMPARE(r.deleted, QList<QUrl>{QUrl::fromLocalFile(dir.filePath(u"gone 100%#1"_s))});
        QHash<QUrl, FileEntry> changed(r.changed.cbegin(), r.changed.cend());
        QCOMPARE(changed.value(QUrl::fromLocalFile(dir.filePath(u"grows"_s))).size, qint64(3));
        QCOMPARE(changed.value(QUrl::fromLocalFile(dir.filePath(u"old"_s))).name, u"renamed"_s);
        QCOMPARE(started.size(), 0); // applied, not relisted

        // What was applied is what update() diffs against.
        r.clear();
        l.update(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));
        QVERIFY(r.idle());
    }

    void busyFileIsCoalesced()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(u"log"_s), {});
        DirLister l;
        Recorder r(l);
        QSignalSpy started(&l, &DirLister::started);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));

        started.clear();
        QSignalSpy changed(&l, &DirLister::itemsChanged);
        QElapsedTimer t;
        t.start();
        while (!t.hasExpired(1000)) {
            for (int i = 0; i < 100; ++i)
                append(dir.filePath(u"log"_s), "line\n");
            QTest::qWait(2);
        }
        QTRY_COMPARE_WITH_TIMEOUT(r.changed.last().second.size, QFileInfo(dir.filePath(u"log"_s)).size(), kTimeout);
        QVERIFY2(changed.size() <= 15, qPrintable(QString::number(changed.size())));
        QCOMPARE(started.size(), 0);
    }

    void overflowRelists()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(u"a"_s), {});
        writeFile(dir.filePath(u"b"_s), {});
        DirLister l;
        Recorder r(l);
        QSignalSpy done(&l, &DirLister::completed);
        l.open(QUrl::fromLocalFile(dir.path()));
        QVERIFY(done.wait(kTimeout));

        r.clear();
        writeFile(dir.filePath(u"c"_s), {});
        // Alternating writes do not merge in the kernel queue, and the event loop is blocked: it overflows.
        QFile a(dir.filePath(u"a"_s)), b(dir.filePath(u"b"_s));
        QVERIFY(a.open(QIODevice::Append | QIODevice::Unbuffered) && b.open(QIODevice::Append | QIODevice::Unbuffered));
        for (int i = 0; i < 20000; ++i)
            (i % 2 ? a : b).write("x");
        QVERIFY(done.wait(kTimeout));
        QCOMPARE(r.added.keys(), QStringList{u"c"_s});
        QCOMPARE(r.changed.size(), 2);
    }

    void watchedFolderGoes_data()
    {
        QTest::addColumn<bool>("moved");
        QTest::newRow("deleted") << false;
        QTest::newRow("moved") << true;
    }

    void watchedFolderGoes()
    {
        QFETCH(bool, moved);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sub = dir.filePath(u"sub"_s);
        QVERIFY(QDir(dir.path()).mkdir(u"sub"_s));
        writeFile(sub + u"/f"_s, {});
        DirLister l;
        Recorder r(l);
        QSignalSpy done(&l, &DirLister::completed);
        QSignalSpy failed(&l, &DirLister::failed);
        l.open(QUrl::fromLocalFile(sub));
        QVERIFY(done.wait(kTimeout));

        if (moved)
            QVERIFY(QDir(dir.path()).rename(u"sub"_s, u"elsewhere"_s));
        else
            QVERIFY(QDir(sub).removeRecursively());
        QVERIFY(failed.wait(kTimeout));
        QCOMPARE(r.deleted, QList<QUrl>{QUrl::fromLocalFile(sub + u"/f"_s)});

        // A new folder at the same path is watched again.
        QVERIFY(QDir(dir.path()).mkdir(u"sub"_s));
        l.update(QUrl::fromLocalFile(sub));
        QVERIFY(done.wait(kTimeout));
        r.clear();
        writeFile(sub + u"/g"_s, {});
        QTRY_COMPARE_WITH_TIMEOUT(r.added.keys(), QStringList{u"g"_s}, kTimeout);
    }

    void outOfWatches()
    {
        QFile limit(u"/proc/sys/user/max_inotify_watches"_s);
        if (!limit.open(QIODevice::ReadOnly) || limit.readAll().trimmed() != "2")
            QSKIP("Runs as tst_dirlister_watchlimit, which allows one inotify instance and two watches");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &n : {u"a"_s, u"b"_s, u"c"_s})
            QVERIFY(QDir(dir.path()).mkdir(n));
        const auto open = [&](DirLister &l, const QString &name) {
            QSignalSpy done(&l, &DirLister::completed);
            l.open(QUrl::fromLocalFile(dir.filePath(name)));
            return done.wait(kTimeout);
        };
        auto a = std::make_unique<DirLister>();
        DirLister b, c;
        Recorder ra(*a), rb(b), rc(c);
        QVERIFY(open(*a, u"a"_s) && open(b, u"b"_s) && open(c, u"c"_s));

        // a and b share the one instance; c gets no watch and changes only when refreshed.
        writeFile(dir.filePath(u"a/x"_s), {});
        writeFile(dir.filePath(u"b/x"_s), {});
        writeFile(dir.filePath(u"c/x"_s), {});
        QTRY_VERIFY_WITH_TIMEOUT(ra.added.contains(u"x"_s) && rb.added.contains(u"x"_s), kTimeout);
        QTest::qWait(300);
        QVERIFY(rc.idle());
        QSignalSpy done(&c, &DirLister::completed);
        c.update(QUrl::fromLocalFile(dir.filePath(u"c"_s)));
        QVERIFY(done.wait(kTimeout));
        QCOMPARE(rc.added.keys(), QStringList{u"x"_s});

        // A freed watch is taken on the next refresh.
        a.reset();
        c.update(QUrl::fromLocalFile(dir.filePath(u"c"_s)));
        QVERIFY(done.wait(kTimeout));
        writeFile(dir.filePath(u"c/y"_s), {});
        QTRY_VERIFY_WITH_TIMEOUT(rc.added.contains(u"y"_s), kTimeout);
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
