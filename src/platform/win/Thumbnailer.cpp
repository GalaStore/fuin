// SPDX-License-Identifier: MIT
// IShellItemImageFactory: Windows' own thumbnail handlers and cache (thumbcache_*.db), shared with Explorer. Files no
// handler thumbnails fall back to Qt's image readers.
#include "../ThumbnailerBackend.h"

#include <QDir>

#include <windows.h>
#include <shobjidl.h>

namespace platform::Thumbnailer {

QImage generate(const QUrl &, qint64, const std::function<QString()> &localFile, const QSize &size)
{
    const QString path = localFile();
    if (path.isEmpty())
        return {};
    QImage img;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellItemImageFactory *factory = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), nullptr,
                                              IID_PPV_ARGS(&factory)))) {
        HBITMAP bitmap = nullptr;
        // Without THUMBNAILONLY the shell answers with the file type's icon, which the view draws itself.
        if (SUCCEEDED(factory->GetImage(SIZE{size.width(), size.height()}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bitmap))) {
            img = QImage::fromHBITMAP(bitmap);
            DeleteObject(bitmap);
        }
        factory->Release();
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return img.isNull() ? readImage(path, size) : img;
}

}
