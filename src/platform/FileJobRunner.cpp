// SPDX-License-Identifier: MIT
// The native engine: copy, move, delete, mkdir, rename, the trash and undo on a worker thread, for local files and the
// remote file systems RemoteFs serves, in any mix.
#include "FileJobRunner.h"
#include "DirLister.h"
#include "FileJobsBackend.h"
#include "Paths.h"
#include "RemoteFs.h"
#include "Trash.h"
#include "TrashBackend.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMimeDatabase>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace platform {

namespace {

fs::path toPath(const QString &path)
{
#ifdef Q_OS_WIN
    return fs::path(paths::toLongPath(path).toStdWString());
#else
    return fs::path(QFile::encodeName(path).toStdString());
#endif
}

fs::path toPath(const QUrl &url)
{
    return toPath(url.adjusted(QUrl::StripTrailingSlash).toLocalFile());
}

QString toQString(const fs::path &p)
{
#ifdef Q_OS_WIN
    return paths::fromLongPath(QString::fromStdWString(p.native()));
#else
    return QFile::decodeName(p.c_str());
#endif
}

QUrl toUrl(const fs::path &p)
{
    return QUrl::fromLocalFile(toQString(p));
}

[[maybe_unused]] bool allLocal(const QList<QUrl> &urls)
{
    return std::all_of(urls.cbegin(), urls.cend(), [](const QUrl &u) { return u.isLocalFile(); });
}

[[maybe_unused]] bool allNative(const QList<QUrl> &urls)
{
    return std::all_of(urls.cbegin(), urls.cend(), [](const QUrl &u) { return u.isLocalFile() || RemoteFs::handles(u); });
}

QUrl child(QUrl dir, const QString &name)
{
    QString path = dir.path(QUrl::FullyDecoded);
    if (!path.endsWith(u'/'))
        path += u'/';
    dir.setPath(path + name, QUrl::DecodedMode);
    return dir;
}

// A local path, or a remote one: then fs::path only holds the server's '/' separated path.
struct Loc {
    std::shared_ptr<RemoteFs> fs; // null for a local path
    fs::path path;

    Loc operator/(const fs::path &name) const { return {fs, path / name}; }
    QString remote() const
    {
        QString p = toQString(path);
#ifdef Q_OS_WIN
        // shortcut: a remote name holding '\\' is taken as two on Windows.
        p.replace(u'\\', u'/');
#endif
        return p;
    }
    QUrl url() const { return fs ? fs->url(remote()) : toUrl(path); }
    QString display() const { return fs ? url().toDisplayString() : QDir::toNativeSeparators(toQString(path)); }
    bool sameFs(const Loc &o) const { return fs == o.fs; }
};

// The parent folder resolved, the name kept: a symlink is compared as itself, not as its target.
fs::path resolved(const Loc &l)
{
    if (l.fs)
        return l.path.lexically_normal();
    std::error_code ec;
    return fs::weakly_canonical(l.path.parent_path(), ec) / l.path.filename();
}

bool same(const Loc &a, const Loc &b)
{
    return a.sameFs(b) && resolved(a) == resolved(b);
}

bool inside(const Loc &path, const Loc &folder)
{
    if (!path.sameFs(folder))
        return false;
    const fs::path p = resolved(path), f = resolved(folder);
    const auto [fi, pi] = std::mismatch(f.begin(), f.end(), p.begin(), p.end());
    return fi == f.end() && pi != p.end();
}

fs::file_status status(const Loc &l, std::error_code &ec)
{
    if (!l.fs)
        return fs::symlink_status(l.path, ec);
    RemoteFs::Stat st;
    ec = l.fs->lstat(l.remote(), st);
    return st.status;
}

bool exists(const Loc &l)
{
    std::error_code ec;
    return fs::exists(status(l, ec));
}

// "name (1).tar.gz", "name (2).tar.gz"… the first that does not exist.
Loc freeName(const Loc &l)
{
    const QString name = toQString(l.path.filename());
    const QString suffix = QMimeDatabase().suffixForFileName(name);
    const QString stem = suffix.isEmpty() ? name : name.chopped(suffix.size() + 1);
    for (int i = 1;; ++i) {
        const Loc c{l.fs, l.path.parent_path() / toPath(QStringLiteral("%1 (%2)").arg(stem).arg(i) + (suffix.isEmpty() ? QString() : u'.' + suffix))};
        if (!exists(c))
            return c;
    }
}

std::error_code children(const Loc &l, const std::atomic_bool &canceled, std::vector<fs::path> &names)
{
    if (l.fs)
        return l.fs->list(l.remote(), canceled, [&](FileEntry &&e) { names.push_back(toPath(e.name)); });
    std::error_code ec;
    for (fs::directory_iterator it(l.path, ec), end; !ec && it != end; it.increment(ec))
        names.push_back(it->path().filename());
    return ec;
}

std::error_code makeDir(const Loc &l)
{
    if (l.fs)
        return l.fs->mkdir(l.remote());
    std::error_code ec;
    if (!fs::create_directory(l.path, ec) && !ec)
        ec = std::make_error_code(std::errc::file_exists);
    return ec;
}

// A file, a symlink or an empty folder; one already gone is no error.
std::error_code removeOne(const Loc &l)
{
    std::error_code ec;
    if (l.fs)
        return (ec = l.fs->remove(l.remote())) == std::errc::no_such_file_or_directory ? std::error_code() : ec;
    fs::remove(l.path, ec);
    return ec;
}

std::error_code moveNoReplace(const Loc &src, const Loc &dst)
{
    if (!src.sameFs(dst))
        return std::make_error_code(std::errc::cross_device_link);
    return src.fs ? src.fs->rename(src.remote(), dst.remote()) : renameNoReplace(src.path, dst.path);
}

// Copies a regular file's data, permissions and times to dst, which must not exist.
std::error_code copyData(const Loc &src, const Loc &dst, const std::function<bool(qint64)> &progress)
{
    if (!src.fs && !dst.fs)
        return copyFile(src.path, dst.path, progress);
    if (!src.fs)
        return upload(toQString(src.path), *dst.fs, dst.remote(), progress);
    if (!dst.fs)
        return download(*src.fs, src.remote(), toQString(dst.path), progress);
    // shortcut: between remote locations the data goes through a local temporary file; SFTP's copy-data extension
    // would keep it on the server where both ends are the same one.
    const QTemporaryDir tmp;
    if (!tmp.isValid())
        return std::make_error_code(std::errc::io_error);
    const QString local = tmp.filePath(QStringLiteral("data"));
    qint64 size = 0;
    std::error_code ec = download(*src.fs, src.remote(), local, [&](qint64 n) {
        size = n;
        return progress(n / 2);
    });
    return ec ? ec : upload(local, *dst.fs, dst.remote(), [&](qint64 n) { return progress(size / 2 + n / 2); });
}

// Permissions and modification time, as far as dst's file system keeps them.
void copyAttributes(const Loc &src, const fs::file_status &st, const Loc &dst)
{
    using namespace std::chrono;
    // libc++ has no clock_cast, and MSVC's file_clock no to_sys or from_sys.
#ifdef _LIBCPP_VERSION
    const auto toSys = [](fs::file_time_type t) { return file_clock::to_sys(t); };
    const auto fromSys = [](sys_seconds t) { return file_clock::from_sys(t); };
#else
    const auto toSys = [](fs::file_time_type t) { return clock_cast<system_clock>(t); };
    const auto fromSys = [](sys_seconds t) { return clock_cast<file_clock>(t); };
#endif
    std::error_code ec;
    if (!src.fs && !dst.fs) {
        fs::permissions(dst.path, st.permissions(), ec);
        if (const auto time = fs::last_write_time(src.path, ec); !ec)
            fs::last_write_time(dst.path, time, ec);
        return;
    }
    qint64 mtime = 0;
    if (src.fs) {
        RemoteFs::Stat rst;
        src.fs->lstat(src.remote(), rst);
        mtime = rst.mtime;
    } else if (const auto time = fs::last_write_time(src.path, ec); !ec) {
        mtime = duration_cast<seconds>(toSys(time).time_since_epoch()).count();
    }
    if (dst.fs) {
        dst.fs->setAttributes(dst.remote(), st.permissions(), mtime);
        return;
    }
    fs::permissions(dst.path, st.permissions(), ec);
    fs::last_write_time(dst.path, fromSys(sys_seconds(seconds(mtime))), ec);
}

// What a NativeJob (UI thread) and its worker thread share.
struct Shared {
    std::atomic_bool canceled = false;
    std::atomic_bool paused = false;
    std::atomic<qint64> bytes = 0, totalBytes = 0, items = 0, totalItems = 0;
    std::mutex mutex; // guards the rest
    std::condition_variable wake;
    Loc current;
    std::optional<Job::Resolution> answer, forAll;
    UrlPairs done;
};

class NativeJob;

// Runs on the worker thread. Every operation returns false once the job stops, on an error (in error) or canceled.
class Engine
{
public:
    Engine(Shared &s, NativeJob *job)
        : s(s)
        , job(job)
    {
    }

    QString error;

    bool fail(const QString &why, const QString &item)
    {
        if (!s.canceled)
            error = QCoreApplication::translate("FileJobRunner", "«%1»: %2").arg(item, why);
        return false;
    }
    bool fail(const QString &why, const Loc &l) { return fail(why, l.display()); }
    bool fail(std::error_code ec, const Loc &l) { return fail(QString::fromLocal8Bit(ec.message()), l); }

    // Connects to a remote location here, off the UI thread, asking the user if the server needs it.
    bool open(const QUrl &u, Loc &l)
    {
        if (u.isLocalFile()) {
            l = {nullptr, toPath(u)};
            return true;
        }
        QString why;
        l = {RemoteFs::get(u, why), toPath(u.adjusted(QUrl::StripTrailingSlash).path(QUrl::FullyDecoded))};
        return l.fs || fail(why, u.toDisplayString());
    }

    // Blocks while paused.
    bool proceed()
    {
        if (s.paused) {
            std::unique_lock lock(s.mutex);
            s.wake.wait(lock, [this] { return !s.paused || s.canceled; });
        }
        return !s.canceled;
    }

    void record(const Loc &src, const Loc &result)
    {
        const std::lock_guard lock(s.mutex);
        s.done.append({src.url(), result.url()});
    }

    void scan(const Loc &l)
    {
        std::error_code ec;
        if (!l.fs)
            return scan(fs::directory_entry(l.path, ec));
        ++s.totalItems;
        RemoteFs::Stat st;
        if (l.fs->lstat(l.remote(), st))
            return;
        if (fs::is_regular_file(st.status))
            s.totalBytes += st.size;
        else if (fs::is_directory(st.status))
            scanRemote(l);
    }
    void countItem() { ++s.totalItems; }

    // fresh tells whether dst is new, not skipped or merged into an existing folder. dst changes when a conflict
    // is resolved with KeepBoth.
    bool copy(const Loc &src, Loc &dst, bool *fresh = nullptr)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        const fs::file_status st = status(src, ec);
        if (ec)
            return fail(ec, src);
        setCurrent(src);
        Step step = Step::Retry;
        while (step == Step::Retry && (ec = create(src, st, dst)) == std::errc::file_exists)
            step = settle(src, dst, fs::is_directory(st), false);
        if (step == Step::Skip)
            return true;
        if (step == Step::Stop)
            return false;
        if (ec && step != Step::Merge)
            return fail(ec, src);
        if (fs::is_directory(st)) {
            std::vector<fs::path> names;
            if ((ec = children(src, s.canceled, names)))
                return fail(ec, src);
            for (const fs::path &name : names) {
                Loc child = dst / name;
                if (!copy(src / name, child))
                    return false;
            }
            // After the children: a read-only folder takes them, and their arrival does not change its time.
            if (step != Step::Merge)
                copyAttributes(src, st, dst);
        }
        ++s.items;
        if (fresh)
            *fresh = step != Step::Merge;
        return true;
    }

    bool move(const Loc &src, Loc &dst, bool *fresh = nullptr)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        const fs::file_status st = status(src, ec);
        if (ec)
            return fail(ec, src);
        setCurrent(src);
        Step step = Step::Retry;
        while (step == Step::Retry) {
            ec = moveNoReplace(src, dst);
            if (ec == std::errc::cross_device_link && exists(dst))
                ec = std::make_error_code(std::errc::file_exists);
            if (ec != std::errc::file_exists)
                break;
            step = settle(src, dst, fs::is_directory(st), true);
        }
        if (step == Step::Skip)
            return true;
        if (step == Step::Stop)
            return false;
        if (step == Step::Merge) {
            std::vector<fs::path> names;
            if ((ec = children(src, s.canceled, names)))
                return fail(ec, src);
            for (const fs::path &name : names) {
                Loc child = dst / name;
                if (!move(src / name, child))
                    return false;
            }
            removeOne(src); // stays when something in it was skipped
            ++s.items;
            return true;
        }
        if (ec == std::errc::cross_device_link) {
            // Another volume or server: the source goes only once all of it is copied, every file checked for its full size.
            scan(src);
            bool copied = false;
            if (!copy(src, dst, &copied))
                return false;
            if (copied && !remove(src, false))
                return false;
            if (fresh)
                *fresh = copied;
            return true;
        }
        if (ec)
            return fail(ec, src);
        ++s.items;
        if (fresh)
            *fresh = true;
        return true;
    }

    bool remove(const Loc &p, bool counted = true)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        if (fs::is_directory(status(p, ec))) {
            setCurrent(p);
            std::vector<fs::path> names;
            if ((ec = children(p, s.canceled, names)))
                return fail(ec, p);
            for (const fs::path &name : names)
                if (!remove(p / name, counted))
                    return false;
        }
        if ((ec = removeOne(p)))
            return fail(ec, p);
        s.items += counted;
        return true;
    }

    bool trash(const Loc &l)
    {
        if (!proceed())
            return false;
        if (l.fs)
            return fail(QCoreApplication::translate("FileJobRunner", "this server has no trash"), l);
        QFile f(toQString(l.path));
        if (!f.moveToTrash())
            return fail(f.errorString(), l);
        record(l, {nullptr, toPath(f.fileName())});
        ++s.items;
        return true;
    }

    bool putBack(const fs::path &trashed, const fs::path &orig)
    {
        std::error_code ec;
        fs::create_directories(orig.parent_path(), ec); // its folder may be gone since
        Loc dst{nullptr, orig};
        if (!move({nullptr, trashed}, dst))
            return false;
        if (!fs::exists(fs::symlink_status(trashed, ec)))
            forgetTrashed(toQString(trashed));
        return true;
    }

private:
    enum class Step { Retry, Merge, Skip, Stop };

    void scan(const fs::directory_entry &e)
    {
        std::error_code ec;
        ++s.totalItems;
        if (e.is_symlink(ec))
            return;
        if (e.is_regular_file(ec)) {
            if (const auto n = e.file_size(ec); !ec)
                s.totalBytes += qint64(n);
        } else if (e.is_directory(ec)) {
            for (fs::directory_iterator it(e.path(), ec), end; !ec && it != end && !s.canceled; it.increment(ec))
                scan(*it);
        }
    }
    // A listing has each entry's type and size: no stat per entry, which would cost a round trip each.
    void scanRemote(const Loc &dir)
    {
        std::vector<FileEntry> entries;
        dir.fs->list(dir.remote(), s.canceled, [&](FileEntry &&e) { entries.push_back(std::move(e)); });
        for (const FileEntry &e : entries) {
            if (s.canceled)
                return;
            ++s.totalItems;
            if (e.isDir && !e.isLink)
                scanRemote(dir / toPath(e.name));
            else if (!e.isLink)
                s.totalBytes += e.size;
        }
    }

    void setCurrent(const Loc &l)
    {
        const std::lock_guard lock(s.mutex);
        s.current = l;
    }

    std::error_code create(const Loc &src, const fs::file_status &st, const Loc &dst)
    {
        std::error_code ec;
        if (fs::is_directory(st)) {
            ec = makeDir(dst);
        } else if (fs::is_symlink(st) && !src.fs && !dst.fs) {
            const fs::path target = fs::read_symlink(src.path, ec);
            if (!ec)
                fs::create_symlink(target, dst.path, ec);
        } else if (fs::is_symlink(st)) {
            QString target;
            if (src.fs)
                ec = src.fs->readLink(src.remote(), target);
            else
                target = toQString(fs::read_symlink(src.path, ec));
            if (!ec && dst.fs)
                ec = dst.fs->symlink(target, dst.remote());
            else if (!ec)
                fs::create_symlink(toPath(target), dst.path, ec);
        } else if (fs::is_regular_file(st)) {
            const qint64 base = s.bytes;
            ec = copyData(src, dst, [this, base](qint64 n) {
                s.bytes = base + n;
                return proceed();
            });
            if (ec && ec != std::errc::file_exists)
                removeOne(dst); // no partial file stays behind
        } else {
            ec = std::make_error_code(std::errc::not_supported); // a device, socket or pipe
        }
        return ec;
    }

    Job::Resolution ask(const Loc &src, const Loc &dst);

    // dst exists. Retry with dst changed (KeepBoth) or freed (Overwrite), Merge into the folder dst, or Skip.
    Step settle(const Loc &src, Loc &dst, bool isDir, bool moving)
    {
        std::error_code ec;
        if (same(src, dst)) {
            if (moving)
                return Step::Skip;
            dst = freeName(dst); // a copy into its own folder
            return Step::Retry;
        }
        const Job::Resolution r = ask(src, dst);
        if (!proceed())
            return Step::Stop;
        switch (r) {
        case Job::Skip:
            return Step::Skip;
        case Job::KeepBoth:
            dst = freeName(dst);
            return Step::Retry;
        case Job::Overwrite:
            if (isDir && fs::is_directory(status(dst, ec)))
                return Step::Merge;
            if (inside(src, dst)) {
                fail(QCoreApplication::translate("FileJobRunner", "it is inside the item it would replace"), src);
                return Step::Stop;
            }
            if (dst.fs)
                return remove(dst, false) ? Step::Retry : Step::Stop;
            if (fs::remove_all(dst.path, ec); ec) {
                fail(ec, dst);
                return Step::Stop;
            }
            return Step::Retry;
        }
        return Step::Stop;
    }

    Shared &s;
    NativeJob *job;
};

class NativeJob final : public Job
{
public:
    using Body = std::function<bool(Engine &)>;

    explicit NativeJob(Body body)
    {
        connect(&m_timer, &QTimer::timeout, this, &NativeJob::tick);
        m_timer.start(200);
        m_clock.start();
        std::thread([s = m_s, job = this, body = std::move(body)] {
            Engine e(*s, job);
            const bool ok = body(e);
            QMetaObject::invokeMethod(job, [job, ok, error = e.error] { job->finish(ok, error); }, Qt::QueuedConnection);
        }).detach();
    }

    void cancel() override { set([this] { m_s->canceled = true; }); }
    void setPaused(bool paused) override { set([this, paused] { m_s->paused = paused; }); }
    void resolve(Resolution r, bool forAll) override
    {
        set([this, r, forAll] {
            m_s->answer = r;
            if (forAll)
                m_s->forAll = r;
        });
    }

private:
    template<typename F>
    void set(F f)
    {
        {
            const std::lock_guard lock(m_s->mutex);
            f();
        }
        m_s->wake.notify_all();
    }

    void tick()
    {
        // An item weighs like 64 KiB on top of its bytes, so that many small files move the bar too.
        constexpr qint64 kItem = 64 * 1024;
        const qint64 bytes = m_s->bytes;
        const qint64 now = bytes + m_s->items * kItem, total = m_s->totalBytes + m_s->totalItems * kItem;
        if (const int p = total ? int(std::min<qint64>(100, 100 * now / total)) : 0; p != m_percent) {
            m_percent = p;
            Q_EMIT percentChanged();
        }
        if (const qint64 ms = m_clock.restart(); ms > 0) {
            const qint64 rate = (bytes - m_lastBytes) * 1000 / ms, unitRate = (now - m_lastUnits) * 1000 / ms;
            m_rate = (m_rate * 3 + rate) / 4;
            m_unitRate = (m_unitRate * 3 + unitRate) / 4;
            m_lastBytes = bytes;
            m_lastUnits = now;
            Q_EMIT speed(m_rate, m_unitRate > 0 ? std::max<qint64>(0, total - now) / m_unitRate : -1);
        }
        Loc current;
        {
            const std::lock_guard lock(m_s->mutex);
            current = m_s->current;
        }
        if ((current.path != m_current.path || !current.sameFs(m_current)) && !current.path.empty()) {
            m_current = current;
            Q_EMIT processing(current.url());
        }
    }

    void finish(bool ok, const QString &error)
    {
        tick();
        m_timer.stop();
        {
            const std::lock_guard lock(m_s->mutex);
            m_done = m_s->done;
        }
        Q_EMIT finished(ok, ok ? QString() : error);
        deleteLater();
    }

    friend class Engine;
    std::shared_ptr<Shared> m_s = std::make_shared<Shared>();
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastBytes = 0, m_lastUnits = 0, m_rate = 0, m_unitRate = 0;
    Loc m_current;
};

Job::Resolution Engine::ask(const Loc &src, const Loc &dst)
{
    std::unique_lock lock(s.mutex);
    if (s.forAll)
        return *s.forAll;
    s.answer.reset();
    QMetaObject::invokeMethod(job, [job = job, src = src.url(), dst = dst.url()] { Q_EMIT job->conflict(src, dst); }, Qt::QueuedConnection);
    s.wake.wait(lock, [this] { return s.answer || s.canceled; });
    return s.answer.value_or(Job::Skip);
}

using PathPairs = std::vector<std::pair<fs::path, fs::path>>;

Job *transfer(UrlPairs pairs, bool moving)
{
    return new NativeJob([pairs = std::move(pairs), moving](Engine &e) {
        std::vector<std::pair<Loc, Loc>> locs;
        for (const auto &[src, dst] : pairs)
            if (Loc a, b; e.open(src, a) && e.open(dst, b))
                locs.emplace_back(std::move(a), std::move(b));
            else
                return false;
        for (const auto &[src, dst] : locs)
            moving ? e.countItem() : e.scan(src);
        for (auto [src, dst] : locs) {
            if (inside(dst, src))
                return e.fail(QCoreApplication::translate("FileJobRunner", "a folder cannot go inside itself"), src);
            bool fresh = false;
            if (!(moving ? e.move(src, dst, &fresh) : e.copy(src, dst, &fresh)))
                return false;
            if (fresh)
                e.record(src, dst);
        }
        return true;
    });
}

Job *transfer(const QList<QUrl> &src, const QUrl &destDir, bool moving)
{
    UrlPairs pairs;
    for (const QUrl &u : src)
        pairs.append({u, child(destDir, u.adjusted(QUrl::StripTrailingSlash).fileName(QUrl::FullyDecoded))});
    return transfer(std::move(pairs), moving);
}

// Runs op on each item, after counting what is in them when scan is set.
template<typename Op>
Job *each(const QList<QUrl> &urls, bool scan, Op op)
{
    return new NativeJob([urls, scan, op](Engine &e) {
        std::vector<Loc> locs;
        for (const QUrl &u : urls)
            if (Loc l; e.open(u, l))
                locs.push_back(std::move(l));
            else
                return false;
        for (const Loc &l : locs)
            scan ? e.scan(l) : e.countItem();
        return std::all_of(locs.cbegin(), locs.cend(), [&](const Loc &l) { return op(e, l); });
    });
}

QList<QUrl> parents(const QList<QUrl> &urls)
{
    QList<QUrl> out;
    for (const QUrl &u : urls)
        out.append(DirLister::upUrl(u));
    return out;
}

// Lists showing a remote folder the job changes update when it finishes: nothing else tells them.
Job *refreshing(Job *job, const QList<QUrl> &folders)
{
    QList<QUrl> remote;
    for (const QUrl &u : folders)
        if (RemoteFs::handles(u))
            remote.append(u.adjusted(QUrl::StripTrailingSlash));
    if (!remote.isEmpty())
        QObject::connect(job, &Job::finished, job, [remote] { DirLister::remoteChanged(remote); });
    return job;
}

// Moves trashed items back, each to the path paired with it or, when that is empty, to where the trash recorded.
Job *putBack(PathPairs pairs)
{
    Job *job = new NativeJob([pairs = std::move(pairs)](Engine &e) {
        for (size_t i = 0; i < pairs.size(); ++i)
            e.countItem();
        for (auto [trashed, orig] : pairs) {
            if (orig.empty())
                orig = toPath(trashOrigin(toQString(trashed)));
            if (orig.empty())
                return e.fail(QCoreApplication::translate("FileJobRunner", "the trash has no record of where it came from"), Loc{nullptr, trashed});
            if (!e.putBack(trashed, orig))
                return false;
        }
        return true;
    });
#ifdef FUIN_WITH_KIO
    QObject::connect(job, &Job::finished, kioTrashChanged);
#endif
    return job;
}

// dirs runs on the worker thread: finding the trash folders stats every mounted volume.
Job *emptyTrash(std::function<QStringList()> dirs)
{
    return new NativeJob([dirs = std::move(dirs)](Engine &e) {
        std::vector<fs::path> paths;
        for (const QString &p : trashContents(dirs()))
            paths.push_back(toPath(p));
        for (const fs::path &p : paths)
            e.scan(Loc{nullptr, p});
        return std::all_of(paths.cbegin(), paths.cend(), [&](const fs::path &p) { return e.remove({nullptr, p}); });
    });
}

}

Job *emptyTrashDirs(const QStringList &dirs)
{
    return emptyTrash([dirs] { return dirs; });
}

namespace Trash {

Job *trash(const QList<QUrl> &urls)
{
#ifdef FUIN_WITH_KIO
    if (!allLocal(urls))
        return kioTrash(urls);
#endif
    Job *job = each(urls, false, [](Engine &e, const Loc &l) { return e.trash(l); });
    UndoStack::instance()->record(UndoStack::Trash, job);
#ifdef FUIN_WITH_KIO
    QObject::connect(job, &Job::finished, kioTrashChanged);
#endif
    return job;
}

Job *restore(const QList<QUrl> &trashUrls)
{
#ifdef FUIN_WITH_KIO
    if (!allLocal(trashUrls))
        return kioRestore(trashUrls);
#endif
    PathPairs pairs;
    for (const QUrl &u : trashUrls)
        pairs.emplace_back(toPath(u), fs::path());
    return putBack(std::move(pairs));
}

Job *empty()
{
#ifdef FUIN_WITH_KIO
    return kioEmptyTrash();
#else
    return emptyTrash(trashDirs);
#endif
}

}

namespace FileJobRunner {

Job *copy(const QList<QUrl> &src, const QUrl &destDir)
{
#ifdef FUIN_WITH_KIO
    if (!allNative(src + QList<QUrl>{destDir}))
        return kioCopy(src, destDir);
#endif
    Job *job = transfer(src, destDir, false);
    UndoStack::instance()->record(UndoStack::Copy, job);
    return refreshing(job, {destDir});
}

Job *move(const QList<QUrl> &src, const QUrl &destDir)
{
#ifdef FUIN_WITH_KIO
    if (!allNative(src + QList<QUrl>{destDir}))
        return kioMove(src, destDir);
#endif
    Job *job = transfer(src, destDir, true);
    UndoStack::instance()->record(UndoStack::Move, job);
    return refreshing(job, parents(src) << destDir);
}

Job *del(const QList<QUrl> &urls)
{
#ifdef FUIN_WITH_KIO
    if (!allNative(urls))
        return kioDel(urls);
#endif
    return refreshing(each(urls, true, [](Engine &e, const Loc &l) { return e.remove(l); }), parents(urls));
}

Job *mkdir(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!allNative({url}))
        return kioMkdir(url);
#endif
    Job *job = each({url}, false, [](Engine &e, const Loc &l) {
        if (const std::error_code ec = makeDir(l))
            return e.fail(ec, l);
        e.record(l, l);
        return true;
    });
    UndoStack::instance()->record(UndoStack::Mkdir, job);
    return refreshing(job, parents({url}));
}

Job *newFile(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!allNative({url}))
        return kioNewFile(url);
#endif
    Job *job = each({url}, false, [](Engine &e, const Loc &l) {
        if (l.fs) {
            constexpr auto perms = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
            if (const std::error_code ec = l.fs->write(l.remote(), perms, [](char *, qint64) { return qint64(0); }))
                return e.fail(ec, l);
        } else if (QFile f(toQString(l.path)); !f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            return e.fail(f.errorString(), l);
        }
        e.record(l, l);
        return true;
    });
    UndoStack::instance()->record(UndoStack::NewFile, job);
    return refreshing(job, parents({url}));
}

Job *rename(const QUrl &src, const QUrl &dst)
{
#ifdef FUIN_WITH_KIO
    if (!allNative({src, dst}))
        return kioRename(src, dst);
#endif
    Job *job = transfer({{src, dst}}, true);
    UndoStack::instance()->record(UndoStack::Rename, job);
    return refreshing(job, parents({src, dst}));
}

}

UndoStack *UndoStack::instance()
{
    static auto *self = new UndoStack(QCoreApplication::instance());
    return self;
}

void UndoStack::record(Kind kind, Job *job)
{
    connect(job, &Job::finished, this, [this, kind, job] {
        if (job->done().isEmpty())
            return;
        m_entries.append({kind, job->done()});
        Q_EMIT changed();
    });
}

Job *UndoStack::undo()
{
    if (m_entries.isEmpty())
        return nullptr;
    const auto [kind, done] = m_entries.takeLast();
    Q_EMIT changed();
    QList<QUrl> results, involved;
    UrlPairs back;
    for (const auto &[src, result] : done) {
        results.append(result);
        involved << result << (kind == Move || kind == Rename ? src : result);
        back.append({result, src});
    }
#ifdef FUIN_WITH_KIO
    if (!allNative(involved))
        return kioUndo(kind, done);
#endif
    switch (kind) {
    case Copy: // to the trash rather than gone: the copies may have been edited since; a server has no trash
        return refreshing(each(results, false, [](Engine &e, const Loc &l) { return l.fs ? e.remove(l) : e.trash(l); }), parents(results));
    case Move:
    case Rename:
        return refreshing(transfer(std::move(back), true), parents(involved));
    case Mkdir: // only while still empty
    case NewFile:
        return refreshing(each(results, false, [](Engine &e, const Loc &l) {
            const std::error_code ec = removeOne(l);
            return !ec || e.fail(ec, l);
        }), parents(results));
    case Trash: {
        PathPairs paths;
        for (const auto &[result, src] : back)
            paths.emplace_back(toPath(result), toPath(src));
        return putBack(std::move(paths));
    }
    }
    return nullptr;
}

}
