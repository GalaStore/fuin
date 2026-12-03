// SPDX-License-Identifier: MIT
#include "Search.h"
#include "../ai/SecretGuard.h"
#include "../platform/DirListerBackend.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPromise>
#include <QRegularExpression>
#include <QThread>
#include <QThreadPool>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace Qt::StringLiterals;

namespace Search {
namespace {

constexpr qint64 kMapAbove = 4 << 20; // smaller files are read into a reused buffer, which beats mapping them

// Kinds of ignore files, highest precedence first: the first kind with a matching rule decides, as in fd and ripgrep.
enum Kind { Custom, DotIgnore, GitIgnore, GitExclude, GitGlobal, Kinds };

struct Rule {
    QString literal; // the pattern when it has no wildcards
    QRegularExpression rx;
    bool negate = false;
    bool dirOnly = false;
    bool anchored = false; // matched against the path from the ignore file's folder, not the name alone

    bool matches(QStringView s) const { return literal.isEmpty() ? rx.matchView(s).hasMatch() : s == literal; }
};

// gitignore's wildcards as a regular expression: * and ? stop at /, ** spans folders.
QString globToRegex(QStringView g)
{
    QString rx = u"^"_s;
    for (qsizetype i = 0; i < g.size(); ++i) {
        const QChar c = g[i];
        if (c == u'*' && i + 1 < g.size() && g[i + 1] == u'*' && (i == 0 || g[i - 1] == u'/')) {
            if (i + 2 == g.size()) {
                rx += u".*"_s;
                break;
            }
            if (g[i + 2] == u'/') {
                rx += u"(?:.*/)?"_s;
                i += 2;
                continue;
            }
        }
        if (c == u'*') {
            rx += u"[^/]*"_s;
        } else if (c == u'?') {
            rx += u"[^/]"_s;
        } else if (c == u'\\' && i + 1 < g.size()) {
            rx += QRegularExpression::escape(g.sliced(++i, 1));
        } else if (const qsizetype end = g.indexOf(u']', i + 2); c == u'[' && end > 0) {
            QStringView set = g.sliced(i + 1, end - i - 1);
            rx += u'[';
            if (set.startsWith(u'!')) {
                rx += u'^';
                set = set.sliced(1);
            }
            rx += set.toString().replace(u"\\"_s, u"\\\\"_s) + u']';
            i = end;
        } else {
            rx += QRegularExpression::escape(QStringView(&c, 1));
        }
    }
    return rx + u'$';
}

bool parseRule(QString line, Rule &r)
{
    if (line.endsWith(u'\r'))
        line.chop(1);
    while (line.endsWith(u' ') && !line.endsWith(u"\\ "_s))
        line.chop(1);
    if (line.isEmpty() || line.startsWith(u'#'))
        return false;
    if (line.startsWith(u'!')) {
        r.negate = true;
        line.remove(0, 1);
    } else if (line.startsWith(u"\\!"_s) || line.startsWith(u"\\#"_s)) {
        line.remove(0, 1);
    }
    if (line.endsWith(u'/')) {
        r.dirOnly = true;
        line.chop(1);
    }
    r.anchored = line.contains(u'/');
    if (line.startsWith(u'/'))
        line.remove(0, 1);
    if (line.isEmpty())
        return false;
    if (line.contains(u'*') || line.contains(u'?') || line.contains(u'[') || line.contains(u'\\')) {
        r.rx.setPattern(globToRegex(line));
        r.rx.optimize(); // before the workers share it
        return r.rx.isValid();
    }
    r.literal = line;
    return true;
}

QList<Rule> readRules(const QString &path)
{
    QList<Rule> rules;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return rules;
    for (const QByteArray &line : f.readAll().split('\n'))
        if (Rule r; parseRule(QString::fromUtf8(line), r))
            rules.append(r);
    return rules;
}

// shortcut: takes the last excludesFile line of either git config file and ignores sections and includes; parse
// git's config fully if someone keeps it elsewhere.
QString globalExcludesFile()
{
    const QString home = QDir::homePath();
    QString xdg = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (xdg.isEmpty())
        xdg = home + u"/.config"_s;
    QString path = xdg + u"/git/ignore"_s;
    static const QRegularExpression rx(uR"rx(^\s*excludesfile\s*=\s*"?(.*?)"?\s*$)rx"_s,
                                       QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
    for (const QString &config : {xdg + u"/git/config"_s, home + u"/.gitconfig"_s}) {
        QFile f(config);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        for (auto it = rx.globalMatch(QString::fromUtf8(f.readAll())); it.hasNext();)
            path = it.next().captured(1);
    }
    if (path.startsWith(u"~/"_s))
        path.replace(0, 1, home);
    return path;
}

// The rules that apply in one folder and below, chained to those of the folders above.
struct Ignores {
    std::shared_ptr<const Ignores> parent;
    QString base; // with a trailing slash
    QList<Rule> rules[Kinds];
    bool inRepo = false;
};

bool ignored(const Ignores *top, const QString &path, QStringView name, bool dir)
{
    if (!top)
        return false;
    for (int k = 0; k < Kinds && (k < GitIgnore || top->inRepo); ++k) {
        for (const Ignores *n = top; n; n = n->parent.get()) {
            const QStringView rel = QStringView(path).sliced(n->base.size());
            for (auto r = n->rules[k].crbegin(); r != n->rules[k].crend(); ++r)
                if ((dir || !r->dirOnly) && r->matches(r->anchored ? rel : name))
                    return !r->negate;
        }
    }
    return false;
}

enum Has { HasGit = 1, HasGitIgnore = 2, HasDotIgnore = 4, HasCustom = 8 };

QString toText(QByteArrayView line) { return QString::fromUtf8(line); }
QString toText(QStringView line) { return line.toString(); }

QString withSlash(const QString &path)
{
    return path.endsWith(u'/') ? path : path + u'/';
}

QThreadPool *pool()
{
    static QThreadPool *p = [] {
        auto *threads = new QThreadPool(QCoreApplication::instance());
        threads->setMaxThreadCount(QThread::idealThreadCount());
        return threads;
    }();
    return p;
}

struct Item {
    QString path;
    std::shared_ptr<const Ignores> ignores; // a folder's
    platform::FileEntry file;               // a file whose content is searched
    bool isDir = true;
};

class Job
{
public:
    explicit Job(const Query &query)
        : m_q(query)
        , m_custom(m_q.content ? u".rgignore"_s : u".fdignore"_s)
        , m_global(readRules(globalExcludesFile()))
        , m_queues(pool()->maxThreadCount())
        , m_running(int(m_queues.size()))
    {
        if (m_q.content && m_q.regex) {
            m_rx.setPattern(m_q.text);
            m_rx.setPatternOptions(QRegularExpression::MultilineOption);
        } else if (!m_q.content && m_q.match == Match::Glob) {
            m_rx = QRegularExpression::fromWildcard(m_q.text, Qt::CaseInsensitive);
        }
        m_rx.optimize(); // compiles once here rather than racing in every worker
        m_needle = m_q.text.toUtf8();
        m_folded = m_q.text.toCaseFolded();
    }

    QPromise<Hit> promise;
    int workers() const { return int(m_queues.size()); }

    void begin()
    {
        std::shared_ptr<const Ignores> ign;
        // Rules from the folders above apply too; .gitignore files count from the repository's top folder down.
        QStringList above;
        for (QDir d(m_q.root); d.cdUp();)
            above.prepend(d.absolutePath());
        for (const QString &dir : std::as_const(above)) {
            const QString b = withSlash(dir);
            int has = 0;
            has |= QFileInfo::exists(b + u".git"_s) ? HasGit : 0;
            has |= QFileInfo::exists(b + u".gitignore"_s) ? HasGitIgnore : 0;
            has |= QFileInfo::exists(b + u".ignore"_s) ? HasDotIgnore : 0;
            has |= QFileInfo::exists(b + m_custom) ? HasCustom : 0;
            ign = descend(b, ign, has);
        }
        push(0, {m_q.root, ign, {}, true});
    }

    void work(int me)
    {
        for (Item it; take(me, it);) {
            if (!stopped())
                it.isDir ? list(me, it) : grep(it);
            if (m_pending.fetch_sub(1) == 1)
                wake(true);
        }
        if (m_running.fetch_sub(1) == 1)
            promise.finish();
    }

private:
    struct Queue {
        std::mutex m;
        std::deque<Item> items;
    };

    bool stopped()
    {
        if (!m_stop && promise.isCanceled()) {
            m_stop = true;
            wake(true);
        }
        return m_stop;
    }

    void wake(bool all)
    {
        { std::lock_guard l(m_idle); }
        all ? m_wake.notify_all() : m_wake.notify_one();
    }

    void push(int me, Item &&it)
    {
        m_pending.fetch_add(1);
        {
            std::lock_guard l(m_queues[me].m);
            m_queues[me].items.push_back(std::move(it));
        }
        m_queued.fetch_add(1);
        wake(false);
    }

    // Newest work of its own first, which keeps a worker deep in one branch; else the oldest of another's.
    bool take(int me, Item &it)
    {
        const int n = workers();
        for (;;) {
            if (stopped())
                return false;
            for (int i = 0; i < n; ++i) {
                Queue &queue = m_queues[(me + i) % n];
                std::lock_guard l(queue.m);
                if (queue.items.empty())
                    continue;
                if (i == 0) {
                    it = std::move(queue.items.back());
                    queue.items.pop_back();
                } else {
                    it = std::move(queue.items.front());
                    queue.items.pop_front();
                }
                m_queued.fetch_sub(1);
                return true;
            }
            std::unique_lock l(m_idle);
            m_wake.wait(l, [this] { return m_queued > 0 || m_pending == 0 || m_stop; });
            if (m_pending == 0)
                return false;
        }
    }

    std::shared_ptr<const Ignores> descend(const QString &base, const std::shared_ptr<const Ignores> &parent, int has) const
    {
        const bool repoTop = has & HasGit;
        const bool inRepo = repoTop || (parent && parent->inRepo);
        if (!repoTop && !(has & (HasDotIgnore | HasCustom)) && !(inRepo && (has & HasGitIgnore)))
            return parent;
        auto n = std::make_shared<Ignores>();
        n->parent = parent;
        n->base = base;
        n->inRepo = inRepo;
        if (has & HasCustom)
            n->rules[Custom] = readRules(base + m_custom);
        if (has & HasDotIgnore)
            n->rules[DotIgnore] = readRules(base + u".ignore"_s);
        if (inRepo && (has & HasGitIgnore))
            n->rules[GitIgnore] = readRules(base + u".gitignore"_s);
        if (repoTop) {
            n->rules[GitExclude] = readRules(base + u".git/info/exclude"_s);
            if (!parent || !parent->inRepo)
                n->rules[GitGlobal] = m_global;
        }
        return n;
    }

    bool nameMatches(const QString &name) const
    {
        switch (m_q.match) {
        case Match::Substring:
            return name.contains(m_q.text, Qt::CaseInsensitive);
        case Match::Glob:
            return m_rx.matchView(name).hasMatch();
        case Match::Fuzzy:
            break;
        }
        qsizetype i = 0;
        for (const QChar c : name)
            if (i < m_folded.size() && c.toCaseFolded() == m_folded[i])
                ++i;
        return i == m_folded.size();
    }

    void list(int me, const Item &it)
    {
        thread_local QList<platform::FileEntry> entries;
        platform::listLocalDir(it.path, m_stop, [](platform::FileEntry &&e) { entries.append(std::move(e)); });
        const QString base = withSlash(it.path);
        int has = 0;
        for (const platform::FileEntry &e : std::as_const(entries)) {
            if (!e.name.startsWith(u'.'))
                continue;
            has |= e.name == ".git"_L1 ? HasGit : e.name == ".gitignore"_L1 ? HasGitIgnore : e.name == ".ignore"_L1 ? HasDotIgnore : 0;
            has |= e.name == m_custom ? HasCustom : 0;
        }
        const std::shared_ptr<const Ignores> ign = descend(base, it.ignores, has);
        QList<Hit> hits;
        for (platform::FileEntry &e : entries) {
            const bool dir = e.isDir && !e.isLink;
            if ((e.isHidden && !m_q.hidden) || e.name == ".git"_L1)
                continue;
            QString path = base + e.name;
            if (ignored(ign.get(), path, e.name, dir) || (m_q.skipSecrets && !dir && SecretGuard::isSecretName(e.name)))
                continue;
            if (!m_q.content && nameMatches(e.name))
                hits.append({e, 0, {}});
            if (dir)
                push(me, {std::move(path), ign, {}, true});
            else if (m_q.content && !e.isLink)
                push(me, {std::move(path), {}, std::move(e), false});
        }
        entries.clear();
        report(hits);
    }

    void grep(const Item &it)
    {
        QFile f;
#ifdef Q_OS_UNIX
        // O_NOFOLLOW: a link put in the file's place since the listing must not lead out of the searched folder.
        // O_NONBLOCK: nor may a FIFO there hang the search.
        const int fd = ::open(QFile::encodeName(it.path).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            return;
        if (struct stat st; fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || !f.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return;
        }
#else
        f.setFileName(it.path);
        if (!f.open(QIODevice::ReadOnly))
            return;
#endif
        const qint64 size = f.size();
        if (size <= 0)
            return;
        thread_local QByteArray buf;
        QByteArrayView data;
        if (size > kMapAbove) {
            const uchar *map = f.map(0, size);
            if (!map)
                return;
            data = {map, size};
        } else {
            buf.resize(size);
            const qint64 n = f.read(buf.data(), size);
            if (n <= 0)
                return;
            data = {buf.constData(), n};
        }
        if (data.contains('\0')) // binary, as ripgrep decides
            return;

        QList<Hit> hits;
        // Reports the line holding each match, at most once per line, counting lines as it goes.
        auto scan = [&](auto view, auto newline, auto find) {
            int line = 1;
            for (qsizetype from = 0, start = 0; hits.size() < m_q.maxPerFile && from < view.size();) {
                const qsizetype pos = find(from);
                if (pos < 0)
                    break;
                for (qsizetype nl; (nl = view.indexOf(newline, start)) >= 0 && nl < pos; start = nl + 1)
                    ++line;
                const qsizetype end = view.indexOf(newline, pos);
                const auto text = view.sliced(start, (end < 0 ? view.size() : end) - start);
                hits.append({it.file, line, toText(text)});
                if (end < 0)
                    break;
                from = start = end + 1;
                ++line;
            }
        };
        if (m_q.regex) {
            const QString text = QString::fromUtf8(data);
            scan(QStringView(text), u'\n', [&](qsizetype from) {
                const QRegularExpressionMatch m = m_rx.matchView(text, from);
                return m.hasMatch() ? m.capturedStart() : -1;
            });
        } else {
            scan(data, '\n', [&](qsizetype from) { return data.indexOf(m_needle, from); });
        }
        report(hits);
    }

    void report(QList<Hit> &hits)
    {
        if (hits.isEmpty())
            return;
        const int before = m_found.fetch_add(int(hits.size()));
        if (before + hits.size() >= m_q.limit) {
            hits.resize(qMax(0, m_q.limit - before));
            m_stop = true;
            wake(true);
        }
        if (!hits.isEmpty())
            promise.addResults(hits);
    }

    const Query m_q;
    const QString m_custom;
    const QList<Rule> m_global;
    QRegularExpression m_rx;
    QByteArray m_needle;
    QString m_folded;
    std::vector<Queue> m_queues;
    std::atomic_int m_running;
    std::atomic_int m_pending{0}; // pushed and not done yet
    std::atomic_int m_queued{0};  // pushed and not taken yet
    std::atomic_int m_found{0};
    std::atomic_bool m_stop{false};
    std::mutex m_idle;
    std::condition_variable m_wake;
};

}

QFuture<Hit> start(const Query &query)
{
    auto job = std::make_shared<Job>(query);
    job->promise.start();
    QFuture<Hit> future = job->promise.future();
    if (query.limit <= 0) {
        job->promise.finish();
        return future;
    }
    job->begin();
    for (int i = 0; i < job->workers(); ++i)
        pool()->start([job, i] { job->work(i); });
    return future;
}

}
