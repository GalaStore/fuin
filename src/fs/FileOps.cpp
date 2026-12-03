// SPDX-License-Identifier: MIT
#include "FileOps.h"
#include "../app/Config.h"
#include "../app/Format.h"
#include "../platform/Clipboard.h"
#include "../platform/DefaultApps.h"
#include "../platform/Launcher.h"
#include "../platform/Paths.h"
#include "../platform/Recents.h"
#include "../platform/Terminal.h"
#include "../platform/Trash.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QMimeData>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>

#include <memory>

FileOps::FileOps(QObject *parent)
    : QObject(parent)
{
    connect(platform::UndoStack::instance(), &platform::UndoStack::changed, this, &FileOps::undoChanged);
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, &FileOps::clipboardChanged);
}

QUrl FileOps::toUrl(const QString &s)
{
    QUrl u(s);
    if (u.scheme().size() <= 1) // "C:/x" parses with the scheme "c"
        u = QUrl::fromLocalFile(Config::expand(s));
    return u;
}

QList<QUrl> FileOps::toUrls(const QStringList &urls)
{
    QList<QUrl> out;
    for (const QString &s : urls)
        if (!s.isEmpty())
            out << toUrl(s);
    return out;
}

bool FileOps::canUndo() const { return platform::UndoStack::instance()->canUndo(); }

QString FileOps::undoText() const
{
    if (!canUndo())
        return {};
    switch (platform::UndoStack::instance()->kind()) {
    case platform::UndoStack::Copy:
        return tr("Copy");
    case platform::UndoStack::Move:
        return tr("Move");
    case platform::UndoStack::Rename:
        return tr("Rename");
    case platform::UndoStack::Mkdir:
        return tr("Create folder");
    case platform::UndoStack::NewFile:
        return tr("Create file");
    case platform::UndoStack::Trash:
        return tr("Move to the trash");
    }
    return {};
}

void FileOps::undo()
{
    if (platform::Job *job = platform::UndoStack::instance()->undo())
        track(job, tr("Undoing"), tr("Undone"), false);
}

QString FileOps::humanSize(double bytes) const
{
    return Format::dataSize(qint64(qMax(0.0, bytes)));
}

// ---------------------------------------------------------------- job tracking

void FileOps::track(platform::Job *job, const QString &label, const QString &doneText, bool undoable)
{
    job->setProperty("fuinLabel", label);
    m_jobs.insert(job);
    connect(job, &platform::Job::percentChanged, this, &FileOps::recompute);
    connect(job, &platform::Job::speed, this, [this](qint64 bps, qint64 secondsLeft) {
        m_speed = bps ? Format::dataSize(bps) + QStringLiteral("/s") : QString();
        if (bps && secondsLeft >= 0)
            m_speed += QStringLiteral(" · ")
                + (secondsLeft < 60 ? tr("%n s left", nullptr, int(secondsLeft)) : tr("%n min left", nullptr, int((secondsLeft + 59) / 60)));
        Q_EMIT progressChanged();
    });
    connect(job, &platform::Job::conflict, this, [this, job](const QUrl &src, const QUrl &dst) {
        m_conflicts.append({job, src, dst});
        if (m_conflicts.size() == 1)
            Q_EMIT conflictChanged();
    });
    connect(job, &platform::Job::processing, this, [this, job, label](const QUrl &src) {
        job->setProperty("fuinLabel", label + QStringLiteral(" · ") + src.fileName());
        recompute();
    });
    connect(job, &platform::Job::finished, this, [this, job, doneText, undoable](bool ok, const QString &error) {
        m_jobs.remove(job);
        if (m_jobs.isEmpty())
            m_paused = false;
        if (m_conflicts.removeIf([job](const Conflict &c) { return c.job == job; }))
            Q_EMIT conflictChanged();
        if (!error.isEmpty())
            Q_EMIT notify(error, QStringLiteral("error"), false);
        else if (ok && !doneText.isEmpty())
            Q_EMIT notify(doneText, QStringLiteral("ok"), undoable);
        recompute();
    });
    if (m_paused)
        job->setPaused(true);
    recompute();
}

void FileOps::recompute()
{
    if (m_jobs.isEmpty()) {
        m_label.clear();
        m_progress = 0;
        m_speed.clear();
    } else {
        qreal sum = 0;
        for (const platform::Job *j : std::as_const(m_jobs))
            sum += j->percent();
        m_progress = sum / (100.0 * m_jobs.size());
        m_label = (*m_jobs.cbegin())->property("fuinLabel").toString();
    }
    Q_EMIT progressChanged();
}

void FileOps::cancelAll()
{
    const auto jobs = m_jobs;
    for (platform::Job *j : jobs)
        j->cancel();
}

void FileOps::setPaused(bool paused)
{
    if (paused == m_paused || (paused && m_jobs.isEmpty()))
        return;
    m_paused = paused;
    for (platform::Job *j : std::as_const(m_jobs))
        j->setPaused(paused);
    Q_EMIT progressChanged();
}

QVariantMap FileOps::conflict() const
{
    if (m_conflicts.isEmpty())
        return {};
    const Conflict &c = m_conflicts.first();
    const QFileInfo src(c.src.toLocalFile()), dst(c.dst.toLocalFile());
    return {{QStringLiteral("name"), c.dst.fileName()},
            {QStringLiteral("folder"), dst.absolutePath()},
            {QStringLiteral("srcSize"), double(src.size())},
            {QStringLiteral("srcTime"), src.lastModified()},
            {QStringLiteral("srcDir"), src.isDir()},
            {QStringLiteral("dstSize"), double(dst.size())},
            {QStringLiteral("dstTime"), dst.lastModified()},
            {QStringLiteral("dstDir"), dst.isDir()}};
}

void FileOps::resolveConflict(const QString &action, bool forAll)
{
    if (m_conflicts.isEmpty())
        return;
    const Conflict c = m_conflicts.takeFirst();
    if (c.job) {
        if (action == QLatin1String("cancel"))
            c.job->cancel();
        else
            c.job->resolve(action == QLatin1String("overwrite") ? platform::Job::Overwrite
                               : action == QLatin1String("keep")  ? platform::Job::KeepBoth
                                                                   : platform::Job::Skip,
                           forAll);
    }
    Q_EMIT conflictChanged();
}

static QString countText(int n, const QString &one, const QString &many)
{
    return n == 1 ? one : many.arg(n);
}

// ---------------------------------------------------------------- operations

void FileOps::copy(const QStringList &urls, const QString &destDir)
{
    const QList<QUrl> src = toUrls(urls);
    if (src.isEmpty())
        return;
    track(platform::FileJobRunner::copy(src, toUrl(destDir)), tr("Copying"), countText(int(src.size()), tr("Copied"), tr("%1 items copied")), true);
}

void FileOps::move(const QStringList &urls, const QString &destDir)
{
    const QList<QUrl> src = toUrls(urls);
    if (src.isEmpty())
        return;
    track(platform::FileJobRunner::move(src, toUrl(destDir)), tr("Moving"), countText(int(src.size()), tr("Moved"), tr("%1 items moved")), true);
}

void FileOps::trash(const QStringList &urls)
{
    const QList<QUrl> src = toUrls(urls);
    if (src.isEmpty())
        return;
    track(platform::Trash::trash(src), tr("Moving to the trash"), countText(int(src.size()), tr("Moved to the trash"), tr("%1 items moved to the trash")), true);
}

void FileOps::deleteForever(const QStringList &urls)
{
    const QList<QUrl> src = toUrls(urls);
    if (src.isEmpty())
        return;
    track(platform::FileJobRunner::del(src), tr("Deleting"), countText(int(src.size()), tr("Deleted"), tr("%1 items deleted")), false);
}

void FileOps::restore(const QStringList &trashUrls)
{
    const QList<QUrl> src = toUrls(trashUrls);
    if (src.isEmpty())
        return;
    track(platform::Trash::restore(src), tr("Restoring"), countText(int(src.size()), tr("Restored"), tr("%1 items restored")), false);
}

void FileOps::emptyTrash()
{
    track(platform::Trash::empty(), tr("Emptying the trash"), tr("Trash emptied"), false);
}

void FileOps::mkdir(const QString &dirUrl, const QString &name)
{
    const QString n = name.trimmed();
    if (!checkName(n))
        return;
    QUrl u = toUrl(dirUrl);
    u.setPath(u.path() + (u.path().endsWith(QLatin1Char('/')) ? QString() : QStringLiteral("/")) + n);
    auto *job = platform::FileJobRunner::mkdir(u);
    connect(job, &platform::Job::finished, this, [this, u](bool ok) {
        if (ok)
            Q_EMIT created(u.toString());
    });
    track(job, tr("Creating folder"), tr("Folder created"), true);
}

void FileOps::newFile(const QString &dirUrl, const QString &name)
{
    const QString n = name.trimmed();
    if (!checkName(n))
        return;
    QUrl u = toUrl(dirUrl);
    u.setPath(u.path() + (u.path().endsWith(QLatin1Char('/')) ? QString() : QStringLiteral("/")) + n);
    auto *job = platform::FileJobRunner::newFile(u);
    connect(job, &platform::Job::finished, this, [this, u](bool ok) {
        if (ok)
            Q_EMIT created(u.toString());
    });
    track(job, tr("Creating file"), tr("File created"), true);
}

void FileOps::rename(const QString &url, const QString &newName)
{
    const QString n = newName.trimmed();
    const QUrl src = toUrl(url);
    if (n == src.fileName() || !checkName(n))
        return;
    QUrl dst = src.adjusted(QUrl::RemoveFilename);
    dst.setPath(dst.path() + n);
    auto *job = platform::FileJobRunner::rename(src, dst);
    connect(job, &platform::Job::finished, this, [this, dst](bool ok) {
        if (ok)
            Q_EMIT created(dst.toString());
    });
    track(job, tr("Renaming"), tr("Renamed"), true);
}

QString FileOps::nameError(const QString &name) const { return platform::paths::nameError(name.trimmed()); }

bool FileOps::checkName(const QString &name)
{
    const QString error = platform::paths::nameError(name);
    if (!error.isEmpty())
        Q_EMIT notify(error, QStringLiteral("error"), false);
    return error.isEmpty();
}

// ---------------------------------------------------------------- clipboard & dnd

void FileOps::setClipboard(const QStringList &urls, bool cut)
{
    const QList<QUrl> list = toUrls(urls);
    if (list.isEmpty())
        return;
    auto *md = new QMimeData;
    platform::Clipboard::setUrls(md, list, cut);
    // Also plain text paths, handy for terminals/editors.
    QStringList paths;
    for (const QUrl &u : list)
        paths << (u.isLocalFile() ? u.toLocalFile() : u.toString());
    md->setText(paths.join(QLatin1Char('\n')));
    QApplication::clipboard()->setMimeData(md);
    Q_EMIT notify(cut ? countText(int(list.size()), tr("Cut"), tr("%1 items cut"))
                      : countText(int(list.size()), tr("Copied to the clipboard"), tr("%1 items copied")),
                  QStringLiteral("info"), false);
}

QStringList FileOps::clipboardUrls() const
{
    QStringList out;
    const QMimeData *md = QApplication::clipboard()->mimeData();
    if (!md)
        return out;
    for (const QUrl &u : platform::Clipboard::urls(md))
        out << u.toString();
    return out;
}

int FileOps::clipboardCount() const { return int(clipboardUrls().size()); }

bool FileOps::clipboardCut() const
{
    const QMimeData *md = QApplication::clipboard()->mimeData();
    return md && platform::Clipboard::isCut(md);
}

void FileOps::paste(const QString &destDir)
{
    const QMimeData *md = QApplication::clipboard()->mimeData();
    if (!md)
        return;
    const QList<QUrl> urls = platform::Clipboard::urls(md);
    if (urls.isEmpty()) {
        Q_EMIT notify(tr("There are no files on the clipboard"), QStringLiteral("info"), false);
        return;
    }
    QStringList s;
    for (const QUrl &u : urls)
        s << u.toString();
    if (platform::Clipboard::isCut(md)) {
        move(s, destDir);
        QApplication::clipboard()->clear();
    } else {
        copy(s, destDir);
    }
}

void FileOps::copyText(const QString &text)
{
    QApplication::clipboard()->setText(text);
    Q_EMIT notify(tr("Copied to the clipboard"), QStringLiteral("info"), false);
}

void FileOps::drop(const QStringList &urls, const QString &destDir, const QString &action)
{
    QStringList src;
    const QUrl dest = toUrl(destDir);
    for (const QString &s : urls) {
        const QUrl u = toUrl(s);
        // ignore drops onto itself / into its own folder
        if (u == dest || u.adjusted(QUrl::RemoveFilename | QUrl::StripTrailingSlash) == dest.adjusted(QUrl::StripTrailingSlash))
            continue;
        src << u.toString();
    }
    if (src.isEmpty())
        return;
    QString act = action;
    if (act == QLatin1String("auto")) {
        const QUrl first = toUrl(src.first());
        act = QStringLiteral("copy");
        if (first.isLocalFile() && dest.isLocalFile()
            && QStorageInfo(first.toLocalFile()).rootPath() == QStorageInfo(dest.toLocalFile()).rootPath())
            act = QStringLiteral("move");
    }
    if (dest.scheme() == QLatin1String("trash"))
        trash(src);
    else if (act == QLatin1String("move"))
        move(src, destDir);
    else
        copy(src, destDir);
}

// ---------------------------------------------------------------- launching

// Human-readable reason for a failed open: names the file and the application, and spells out
// the common "Terminal=true app but no usable terminal" case instead of the launcher's generic text.
static QString openErrorText(const QUrl &url, const QString &mimeType, const QString &error)
{
    const QString file = url.fileName().isEmpty() ? url.toDisplayString(QUrl::PreferLocalFile) : url.fileName();
    const auto app = mimeType.isEmpty() ? std::nullopt : platform::DefaultApps::preferred(mimeType);
    if (!app)
        return FileOps::tr("Could not open «%1»: %2").arg(file, error);
    if (app->terminal) {
        const QString terminal = platform::Launcher::terminal();
        if (terminal.isEmpty() || QStandardPaths::findExecutable(terminal).isEmpty())
            return FileOps::tr("Could not open «%1» with %2: it runs in a terminal and «%3» is not installed. "
                               "Set TerminalApplication in ~/.config/fuinrc or choose another default application.")
                .arg(file, app->name, terminal.isEmpty() ? FileOps::tr("(none)") : terminal);
    }
    return FileOps::tr("Could not open «%1» with %2: %3").arg(file, app->name, error);
}

void FileOps::open(const QString &url)
{
    const QUrl target = toUrl(url);
    if (target.isLocalFile())
        platform::Recents::add(target.toLocalFile());
    auto mimeType = std::make_shared<QString>();
    platform::Launcher::open(
        target, this,
        [mimeType](const QString &mime) {
            *mimeType = mime;
            Config::instance()->noteOpenedMimeType(mime);
        },
        [this, target, mimeType](const QString &error) {
            Q_EMIT notify(openErrorText(target, *mimeType, error), QStringLiteral("error"), false);
        });
}

QVariantList FileOps::openWithApps(const QString &mimeType) const
{
    QVariantList out;
    for (const platform::App &a : platform::DefaultApps::forMimeType(mimeType)) {
        if (out.size() >= 12)
            break;
        out << QVariantMap{{QStringLiteral("id"), a.id}, {QStringLiteral("name"), a.name}, {QStringLiteral("icon"), a.icon}};
    }
    return out;
}

void FileOps::openWith(const QString &storageId, const QStringList &urls)
{
    platform::Launcher::openWith(storageId, toUrls(urls), this, [this](const QString &error) { Q_EMIT notify(error, QStringLiteral("error"), false); });
}

void FileOps::openWithDialog(const QStringList &urls)
{
    platform::Launcher::openWithDialog(toUrls(urls));
}

bool FileOps::hasProgram(const QString &name) const
{
    return !QStandardPaths::findExecutable(name).isEmpty();
}

void FileOps::openTerminal(const QString &dir, const QStringList &command)
{
    QString d = dir;
    const QUrl u = toUrl(dir);
    if (u.isLocalFile())
        d = u.toLocalFile();
    if (!QFileInfo(d).isDir())
        d = QFileInfo(d).absolutePath();
    const QString term = Config::instance()->terminal();
    if (term.isEmpty()) {
        Q_EMIT notify(tr("No terminal found"), QStringLiteral("error"), false);
        return;
    }
    const Terminal::Launch l = Terminal::launch(term, d, command);
    if (!QProcess::startDetached(l.program, l.args, l.workingDirectory))
        Q_EMIT notify(tr("Could not open %1").arg(term), QStringLiteral("error"), false);
}

void FileOps::openInEditor(const QString &path)
{
    const QUrl u = toUrl(path);
    const QString p = u.isLocalFile() ? u.toLocalFile() : path;
    const QString ed = Config::instance()->editor();
    if (ed.isEmpty() || !QProcess::startDetached(ed, {p}, QFileInfo(p).isDir() ? p : QFileInfo(p).absolutePath()))
        Q_EMIT notify(tr("Editor not found"), QStringLiteral("error"), false);
}

void FileOps::openInFileManagerWindow(const QString &url)
{
    QProcess::startDetached(QCoreApplication::arguments().constFirst(), {QStringLiteral("--new-window"), url});
}
