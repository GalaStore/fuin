// SPDX-License-Identifier: MIT
// The native engine for local files: copy, move, delete, mkdir, rename, the trash and undo on a worker thread.
#include "FileJobRunner.h"
#include "FileJobsBackend.h"
#include "Trash.h"
#include "TrashBackend.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QMimeDatabase>
#include <QTimer>

#include <algorithm>
#include <atomic>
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
    return fs::path(path.toStdWString());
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
    return QString::fromStdWString(p.native());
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

// The parent folder resolved, the name kept: a symlink is compared as itself, not as its target.
fs::path resolved(const fs::path &p)
{
    std::error_code ec;
    return fs::weakly_canonical(p.parent_path(), ec) / p.filename();
}

bool inside(const fs::path &path, const fs::path &folder)
{
    const fs::path p = resolved(path), f = resolved(folder);
    const auto [fi, pi] = std::mismatch(f.begin(), f.end(), p.begin(), p.end());
    return fi == f.end() && pi != p.end();
}

// "name (1).tar.gz", "name (2).tar.gz"… the first that does not exist.
fs::path freeName(const fs::path &p)
{
    const QString name = toQString(p.filename());
    const QString suffix = QMimeDatabase().suffixForFileName(name);
    const QString stem = suffix.isEmpty() ? name : name.chopped(suffix.size() + 1);
    std::error_code ec;
    for (int i = 1;; ++i) {
        const fs::path c = p.parent_path() / toPath(QStringLiteral("%1 (%2)").arg(stem).arg(i) + (suffix.isEmpty() ? QString() : u'.' + suffix));
        if (!fs::exists(fs::symlink_status(c, ec)))
            return c;
    }
}

// What a NativeJob (UI thread) and its worker thread share.
struct Shared {
    std::atomic_bool canceled = false;
    std::atomic_bool paused = false;
    std::atomic<qint64> bytes = 0, totalBytes = 0, items = 0, totalItems = 0;
    std::mutex mutex; // guards the rest
    std::condition_variable wake;
    fs::path current;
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

    bool fail(const QString &why, const fs::path &p)
    {
        if (!s.canceled)
            error = QCoreApplication::translate("FileJobRunner", "«%1»: %2").arg(toQString(p), why);
        return false;
    }
    bool fail(std::error_code ec, const fs::path &p) { return fail(QString::fromLocal8Bit(ec.message()), p); }

    // Blocks while paused.
    bool proceed()
    {
        if (s.paused) {
            std::unique_lock lock(s.mutex);
            s.wake.wait(lock, [this] { return !s.paused || s.canceled; });
        }
        return !s.canceled;
    }

    void record(const fs::path &src, const fs::path &result)
    {
        const std::lock_guard lock(s.mutex);
        s.done.append({toUrl(src), toUrl(result)});
    }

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
    void scan(const fs::path &p)
    {
        std::error_code ec;
        scan(fs::directory_entry(p, ec));
    }
    void countItem() { ++s.totalItems; }

    // fresh tells whether dst is new, not skipped or merged into an existing folder. dst changes when a conflict
    // is resolved with KeepBoth.
    bool copy(const fs::path &src, fs::path &dst, bool *fresh = nullptr)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(src, ec);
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
            for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
                fs::path child = dst / it->path().filename();
                if (!copy(it->path(), child))
                    return false;
            }
            if (ec)
                return fail(ec, src);
            // After the children: a read-only folder takes them, and their arrival does not change its time.
            if (step != Step::Merge) {
                fs::permissions(dst, st.permissions(), ec);
                if (const auto time = fs::last_write_time(src, ec); !ec)
                    fs::last_write_time(dst, time, ec);
            }
        }
        ++s.items;
        if (fresh)
            *fresh = step != Step::Merge;
        return true;
    }

    bool move(const fs::path &src, fs::path &dst, bool *fresh = nullptr)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(src, ec);
        if (ec)
            return fail(ec, src);
        setCurrent(src);
        Step step = Step::Retry;
        while (step == Step::Retry) {
            ec = renameNoReplace(src, dst);
            if (std::error_code e; ec == std::errc::cross_device_link && fs::exists(fs::symlink_status(dst, e)))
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
            for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
                fs::path child = dst / it->path().filename();
                if (!move(it->path(), child))
                    return false;
            }
            if (ec)
                return fail(ec, src);
            fs::remove(src, ec); // stays when something in it was skipped
            ++s.items;
            return true;
        }
        if (ec == std::errc::cross_device_link) {
            // Another volume: the source goes only once all of it is copied, every file checked for its full size.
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

    bool remove(const fs::path &p, bool counted = true)
    {
        if (!proceed())
            return false;
        std::error_code ec;
        if (fs::is_directory(fs::symlink_status(p, ec))) {
            setCurrent(p);
            for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
                if (!remove(it->path(), counted))
                    return false;
            if (ec)
                return fail(ec, p);
        }
        if (!fs::remove(p, ec) && ec)
            return fail(ec, p);
        s.items += counted;
        return true;
    }

    bool trash(const fs::path &p)
    {
        if (!proceed())
            return false;
        QFile f(toQString(p));
        if (!f.moveToTrash())
            return fail(f.errorString(), p);
        record(p, toPath(f.fileName()));
        ++s.items;
        return true;
    }

    bool putBack(const fs::path &trashed, fs::path orig)
    {
        std::error_code ec;
        fs::create_directories(orig.parent_path(), ec); // its folder may be gone since
        if (!move(trashed, orig))
            return false;
        if (!fs::exists(fs::symlink_status(trashed, ec)))
            forgetTrashed(toQString(trashed));
        return true;
    }

private:
    enum class Step { Retry, Merge, Skip, Stop };

    void setCurrent(const fs::path &p)
    {
        const std::lock_guard lock(s.mutex);
        s.current = p;
    }

    std::error_code create(const fs::path &src, const fs::file_status &st, const fs::path &dst)
    {
        std::error_code ec;
        if (fs::is_directory(st)) {
            if (!fs::create_directory(dst, ec) && !ec)
                ec = std::make_error_code(std::errc::file_exists);
        } else if (fs::is_symlink(st)) {
            const fs::path target = fs::read_symlink(src, ec);
            if (!ec)
                fs::create_symlink(target, dst, ec);
        } else if (fs::is_regular_file(st)) {
            const qint64 base = s.bytes;
            ec = copyFile(src, dst, [this, base](qint64 n) {
                s.bytes = base + n;
                return proceed();
            });
            if (std::error_code e; ec && ec != std::errc::file_exists)
                fs::remove(dst, e); // no partial file stays behind
        } else {
            ec = std::make_error_code(std::errc::not_supported); // a device, socket or pipe
        }
        return ec;
    }

    Job::Resolution ask(const fs::path &src, const fs::path &dst);

    // dst exists. Retry with dst changed (KeepBoth) or freed (Overwrite), Merge into the folder dst, or Skip.
    Step settle(const fs::path &src, fs::path &dst, bool isDir, bool moving)
    {
        std::error_code ec;
        if (resolved(src) == resolved(dst)) {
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
            if (isDir && fs::is_directory(fs::symlink_status(dst, ec)))
                return Step::Merge;
            if (inside(src, dst)) {
                fail(QCoreApplication::translate("FileJobRunner", "it is inside the item it would replace"), src);
                return Step::Stop;
            }
            if (fs::remove_all(dst, ec); ec) {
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
        fs::path current;
        {
            const std::lock_guard lock(m_s->mutex);
            current = m_s->current;
        }
        if (current != m_current && !current.empty()) {
            m_current = current;
            Q_EMIT processing(toUrl(current));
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
    fs::path m_current;
};

Job::Resolution Engine::ask(const fs::path &src, const fs::path &dst)
{
    std::unique_lock lock(s.mutex);
    if (s.forAll)
        return *s.forAll;
    s.answer.reset();
    QMetaObject::invokeMethod(job, [job = job, src = toUrl(src), dst = toUrl(dst)] { Q_EMIT job->conflict(src, dst); }, Qt::QueuedConnection);
    s.wake.wait(lock, [this] { return s.answer || s.canceled; });
    return s.answer.value_or(Job::Skip);
}

using PathPairs = std::vector<std::pair<fs::path, fs::path>>;

Job *transfer(PathPairs pairs, bool moving)
{
    return new NativeJob([pairs = std::move(pairs), moving](Engine &e) {
        for (const auto &[src, dst] : pairs)
            moving ? e.countItem() : e.scan(src);
        for (auto [src, dst] : pairs) {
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
    PathPairs pairs;
    const fs::path dir = toPath(destDir);
    for (const QUrl &u : src) {
        const fs::path p = toPath(u);
        pairs.emplace_back(p, dir / p.filename());
    }
    return transfer(std::move(pairs), moving);
}

// Runs op on each path, after counting what is in them when scan is set.
template<typename Op>
Job *each(const QList<QUrl> &urls, bool scan, Op op)
{
    std::vector<fs::path> paths;
    for (const QUrl &u : urls)
        paths.push_back(toPath(u));
    return new NativeJob([paths = std::move(paths), scan, op](Engine &e) {
        for (const fs::path &p : paths)
            scan ? e.scan(p) : e.countItem();
        return std::all_of(paths.cbegin(), paths.cend(), [&](const fs::path &p) { return op(e, p); });
    });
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
                return e.fail(QCoreApplication::translate("FileJobRunner", "the trash has no record of where it came from"), trashed);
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
            e.scan(p);
        return std::all_of(paths.cbegin(), paths.cend(), [&](const fs::path &p) { return e.remove(p); });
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
    Job *job = each(urls, false, [](Engine &e, const fs::path &p) { return e.trash(p); });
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
    if (!destDir.isLocalFile() || !allLocal(src))
        return kioCopy(src, destDir);
#endif
    Job *job = transfer(src, destDir, false);
    UndoStack::instance()->record(UndoStack::Copy, job);
    return job;
}

Job *move(const QList<QUrl> &src, const QUrl &destDir)
{
#ifdef FUIN_WITH_KIO
    if (!destDir.isLocalFile() || !allLocal(src))
        return kioMove(src, destDir);
#endif
    Job *job = transfer(src, destDir, true);
    UndoStack::instance()->record(UndoStack::Move, job);
    return job;
}

Job *del(const QList<QUrl> &urls)
{
#ifdef FUIN_WITH_KIO
    if (!allLocal(urls))
        return kioDel(urls);
#endif
    return each(urls, true, [](Engine &e, const fs::path &p) { return e.remove(p); });
}

Job *mkdir(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!url.isLocalFile())
        return kioMkdir(url);
#endif
    Job *job = each({url}, false, [](Engine &e, const fs::path &p) {
        std::error_code ec;
        if (!fs::create_directory(p, ec))
            return e.fail(ec ? ec : std::make_error_code(std::errc::file_exists), p);
        e.record(p, p);
        return true;
    });
    UndoStack::instance()->record(UndoStack::Mkdir, job);
    return job;
}

Job *newFile(const QUrl &url)
{
#ifdef FUIN_WITH_KIO
    if (!url.isLocalFile())
        return kioNewFile(url);
#endif
    Job *job = each({url}, false, [](Engine &e, const fs::path &p) {
        QFile f(toQString(p));
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return e.fail(f.errorString(), p);
        e.record(p, p);
        return true;
    });
    UndoStack::instance()->record(UndoStack::NewFile, job);
    return job;
}

Job *rename(const QUrl &src, const QUrl &dst)
{
#ifdef FUIN_WITH_KIO
    if (!src.isLocalFile() || !dst.isLocalFile())
        return kioRename(src, dst);
#endif
    Job *job = transfer({{toPath(src), toPath(dst)}}, true);
    UndoStack::instance()->record(UndoStack::Rename, job);
    return job;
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
    PathPairs back;
    for (const auto &[src, result] : done) {
        results.append(result);
        involved << result << (kind == Move || kind == Rename ? src : result);
        back.emplace_back(toPath(result), toPath(src));
    }
#ifdef FUIN_WITH_KIO
    if (!allLocal(involved))
        return kioUndo(kind, done);
#endif
    switch (kind) {
    case Copy: // to the trash rather than gone: the copies may have been edited since
        return each(results, false, [](Engine &e, const fs::path &p) { return e.trash(p); });
    case Move:
    case Rename:
        return transfer(std::move(back), true);
    case Mkdir: // only while still empty
    case NewFile:
        return each(results, false, [](Engine &e, const fs::path &p) {
            std::error_code ec;
            return fs::remove(p, ec) || !ec || e.fail(ec, p);
        });
    case Trash:
        return putBack(std::move(back));
    }
    return nullptr;
}

}
