// SPDX-License-Identifier: MIT
// The history behind recent:/. HOME and the XDG folders point to a temporary folder, so the user's own history and
// recently-used.xbel are never touched.
#include "platform/DirLister.h"
#include "platform/Recents.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
namespace Recents = platform::Recents;

class TestRecents : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;

    QString touch(const QString &name)
    {
        const QString path = m_home.filePath(u"work/"_s + name);
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            qFatal("cannot create %s", qPrintable(path));
        return path;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("HOME", QFile::encodeName(m_home.path()));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_home.filePath(u"config"_s)));
        qputenv("XDG_DATA_HOME", QFile::encodeName(m_home.filePath(u"share"_s)));
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // Windows and macOS take the config folder from the user's account, so Qt's test mode moves it aside instead;
        // the Windows shell's own Recent folder comes from APPDATA, and Spotlight's recents are searched under HOME.
        QStandardPaths::setTestModeEnabled(true);
        qputenv("APPDATA", QFile::encodeName(m_home.path()));
        QVERIFY(Recents::file().contains(u"qttest"_s));
#else
        QVERIFY(Recents::file().startsWith(m_home.path()));
#endif
    }

    void init()
    {
        Recents::setEnabled(true);
        Recents::setExcluded(nullptr);
        Recents::clear();
        QFile::remove(m_home.filePath(u"share/recently-used.xbel"_s));
    }

    void addNewestFirstAndDedupe()
    {
        const QString a = touch(u"a.txt"_s), b = touch(u"b.txt"_s);
        Recents::add(a);
        Recents::add(b);
        QCOMPARE(Recents::list(), (QStringList{b, a}));
        Recents::add(a + u"/../a.txt"_s); // the same file, cleaned
        QCOMPARE(Recents::list(), (QStringList{a, b}));
    }

    void limit()
    {
        for (int i = 0; i < Recents::limit + 5; ++i)
            Recents::add(u"/no/such/%1"_s.arg(i));
        const QStringList l = Recents::list();
        QCOMPARE(l.size(), Recents::limit);
        QCOMPARE(l.first(), u"/no/such/%1"_s.arg(Recents::limit + 4));
        QCOMPARE(l.last(), u"/no/such/5"_s);
    }

    void clear()
    {
        Recents::add(touch(u"a.txt"_s));
        Recents::clear();
        QVERIFY(Recents::list().isEmpty());
        QVERIFY(!QFile::exists(Recents::file()));
    }

    void disable()
    {
        const QString a = touch(u"a.txt"_s), b = touch(u"b.txt"_s);
        Recents::add(a);
        Recents::setEnabled(false);
        Recents::add(b);
        QVERIFY(Recents::list().isEmpty());
        Recents::setEnabled(true);
        QCOMPARE(Recents::list(), QStringList{a}); // kept, not recorded while off
    }

    void persistence()
    {
        const QString a = touch(u"a.txt"_s);
        Recents::add(a);
        QFile f(Recents::file());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains(QFile::encodeName(m_home.path())));
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS) // there initTestCase checked Qt's test-mode folder
        QCOMPARE(QFileInfo(Recents::file()).path(), m_home.filePath(u"config/fuin"_s));
#endif
        f.close();
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate)); // a damaged file reads as empty
        f.write("not json");
        f.close();
        QVERIFY(Recents::list().isEmpty());
        Recents::add(a);
        QCOMPARE(Recents::list(), QStringList{a});
    }

    void secretsExcluded()
    {
        Recents::setExcluded([](const QString &name) { return name == ".env"_L1; });
        const QString env = touch(u".env"_s), a = touch(u"a.txt"_s);
        Recents::add(env);
        Recents::add(a);
        QCOMPARE(Recents::list(), QStringList{a});
    }

#ifdef Q_OS_LINUX
    void mergesRecentlyUsedXbel()
    {
        const QString a = touch(u"a.txt"_s), b = touch(u"b c.txt"_s), env = touch(u".env"_s);
        QDir().mkpath(m_home.filePath(u"share"_s));
        QFile x(m_home.filePath(u"share/recently-used.xbel"_s));
        QVERIFY(x.open(QIODevice::WriteOnly));
        const auto bookmark = [](const QByteArray &href, const char *visited) {
            return "  <bookmark href=\"" + href + "\" added=\"2001-01-01T00:00:00.123456Z\" modified=\"2001-01-01T00:00:00Z\" visited=\""
                + visited + "\"><info><metadata owner=\"http://freedesktop.org\"/></info></bookmark>\n";
        };
        x.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xbel version=\"1.0\">\n"
                + bookmark(QUrl::fromLocalFile(b).toEncoded(), "2099-01-01T00:00:00.123456Z")
                + bookmark(QUrl::fromLocalFile(a).toEncoded(), "2001-01-01T00:00:00Z")
                + bookmark(QUrl::fromLocalFile(env).toEncoded(), "2001-01-01T00:00:00Z") + bookmark("https://example.org/", "2099-01-01T00:00:00Z")
                + "</xbel>\n");
        x.close();
        Recents::setExcluded([](const QString &name) { return name == ".env"_L1; });
        Recents::add(a); // now: newer than the xbel's entry for a, older than b's
        QCOMPARE(Recents::list(), (QStringList{b, a}));
        Recents::setEnabled(false);
        QVERIFY(Recents::list().isEmpty());
    }
#endif

    void listsRecentView()
    {
        const QString a = touch(u"a.txt"_s);
        const QString dir = m_home.filePath(u"work/folder"_s);
        QDir().mkpath(dir);
        Recents::add(a);
        Recents::add(dir);
        Recents::add(m_home.filePath(u"gone.txt"_s));
        platform::DirLister lister;
        QList<platform::FileEntry> items;
        connect(&lister, &platform::DirLister::itemsAdded, this, [&](const QList<platform::FileEntry> &l) { items += l; });
        QSignalSpy done(&lister, &platform::DirLister::completed);
        lister.open(QUrl(u"recent:/"_s));
        QVERIFY(done.wait());
        QCOMPARE(items.size(), 2);
        QCOMPARE(items.at(0).url, QUrl::fromLocalFile(dir));
        QVERIFY(items.at(0).isDir);
        QCOMPARE(items.at(1).url, QUrl::fromLocalFile(a));
    }
};

QTEST_GUILESS_MAIN(TestRecents)
#include "tst_recents.moc"
