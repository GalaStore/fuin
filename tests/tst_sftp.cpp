// SPDX-License-Identifier: MIT
// SFTP through libssh against a throwaway sshd run unprivileged on a free port: host keys, key authentication, listing
// and the native file operations engine between local folders and the server. HOME points into a temporary folder, so
// the user's own ~/.ssh is never read or written. Skipped where sshd cannot start.
#include "platform/DirLister.h"
#include "platform/FileJobRunner.h"
#include "platform/RemoteFs.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <utime.h>

using namespace Qt::StringLiterals;
using namespace platform;

namespace {
constexpr int kTimeout = 30000;

struct Result {
    bool ok = false;
    QString error;
};

Result run(Job *job, const std::function<void(Job *)> &onConflict = {})
{
    if (onConflict)
        QObject::connect(job, &Job::conflict, job, [job, onConflict] { onConflict(job); });
    QSignalSpy done(job, &Job::finished);
    if (!done.wait(kTimeout))
        return {false, u"timeout"_s};
    return {done.first().at(0).toBool(), done.first().at(1).toString()};
}

void write(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("cannot write %s", qPrintable(path));
}

QByteArray read(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

void setMtime(const QString &path, qint64 secs)
{
    const utimbuf t{secs, secs};
    utime(QFile::encodeName(path).constData(), &t);
}

struct stat lstatOf(const QString &path)
{
    struct stat st{};
    lstat(QFile::encodeName(path).constData(), &st);
    return st;
}

bool sh(const QString &command)
{
    return QProcess::execute(u"sh"_s, {u"-c"_s, command}) == 0;
}

struct Listing {
    QHash<QString, FileEntry> entries;
    QString error;
};

Listing list(const QUrl &url)
{
    DirLister l;
    Listing out;
    QObject::connect(&l, &DirLister::itemsAdded, &l, [&](const QList<FileEntry> &items) {
        for (const FileEntry &e : items)
            out.entries.insert(e.name, e);
    });
    QObject::connect(&l, &DirLister::failed, &l, [&](const QString &error) { out.error = error; });
    QSignalSpy done(&l, &DirLister::completed);
    l.open(url);
    if (!QTest::qWaitFor([&] { return done.count() || !out.error.isEmpty(); }, kTimeout))
        out.error = u"timeout"_s;
    return out;
}
}

class TestSftp : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;
    QProcess m_sshd;
    int m_port = 0;
    QString m_srv; // the server's folder, the same path on both sides
    QString m_known;
    bool m_trust = true;
    QString m_secret; // null: cancel
    QList<QVariantList> m_trustAsked, m_secretAsked;

    QUrl url(const QString &path = {}) const
    {
        QUrl u;
        u.setScheme(u"sftp"_s);
        u.setHost(u"127.0.0.1"_s);
        u.setPort(m_port);
        u.setPath(m_srv + path, QUrl::DecodedMode);
        return u;
    }
    QString local(const QString &path) const { return m_tmp.filePath(path); }
    void fresh()
    {
        RemoteFs::disconnectAll();
        m_trustAsked.clear();
        m_secretAsked.clear();
    }

private Q_SLOTS:
    void initTestCase()
    {
        const QString sshd = QStandardPaths::findExecutable(u"sshd"_s, {u"/usr/bin"_s, u"/usr/sbin"_s});
        if (sshd.isEmpty() || QStandardPaths::findExecutable(u"ssh-keygen"_s).isEmpty())
            QSKIP("sshd or ssh-keygen is not installed");
        QVERIFY(m_tmp.isValid());
        const QString home = local(u"home"_s);
        QVERIFY(QDir().mkpath(home + u"/.ssh"_s));
        qputenv("HOME", QFile::encodeName(home));
        qunsetenv("SSH_AUTH_SOCK");
        m_known = home + u"/.ssh/known_hosts"_s;
        m_srv = local(u"srv"_s);
        QVERIFY(QDir().mkpath(m_srv));
        QVERIFY(sh(u"ssh-keygen -q -t ed25519 -N '' -f '%1/host_key' && ssh-keygen -q -t ed25519 -N '' -f '%1/other_key'"
                   " && ssh-keygen -q -t ed25519 -N '' -f '%2/.ssh/id_ed25519'"
                   " && ssh-keygen -q -t ed25519 -N secret -f '%1/locked_key'"
                   " && cat '%2/.ssh/id_ed25519.pub' '%1/locked_key.pub' > '%1/authorized_keys'"_s.arg(m_tmp.path(), home)));
        {
            QTcpServer probe;
            QVERIFY(probe.listen(QHostAddress::LocalHost));
            m_port = probe.serverPort();
        }
        write(local(u"sshd_config"_s), u"ListenAddress 127.0.0.1\nPort %1\nHostKey %2/host_key\nAuthorizedKeysFile %2/authorized_keys\n"
                                       "PidFile none\nUsePAM no\nStrictModes no\nPasswordAuthentication no\n"
                                       "KbdInteractiveAuthentication no\nSubsystem sftp internal-sftp\n"_s.arg(m_port).arg(m_tmp.path()).toUtf8());
        m_sshd.setProcessChannelMode(QProcess::MergedChannels);
        m_sshd.start(sshd, {u"-D"_s, u"-e"_s, u"-f"_s, local(u"sshd_config"_s)});
        if (!QTest::qWaitFor([this] { return m_sshd.readAll().contains("Server listening") || m_sshd.state() == QProcess::NotRunning; }, 5000)
            || m_sshd.state() != QProcess::Running)
            QSKIP("sshd does not start unprivileged here");

        connect(RemoteAuth::instance(), &RemoteAuth::trustRequested, this, [this](int id, const QString &host, const QString &type, const QString &fp, bool changed) {
            m_trustAsked.append({host, type, fp, changed});
            RemoteAuth::instance()->answer(id, m_trust);
        });
        connect(RemoteAuth::instance(), &RemoteAuth::secretRequested, this, [this](int id, const QString &, const QString &prompt) {
            m_secretAsked.append({prompt});
            RemoteAuth::instance()->answer(id, !m_secret.isNull(), m_secret);
        });
    }

    void cleanupTestCase()
    {
        m_sshd.kill();
        m_sshd.waitForFinished();
    }

    void unknownHostKeyAsks()
    {
        fresh();
        m_trust = false;
        QVERIFY(list(url()).error.contains(u"not trusted"_s));
        QCOMPARE(m_trustAsked.size(), 1);
        QCOMPARE(m_trustAsked[0][1].toString(), u"ssh-ed25519"_s);
        QVERIFY(m_trustAsked[0][2].toString().startsWith(u"SHA256:"_s));
        QCOMPARE(m_trustAsked[0][3].toBool(), false);
        QVERIFY(!QFile::exists(m_known));

        fresh();
        m_trust = true;
        QCOMPARE(list(url()).error, QString());
        QVERIFY(read(m_known).startsWith(u"[127.0.0.1]:%1 "_s.arg(m_port).toUtf8()));

        fresh();
        QCOMPARE(list(url()).error, QString());
        QVERIFY(m_trustAsked.isEmpty()); // known now
    }

    void changedHostKeyAsksAndIsNotSaved()
    {
        const QByteArray good = read(m_known);
        const QByteArray other = u"[127.0.0.1]:%1 "_s.arg(m_port).toUtf8() + read(local(u"other_key.pub"_s));
        write(m_known, other);
        fresh();
        m_trust = false;
        QVERIFY(list(url()).error.contains(u"changed"_s));
        QCOMPARE(m_trustAsked.size(), 1);
        QCOMPARE(m_trustAsked[0][3].toBool(), true);

        fresh();
        m_trust = true;
        QCOMPARE(list(url()).error, QString());
        QCOMPARE(read(m_known), other);
        write(m_known, good);
    }

    void lockedKeyAsksForItsPassphrase()
    {
        const QString key = local(u"home/.ssh/id_ed25519"_s);
        QVERIFY(QFile::rename(key, key + u".plain"_s) && QFile::rename(key + u".pub"_s, key + u".plain.pub"_s));
        QVERIFY(QFile::copy(local(u"locked_key"_s), key) && QFile::copy(local(u"locked_key.pub"_s), key + u".pub"_s));

        fresh();
        m_secret = QString();
        QVERIFY(!list(url()).error.isEmpty());
        QVERIFY(!m_secretAsked.isEmpty());

        fresh();
        m_secret = u"secret"_s;
        QCOMPARE(list(url()).error, QString());
        QCOMPARE(m_secretAsked.size(), 1);

        QVERIFY(QFile::remove(key) && QFile::remove(key + u".pub"_s));
        QVERIFY(QFile::rename(key + u".plain"_s, key) && QFile::rename(key + u".plain.pub"_s, key + u".pub"_s));
        m_secret = QString();
        fresh();
    }

    void listing()
    {
        const QString d = m_srv + u"/list"_s;
        QDir().mkpath(d + u"/sub"_s);
        write(d + u"/a.txt"_s, "hello");
        write(d + u"/.hidden"_s, "");
        write(d + u"/50% #1?.txt"_s, "x");
        QFile::link(u"sub"_s, d + u"/to-sub"_s);
        QFile::link(u"gone"_s, d + u"/broken"_s);
        setMtime(d + u"/a.txt"_s, 1000000000);

        const Listing l = list(url(u"/list"_s));
        QCOMPARE(l.error, QString());
        QCOMPARE(QSet<QString>(l.entries.keyBegin(), l.entries.keyEnd()),
                 (QSet<QString>{u"sub"_s, u"a.txt"_s, u".hidden"_s, u"50% #1?.txt"_s, u"to-sub"_s, u"broken"_s}));
        const FileEntry a = l.entries[u"a.txt"_s];
        QCOMPARE(a.size, 5);
        QCOMPARE(a.mtime, 1000000000);
        QCOMPARE(a.url, url(u"/list/a.txt"_s));
        QVERIFY(l.entries[u".hidden"_s].isHidden);
        QCOMPARE(l.entries[u"50% #1?.txt"_s].url.path(QUrl::FullyDecoded), d + u"/50% #1?.txt"_s);
        QVERIFY(l.entries[u"sub"_s].isDir);
        QVERIFY(l.entries[u"to-sub"_s].isLink && l.entries[u"to-sub"_s].isDir);
        QVERIFY(l.entries[u"broken"_s].isLink && !l.entries[u"broken"_s].isDir);

        QVERIFY(list(url(u"/nope"_s)).error.contains(u"No such file"_s));
    }

    void copyBothWaysKeepsMetadata()
    {
        const QString a = local(u"up/a"_s);
        QDir().mkpath(a + u"/sub"_s);
        write(a + u"/one.txt"_s, "one");
        write(a + u"/sub/big.bin"_s, QByteArray(3 * 1024 * 1024 + 17, 'x'));
        QFile::link(u"one.txt"_s, a + u"/link"_s);
        QFile::setPermissions(a + u"/one.txt"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        setMtime(a + u"/one.txt"_s, 1000000000);
        setMtime(a + u"/sub"_s, 1100000000);
        QDir().mkpath(m_srv + u"/up"_s);

        QVERIFY(run(FileJobRunner::copy({QUrl::fromLocalFile(a)}, url(u"/up"_s))).ok);
        const QString r = m_srv + u"/up/a"_s;
        QCOMPARE(read(r + u"/one.txt"_s), "one");
        QCOMPARE(read(r + u"/sub/big.bin"_s), QByteArray(3 * 1024 * 1024 + 17, 'x'));
        QCOMPARE(QFile::symLinkTarget(r + u"/link"_s), r + u"/one.txt"_s);
        QCOMPARE(lstatOf(r + u"/one.txt"_s).st_mode & 0777, 0700u);
        QCOMPARE(lstatOf(r + u"/one.txt"_s).st_mtime, 1000000000);
        QCOMPARE(lstatOf(r + u"/sub"_s).st_mtime, 1100000000);

        const QString down = local(u"down"_s);
        QDir().mkpath(down);
        QVERIFY(run(FileJobRunner::copy({url(u"/up/a"_s)}, QUrl::fromLocalFile(down))).ok);
        QCOMPARE(read(down + u"/a/sub/big.bin"_s), QByteArray(3 * 1024 * 1024 + 17, 'x'));
        QCOMPARE(QFile::symLinkTarget(down + u"/a/link"_s), down + u"/a/one.txt"_s);
        QCOMPARE(lstatOf(down + u"/a/one.txt"_s).st_mode & 0777, 0700u);
        QCOMPARE(lstatOf(down + u"/a/one.txt"_s).st_mtime, 1000000000);
        QCOMPARE(lstatOf(down + u"/a/sub"_s).st_mtime, 1100000000);

        // Undo removes the server's copy (it has no trash) and trashes nothing locally.
        QVERIFY(run(FileJobRunner::copy({QUrl::fromLocalFile(a + u"/one.txt"_s)}, url(u"/up/a/sub"_s))).ok);
        QVERIFY(QFile::exists(r + u"/sub/one.txt"_s));
        QVERIFY(run(UndoStack::instance()->undo()).ok);
        QVERIFY(!QFile::exists(r + u"/sub/one.txt"_s));
    }

    void conflictsRenameAndUndo()
    {
        const QString d = m_srv + u"/ops"_s;
        QDir().mkpath(d);
        write(d + u"/x.txt"_s, "server");
        write(local(u"x.txt"_s), "local");

        int asked = 0;
        const Result r = run(FileJobRunner::copy({QUrl::fromLocalFile(local(u"x.txt"_s))}, url(u"/ops"_s)), [&](Job *job) {
            ++asked;
            job->resolve(Job::KeepBoth, false);
        });
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(asked, 1);
        QCOMPARE(read(d + u"/x.txt"_s), "server");
        QCOMPARE(read(d + u"/x (1).txt"_s), "local");

        QVERIFY(run(FileJobRunner::copy({QUrl::fromLocalFile(local(u"x.txt"_s))}, url(u"/ops"_s)), [](Job *job) { job->resolve(Job::Overwrite, false); }).ok);
        QCOMPARE(read(d + u"/x.txt"_s), "local");

        QVERIFY(run(FileJobRunner::rename(url(u"/ops/x.txt"_s), url(u"/ops/y.txt"_s))).ok);
        QCOMPARE(read(d + u"/y.txt"_s), "local");
        QVERIFY(run(FileJobRunner::rename(url(u"/ops/y.txt"_s), url(u"/ops/x (1).txt"_s)), [](Job *job) { job->resolve(Job::Skip, false); }).ok);
        QVERIFY(QFile::exists(d + u"/y.txt"_s));
        QVERIFY(run(UndoStack::instance()->undo()).ok); // the first rename: the skipped one did nothing
        QVERIFY(QFile::exists(d + u"/x.txt"_s) && !QFile::exists(d + u"/y.txt"_s));

        QVERIFY(run(FileJobRunner::mkdir(url(u"/ops/new"_s))).ok);
        QVERIFY(QFileInfo(d + u"/new"_s).isDir());
        QVERIFY(!run(FileJobRunner::mkdir(url(u"/ops/new"_s))).ok);
        QVERIFY(run(FileJobRunner::newFile(url(u"/ops/new/empty.txt"_s))).ok);
        QCOMPARE(read(d + u"/new/empty.txt"_s), QByteArray());
        QVERIFY(run(UndoStack::instance()->undo()).ok);
        QVERIFY(!QFile::exists(d + u"/new/empty.txt"_s));
        QVERIFY(run(UndoStack::instance()->undo()).ok);
        QVERIFY(!QFile::exists(d + u"/new"_s));
    }

    void moveAcrossAndBack()
    {
        const QString src = local(u"mv"_s);
        QDir().mkpath(src + u"/inner"_s);
        write(src + u"/inner/f.txt"_s, "f");
        QDir().mkpath(m_srv + u"/mv"_s);

        QVERIFY(run(FileJobRunner::move({QUrl::fromLocalFile(src)}, url(u"/mv"_s))).ok);
        QVERIFY(!QFile::exists(src));
        QCOMPARE(read(m_srv + u"/mv/mv/inner/f.txt"_s), "f");
        QVERIFY(run(UndoStack::instance()->undo()).ok);
        QCOMPARE(read(src + u"/inner/f.txt"_s), "f");
        QVERIFY(!QFile::exists(m_srv + u"/mv/mv"_s));

        QVERIFY(run(FileJobRunner::del({url(u"/mv"_s)})).ok);
        QVERIFY(!QFile::exists(m_srv + u"/mv"_s));
    }

    void folderIntoItselfFails()
    {
        QDir().mkpath(m_srv + u"/self/in"_s);
        const Result r = run(FileJobRunner::move({url(u"/self"_s)}, url(u"/self/in"_s)));
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(u"inside itself"_s), qPrintable(r.error));
    }

    void jobsRefreshTheRemoteView()
    {
        QDir().mkpath(m_srv + u"/view"_s);
        DirLister l;
        QStringList added;
        connect(&l, &DirLister::itemsAdded, &l, [&](const QList<FileEntry> &items) {
            for (const FileEntry &e : items)
                added << e.name;
        });
        QSignalSpy done(&l, &DirLister::completed);
        l.open(url(u"/view"_s));
        QVERIFY(done.wait(kTimeout));
        write(local(u"new.txt"_s), "n");
        QVERIFY(run(FileJobRunner::copy({QUrl::fromLocalFile(local(u"new.txt"_s))}, url(u"/view/"_s))).ok);
        QTRY_COMPARE_WITH_TIMEOUT(added, QStringList{u"new.txt"_s}, kTimeout);
    }

    void cancelLeavesNoPartialFile()
    {
        const QString big = local(u"big.bin"_s);
        QVERIFY(sh(u"truncate -s 256M '%1'"_s.arg(big)));
        Job *job = FileJobRunner::copy({QUrl::fromLocalFile(big)}, url());
        QSignalSpy finished(job, &Job::finished);
        QVERIFY(QTest::qWaitFor([&] { return QFile::exists(m_srv + u"/big.bin"_s) || finished.count(); }, kTimeout));
        if (!finished.count())
            job->cancel();
        const Result r = finished.count() ? Result{finished.first().at(0).toBool(), finished.first().at(1).toString()} : run(job);
        QFile::remove(big);
        if (r.ok)
            QSKIP("the copy finished before it could be canceled");
        QCOMPARE(r.error, QString());
        QVERIFY(!QFile::exists(m_srv + u"/big.bin"_s));
    }
};

QTEST_GUILESS_MAIN(TestSftp)
#include "tst_sftp.moc"
