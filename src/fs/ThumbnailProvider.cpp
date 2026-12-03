// SPDX-License-Identifier: MIT
#include "ThumbnailProvider.h"
#include "../platform/Thumbnailer.h"

#include <QImage>
#include <QMutex>
#include <QQuickTextureFactory>
#include <QUrl>

namespace {
class ThumbResponse : public QQuickImageResponse
{
public:
    ThumbResponse(const QUrl &url, const QSize &size)
        : m_future(platform::Thumbnailer::request(url, size.isValid() && !size.isEmpty() ? size : QSize(256, 256)))
    {
        m_future.then(this, [this](const QImage &img) { finish(img); });
    }

    void finish(const QImage &img)
    {
        {
            QMutexLocker lock(&m_mutex);
            if (m_done)
                return;
            m_done = true;
            m_image = img;
        }
        Q_EMIT finished();
    }

    QQuickTextureFactory *textureFactory() const override
    {
        QMutexLocker lock(&m_mutex);
        return QQuickTextureFactory::textureFactoryForImage(m_image);
    }

    QString errorString() const override
    {
        QMutexLocker lock(&m_mutex);
        return m_image.isNull() ? QStringLiteral("no thumbnail") : QString();
    }

    // The view destroys the delegates scrolled away, which cancels their requests that have not started.
    void cancel() override
    {
        m_future.cancel();
        finish(QImage());
    }

private:
    QFuture<QImage> m_future;
    mutable QMutex m_mutex;
    QImage m_image;
    bool m_done = false;
};
}

QQuickImageResponse *ThumbnailProvider::requestImageResponse(const QString &id, const QSize &requestedSize)
{
    QString enc = id;
    const int at = enc.lastIndexOf(QLatin1Char('@'));
    if (at > 0)
        enc = enc.left(at); // "@mtime" only busts QML's image cache
    const QUrl url(QUrl::fromPercentEncoding(enc.toLatin1()));
    return new ThumbResponse(url, requestedSize);
}
