// SPDX-License-Identifier: MIT
// QLThumbnailGenerator: Quick Look's thumbnail extensions and cache, as Finder uses them. Files it cannot thumbnail
// fall back to Qt's image readers.
#include "../ThumbnailerBackend.h"

#import <Foundation/Foundation.h>
#import <QuickLookThumbnailing/QuickLookThumbnailing.h>

namespace platform::Thumbnailer {

QImage generate(const QUrl &, qint64, const std::function<QString()> &localFile, const QSize &size)
{
    const QString path = localFile();
    if (path.isEmpty())
        return {};
    __block QImage img;
    @autoreleasepool {
        auto *request = [[QLThumbnailGenerationRequest alloc] initWithFileAtURL:[NSURL fileURLWithPath:path.toNSString()]
                                                                           size:CGSizeMake(size.width(), size.height())
                                                                          scale:1
                                                            representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [[QLThumbnailGenerator sharedGenerator]
            generateBestRepresentationForRequest:request
                               completionHandler:^(QLThumbnailRepresentation *thumbnail, NSError *) {
                                   if (CGImageRef cg = thumbnail ? thumbnail.CGImage : nullptr) {
                                       img = QImage(int(CGImageGetWidth(cg)), int(CGImageGetHeight(cg)), QImage::Format_ARGB32_Premultiplied);
                                       img.fill(Qt::transparent);
                                       CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
                                       CGContextRef ctx = CGBitmapContextCreate(img.bits(), img.width(), img.height(), 8, img.bytesPerLine(), space,
                                                                                kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
                                       CGContextDrawImage(ctx, CGRectMake(0, 0, img.width(), img.height()), cg);
                                       CGContextRelease(ctx);
                                       CGColorSpaceRelease(space);
                                   }
                                   dispatch_semaphore_signal(done);
                               }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_release(done);
        [request release];
    }
    return img.isNull() ? readImage(path, size) : img;
}

}
