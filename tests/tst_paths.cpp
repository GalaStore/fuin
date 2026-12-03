// SPDX-License-Identifier: MIT
// Path and file name rules of every OS, run on every OS: they are pure string logic.
#include "platform/Paths.h"

#include <QTest>
#include <QUrl>

using namespace Qt::StringLiterals;
using namespace platform::paths;

Q_DECLARE_METATYPE(platform::paths::Style)

class TestPaths : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void roots_data()
    {
        QTest::addColumn<Style>("style");
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("root");
        QTest::addColumn<bool>("isRoot");
        QTest::newRow("posix /") << Style::Posix << u"/"_s << u"/"_s << true;
        QTest::newRow("posix folder") << Style::Posix << u"/home/ana"_s << u"/"_s << false;
        QTest::newRow("posix relative") << Style::Posix << u"docs/a"_s << QString() << false;
        QTest::newRow("posix C:") << Style::Posix << u"C:/Users"_s << QString() << false;
        QTest::newRow("posix //") << Style::Posix << u"//server/share"_s << u"/"_s << false;
        QTest::newRow("drive") << Style::Windows << u"C:/"_s << u"C:/"_s << true;
        QTest::newRow("drive without slash") << Style::Windows << u"d:"_s << u"d:/"_s << true;
        QTest::newRow("drive backslash") << Style::Windows << u"C:\\"_s << u"C:/"_s << true;
        QTest::newRow("drive folder") << Style::Windows << u"C:\\Users\\ana"_s << u"C:/"_s << false;
        QTest::newRow("drive relative") << Style::Windows << u"C:Users"_s << QString() << false;
        QTest::newRow("unc share") << Style::Windows << u"//server/share"_s << u"//server/share"_s << true;
        QTest::newRow("unc share slash") << Style::Windows << u"\\\\server\\share\\"_s << u"//server/share"_s << true;
        QTest::newRow("unc folder") << Style::Windows << u"//server/share/a/b"_s << u"//server/share"_s << false;
        QTest::newRow("windows root of drive") << Style::Windows << u"/Windows"_s << u"/"_s << false;
        QTest::newRow("windows relative") << Style::Windows << u"a\\b"_s << QString() << false;
    }
    void roots()
    {
        QFETCH(Style, style);
        QFETCH(QString, path);
        QTEST(root(path, style), "root");
        QTEST(isRoot(path, style), "isRoot");
    }

    void crumbs_data()
    {
        QTest::addColumn<Style>("style");
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("home");
        QTest::addColumn<QStringList>("labels");
        QTest::addColumn<QStringList>("paths");
        const QString posixHome = u"/home/ana"_s, winHome = u"C:/Users/ana"_s;
        QTest::newRow("posix root") << Style::Posix << u"/"_s << posixHome << QStringList{u"/"_s} << QStringList{u"/"_s};
        QTest::newRow("posix system") << Style::Posix << u"/usr/share"_s << posixHome << QStringList{u"/"_s, u"usr"_s, u"share"_s}
                                      << QStringList{u"/"_s, u"/usr"_s, u"/usr/share"_s};
        QTest::newRow("posix home") << Style::Posix << posixHome << posixHome << QStringList{posixHome} << QStringList{posixHome};
        QTest::newRow("posix in home") << Style::Posix << u"/home/ana/Dev/fuin"_s << posixHome
                                       << QStringList{posixHome, u"Dev"_s, u"fuin"_s}
                                       << QStringList{posixHome, u"/home/ana/Dev"_s, u"/home/ana/Dev/fuin"_s};
        QTest::newRow("posix home prefix") << Style::Posix << u"/home/anabel"_s << posixHome << QStringList{u"/"_s, u"home"_s, u"anabel"_s}
                                           << QStringList{u"/"_s, u"/home"_s, u"/home/anabel"_s};
        QTest::newRow("posix relative") << Style::Posix << u"a/b"_s << posixHome << QStringList() << QStringList();
        QTest::newRow("drive root") << Style::Windows << u"C:/"_s << winHome << QStringList{u"C:"_s} << QStringList{u"C:/"_s};
        QTest::newRow("drive without slash") << Style::Windows << u"D:"_s << winHome << QStringList{u"D:"_s} << QStringList{u"D:/"_s};
        QTest::newRow("other drive") << Style::Windows << u"D:\\Games\\Old"_s << winHome << QStringList{u"D:"_s, u"Games"_s, u"Old"_s}
                                     << QStringList{u"D:/"_s, u"D:/Games"_s, u"D:/Games/Old"_s};
        QTest::newRow("windows in home") << Style::Windows << u"c:/users/ana/Documents"_s << winHome
                                         << QStringList{winHome, u"Documents"_s} << QStringList{winHome, u"C:/Users/ana/Documents"_s};
        QTest::newRow("unc share") << Style::Windows << u"//nas/media"_s << winHome << QStringList{u"\\\\nas\\media"_s}
                                   << QStringList{u"//nas/media"_s};
        QTest::newRow("unc folder") << Style::Windows << u"\\\\nas\\media\\Films\\2024"_s << winHome
                                    << QStringList{u"\\\\nas\\media"_s, u"Films"_s, u"2024"_s}
                                    << QStringList{u"//nas/media"_s, u"//nas/media/Films"_s, u"//nas/media/Films/2024"_s};
        const QString longDir = QString(u"x"_s).repeated(200);
        QTest::newRow("long path") << Style::Windows << u"C:/"_s + longDir + u"/"_s + longDir << winHome
                                   << QStringList{u"C:"_s, longDir, longDir}
                                   << QStringList{u"C:/"_s, u"C:/"_s + longDir, u"C:/"_s + longDir + u"/"_s + longDir};
    }
    void crumbs()
    {
        QFETCH(Style, style);
        QFETCH(QString, path);
        QFETCH(QString, home);
        QStringList labels, paths;
        for (const Crumb &c : platform::paths::crumbs(path, home, style)) {
            labels << c.label;
            paths << c.path;
        }
        QTEST(labels, "labels");
        QTEST(paths, "paths");
    }

    // Each crumb's path survives the trip through a URL, as the path bar navigates with URLs. Qt maps drive letters
    // only on Windows, UNC hosts everywhere.
    void crumbUrls()
    {
        for (const Crumb &c : platform::paths::crumbs(u"//nas/media/Films"_s, QString(), Style::Windows))
            QCOMPARE(QUrl::fromLocalFile(c.path).toLocalFile(), c.path);
    }

    void names_data()
    {
        QTest::addColumn<Style>("style");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("error");
        for (const Style s : {Style::Posix, Style::Windows}) {
            const char *os = s == Style::Posix ? "posix " : "windows ";
            QTest::addRow("%sordinary", os) << s << u"Informe 2024.pdf"_s << QString();
            QTest::addRow("%sunicode", os) << s << u"封印 ✓"_s << QString();
            QTest::addRow("%sdotfile", os) << s << u".config"_s << QString();
            QTest::addRow("%sempty", os) << s << QString() << u"The name cannot be empty"_s;
            QTest::addRow("%sdot", os) << s << u"."_s << u"«.» is not a valid name"_s;
            QTest::addRow("%sdotdot", os) << s << u".."_s << u"«..» is not a valid name"_s;
            QTest::addRow("%sslash", os) << s << u"a/b"_s << u"The name cannot contain «/»"_s;
            QTest::addRow("%sconsole", os) << s << u"console.log"_s << QString();
            QTest::addRow("%scom10", os) << s << u"COM10"_s << QString();
        }
        const QString winOnly[] = {u"a\\b"_s, u"C:"_s, u"what?"_s, u"*.txt"_s, u"say \"hi\""_s, u"<tag>"_s, u"a|b"_s};
        const QString bad[] = {u"\\"_s, u":"_s, u"?"_s, u"*"_s, u"\""_s, u"<"_s, u"|"_s};
        for (int i = 0; i < 7; ++i) {
            QTest::addRow("posix allows %s", qPrintable(winOnly[i])) << Style::Posix << winOnly[i] << QString();
            QTest::addRow("windows rejects %s", qPrintable(winOnly[i])) << Style::Windows << winOnly[i]
                                                                       << u"The name cannot contain «%1»"_s.arg(bad[i]);
        }
        QTest::newRow("posix tab") << Style::Posix << u"a\tb"_s << QString();
        QTest::newRow("windows tab") << Style::Windows << u"a\tb"_s << u"The name cannot contain control characters"_s;
        QTest::newRow("posix nul") << Style::Posix << u"a"_s + QChar(0) << u"The name cannot contain control characters"_s;
        const QString trailing = u"On Windows a name cannot end with a dot or a space"_s;
        for (const QString &n : {u"notes."_s, u"notes "_s, u"..."_s, u"a. "_s}) {
            QTest::addRow("posix trailing %s", qPrintable(n)) << Style::Posix << n << QString();
            QTest::addRow("windows trailing %s", qPrintable(n)) << Style::Windows << n << trailing;
        }
        for (const QString &n : {u"CON"_s, u"con"_s, u"Prn"_s, u"AUX"_s, u"nul"_s, u"COM1"_s, u"com9"_s, u"LPT1"_s, u"lpt9"_s,
                                 u"COM¹"_s, u"NUL.txt"_s, u"con.tar.gz"_s, u"AUX .log"_s, u"lpt3.x"_s}) {
            QTest::addRow("posix allows %s", qPrintable(n)) << Style::Posix << n << QString();
            QTest::addRow("windows reserves %s", qPrintable(n)) << Style::Windows << n << u"«%1» is a reserved name on Windows"_s.arg(n);
        }
        for (const QString &n : {u"LPT"_s, u"CONSOLE"_s, u"nul_.txt"_s, u"xcon"_s, u"auxiliary.txt"_s})
            QTest::addRow("windows allows %s", qPrintable(n)) << Style::Windows << n << QString();
    }
    void names()
    {
        QFETCH(Style, style);
        QFETCH(QString, name);
        QTEST(nameError(name, style), "error");
    }

    void longPaths_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("win32");
        QTest::addColumn<QString>("back");
        const QString deep = QString(u"x"_s).repeated(250) + u"/"_s + QString(u"y"_s).repeated(250);
        QTest::newRow("drive") << u"C:/Users/ana"_s << u"\\\\?\\C:\\Users\\ana"_s << u"C:/Users/ana"_s;
        QTest::newRow("drive root") << u"C:/"_s << u"\\\\?\\C:\\"_s << u"C:/"_s;
        QTest::newRow("bare drive") << u"C:"_s << u"\\\\?\\C:\\"_s << u"C:/"_s;
        QTest::newRow("dots") << u"C:/a/./b/../c"_s << u"\\\\?\\C:\\a\\c"_s << u"C:/a/c"_s;
        QTest::newRow("doubled slash") << u"D:/a//b/"_s << u"\\\\?\\D:\\a\\b"_s << u"D:/a/b"_s;
        QTest::newRow("unc") << u"//nas/media/Films"_s << u"\\\\?\\UNC\\nas\\media\\Films"_s << u"//nas/media/Films"_s;
        QTest::newRow("unc share") << u"//nas/media"_s << u"\\\\?\\UNC\\nas\\media\\"_s << u"//nas/media/"_s;
        QTest::newRow("long") << u"C:/"_s + deep << u"\\\\?\\C:\\"_s + QString(deep).replace(u'/', u'\\') << u"C:/"_s + deep;
        QTest::newRow("prefixed") << u"\\\\?\\C:\\a"_s << u"\\\\?\\C:\\a"_s << u"C:/a"_s;
        QTest::newRow("device") << u"\\\\.\\PhysicalDrive0"_s << u"\\\\.\\PhysicalDrive0"_s << u"//./PhysicalDrive0"_s;
        QTest::newRow("relative") << u"a/b"_s << u"a\\b"_s << u"a/b"_s;
    }
    void longPaths()
    {
        QFETCH(QString, path);
        QFETCH(QString, win32);
        QCOMPARE(toLongPath(path), win32);
        QTEST(fromLongPath(win32), "back");
    }
};

QTEST_GUILESS_MAIN(TestPaths)
#include "tst_paths.moc"
