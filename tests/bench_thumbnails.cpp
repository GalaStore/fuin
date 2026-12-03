// SPDX-License-Identifier: MIT
// Usage: bench_thumbnails [count]   (default: 5000)
// Flings through a grid of count 1024x768 JPEG photos as a view would (8 columns, 6 rows in view and 2 above and
// below, a screen a frame), asking for the thumbnails coming into view and canceling the ones leaving, and times the
// work on the UI thread per frame and how long the last screen takes once scrolling stops; then thumbnails
// everything, and again from the disk cache, as after a restart. HOME and the XDG folders point to a temporary folder.
#include "platform/Thumbnailer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHash>
#include <QTemporaryDir>
#include <QTimer>
#include <QtConcurrentMap>

#include <cstdio>
#include <numeric>

using namespace Qt::StringLiterals;

namespace {

constexpr int kCols = 8, kRows = 6, kBuffer = 2, kStep = 6, kFrameMs = 16;
constexpr QSize kSize(192, 192); // a 128 px cell at 1.5x, as FileDelegate asks

struct Scroll {
    double maxWorkMs = 0, maxLateMs = 0;
    qint64 lastScreenMs = 0;
    int requested = 0, canceled = 0;
};

Scroll scroll(const QList<QUrl> &urls)
{
    const int n = int(urls.size());
    const int lastTop = qMax(0, (n + kCols - 1) / kCols - kRows);
    Scroll s;
    QHash<int, QFuture<QImage>> live;
    int top = 0;
    qint64 stoppedAt = -1, prevTick = -1;
    QElapsedTimer clock, work;
    clock.start();
    QEventLoop loop;
    QTimer timer;
    timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer, &QTimer::timeout, [&] {
        const qint64 now = clock.nsecsElapsed();
        if (prevTick >= 0)
            s.maxLateMs = qMax(s.maxLateMs, (now - prevTick) / 1e6 - kFrameMs);
        prevTick = now;
        work.start();
        const int lo = qMax(0, top - kBuffer) * kCols, hi = qMin(n, (top + kRows + kBuffer) * kCols);
        for (auto it = live.begin(); it != live.end();) {
            if (it.key() >= lo && it.key() < hi) {
                ++it;
                continue;
            }
            if (!it->isFinished()) {
                it->cancel();
                ++s.canceled;
            }
            it = live.erase(it);
        }
        for (int i = lo; i < hi; ++i) {
            if (!live.contains(i)) {
                live.insert(i, platform::Thumbnailer::request(urls.at(i), kSize));
                ++s.requested;
            }
        }
        s.maxWorkMs = qMax(s.maxWorkMs, work.nsecsElapsed() / 1e6);
        if (top < lastTop) {
            top = qMin(lastTop, top + kStep);
            return;
        }
        if (stoppedAt < 0)
            stoppedAt = now;
        for (int i = top * kCols; i < qMin(n, (top + kRows) * kCols); ++i)
            if (!live.value(i).isFinished())
                return;
        s.lastScreenMs = (now - stoppedAt) / 1000000;
        loop.quit();
    });
    timer.start(kFrameMs);
    loop.exec();
    for (QFuture<QImage> &f : live)
        f.waitForFinished();
    return s;
}

// Thumbnails of every url, waited for; returns the milliseconds taken and counts the null ones.
qint64 all(const QList<QUrl> &urls, int &nulls)
{
    QElapsedTimer t;
    t.start();
    QList<QFuture<QImage>> futures;
    for (const QUrl &u : urls)
        futures << platform::Thumbnailer::request(u, kSize);
    nulls = 0;
    for (QFuture<QImage> &f : futures)
        nulls += f.result().isNull();
    return t.elapsed();
}

}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const int n = argc > 1 ? QByteArray(argv[1]).toInt() : 5000;
    QTemporaryDir tmp;
    if (!tmp.isValid() || n <= 0) {
        std::fprintf(stderr, "usage: bench_thumbnails [count]\n");
        return 1;
    }
    for (const char *var : {"HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS"})
        qputenv(var, tmp.filePath(QString::fromLatin1(var)).toUtf8());

    QDir().mkpath(tmp.filePath(u"photos"_s));
    QList<QUrl> urls(n);
    QList<int> idx(n);
    std::iota(idx.begin(), idx.end(), 0);
    QUrl *out = urls.data();
    QElapsedTimer t;
    t.start();
    QtConcurrent::blockingMap(idx, [&](int i) {
        QImage img(1024, 768, QImage::Format_RGB32);
        for (int y = 0; y < img.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = 0; x < img.width(); ++x)
                line[x] = qRgb((x + i) & 255, (y * 3 + i * 7) & 255, ((x ^ y) + i * 13) & 255);
        }
        const QString file = tmp.filePath(u"photos/%1.jpg"_s.arg(i, 5, 10, QLatin1Char('0')));
        img.save(file, "JPEG", 85);
        out[i] = QUrl::fromLocalFile(file);
    });
    std::printf("%d photos of 1024x768 made in %lld ms\n", n, t.elapsed());

    int failures = 0;
    const auto report = [&](const char *what, const Scroll &s) {
        std::printf("%s: %d requested, %d canceled; UI thread per frame: max %.2f ms work, max %.1f ms late; "
                    "last screen %lld ms after stopping\n",
                    what, s.requested, s.canceled, s.maxWorkMs, s.maxLateMs, s.lastScreenMs);
        if (s.maxWorkMs > kFrameMs) {
            std::printf("FAIL: thumbnail work stalled the UI thread for more than a frame\n");
            ++failures;
        }
    };
    report("scroll, cold cache", scroll(urls));

    int nulls = 0;
    qint64 ms = all(urls, nulls);
    std::printf("all %d, the rest made: %lld ms\n", n, ms);
    const qsizetype cached = QDir(tmp.filePath(u"XDG_CACHE_HOME/thumbnails/large"_s)).entryList(QDir::Files).size();
    ms = all(urls, nulls);
    std::printf("all %d from the disk cache (%lld files), as after a restart: %lld ms\n", n, qlonglong(cached), ms);
    if (nulls || cached != n) {
        std::printf("FAIL: %d without a thumbnail, %lld of %d cached\n", nulls, qlonglong(cached), n);
        ++failures;
    }
    report("scroll, warm cache", scroll(urls));
    return failures ? 1 : 0;
}
