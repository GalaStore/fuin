// SPDX-License-Identifier: MIT
// The URL lists of copy and cut, as the backend puts them on the clipboard and reads them back.
#include "platform/Clipboard.h"

#include <QMimeData>
#include <QTest>

using namespace Qt::StringLiterals;
namespace Clipboard = platform::Clipboard;

class TestClipboard : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void roundTrip_data()
    {
        QTest::addColumn<bool>("cut");
        QTest::newRow("copy") << false;
        QTest::newRow("cut") << true;
    }

    void roundTrip()
    {
        QFETCH(bool, cut);
        const QList<QUrl> urls{QUrl::fromLocalFile(u"/tmp/ñandú 🐦.md"_s), QUrl(u"sftp://host/srv/a b"_s)};
        QMimeData md;
        Clipboard::setUrls(&md, urls, cut);
        QCOMPARE(Clipboard::urls(&md), urls);
        QCOMPARE(Clipboard::isCut(&md), cut);
    }

    void foreignUrlsAreCopies()
    {
        QMimeData md;
        md.setUrls({QUrl::fromLocalFile(u"/tmp/a"_s)});
        QVERIFY(!Clipboard::isCut(&md));
    }
};

QTEST_GUILESS_MAIN(TestClipboard)
#include "tst_clipboard.moc"
