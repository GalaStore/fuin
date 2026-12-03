// SPDX-License-Identifier: MIT
#include "fs/FolderModel.h"
#include "platform/FileJobRunner.h"
#include "platform/Recents.h"

#include <QAbstractItemModelTester>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <numeric>
#include <random>

using namespace Qt::StringLiterals;

namespace {
constexpr int kTimeout = 10000;

class Model : public FolderModel
{
public:
    Model()
    {
        setShowHidden(false);
        setSortField(u"name"_s);
        setSortReversed(false);
    }

    bool list(const QString &dir)
    {
        return waitListed([&] { navigate(dir); });
    }

    bool relist()
    {
        return waitListed([&] { refresh(); });
    }

    template<typename Start>
    bool waitListed(Start start)
    {
        bool done = false;
        const auto c = connect(this, &FolderModel::loadingChanged, this, [&] { done |= !loading(); });
        start();
        const bool ok = QTest::qWaitFor([&] { return done; }, kTimeout);
        disconnect(c);
        return ok;
    }

    QStringList names() const
    {
        QStringList out;
        for (int i = 0; i < rowCount(); ++i)
            out << itemAt(i).name;
        return out;
    }

    QString currentName() const { return itemAt(currentIndex()).name; }

    QSet<QString> selectedNames() const
    {
        QSet<QString> out;
        for (const QString &p : selectedPaths())
            out << QFileInfo(p).fileName();
        return out;
    }

    void select(const QStringList &names, const QString &current)
    {
        QList<int> rows;
        for (const QString &n : names)
            rows << indexOfUrl(path(n));
        setSelection(rows, false);
        setCurrentIndex(indexOfUrl(path(current)));
    }

    QString path(const QString &name) const { return localPath() + u'/' + name; }

    QAbstractItemModelTester tester{this, QAbstractItemModelTester::FailureReportingMode::Fatal};
};

void createFile(const QString &path)
{
    if (!QFile(path).open(QIODevice::WriteOnly))
        qFatal("cannot create %s", qPrintable(path));
}

QString entryName(int i)
{
    return (i % 5 == 0 ? (i % 2 ? u"Dir"_s : u"dir"_s) : (i % 2 ? u"File"_s : u"file"_s)) + QString::number(i);
}

// Returns the visible names in the model's order: folders first, then numeric case-insensitive names.
QStringList populate(const QString &dir, int n, bool shuffled)
{
    QList<int> order(n);
    std::iota(order.begin(), order.end(), 0);
    if (shuffled)
        std::shuffle(order.begin(), order.end(), std::mt19937(42));
    for (int i : std::as_const(order)) {
        if (i % 5 == 0) {
            QDir(dir).mkdir(entryName(i));
        } else {
            createFile(dir + u'/' + entryName(i));
            if (i % 7 == 0)
                createFile(dir + u"/.hidden"_s + QString::number(i));
        }
    }
    QStringList dirs, files;
    for (int i = 0; i < n; ++i)
        (i % 5 == 0 ? dirs : files) << entryName(i);
    return dirs + files;
}

void touch(const QString &path, qint64 secs)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite) || !f.setFileTime(QDateTime::fromSecsSinceEpoch(secs), QFileDevice::FileModificationTime))
        qFatal("cannot set the time of %s", qPrintable(path));
}

bool renameFile(const QString &from, const QString &to)
{
    QSignalSpy done(platform::FileJobRunner::rename(QUrl::fromLocalFile(from), QUrl::fromLocalFile(to)), &platform::Job::finished);
    return done.wait(kTimeout) && done.first().first().toBool();
}
}

class TestFolderModel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        // FolderModel's collator follows the default locale, and under C it ignores numeric and case-insensitive mode.
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QCoreApplication::instance()->setQuitLockEnabled(false);
    }

    void listing_data()
    {
        QTest::addColumn<bool>("shuffled");
        QTest::newRow("creation order") << false;
        QTest::newRow("shuffled") << true;
    }

    void listing()
    {
        QFETCH(bool, shuffled);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList expected = populate(dir.path(), 3000, shuffled);
        Model m;
        QVERIFY(m.list(dir.path()));
        QCOMPARE(m.names(), expected);
    }

    void hiddenAndFilter()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList expected = populate(dir.path(), 300, true);
        Model m;
        QVERIFY(m.list(dir.path()));
        QCOMPARE(m.names(), expected);

        m.setShowHidden(true);
        QStringList all = m.names();
        QStringList want = expected + QDir(dir.path()).entryList(QDir::Hidden | QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
        want.removeDuplicates();
        std::sort(all.begin(), all.end());
        std::sort(want.begin(), want.end());
        QCOMPARE(all, want);
        QVERIFY(all.size() > expected.size());

        m.setShowHidden(false);
        QCOMPARE(m.names(), expected);

        m.setFilter(u"FILE1"_s);
        QStringList filtered;
        for (const QString &n : expected)
            if (n.contains(u"file1"_s, Qt::CaseInsensitive))
                filtered << n;
        QVERIFY(!filtered.isEmpty());
        QCOMPARE(m.names(), filtered);
        m.setFilter({});
        QCOMPARE(m.names(), expected);
    }

    void typeFilter()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const char *n : {"a.png", "B.PNG", "c.jpg", "d.txt", "e.tar.gz", "notes"})
            createFile(dir.filePath(QString::fromLatin1(n)));
        QDir(dir.path()).mkdir(u"sub.d"_s);
        Model m;
        QVERIFY(m.list(dir.path()));

        m.setTypeFilter({u"*.png"_s});
        QCOMPARE(m.names(), (QStringList{u"sub.d"_s, u"a.png"_s, u"B.PNG"_s}));
        m.setTypeFilter({u"image/*"_s});
        QCOMPARE(m.names(), (QStringList{u"sub.d"_s, u"a.png"_s, u"B.PNG"_s, u"c.jpg"_s}));
        m.setTypeFilter({u"text/plain"_s, u"*.gz"_s});
        QCOMPARE(m.names(), (QStringList{u"sub.d"_s, u"d.txt"_s, u"e.tar.gz"_s}));
        m.setTypeFilter({});
        QCOMPARE(m.rowCount(), 7);
    }

    void refreshMovesByTime_data()
    {
        QTest::addColumn<int>("moved");
        QTest::newRow("few") << 3;
        QTest::newRow("many") << 60;
    }

    void refreshMovesByTime()
    {
        QFETCH(int, moved);
        constexpr int n = 500;
        constexpr qint64 base = 1600000000;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<qint64> mtime(n);
        for (int i = 0; i < n; ++i) {
            const QString p = dir.filePath(u"f"_s + QString::number(i));
            createFile(p);
            touch(p, mtime[i] = base + i);
        }
        const auto expected = [&] {
            QList<int> idx(n);
            std::iota(idx.begin(), idx.end(), 0);
            std::sort(idx.begin(), idx.end(), [&](int a, int b) { return mtime.at(a) > mtime.at(b); });
            QStringList out;
            for (int i : idx)
                out << u"f"_s + QString::number(i);
            return out;
        };

        Model m;
        m.setSortField(u"time"_s);
        QVERIFY(m.list(dir.path()));
        QCOMPARE(m.names(), expected());

        m.select({u"f7"_s, u"f100"_s, u"f101"_s}, u"f7"_s);
        for (int t = 0; t < moved; ++t) {
            const int i = 7 * t;
            touch(dir.filePath(u"f"_s + QString::number(i)), mtime[i] = t % 2 ? base + 10000 + t : base - 10000 - t);
        }
        QVERIFY(m.relist());
        QCOMPARE(m.names(), expected());
        QCOMPARE(m.selectedNames(), (QSet<QString>{u"f7"_s, u"f100"_s, u"f101"_s}));
        QCOMPARE(m.currentName(), u"f7"_s);
    }

    void renameLeavesAndEnters()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList expected = populate(dir.path(), 100, false);
        Model m;
        QVERIFY(m.list(dir.path()));
        m.select({u"file2"_s, u"file4"_s}, u"file4"_s);

        QVERIFY(renameFile(m.path(u"file2"_s), m.path(u".file2"_s)));
        QTRY_COMPARE_WITH_TIMEOUT(m.rowCount(), int(expected.size()) - 1, kTimeout);
        QCOMPARE(m.indexOfUrl(m.path(u"file2"_s)), -1);
        QCOMPARE(m.selectedNames(), QSet<QString>{u"file4"_s});
        QCOMPARE(m.currentName(), u"file4"_s);

        QVERIFY(renameFile(m.path(u".file2"_s), m.path(u"file2"_s)));
        QTRY_COMPARE_WITH_TIMEOUT(m.rowCount(), int(expected.size()), kTimeout);
        QCOMPARE(m.names(), expected);

        m.setFilter(u"file"_s);
        m.setCurrentIndex(m.indexOfUrl(m.path(u"file4"_s)));
        const int shown = m.rowCount();
        QVERIFY(renameFile(m.path(u"file6"_s), m.path(u"other6"_s)));
        QTRY_COMPARE_WITH_TIMEOUT(m.rowCount(), shown - 1, kTimeout);
        QCOMPARE(m.indexOfUrl(m.path(u"other6"_s)), -1);
        QCOMPARE(m.currentName(), u"file4"_s);
    }

    void externalChangesKeepSelection()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList expected = populate(dir.path(), 100, false);
        Model m;
        QVERIFY(m.list(dir.path()));
        m.select({u"file2"_s, u"file4"_s, u"file6"_s}, u"file4"_s);
        const auto mv = [&](const QString &from, const QString &to) { return QFile::rename(m.path(from), m.path(to)); };

        QVERIFY(mv(u"file4"_s, u"file4b"_s));
        QTRY_VERIFY_WITH_TIMEOUT(m.indexOfUrl(m.path(u"file4b"_s)) >= 0, kTimeout);
        QCOMPARE(m.selectedNames(), (QSet<QString>{u"file2"_s, u"file4b"_s, u"file6"_s}));
        QCOMPARE(m.currentName(), u"file4b"_s);

        QVERIFY(mv(u"file2"_s, u".file2"_s));
        QVERIFY(QFile::remove(m.path(u"file6"_s)));
        createFile(m.path(u"file0new"_s));
        // All three changes, which Windows may report in separate batches.
        QTRY_VERIFY_WITH_TIMEOUT(m.indexOfUrl(m.path(u"file0new"_s)) >= 0 && m.rowCount() == int(expected.size()) - 1, kTimeout);
        QCOMPARE(m.indexOfUrl(m.path(u"file2"_s)), -1);
        QCOMPARE(m.selectedNames(), QSet<QString>{u"file4b"_s});
        QCOMPARE(m.currentName(), u"file4b"_s);
    }

    void massDelete()
    {
        constexpr int n = 2000;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QStringList survivors;
        for (int i = 0; i < n; ++i) {
            createFile(dir.filePath(u"f"_s + QString::number(i)));
            if (i % 2)
                survivors << u"f"_s + QString::number(i);
        }
        Model m;
        QVERIFY(m.list(dir.path()));
        QCOMPARE(m.rowCount(), n);

        m.select({u"f10"_s, u"f11"_s, u"f1500"_s, u"f1999"_s}, u"f1501"_s);
        for (int i = 0; i < n; i += 2)
            QVERIFY(QFile::remove(dir.filePath(u"f"_s + QString::number(i))));
        QVERIFY(m.relist());
        QCOMPARE(m.names(), survivors);
        QCOMPARE(m.selectedNames(), (QSet<QString>{u"f11"_s, u"f1999"_s}));
        QCOMPARE(m.currentName(), u"f1501"_s);
    }

    void gitStatus()
    {
        if (QStandardPaths::findExecutable(u"git"_s).isEmpty())
            QSKIP("git is not installed");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = QFileInfo(dir.path()).canonicalFilePath();
        const auto git = [&](const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(root);
            p.start(u"git"_s, QStringList{u"-c"_s, u"user.name=t"_s, u"-c"_s, u"user.email=t@example.com"_s, u"-c"_s, u"commit.gpgsign=false"_s} + args);
            return p.waitForFinished(kTimeout) && p.exitCode() == 0;
        };
        const auto write = [&](const QString &name, const QByteArray &data) {
            QFile f(root + u'/' + name);
            return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
        };
        const auto repoState = [&](Model &m) {
            QSignalSpy spy(&m, &FolderModel::repoChanged);
            m.navigate(root);
            QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 2 || m.repoDirty() >= 0, kTimeout);
        };

        {
            Model m;
            QVERIFY(m.list(root));
            QTest::qWait(300);
            QCOMPARE(m.repoRoot(), QString());
            QCOMPARE(m.repoDirty(), -1);
        }

        QVERIFY(git({u"init"_s, u"-q"_s, u"-b"_s, u"main"_s}));
        QVERIFY(write(u"tracked.txt"_s, "one"));
        QVERIFY(git({u"add"_s, u"."_s}));
        QVERIFY(git({u"commit"_s, u"-q"_s, u"-m"_s, u"first"_s}));
        QVERIFY(write(u"tracked.txt"_s, "two"));
        QVERIFY(write(u"new.txt"_s, "new"));
        {
            Model m;
            repoState(m);
            QCOMPARE(m.repoRoot(), root);
            QCOMPARE(m.repoBranch(), u"main"_s);
            QCOMPARE(m.repoDirty(), 2);
        }

        QVERIFY(git({u"checkout"_s, u"-q"_s, u"--detach"_s}));
        QProcess rev;
        rev.setWorkingDirectory(root);
        rev.start(u"git"_s, {u"rev-parse"_s, u"HEAD"_s});
        QVERIFY(rev.waitForFinished(kTimeout));
        const QString sha = QString::fromUtf8(rev.readAllStandardOutput()).trimmed().left(7);
        {
            Model m;
            repoState(m);
            QCOMPARE(m.repoBranch(), sha);
            QCOMPARE(m.repoDirty(), 2);
        }
    }

    // HOME and the XDG config folder are temporary, so the user's git excludes play no part.
    void search()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const QByteArray oldHome = qgetenv("HOME"), oldConfig = qgetenv("XDG_CONFIG_HOME");
        qputenv("HOME", QFile::encodeName(home.path()));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(home.filePath(u".config"_s)));
        platform::Recents::setEnabled(false);
        const auto restore = qScopeGuard([&] {
            qputenv("HOME", oldHome);
            oldConfig.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", oldConfig);
            platform::Recents::setEnabled(true);
        });
        const QString root = home.filePath(u"root"_s);
        QVERIFY(QDir().mkpath(root + u"/.git"_s) && QDir().mkpath(root + u"/sub/deep"_s));
        for (const QString &name : {u".gitignore"_s, u"one_needle.txt"_s, u"sub/Two_NEEDLE.md"_s, u"sub/deep/three-needle"_s, u".hidden_needle"_s,
                                    u"ignored_needle.txt"_s, u"other.txt"_s})
            createFile(root + u'/' + name);
        QFile ignore(root + u"/.gitignore"_s);
        QVERIFY(ignore.open(QIODevice::WriteOnly) && ignore.write("ignored*\n") > 0);
        ignore.close();

        Model m;
        QVERIFY(m.list(root));
        const auto found = [&] {
            QStringList names = m.names();
            names.sort();
            return m.searchBusy() ? QStringList{} : names;
        };
        m.setSearchQuery(u"needle"_s);
        QTRY_COMPARE_WITH_TIMEOUT(found(), (QStringList{u"Two_NEEDLE.md"_s, u"one_needle.txt"_s, u"three-needle"_s}), kTimeout);
        m.setShowHidden(true);
        QTRY_COMPARE_WITH_TIMEOUT(found(), (QStringList{u".hidden_needle"_s, u"Two_NEEDLE.md"_s, u"one_needle.txt"_s, u"three-needle"_s}), kTimeout);
        m.setSearchQuery(u"*.MD"_s);
        QTRY_COMPARE_WITH_TIMEOUT(found(), QStringList{u"Two_NEEDLE.md"_s}, kTimeout);
        m.setSearchQuery({});
        QCOMPARE(m.rowCount(), 7);
    }

    // HOME points to a temporary folder and the history is off, so nothing of the user's is listed or written.
    void crumbsAndUp()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX roots and HOME; on Windows the home folder comes from the account, and tst_paths covers drive roots");
#endif
        QTemporaryDir home;
        QVERIFY(home.isValid());
        QVERIFY(QDir(home.path()).mkpath(u"a/b"_s));
        const QByteArray oldHome = qgetenv("HOME");
        qputenv("HOME", QFile::encodeName(home.path()));
        platform::Recents::setEnabled(false);
        const auto restore = qScopeGuard([&] {
            qputenv("HOME", oldHome);
            platform::Recents::setEnabled(true);
        });
        const auto field = [](const QVariantList &crumbs, const char *key) {
            QStringList out;
            for (const QVariant &c : crumbs)
                out << c.toMap().value(QString::fromLatin1(key)).toString();
            return out;
        };

        Model m;
        QVERIFY(m.list(u"/"_s));
        QVERIFY(!m.canUp());
        QCOMPARE(m.title(), u"System"_s);
        QCOMPARE(field(m.crumbs(), "label"), QStringList{u"/"_s});
        QCOMPARE(field(m.crumbs(), "icon"), QStringList{u"hard_drive"_s});
        QCOMPARE(field(m.crumbs(), "url"), QStringList{u"file:///"_s});

        QVERIFY(m.list(home.filePath(u"a/b/"_s)));
        QVERIFY(m.canUp());
        QCOMPARE(m.displayPath(), u"~/a/b"_s);
        QCOMPARE(field(m.crumbs(), "label"), (QStringList{u"Home"_s, u"a"_s, u"b"_s}));
        QCOMPARE(field(m.crumbs(), "icon"), (QStringList{u"home"_s, QString(), QString()}));
        QCOMPARE(field(m.crumbs(), "url").last(), QUrl::fromLocalFile(home.filePath(u"a/b"_s)).toString());
        QVERIFY(m.waitListed([&] { m.up(); }));
        QCOMPARE(m.displayPath(), u"~/a"_s);
    }

    void selectionSurvivesListing_data() { listing_data(); }

    void selectionSurvivesListing()
    {
        QFETCH(bool, shuffled);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList expected = populate(dir.path(), 5000, shuffled);
        Model m;
        int merges = 0;
        QSet<QString> selected;
        QString current;
        // Like a QML handler reacting to the first rows, while later batches are still being merged.
        connect(&m, &FolderModel::countChanged, &m, [&] {
            if (!m.loading() || m.rowCount() == 0)
                return;
            if (merges++ > 0)
                return;
            const int last = m.rowCount() - 1;
            m.setSelection({0, last / 2, last}, false);
            m.setCurrentIndex(last / 2);
            selected = m.selectedNames();
            current = m.currentName();
        });
        QVERIFY(m.list(dir.path()));
        QCOMPARE(m.names(), expected);
        QVERIFY2(merges >= 2, "the listing arrived in a single merge, so nothing was merged after selecting");
        QCOMPARE(selected.size(), 3);
        QCOMPARE(m.selectedNames(), selected);
        QCOMPARE(m.currentName(), current);
    }
};

QTEST_GUILESS_MAIN(TestFolderModel)
#include "tst_foldermodel.moc"
