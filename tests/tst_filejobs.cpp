// SPDX-License-Identifier: MIT
// The native file operations engine: copy, move, delete, mkdir, rename, conflicts, cancel, errors and undo.
#include "platform/FileJobRunner.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utime.h>

using namespace Qt::StringLiterals;
using platform::FileJobRunner::copy;
using platform::FileJobRunner::move;
using platform::Job;
using platform::UndoStack;

namespace {
constexpr int kTimeout = 30000;

struct Result {
    bool ok = false;
    QString error;
};

using OnConflict = std::function<void(Job *, const QUrl &src, const QUrl &dst)>;

Result run(Job *job, const OnConflict &onConflict = {})
{
    if (onConflict)
        QObject::connect(job, &Job::conflict, job, [job, onConflict](const QUrl &src, const QUrl &dst) { onConflict(job, src, dst); });
    QSignalSpy done(job, &Job::finished);
    if (!done.wait(kTimeout))
        return {false, u"timeout"_s};
    return {done.first().at(0).toBool(), done.first().at(1).toString()};
}

Result undo()
{
    Job *job = UndoStack::instance()->undo();
    return job ? run(job) : Result{false, u"nothing to undo"_s};
}

QUrl url(const QString &path)
{
    return QUrl::fromLocalFile(path);
}

void write(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("cannot write %s", qPrintable(path));
}

QByteArray read(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

void setMtime(const QString &path, qint64 secs)
{
    const utimbuf t{secs, secs};
    utime(QFile::encodeName(path).constData(), &t);
}

qint64 mtime(const QString &path)
{
    struct stat st{};
    lstat(QFile::encodeName(path).constData(), &st);
    return st.st_mtime;
}

// a/one.txt (0640, old mtime, an xattr where supported), a/sub/two.bin, a/link -> one.txt, a/ro/ (read-only, with three.txt)
void makeTree(const QString &a)
{
    QDir().mkpath(a + u"/sub"_s);
    QDir().mkpath(a + u"/ro"_s);
    write(a + u"/one.txt"_s, "one");
    write(a + u"/sub/two.bin"_s, QByteArray(300000, 'x'));
    write(a + u"/ro/three.txt"_s, "three");
    QFile::link(u"one.txt"_s, a + u"/link"_s);
    QFile::setPermissions(a + u"/one.txt"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup);
#ifdef Q_OS_MACOS
    setxattr(QFile::encodeName(a + u"/one.txt"_s).constData(), "user.fuin", "yes", 3, 0, 0); // Darwin adds a position
#else
    setxattr(QFile::encodeName(a + u"/one.txt"_s).constData(), "user.fuin", "yes", 3, 0);
#endif
    setMtime(a + u"/one.txt"_s, 1000000000);
    setMtime(a + u"/sub"_s, 1100000000);
    QFile::setPermissions(a + u"/ro"_s, QFile::ReadOwner | QFile::ExeOwner);
}

QString xattr(const QString &path)
{
    char buf[16] = {};
#ifdef Q_OS_MACOS
    const ssize_t n = getxattr(QFile::encodeName(path).constData(), "user.fuin", buf, sizeof buf, 0, 0);
#else
    const ssize_t n = getxattr(QFile::encodeName(path).constData(), "user.fuin", buf, sizeof buf);
#endif
    return n < 0 ? QString() : QString::fromLatin1(buf, n);
}

bool isRoot()
{
    return geteuid() == 0;
}
}

class TestFileJobs : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::instance()->setQuitLockEnabled(false);
    }

    void copyTreeKeepsMetadata()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(u"a"_s), out = dir.filePath(u"out"_s);
        makeTree(a);
        QDir().mkdir(out);
        const bool xattrs = !xattr(a + u"/one.txt"_s).isEmpty();

        const Result r = run(copy({url(a)}, url(out)), [](Job *, const QUrl &, const QUrl &) { QFAIL("unexpected conflict"); });
        QVERIFY2(r.ok, qPrintable(r.error));

        const QString b = out + u"/a"_s;
        QCOMPARE(read(b + u"/one.txt"_s), "one");
        QCOMPARE(read(b + u"/sub/two.bin"_s), QByteArray(300000, 'x'));
        QCOMPARE(read(b + u"/ro/three.txt"_s), "three");
        QCOMPARE(QFileInfo(b + u"/link"_s).symLinkTarget(), b + u"/one.txt"_s);
        QCOMPARE(QFile::permissions(b + u"/one.txt"_s), QFile::permissions(a + u"/one.txt"_s));
        QCOMPARE(QFile::permissions(b + u"/ro"_s), QFile::permissions(a + u"/ro"_s));
        QCOMPARE(mtime(b + u"/one.txt"_s), 1000000000);
        QCOMPARE(mtime(b + u"/sub"_s), 1100000000);
        if (xattrs)
            QCOMPARE(xattr(b + u"/one.txt"_s), u"yes"_s);

        QFile::setPermissions(a + u"/ro"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile::setPermissions(b + u"/ro"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }

    void copyIntoItsOwnFolderKeepsBoth()
    {
        QTemporaryDir dir;
        write(dir.filePath(u"report.tar.gz"_s), "r");
        QVERIFY(run(copy({url(dir.filePath(u"report.tar.gz"_s))}, url(dir.path()))).ok);
        QVERIFY(run(copy({url(dir.filePath(u"report.tar.gz"_s))}, url(dir.path()))).ok);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files, QDir::Name), (QStringList{u"report (1).tar.gz"_s, u"report (2).tar.gz"_s, u"report.tar.gz"_s}));
    }

    void folderIntoItselfFails()
    {
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath(u"a/b"_s));
        const Result r = run(copy({url(dir.filePath(u"a"_s))}, url(dir.filePath(u"a/b"_s))));
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(u"inside itself"_s), qPrintable(r.error));
        QVERIFY(!run(move({url(dir.filePath(u"a"_s))}, url(dir.filePath(u"a/b"_s)))).ok);
        QVERIFY(QFileInfo::exists(dir.filePath(u"a/b"_s)));
    }

    void conflicts_data()
    {
        QTest::addColumn<bool>("moving");
        QTest::addColumn<int>("resolution");
        QTest::addColumn<bool>("forAll");
        QTest::addColumn<QStringList>("expected"); // contents of x, y, x (1), the merged folder's old.txt and new.txt
        for (const bool moving : {false, true}) {
            const char *op = moving ? "move" : "copy";
            QTest::addRow("%s overwrite", op) << moving << int(Job::Overwrite) << false << QStringList{u"new x"_s, u"new y"_s, u"<missing>"_s, u"old"_s, u"new"_s};
            QTest::addRow("%s overwrite all", op) << moving << int(Job::Overwrite) << true << QStringList{u"new x"_s, u"new y"_s, u"<missing>"_s, u"old"_s, u"new"_s};
            QTest::addRow("%s skip", op) << moving << int(Job::Skip) << false << QStringList{u"old x"_s, u"old y"_s, u"<missing>"_s, u"old"_s, u"<missing>"_s};
            QTest::addRow("%s keep both", op) << moving << int(Job::KeepBoth) << true << QStringList{u"old x"_s, u"old y"_s, u"new x"_s, u"old"_s, u"<missing>"_s};
        }
    }

    void conflicts()
    {
        QFETCH(bool, moving);
        QFETCH(int, resolution);
        QFETCH(bool, forAll);
        QFETCH(QStringList, expected);
        QTemporaryDir dir;
        const QString src = dir.filePath(u"src"_s), dst = dir.filePath(u"dst"_s);
        QDir().mkpath(src + u"/d"_s);
        QDir().mkpath(dst + u"/d"_s);
        write(src + u"/x"_s, "new x");
        write(src + u"/y"_s, "new y");
        write(src + u"/d/new.txt"_s, "new");
        write(dst + u"/x"_s, "old x");
        write(dst + u"/y"_s, "old y");
        write(dst + u"/d/old.txt"_s, "old");

        int asked = 0;
        const QList<QUrl> items{url(src + u"/x"_s), url(src + u"/y"_s), url(src + u"/d"_s)};
        const Result r = run(moving ? move(items, url(dst)) : copy(items, url(dst)), [&](Job *job, const QUrl &from, const QUrl &to) {
            ++asked;
            QCOMPARE(to.fileName(), from.fileName());
            job->resolve(Job::Resolution(resolution), forAll);
        });
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(asked, forAll ? 1 : 3);
        QStringList got;
        for (const QString name : {u"x"_s, u"y"_s, u"x (1)"_s, u"d/old.txt"_s, u"d/new.txt"_s})
            got << QString::fromUtf8(read(dst + u'/' + name));
        QCOMPARE(got, expected);
        const bool gone = moving && resolution != Job::Skip;
        QCOMPARE(QFileInfo::exists(src + u"/x"_s), !gone);
        QCOMPARE(QFileInfo::exists(src + u"/d"_s), !gone);
    }

    void cancelLeavesNoPartialFile()
    {
        QTemporaryDir dir;
        const QString big = dir.filePath(u"big"_s), out = dir.filePath(u"out"_s);
        QFile f(big);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QVERIFY(f.resize(128 << 20));
        f.close();
        QDir().mkdir(out);

        Job *job = copy({url(big)}, url(out));
        QSignalSpy done(job, &Job::finished);
        // Paused as soon as the destination exists, without handling events (finished() is queued until then), so the
        // cancel comes in the middle of the file.
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(out + u"/big"_s) && !timer.hasExpired(kTimeout))
            ;
        job->setPaused(true);
        job->cancel();
        QVERIFY(done.wait(kTimeout));
        if (done.first().at(0).toBool())
            QSKIP("The copy finished before it could be canceled");
        QCOMPARE(done.first().at(1).toString(), QString());
        QVERIFY(!QFileInfo::exists(out + u"/big"_s));
    }

    void cancelWhileAsking()
    {
        QTemporaryDir dir;
        write(dir.filePath(u"x"_s), "x");
        QDir().mkdir(dir.filePath(u"out"_s));
        write(dir.filePath(u"out/x"_s), "old");
        const Result r = run(copy({url(dir.filePath(u"x"_s))}, url(dir.filePath(u"out"_s))), [](Job *job, const QUrl &, const QUrl &) { job->cancel(); });
        QVERIFY(!r.ok);
        QCOMPARE(r.error, QString());
        QCOMPARE(read(dir.filePath(u"out/x"_s)), "old");
    }

    void permissionErrors()
    {
        if (isRoot())
            QSKIP("root ignores file permissions");
        QTemporaryDir dir;
        const QString ro = dir.filePath(u"ro"_s), secret = dir.filePath(u"secret"_s);
        QDir().mkdir(ro);
        write(dir.filePath(u"f"_s), "f");
        write(secret, "s");
        QFile::setPermissions(ro, QFile::ReadOwner | QFile::ExeOwner);
        QFile::setPermissions(secret, {});

        Result r = run(copy({url(dir.filePath(u"f"_s))}, url(ro)));
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(u"ermission denied"_s), qPrintable(r.error));
        r = run(move({url(dir.filePath(u"f"_s))}, url(ro)));
        QVERIFY(!r.ok);
        QVERIFY(QFileInfo::exists(dir.filePath(u"f"_s)));

        QDir().mkdir(dir.filePath(u"out"_s));
        r = run(copy({url(secret)}, url(dir.filePath(u"out"_s))));
        QVERIFY(!r.ok);
        QVERIFY(!QFileInfo::exists(dir.filePath(u"out/secret"_s)));

        QFile::setPermissions(ro, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }

    void deleteTree()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(u"a"_s);
        makeTree(a);
        QFile::setPermissions(a + u"/ro"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const Result r = run(platform::FileJobRunner::del({url(a), url(dir.filePath(u"missing"_s))}));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(!QFileInfo::exists(a));
    }

    void undoEveryOperation()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(u"a"_s), out = dir.filePath(u"out"_s);
        write(a, "a");

        QVERIFY(run(platform::FileJobRunner::mkdir(url(out))).ok);
        QCOMPARE(UndoStack::instance()->kind(), UndoStack::Mkdir);
        QVERIFY(undo().ok);
        QVERIFY(!QFileInfo::exists(out));

        QVERIFY(run(platform::FileJobRunner::newFile(url(dir.filePath(u"n"_s)))).ok);
        QCOMPARE(UndoStack::instance()->kind(), UndoStack::NewFile);
        QVERIFY(!run(platform::FileJobRunner::newFile(url(dir.filePath(u"n"_s)))).ok);
        QVERIFY(undo().ok);
        QVERIFY(!QFileInfo::exists(dir.filePath(u"n"_s)));

        QDir().mkdir(out);
        QVERIFY(run(move({url(a)}, url(out))).ok);
        QCOMPARE(UndoStack::instance()->kind(), UndoStack::Move);
        QVERIFY(undo().ok);
        QCOMPARE(read(a), "a");
        QVERIFY(!QFileInfo::exists(out + u"/a"_s));

        QVERIFY(run(platform::FileJobRunner::rename(url(a), url(dir.filePath(u"b"_s)))).ok);
        QCOMPARE(UndoStack::instance()->kind(), UndoStack::Rename);
        QVERIFY(undo().ok);
        QCOMPARE(read(a), "a");
        QVERIFY(!QFileInfo::exists(dir.filePath(u"b"_s)));
    }

    void undoCopyTrashesTheCopy()
    {
        // The home volume's trash, which test mode keeps under ~/.qttest.
        const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        QDir().mkpath(data);
        QTemporaryDir dir(data + u"/fuin-filejobs-XXXXXX"_s);
        const QString name = QFileInfo(dir.path()).fileName() + u".txt"_s;
        write(dir.filePath(name), "copy me");
        QDir().mkdir(dir.filePath(u"out"_s));
        QVERIFY(run(copy({url(dir.filePath(name))}, url(dir.filePath(u"out"_s)))).ok);
        QCOMPARE(UndoStack::instance()->kind(), UndoStack::Copy);
        const Result r = undo();
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(!QFileInfo::exists(dir.filePath(u"out/"_s + name)));
        QVERIFY(QFileInfo::exists(dir.filePath(name)));
#ifdef Q_OS_MACOS
        // NSFileManager trashes into the account's ~/.Trash, which test mode does not move.
        const QString trashed = QDir::homePath() + u"/.Trash/"_s + name;
#else
        const QString trashed = data + u"/Trash/files/"_s + name;
#endif
        QCOMPARE(read(trashed), "copy me");
        QFile::remove(trashed);
        QFile::remove(data + u"/Trash/info/"_s + name + u".trashinfo"_s);
    }

    // These two run in tst_filejobs_volumes, on a 4 MiB tmpfs mounted in a user namespace.
    void crossVolumeMove()
    {
        const QString volume = qEnvironmentVariable("FUIN_TEST_SMALL_VOLUME");
        if (volume.isEmpty())
            QSKIP("Runs under tst_filejobs_volumes");
        QTemporaryDir dir;
        const QString a = dir.filePath(u"a"_s);
        makeTree(a);
        QFile::setPermissions(a + u"/ro"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const Result r = run(move({url(a)}, url(volume)));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(!QFileInfo::exists(a));
        QCOMPARE(read(volume + u"/a/sub/two.bin"_s), QByteArray(300000, 'x'));
        QCOMPARE(mtime(volume + u"/a/one.txt"_s), 1000000000);
        QCOMPARE(QFileInfo(volume + u"/a/link"_s).symLinkTarget(), volume + u"/a/one.txt"_s);
        QVERIFY(undo().ok);
        QCOMPARE(read(a + u"/one.txt"_s), "one");
        QVERIFY(!QFileInfo::exists(volume + u"/a"_s));
    }

    void diskFull()
    {
        const QString volume = qEnvironmentVariable("FUIN_TEST_SMALL_VOLUME");
        if (volume.isEmpty())
            QSKIP("Runs under tst_filejobs_volumes");
        QTemporaryDir dir;
        write(dir.filePath(u"big"_s), QByteArray(8 << 20, 'b'));
        const Result r = run(move({url(dir.filePath(u"big"_s))}, url(volume)));
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(u"No space left"_s), qPrintable(r.error));
        QVERIFY(!QFileInfo::exists(volume + u"/big"_s));
        QCOMPARE(QFileInfo(dir.filePath(u"big"_s)).size(), 8 << 20);
    }
};

QTEST_GUILESS_MAIN(TestFileJobs)
#include "tst_filejobs.moc"
