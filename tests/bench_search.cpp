// SPDX-License-Identifier: MIT
// Times the search engine against fd and ripgrep, run as fuin_search used to run them, on a generated corpus:
// names over 100 000 files, content over 20 000 files of 8 KiB. Warm cache, median of 7 runs after one warm-up.
// Fails when a name or literal content search takes more than 1.5 times the external tool. Skipped without fd or rg.
#include "fs/Search.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <random>

using namespace Qt::StringLiterals;

namespace {

constexpr int kRuns = 7;

struct Timed {
    double ms;
    qsizetype results;
};

Timed median(const std::function<qsizetype()> &run)
{
    run();
    QList<double> times;
    qsizetype results = 0;
    for (int i = 0; i < kRuns; ++i) {
        QElapsedTimer t;
        t.start();
        results = run();
        times << t.nsecsElapsed() / 1e6;
    }
    std::sort(times.begin(), times.end());
    return {times[kRuns / 2], results};
}

qsizetype tool(const QString &exe, const QStringList &args)
{
    QProcess p;
    p.start(exe, args);
    p.waitForFinished(-1);
    return p.readAllStandardOutput().count('\n');
}

qsizetype engine(const Search::Query &q)
{
    QFuture<Search::Hit> f = Search::start(q);
    f.waitForFinished();
    return f.resultCount();
}

bool write(const QString &path, const QByteArray &data)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString fd = QStandardPaths::findExecutable(u"fd"_s), rg = QStandardPaths::findExecutable(u"rg"_s);
    if (fd.isEmpty() || rg.isEmpty()) {
        std::printf("fd or rg is not installed: skipped\n");
        return 77;
    }
    QTemporaryDir home(u"/tmp/fuin-bench-search-XXXXXX"_s);
    if (!home.isValid())
        return 1;
    // Neither the user's git excludes nor their ripgrep config may change the runs.
    qputenv("HOME", QFile::encodeName(home.path()));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(home.filePath(u".config"_s)));
    qunsetenv("RIPGREP_CONFIG_PATH");

    std::mt19937 rnd(29);
    const char *words[] = {"alpha", "beta", "gamma", "delta", "model", "view", "data", "file", "core", "test", "util", "main",
                           "parse", "load", "save", "index", "cache", "event", "item", "list", "node", "tree", "path", "query"};
    auto word = [&] { return QByteArray(words[rnd() % std::size(words)]); };

    // 10 x 10 x 10 folders of 100 files in a git repository, 1 name in 100 holding the needle.
    const QString names = home.filePath(u"names"_s);
    QDir().mkpath(names + u"/.git"_s);
    write(names + u"/.gitignore"_s, "*.o\n");
    for (int a = 0; a < 10; ++a)
        for (int b = 0; b < 10; ++b)
            for (int c = 0; c < 10; ++c) {
                const QString dir = names + u"/%1_%2/%3_%4/%5_%6"_s.arg(QString::fromLatin1(word())).arg(a).arg(QString::fromLatin1(word())).arg(b).arg(QString::fromLatin1(word())).arg(c);
                QDir().mkpath(dir);
                for (int i = 0; i < 100; ++i) {
                    const QByteArray name = word() + '_' + (rnd() % 100 ? word() : QByteArray("needle")) + '_' + QByteArray::number(i) + (i % 10 ? ".txt" : ".o");
                    write(dir + u'/' + QString::fromLatin1(name), {});
                }
            }

    // 20 folders of 1 000 text files of 8 KiB, 1 file in 50 holding the needle once.
    const QString texts = home.filePath(u"texts"_s);
    for (int d = 0; d < 20; ++d) {
        const QString dir = texts + u"/dir%1"_s.arg(d);
        QDir().mkpath(dir);
        for (int i = 0; i < 1000; ++i) {
            QByteArray data;
            while (data.size() < 8192)
                data += word() + (rnd() % 12 ? " " : "\n");
            if (rnd() % 50 == 0)
                data.insert(rnd() % data.size(), " needle_" + word() + "7 ");
            write(dir + u"/f%1.txt"_s.arg(i), data);
        }
    }

    Search::Query name;
    name.root = names;
    name.text = u"needle"_s;
    name.limit = 1 << 30;
    Search::Query literal;
    literal.root = texts;
    literal.text = u"needle_"_s;
    literal.content = true;
    literal.limit = 1 << 30;
    Search::Query regex = literal;
    regex.text = u"needle_[a-z]+[0-9]"_s;
    regex.regex = true;

    struct Case {
        const char *label;
        Timed external, ours;
        bool gated;
    };
    const Case cases[] = {
        {"names, 100k files (fd)", median([&] { return tool(fd, {u"--absolute-path"_s, u"--color"_s, u"never"_s, u"--ignore-case"_s, u"--fixed-strings"_s, u"--"_s, name.text, names}); }),
         median([&] { return engine(name); }), true},
        {"content, literal (rg)", median([&] { return tool(rg, {u"-n"_s, u"--max-count=3"_s, u"-F"_s, u"--color=never"_s, u"--"_s, literal.text, texts}); }),
         median([&] { return engine(literal); }), true},
        {"content, regex (rg)", median([&] { return tool(rg, {u"-n"_s, u"--max-count=3"_s, u"--color=never"_s, u"--"_s, regex.text, texts}); }),
         median([&] { return engine(regex); }), false},
    };
    int failures = 0;
    std::printf("%-26s %10s %10s %7s %9s\n", "case", "external", "fuin", "ratio", "results");
    for (const Case &c : cases) {
        const double ratio = c.ours.ms / c.external.ms;
        const bool wrong = c.ours.results != c.external.results;
        const bool slow = c.gated && ratio > 1.5;
        failures += wrong || slow;
        std::printf("%-26s %8.1f ms %7.1f ms %6.2fx %9lld%s%s\n", c.label, c.external.ms, c.ours.ms, ratio, qlonglong(c.ours.results),
                    wrong ? qPrintable(u"  WRONG RESULT (external: %1)"_s.arg(c.external.results)) : "", slow ? "  TOO SLOW" : "");
    }
    return failures ? 1 : 0;
}
