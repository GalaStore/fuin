// SPDX-License-Identifier: MIT
// The sidebar follows its place folders appearing, going and being renamed.
#include "app/Config.h"
#include "fs/PlacesModel.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;

namespace {
constexpr int kTimeout = 5000;

QStringList names(const PlacesModel &m)
{
    QStringList out;
    for (int i = 0; i < m.rowCount(); ++i)
        out << m.data(m.index(i), PlacesModel::NameRole).toString();
    return out;
}
}

class TestPlacesModel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QFile::remove(Config::instance()->configFile());
        QVERIFY(Config::instance()->configFile().contains(QLatin1String(".qttest")));
    }

    void cleanupTestCase() { QFile::remove(Config::instance()->configFile()); }

    void followsPlaceFolders()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Config::instance()->setExtraPlacesSetting({u"Probe|"_s + dir.filePath(u"probe"_s) + u"|folder"_s});
        Config::instance()->setProjectsSetting({dir.filePath(u"code"_s)});
        PlacesModel m;
        QVERIFY(!names(m).contains(u"Probe"_s));

        QVERIFY(QDir(dir.path()).mkdir(u"probe"_s));
        QTRY_VERIFY_WITH_TIMEOUT(names(m).contains(u"Probe"_s), kTimeout);
        QVERIFY(QDir(dir.path()).mkdir(u"code"_s));
        QTRY_VERIFY_WITH_TIMEOUT(names(m).contains(u"Projects"_s), kTimeout);

        QVERIFY(QDir(dir.path()).rename(u"probe"_s, u"elsewhere"_s));
        QTRY_VERIFY_WITH_TIMEOUT(!names(m).contains(u"Probe"_s), kTimeout);
        QVERIFY(QDir(dir.filePath(u"code"_s)).removeRecursively());
        QTRY_VERIFY_WITH_TIMEOUT(!names(m).contains(u"Projects"_s), kTimeout);

        // Other changes in the parent folder are not reloads.
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QFile f(dir.filePath(u"unrelated"_s));
        QVERIFY(f.open(QIODevice::WriteOnly));
        QTest::qWait(300);
        QCOMPARE(reset.count(), 0);
    }
};

QTEST_GUILESS_MAIN(TestPlacesModel)
#include "tst_placesmodel.moc"
