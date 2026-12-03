// SPDX-License-Identifier: MIT
// The expected results were captured from fuin_search when it ran fd and ripgrep, on the same tree.
#include "fs/Search.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>

using namespace Qt::StringLiterals;

class TestSearch : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void search_data();
    void search();
    void limit();
    void cancel();

private:
    void write(const QString &rel, const QByteArray &data);
    QStringList run(Search::Query q);
    QTemporaryDir m_home;
    QString m_root;
};

void TestSearch::write(const QString &rel, const QByteArray &data)
{
    const QString path = m_root + rel;
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

void TestSearch::initTestCase()
{
    QVERIFY(m_home.isValid());
    m_root = m_home.path() + u'/';
    qputenv("HOME", QFile::encodeName(m_home.path()));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_root + u".config"_s));

    write(u".config/git/ignore"_s, "*.globalignored\n");
    write(u"proj/.git/HEAD"_s, "ref: refs/heads/main\n");
    write(u"proj/.git/info/exclude"_s, "excluded_info.txt\n");
    write(u"proj/.gitignore"_s, "# comment\n*.log\nbuild/\n/rootonly.txt\n!keep.log\ndocs/**/gen\n");
    write(u"proj/.ignore"_s, "ignored_by_dotignore.txt\n");
    write(u"proj/README.md"_s, "hello world\nneedle here\n");
    write(u"proj/keep.log"_s, "needle log kept\n");
    write(u"proj/debug.log"_s, "needle in ignored log\n");
    write(u"proj/rootonly.txt"_s, "needle root\n");
    write(u"proj/build/out.txt"_s, "needle build\n");
    write(u"proj/ignored_by_dotignore.txt"_s, "needle\n");
    write(u"proj/excluded_info.txt"_s, "needle\n");
    write(u"proj/x.globalignored"_s, "needle\n");
    write(u"proj/src/main.py"_s, "def needle():\n    return 'needle'\nneedle 3\nneedle 4\n");
    write(u"proj/src/rootonly.txt"_s, "needle nested rootonly\n");
    write(u"proj/src/nested.log"_s, "needle nested log\n");
    write(u"proj/src/.gitignore"_s, "*.tmp\n!important.tmp\n");
    write(u"proj/src/a.tmp"_s, "needle\n");
    write(u"proj/src/important.tmp"_s, "needle important\n");
    write(u"proj/src/sub/.hidden_needle.txt"_s, "needle hidden\n");
    write(u"proj/src/sub/deep_needle.txt"_s, "needle\n");
    write(u"proj/.config_needle/x.txt"_s, "needle\n");
    write(u"proj/docs/a/gen/file.txt"_s, "needle gen\n");
    write(u"proj/docs/a/notgen/needle.md"_s, "needle\n");
    write(u"proj/.env"_s, "TOKEN=needle\n");
    write(u"proj/secrets.json"_s, "needle secret\n");
    write(u"proj/id_rsa"_s, "needle key\n");
    write(u"proj/credentials/needle.txt"_s, "needle\n");
    write(u"proj/bin/data.bin"_s, QByteArray("needle\0\1\2\n", 10));
    QVERIFY(QFile::link(u"src"_s, m_root + u"proj/link_to_src"_s));
    QVERIFY(QFile::link(u"README.md"_s, m_root + u"proj/link_needle"_s));
    write(u"proj/Needle_Upper.TXT"_s, "NEEDLE upper\n");
    write(u"proj/café_needle.txt"_s, "needle café\n");
    write(u"proj/crlf.txt"_s, "needle crlf\r\nline2\r\n");
    QCOMPARE(mkfifo(QFile::encodeName(m_root + u"proj/pipe_needle"_s).constData(), 0600), 0);
    write(u"proj/needle_dir/inner/f.txt"_s, "x\n");
    write(u"plain/.gitignore"_s, "*.txt\n");
    write(u"plain/.ignore"_s, "skip.md\n");
    write(u"plain/a.txt"_s, "needle\n");
    write(u"plain/skip.md"_s, "needle\n");
    write(u"plain/keep.md"_s, "needle\n");
}

// Sorted paths relative to HOME as fuin_search prints them: folders with a slash, content hits as path:line:text.
QStringList TestSearch::run(Search::Query q)
{
    q.root = m_root + q.root;
    QFuture<Search::Hit> f = Search::start(q);
    f.waitForFinished();
    QStringList out;
    for (const Search::Hit &h : f.results()) {
        QString p = h.file.url.toLocalFile().mid(m_root.size());
        if (q.content)
            p += u':' + QString::number(h.line) + u':' + h.text;
        else if (h.file.isDir && !h.file.isLink)
            p += u'/';
        out << p;
    }
    out.sort();
    return out;
}

void TestSearch::search_data()
{
    QTest::addColumn<QString>("root");
    QTest::addColumn<QString>("text");
    QTest::addColumn<bool>("content");
    QTest::addColumn<int>("options"); // 1 hidden without the secret filter (the view), 2 glob, 4 fuzzy, 8 regex
    QTest::addColumn<QStringList>("expected");

    const QStringList needles{u"proj/Needle_Upper.TXT"_s,       u"proj/café_needle.txt"_s, u"proj/credentials/needle.txt"_s,
                              u"proj/docs/a/notgen/needle.md"_s, u"proj/link_needle"_s,     u"proj/needle_dir/"_s,
                              u"proj/pipe_needle"_s,             u"proj/src/sub/deep_needle.txt"_s};
    QTest::newRow("name") << u"proj"_s << u"needle"_s << false << 0 << needles;
    QTest::newRow("name ignoring case") << u"proj"_s << u"NEEDLE"_s << false << 0 << needles;
    QTest::newRow("name, anchored rule above the root") << u"proj/src"_s << u"rootonly"_s << false << 0 << QStringList{u"proj/src/rootonly.txt"_s};
    QTest::newRow("name, rule above the root") << u"proj/src"_s << u"log"_s << false << 0 << QStringList{};
    QTest::newRow("name, .ignore outside a repository") << u"plain"_s << u"md"_s << false << 0 << QStringList{u"plain/keep.md"_s};
    QTest::newRow("name, .gitignore outside a repository") << u"plain"_s << u"a"_s << false << 0 << QStringList{u"plain/a.txt"_s};
    QTest::newRow("name, secrets left out") << u"proj"_s << u"secret"_s << false << 0 << QStringList{};
    QStringList hidden = needles;
    hidden << u"proj/.config_needle/"_s << u"proj/src/sub/.hidden_needle.txt"_s;
    hidden.sort();
    QTest::newRow("name, hidden") << u"proj"_s << u"needle"_s << false << 1 << hidden;
    QTest::newRow("glob") << u"proj"_s << u"*.MD"_s << false << 2 << QStringList{u"proj/README.md"_s, u"proj/docs/a/notgen/needle.md"_s};
    QTest::newRow("fuzzy") << u"proj"_s << u"ndlup"_s << false << 4 << QStringList{u"proj/Needle_Upper.TXT"_s};

    QTest::newRow("content") << u"proj"_s << u"needle"_s << true << 0
                             << QStringList{u"proj/README.md:2:needle here"_s,
                                            u"proj/café_needle.txt:1:needle café"_s,
                                            u"proj/credentials/needle.txt:1:needle"_s,
                                            u"proj/crlf.txt:1:needle crlf\r"_s,
                                            u"proj/docs/a/notgen/needle.md:1:needle"_s,
                                            u"proj/keep.log:1:needle log kept"_s,
                                            u"proj/src/important.tmp:1:needle important"_s,
                                            u"proj/src/main.py:1:def needle():"_s,
                                            u"proj/src/main.py:2:    return 'needle'"_s,
                                            u"proj/src/main.py:3:needle 3"_s,
                                            u"proj/src/rootonly.txt:1:needle nested rootonly"_s,
                                            u"proj/src/sub/deep_needle.txt:1:needle"_s};
    QTest::newRow("content below") << u"proj/src"_s << u"needle"_s << true << 0
                                   << QStringList{u"proj/src/important.tmp:1:needle important"_s,
                                                  u"proj/src/main.py:1:def needle():"_s,
                                                  u"proj/src/main.py:2:    return 'needle'"_s,
                                                  u"proj/src/main.py:3:needle 3"_s,
                                                  u"proj/src/rootonly.txt:1:needle nested rootonly"_s,
                                                  u"proj/src/sub/deep_needle.txt:1:needle"_s};
    QTest::newRow("content outside a repository") << u"plain"_s << u"needle"_s << true << 0
                                                  << QStringList{u"plain/a.txt:1:needle"_s, u"plain/keep.md:1:needle"_s};
    QTest::newRow("content, UTF-8") << u"proj"_s << u"café"_s << true << 0 << QStringList{u"proj/café_needle.txt:1:needle café"_s};
    QTest::newRow("content, case-sensitive") << u"proj"_s << u"NEEDLE"_s << true << 0 << QStringList{u"proj/Needle_Upper.TXT:1:NEEDLE upper"_s};
    QTest::newRow("regex") << u"proj/src"_s << uR"(^needle \d$)"_s << true << 8
                           << QStringList{u"proj/src/main.py:3:needle 3"_s, u"proj/src/main.py:4:needle 4"_s};
}

void TestSearch::search()
{
    QFETCH(QString, root);
    QFETCH(QString, text);
    QFETCH(bool, content);
    QFETCH(int, options);
    QFETCH(QStringList, expected);
    Search::Query q;
    q.root = root;
    q.text = text;
    q.content = content;
    q.hidden = options & 1;
    q.skipSecrets = !(options & 1);
    q.match = options & 2 ? Search::Match::Glob : options & 4 ? Search::Match::Fuzzy : Search::Match::Substring;
    q.regex = options & 8;
    QCOMPARE(run(q), expected);
}

void TestSearch::limit()
{
    Search::Query q;
    q.root = u"proj"_s;
    q.text = u"needle"_s;
    q.limit = 3;
    QCOMPARE(run(q).size(), 3);
    q.content = true;
    q.limit = 2;
    QCOMPARE(run(q).size(), 2);
}

void TestSearch::cancel()
{
    for (int d = 0; d < 50; ++d) {
        QVERIFY(QDir().mkpath(m_root + u"many/%1"_s.arg(d)));
        for (int i = 0; i < 200; ++i)
            QVERIFY(QFile(m_root + u"many/%1/%2.txt"_s.arg(d).arg(i)).open(QIODevice::WriteOnly));
    }
    Search::Query q;
    q.root = m_root + u"many"_s;
    q.text = u"txt"_s;
    q.limit = 1 << 30;
    QFuture<Search::Hit> f = Search::start(q);
    f.cancel();
    QElapsedTimer t;
    t.start();
    f.waitForFinished();
    QVERIFY(t.elapsed() < 5000);
    // A newer search started right after runs to the end.
    q.root = u"many"_s;
    QCOMPARE(run(q).size(), 10000);
}

QTEST_GUILESS_MAIN(TestSearch)
#include "tst_search.moc"
