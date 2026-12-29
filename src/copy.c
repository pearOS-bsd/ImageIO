/* CGImageCreateCopyWithParameters: a copy of a picture in another size and format.  BSD-2-Clause.
 *
 * Private and used by sips (resize, crop, pad, rotate, flip, profile match).  The signature is in the name of the
 * function it forwards to on macOS 26.7.2; what the arguments mean was recorded from sips (docs IMAGEIO.md):
 * a bitmap of the asked format is made, filled with `fill`, and the source is drawn through `transform`, which maps
 * source pixels (origin at the bottom left) to destination pixels. */
#include "internal.h"

CGImageRef CGImageCreateCopyWithParameters(CGImageRef image, CGColorRef fill, CGAffineTransform transform, size_t width,
                                           size_t height, size_t bpc, size_t bpp, size_t bpr, CGColorSpaceRef space,
                                           uint32_t info, bool interpolate, CGColorRenderingIntent intent,
                                           CGInterpolationQuality quality, bool unused) {
    if (!image || !width || !height || width > IIO_MAX_PIXELS / height) return NULL;
    if (!space) space = CGImageGetColorSpace(image);
    size_t components = CGColorSpaceGetNumberOfComponents(space);
    CGContextRef c = CGBitmapContextCreate(NULL, width, height, bpc, bpr, space, info);
    /* formats a bitmap context cannot have (24 bits per pixel) become the nearest one it can, rows aligned to 16 */
    if (!c) {
        CGImageAlphaInfo alpha = CGImageGetAlphaInfo(image);
        uint32_t other = info;
        if (components == 3)   /* 16 bits per component keep the byte order of the source */
            other = (alpha == kCGImageAlphaNone || alpha == kCGImageAlphaNoneSkipLast || alpha == kCGImageAlphaNoneSkipFirst
                         ? (uint32_t)kCGImageAlphaNoneSkipLast
                         : (uint32_t)kCGImageAlphaPremultipliedLast) |
                    (bpc > 8 ? CGImageGetBitmapInfo(image) & kCGBitmapByteOrderMask : 0);
        size_t pixel = (components + (components == 3)) * bpc / 8;
        c = CGBitmapContextCreate(NULL, width, height, bpc, (width * pixel + 15) & ~(size_t)15, space, other);
    }
    if (!c) return NULL;
    CGRect all = CGRectMake(0, 0, width, height);
    if (fill) {
        CGContextSetFillColorWithColor(c, fill);
        CGContextFillRect(c, all);
    }
    CGContextSetRenderingIntent(c, intent);
    CGContextSetInterpolationQuality(c, interpolate ? kCGInterpolationHigh : kCGInterpolationNone);
    CGContextConcatCTM(c, transform);
    CGContextDrawImage(c, CGRectMake(0, 0, CGImageGetWidth(image), CGImageGetHeight(image)), image);
    CGImageRef copy = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    return copy;
}
