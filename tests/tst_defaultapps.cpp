// SPDX-License-Identifier: MIT
// Default applications and "Open with" on Linux (XDG MIME applications spec). HOME and every XDG folder point to a
// temporary folder with fake .desktop files, so the user's own mimeapps.list is never read or written, and the only
// program launched is a script that records its arguments.
#include "platform/DefaultApps.h"
#include "platform/Launcher.h"

#include <QDir>
#include <QFile>
#include <QLocale>
#include <QMimeDatabase>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
namespace DefaultApps = platform::DefaultApps;

class TestDefaultApps : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;

    QString path(const QString &rel) const { return m_tmp.filePath(rel); }

    void write(const QString &rel, const QByteArray &content)
    {
        const QString file = path(rel);
        QDir().mkpath(QFileInfo(file).path());
        QFile f(file);
        if (!f.open(QIODevice::WriteOnly) || f.write(content) != content.size())
            qFatal("cannot write %s", qPrintable(file));
    }

    QByteArray read(const QString &rel) const
    {
        QFile f(path(rel));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    void app(const QString &rel, const QByteArray &mimeTypes, const QByteArray &extra = {})
    {
        write(rel, "[Desktop Entry]\nType=Application\nName=" + QFileInfo(rel).baseName().toUtf8() + "\nExec=sh %f\nMimeType=" + mimeTypes + "\n" + extra);
    }

    QStringList ids(const QList<platform::App> &apps) const
    {
        QStringList out;
        for (const platform::App &a : apps)
            out << a.id;
        return out;
    }

    QString preferred(const QString &mimeType) const
    {
        DefaultApps::sync();
        const auto a = DefaultApps::preferred(mimeType);
        return a ? a->id : QString();
    }

    QStringList outputs() const
    {
        QStringList out;
        const QDir bin(path(u"b in"_s));
        for (const QString &f : bin.entryList({u"out.*"_s}, QDir::Files)) {
            QFile file(bin.filePath(f));
            if (file.open(QIODevice::ReadOnly))
                out << QString::fromUtf8(file.readAll()).trimmed().replace(u'\n', u'|');
        }
        out.sort();
        return out;
    }

    void clearOutputs()
    {
        QDir bin(path(u"b in"_s));
        for (const QString &f : bin.entryList({u"out.*"_s}, QDir::Files))
            bin.remove(f);
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_tmp.isValid());
        // The system's MIME database stays reachable through a data folder that holds nothing else.
        const QString mime = QStandardPaths::locate(QStandardPaths::GenericDataLocation, u"mime"_s, QStandardPaths::LocateDirectory);
        QVERIFY(QDir().mkpath(path(u"system"_s)));
        QVERIFY(mime.isEmpty() || QFile::link(mime, path(u"system/mime"_s)));
        qputenv("HOME", QFile::encodeName(path(u"home"_s)));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(path(u"config"_s)));
        qputenv("XDG_CONFIG_DIRS", QFile::encodeName(path(u"etc"_s)));
        qputenv("XDG_DATA_HOME", QFile::encodeName(path(u"data"_s)));
        qputenv("XDG_DATA_DIRS", QFile::encodeName(path(u"share1"_s) + u':' + path(u"share2"_s) + u':' + path(u"system"_s)));
        qputenv("XDG_CURRENT_DESKTOP", "Test:Other");
        QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation), path(u"config"_s));
        QVERIFY(QMimeDatabase().mimeTypeForName(u"text/markdown"_s).inherits(u"text/plain"_s));
    }

    void init()
    {
        for (const char *dir : {"home", "config", "etc", "data", "share1", "share2", "b in", "dotfiles"})
            QDir(path(QString::fromLatin1(dir))).removeRecursively();
    }

    void listing()
    {
        app(u"share1/applications/b.desktop"_s, "text/markdown;");
        app(u"share1/applications/a.desktop"_s, "text/plain;", "Name[es]=Editor A\nGenericName=Text\\sEditor\nIcon=a-icon\nTerminal=true\n");
        app(u"share1/applications/sub/c.desktop"_s, "text/plain;");
        app(u"share1/applications/hidden.desktop"_s, "text/plain;", "Hidden=true\n");
        app(u"share1/applications/missing.desktop"_s, "text/plain;", "TryExec=/nonexistent/fuin-test\n");
        write(u"share1/applications/link.desktop"_s, "[Desktop Entry]\nType=Link\nURL=https://example.org\nMimeType=text/plain;\n");
        app(u"share2/applications/a.desktop"_s, "image/png;"); // hidden by share1's a.desktop
        app(u"share2/applications/d.desktop"_s, "text/plain;");
        QLocale::setDefault(QLocale(u"es_ES"_s));
        DefaultApps::sync();
        QLocale::setDefault(QLocale::c());

        QCOMPARE(ids(DefaultApps::forMimeType(u"text/markdown"_s)), (QStringList{u"b.desktop"_s, u"a.desktop"_s, u"sub-c.desktop"_s, u"d.desktop"_s}));
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/markdown"_s, true)), QStringList{u"b.desktop"_s});
        QVERIFY(DefaultApps::forMimeType(u"image/png"_s).isEmpty());
        QVERIFY(!DefaultApps::find(u"hidden.desktop"_s));
        QVERIFY(!DefaultApps::find(u"missing.desktop"_s));
        QVERIFY(!DefaultApps::find(u"link.desktop"_s));

        const auto a = DefaultApps::find(u"a.desktop"_s);
        QVERIFY(a);
        QCOMPARE(a->name, u"Editor A"_s);
        QCOMPARE(DefaultApps::find(u"b.desktop"_s)->name, u"b"_s);
        QCOMPARE(a->genericName, u"Text Editor"_s);
        QCOMPARE(a->icon, u"a-icon"_s);
        QVERIFY(a->terminal);

        // An application installed later shows up without an explicit sync.
        app(u"data/applications/e.desktop"_s, "text/plain;");
        QTRY_VERIFY_WITH_TIMEOUT(DefaultApps::find(u"e.desktop"_s), 3000);
    }

    // Each list overrides the ones below it: $XDG_CONFIG_HOME, $XDG_CONFIG_DIRS, $XDG_DATA_HOME/applications and
    // $XDG_DATA_DIRS/applications, each with its $desktop-mimeapps.list in XDG_CURRENT_DESKTOP's order first.
    void precedence()
    {
        for (const char *id : {"a", "b", "c", "d", "e", "f", "g"})
            app(u"share2/applications/"_s + QLatin1String(id) + u".desktop"_s, "text/plain;");
        QCOMPARE(preferred(u"text/plain"_s), u"a.desktop"_s); // no default: the first associated one

        const struct {
            const char *file, *value, *expected;
        } steps[] = {
            {"share2/applications/mimeapps.list", "g.desktop", "g.desktop"},
            {"share1/applications/mimeapps.list", "f.desktop", "f.desktop"},
            {"data/applications/mimeapps.list", "e.desktop", "e.desktop"},
            {"etc/mimeapps.list", "d.desktop", "d.desktop"},
            {"etc/other-mimeapps.list", "c.desktop", "c.desktop"},
            {"etc/test-mimeapps.list", "b.desktop", "b.desktop"},
            {"config/mimeapps.list", "a.desktop", "a.desktop"},
            {"config/other-mimeapps.list", "f.desktop", "f.desktop"},
            {"config/test-mimeapps.list", "gone.desktop;e.desktop;", "e.desktop"}, // the first one installed
        };
        for (const auto &step : steps) {
            write(QString::fromLatin1(step.file), "[Default Applications]\ntext/plain=" + QByteArray(step.value) + "\n");
            QCOMPARE(preferred(u"text/plain"_s), QString::fromLatin1(step.expected));
        }
        // A default for the type wins over one for its parent; the parent's applies when the type has none.
        QCOMPARE(preferred(u"text/markdown"_s), u"e.desktop"_s);
        write(u"config/mimeapps.list"_s, "[Default Applications]\ntext/markdown=c.desktop\n");
        write(u"config/test-mimeapps.list"_s, "");
        QCOMPARE(preferred(u"text/markdown"_s), u"c.desktop"_s);
        QCOMPARE(preferred(u"text/plain"_s), u"f.desktop"_s);
    }

    void associations()
    {
        app(u"share1/applications/a.desktop"_s, "text/plain;");
        app(u"share1/applications/b.desktop"_s, "text/plain;");
        app(u"share1/applications/c.desktop"_s, "image/png;");
        write(u"config/mimeapps.list"_s, "[Added Associations]\ntext/plain=c.desktop;gone.desktop;\n\n[Removed Associations]\ntext/plain=a.desktop;\n");
        DefaultApps::sync();
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/plain"_s)), (QStringList{u"c.desktop"_s, u"b.desktop"_s}));
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/plain"_s, true)), (QStringList{u"c.desktop"_s, u"b.desktop"_s}));
        QCOMPARE(preferred(u"text/plain"_s), u"c.desktop"_s);

        // A lower list removes neither what a higher one added nor its own default once a higher list removed it.
        write(u"share1/applications/mimeapps.list"_s, "[Default Applications]\ntext/plain=a.desktop\n[Removed Associations]\ntext/plain=c.desktop\n");
        QCOMPARE(preferred(u"text/plain"_s), u"c.desktop"_s);
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/plain"_s)), (QStringList{u"c.desktop"_s, u"b.desktop"_s}));

        // Removing for a parent type removes from the type's own list only what came through the parent.
        write(u"config/mimeapps.list"_s, "[Removed Associations]\ntext/plain=b.desktop;\n[Added Associations]\ntext/markdown=b.desktop\n");
        write(u"share1/applications/mimeapps.list"_s, "");
        DefaultApps::sync();
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/markdown"_s)), (QStringList{u"b.desktop"_s, u"a.desktop"_s}));

        // Aliases count as their canonical type.
        if (QMimeDatabase().mimeTypeForName(u"text/x-markdown"_s).name() != u"text/markdown"_s)
            QSKIP("text/x-markdown is not an alias of text/markdown in this MIME database");
        write(u"config/mimeapps.list"_s, "[Added Associations]\ntext/x-markdown=c.desktop\n");
        DefaultApps::sync();
        QCOMPARE(ids(DefaultApps::forMimeType(u"text/markdown"_s, true)), QStringList{u"c.desktop"_s});
    }

    void writeDefault()
    {
        app(u"share1/applications/a.desktop"_s, "text/plain;");
        app(u"share1/applications/b.desktop"_s, "text/plain;");
        app(u"share1/applications/c.desktop"_s, "image/png;");
        write(u"config/mimeapps.list"_s,
              "# kept\n[Default Applications]\nimage/png=c.desktop;\n\n[Added Associations]\ntext/plain=b.desktop;a.desktop;\n\n"
              "[Removed Associations]\ntext/plain=a.desktop;c.desktop;\n\n[Custom]\nx=y\n");
        QCOMPARE(preferred(u"text/plain"_s), u"b.desktop"_s);

        bool done = false;
        DefaultApps::setPreferred(u"text/plain"_s, u"a.desktop"_s, this, [&] { done = true; });
        QVERIFY(done);
        QCOMPARE(DefaultApps::preferred(u"text/plain"_s)->id, u"a.desktop"_s);
        QCOMPARE(read(u"config/mimeapps.list"_s),
                 "# kept\n[Default Applications]\nimage/png=c.desktop;\ntext/plain=a.desktop;\n\n[Added Associations]\n"
                 "text/plain=a.desktop;b.desktop;\n\n[Removed Associations]\ntext/plain=c.desktop;\n\n[Custom]\nx=y\n");

        // The last removed entry goes, the canonical name is written, and a symlinked list stays a symlink.
        write(u"dotfiles/mimeapps.list"_s, "[Removed Associations]\ntext/plain=b.desktop\n");
        QFile::remove(path(u"config/mimeapps.list"_s));
        QVERIFY(QFile::link(path(u"dotfiles/mimeapps.list"_s), path(u"config/mimeapps.list"_s)));
        DefaultApps::setPreferred(u"text/x-markdown"_s, u"b.desktop"_s, this, [] {});
        DefaultApps::setPreferred(u"text/plain"_s, u"b.desktop"_s, this, [] {});
        QVERIFY(QFileInfo(path(u"config/mimeapps.list"_s)).isSymLink());
        QCOMPARE(read(u"dotfiles/mimeapps.list"_s),
                 "[Removed Associations]\n\n[Default Applications]\ntext/markdown=b.desktop;\ntext/plain=b.desktop;\n\n"
                 "[Added Associations]\ntext/markdown=b.desktop;\ntext/plain=b.desktop;\n");

        // Without any list or $XDG_CONFIG_HOME yet.
        QDir(path(u"config"_s)).removeRecursively();
        DefaultApps::setPreferred(u"text/plain"_s, u"a.desktop"_s, this, [] {});
        QCOMPARE(read(u"config/mimeapps.list"_s), "[Default Applications]\ntext/plain=a.desktop;\n\n[Added Associations]\ntext/plain=a.desktop;\n");
        QCOMPARE(preferred(u"text/plain"_s), u"a.desktop"_s);
    }

    // What Fūin writes is what GLib (gio) and xdg-utils read.
    void otherXdgApps()
    {
        app(u"share1/applications/a.desktop"_s, "text/plain;");
        app(u"share1/applications/b.desktop"_s, "text/plain;");
        write(u"config/mimeapps.list"_s, "[Default Applications]\ntext/plain=a.desktop\n");
        DefaultApps::setPreferred(u"text/plain"_s, u"b.desktop"_s, this, [] {});
        int checked = 0;
        for (const QStringList &cmd : {QStringList{u"gio"_s, u"mime"_s, u"text/plain"_s}, QStringList{u"xdg-mime"_s, u"query"_s, u"default"_s, u"text/plain"_s}}) {
            if (QStandardPaths::findExecutable(cmd.first()).isEmpty())
                continue;
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(u"LC_ALL"_s, u"C"_s);
            env.insert(u"XDG_CURRENT_DESKTOP"_s, u"X-Generic"_s); // xdg-mime's own lookup, not a desktop's tool
            p.setProcessEnvironment(env);
            p.start(cmd.first(), cmd.mid(1));
            QVERIFY(p.waitForFinished());
            const QString out = QString::fromUtf8(p.readAllStandardOutput());
            QVERIFY2(out.section(u'\n', 0, 0).contains(u"b.desktop"_s), qPrintable(cmd.first() + u": "_s + out));
            ++checked;
        }
        if (!checked)
            QSKIP("neither gio nor xdg-mime is installed");
    }

    void openWith()
    {
        write(u"b in/record"_s, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$(mktemp \"$(dirname \"$0\")/out.XXXXXX\")\"\n");
        QVERIFY(QFile::setPermissions(path(u"b in/record"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QByteArray record = "\"" + path(u"b in/record"_s).toUtf8() + "\"";
        const QString desktop = path(u"share1/applications/urls.desktop"_s);
        write(u"share1/applications/files.desktop"_s, "[Desktop Entry]\nType=Application\nName=Files App\nExec=" + record + " --name=%c %F\n");
        write(u"share1/applications/single.desktop"_s, "[Desktop Entry]\nType=Application\nName=One\nExec=" + record + " 100%% %f\n");
        write(u"share1/applications/urls.desktop"_s,
              "[Desktop Entry]\nType=Application\nName=Urls\nIcon=web\nExec=" + record + " \"say \\\\\"hi\\\\\"\" %i %U %k\n");
        DefaultApps::sync();
        const QList<QUrl> files{QUrl::fromLocalFile(path(u"x 1.txt"_s)), QUrl::fromLocalFile(path(u"y.txt"_s))};
        QStringList errors;
        const auto onError = [&](const QString &e) { errors << e; };

        platform::Launcher::openWith(u"files.desktop"_s, files, this, onError);
        QTRY_COMPARE(outputs(), QStringList{u"--name=Files App|"_s + path(u"x 1.txt"_s) + u'|' + path(u"y.txt"_s)});
        clearOutputs();

        platform::Launcher::openWith(u"single.desktop"_s, files, this, onError);
        QTRY_COMPARE(outputs(), (QStringList{u"100%|"_s + path(u"x 1.txt"_s), u"100%|"_s + path(u"y.txt"_s)}));
        clearOutputs();

        // Applications that take URLs get remote ones as they are.
        platform::Launcher::openWith(u"urls.desktop"_s, {files.first(), QUrl(u"sftp://example.invalid/a%20b"_s)}, this, onError);
        QTRY_COMPARE(outputs(), QStringList{u"say \"hi\"|--icon|web|"_s + path(u"x 1.txt"_s) + u"|sftp://example.invalid/a%20b|"_s + desktop});
        QVERIFY(errors.isEmpty());

        // The others get local copies; a location without one fails and starts nothing.
        clearOutputs();
        platform::Launcher::openWith(u"files.desktop"_s, {QUrl(u"fuintest://host/file"_s)}, this, onError);
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY2(errors.first().contains(u"fuintest://host/file"_s), qPrintable(errors.first()));
        platform::Launcher::openWith(u"gone.desktop"_s, files, this, onError);
        QCOMPARE(errors.size(), 2);
        QTest::qWait(200);
        QVERIFY(outputs().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestDefaultApps)
#include "tst_defaultapps.moc"
