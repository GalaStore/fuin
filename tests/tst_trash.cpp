// SPDX-License-Identifier: MIT
// The native trash: moving to it, undo, listing, restoring and emptying, with the home trash and a volume's
// $topdir/.Trash-$uid. HOME and XDG_DATA_HOME point to a temporary folder, so the user's own trash is never touched.
#include "platform/DirLister.h"
#include "platform/Trash.h"
#include "platform/TrashBackend.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <optional>

#include <unistd.h>

using namespace Qt::StringLiterals;
using platform::FileEntry;
using platform::Job;
using platform::UndoStack;

namespace {

struct Result {
    bool ok = false;
    QString error;
};

Result run(Job *job, std::optional<Job::Resolution> answer = {})
{
    if (answer)
        QObject::connect(job, &Job::conflict, job, [job, answer] { job->resolve(*answer, false); });
    QSignalSpy done(job, &Job::finished);
    if (!done.wait(30000))
        return {false, u"timeout"_s};
    return {done.first().at(0).toBool(), done.first().at(1).toString()};
}

void write(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("cannot write %s", qPrintable(path));
}

QByteArray read(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

QList<FileEntry> list(const QStringList &dirs)
{
    QList<FileEntry> out;
    const std::atomic_bool canceled = false;
    platform::listTrash(dirs, canceled, [&](FileEntry &&e) { out.append(std::move(e)); });
    return out;
}

QStringList entriesOf(const QString &dir)
{
    return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

}

class TestTrash : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;
    QString m_trash; // the home trash
    QString m_work;  // on the home volume, so its items go to the home trash

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("HOME", QFile::encodeName(m_home.path()));
        qputenv("XDG_DATA_HOME", QFile::encodeName(m_home.filePath(u"share"_s)));
        QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation), m_home.filePath(u"share"_s));
        m_trash = m_home.filePath(u"share/Trash"_s);
        m_work = m_home.filePath(u"work"_s);
    }

    void init()
    {
        QDir(m_work).removeRecursively();
        QDir(m_trash).removeRecursively();
        QDir().mkpath(m_work);
        QDir().mkpath(m_home.filePath(u"share"_s)); // Qt creates the trash only in an existing XDG_DATA_HOME
    }

    void trashAndUndo()
    {
        write(m_work + u"/a b%.txt"_s, "a");
        write(m_work + u"/dir/inner.txt"_s, "inner");
        const Result r = run(platform::Trash::trash({QUrl::fromLocalFile(m_work + u"/a b%.txt"_s), QUrl::fromLocalFile(m_work + u"/dir"_s)}));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(entriesOf(m_work).isEmpty());
        QCOMPARE(read(m_trash + u"/files/a b%.txt"_s), "a");
        QCOMPARE(read(m_trash + u"/files/dir/inner.txt"_s), "inner");
        const QByteArray info = read(m_trash + u"/info/a b%.txt.trashinfo"_s);
        QVERIFY2(info.startsWith("[Trash Info]\nPath=" + QFile::encodeName(m_work).toPercentEncoding("/") + "/a%20b%25.txt\nDeletionDate="),
                 info.constData());

        QCOMPARE(UndoStack::instance()->kind(), UndoStack::Trash);
        const Result u = run(UndoStack::instance()->undo());
        QVERIFY2(u.ok, qPrintable(u.error));
        QCOMPARE(read(m_work + u"/a b%.txt"_s), "a");
        QCOMPARE(read(m_work + u"/dir/inner.txt"_s), "inner");
        QVERIFY(entriesOf(m_trash + u"/files"_s).isEmpty());
        QVERIFY(entriesOf(m_trash + u"/info"_s).isEmpty());
    }

    void listAndRestore()
    {
        write(m_work + u"/sub/same.txt"_s, "first");
        QVERIFY(run(platform::Trash::trash({QUrl::fromLocalFile(m_work + u"/sub/same.txt"_s)})).ok);
        write(m_work + u"/sub/same.txt"_s, "second");
        QVERIFY(run(platform::Trash::trash({QUrl::fromLocalFile(m_work + u"/sub/same.txt"_s)})).ok);
        QVERIFY(QDir(m_work + u"/sub"_s).removeRecursively());

        const QList<FileEntry> items = list({m_trash});
        QCOMPARE(items.size(), 2);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        for (const FileEntry &e : items) {
            QCOMPARE(e.name, u"same.txt"_s);
            QCOMPARE(e.origPath, m_work + u"/sub/same.txt"_s);
            QVERIFY(qAbs(e.deletedAt - now) < 60);
            QVERIFY(e.url.toLocalFile().startsWith(m_trash + u"/files/"_s));
        }

        // The first goes back into its folder, gone since; the second meets it there and keeps both.
        Result r = run(platform::Trash::restore({items[0].url}));
        QVERIFY2(r.ok, qPrintable(r.error));
        r = run(platform::Trash::restore({items[1].url}), Job::KeepBoth);
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(QSet<QByteArray>({read(m_work + u"/sub/same.txt"_s), read(m_work + u"/sub/same (1).txt"_s)}), QSet<QByteArray>({"first", "second"}));
        QVERIFY(list({m_trash}).isEmpty());
        QVERIFY(entriesOf(m_trash + u"/info"_s).isEmpty());
    }

    void restoreNeedsARecord()
    {
        write(m_work + u"/plain.txt"_s, "x");
        const Result r = run(platform::Trash::restore({QUrl::fromLocalFile(m_work + u"/plain.txt"_s)}));
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(u"no record"_s), qPrintable(r.error));
        QCOMPARE(read(m_work + u"/plain.txt"_s), "x");
    }

    // A volume's trash as another file manager left it: paths relative to the volume, a stale record, a folder size.
    void volumeTrash()
    {
        const QString top = m_work + u"/volume"_s;
        const QString trash = top + u"/.Trash-"_s + QString::number(getuid());
        write(trash + u"/files/doc.txt"_s, "doc");
        write(trash + u"/info/doc.txt.trashinfo"_s, "[Trash Info]\nPath=docs/2024/doc.txt\nDeletionDate=2024-05-06T07:08:09\n");
        write(trash + u"/files/my dir/x"_s, "x");
        write(trash + u"/info/my dir.trashinfo"_s, "[Trash Info]\nPath=" + QFile::encodeName(top).toPercentEncoding("/") + "/my%20dir\nDeletionDate=2024-05-06T07:08:10\n");
        write(trash + u"/info/gone.txt.trashinfo"_s, "[Trash Info]\nPath=gone.txt\nDeletionDate=2024-05-06T07:08:11\n");
        write(trash + u"/directorysizes"_s, "1 1714972090000 my%20dir\n2 1714972090000 other\n");

        QList<FileEntry> items = list({trash});
        std::sort(items.begin(), items.end(), [](const FileEntry &a, const FileEntry &b) { return a.name < b.name; });
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].name, u"doc.txt"_s);
        QCOMPARE(items[0].origPath, top + u"/docs/2024/doc.txt"_s);
        QCOMPARE(items[0].deletedAt, QDateTime(QDate(2024, 5, 6), QTime(7, 8, 9)).toSecsSinceEpoch());
        QCOMPARE(items[1].name, u"my dir"_s);
        QVERIFY(items[1].isDir);

        const Result r = run(platform::Trash::restore({items[0].url, items[1].url}));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(read(top + u"/docs/2024/doc.txt"_s), "doc");
        QCOMPARE(read(top + u"/my dir/x"_s), "x");
        QCOMPARE(read(trash + u"/directorysizes"_s), "2 1714972090000 other\n");
        QCOMPARE(entriesOf(trash + u"/info"_s), QStringList{u"gone.txt.trashinfo"_s});
    }

    void empty()
    {
        const QString trash = m_work + u"/volume/.Trash-"_s + QString::number(getuid());
        write(trash + u"/files/a/b"_s, "b");
        write(trash + u"/info/a.trashinfo"_s, "[Trash Info]\nPath=a\nDeletionDate=2024-05-06T07:08:09\n");
        write(trash + u"/directorysizes"_s, "1 1 a\n");
        write(m_work + u"/c.txt"_s, "c");
        QVERIFY(run(platform::Trash::trash({QUrl::fromLocalFile(m_work + u"/c.txt"_s)})).ok);
        QCOMPARE(list({m_trash, trash}).size(), 2);

        const Result r = run(platform::emptyTrashDirs({m_trash, trash}));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(list({m_trash, trash}).isEmpty());
        QCOMPARE(entriesOf(trash), QStringList({u"files"_s, u"info"_s}));
        QVERIFY(entriesOf(trash + u"/files"_s).isEmpty() && entriesOf(trash + u"/info"_s).isEmpty());
        QVERIFY(entriesOf(m_trash + u"/files"_s).isEmpty() && entriesOf(m_trash + u"/info"_s).isEmpty());
    }

    void trashView()
    {
#ifdef FUIN_WITH_KIO
        QSKIP("KIO lists trash:/ in this build");
#endif
        write(m_work + u"/shown.txt"_s, "s");
        QVERIFY(run(platform::Trash::trash({QUrl::fromLocalFile(m_work + u"/shown.txt"_s)})).ok);
        QVERIFY(platform::trashDirs().contains(m_trash));
        platform::DirLister lister;
        QList<FileEntry> items;
        connect(&lister, &platform::DirLister::itemsAdded, this, [&](const QList<FileEntry> &added) { items += added; });
        QSignalSpy completed(&lister, &platform::DirLister::completed);
        lister.open(QUrl(u"trash:/"_s));
        QVERIFY(completed.wait());
        // Other volumes' trashes are listed too: only the item from the temporary home trash is checked.
        const auto it = std::find_if(items.cbegin(), items.cend(), [this](const FileEntry &e) { return e.origPath == m_work + u"/shown.txt"_s; });
        QVERIFY(it != items.cend());
        QCOMPARE(it->name, u"shown.txt"_s);
    }
};

QTEST_GUILESS_MAIN(TestTrash)
#include "tst_trash.moc"
