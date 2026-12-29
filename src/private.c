/* Private functions that programs and frameworks of macOS import.  BSD-2-Clause.
 * Signatures from their symbols and from Zword on macOS 26.7.2; what they answer was recorded by calling Apple's
 * (tests/iotest.c "private"). */
#include "internal.h"
#include <IOSurface/IOSurfaceRef.h>

/* a bitmap of `w` x `h` with the picture drawn into all of it, rows aligned to 16 */
static CGImageRef redrawn(CGImageRef image, size_t w, size_t h, size_t bpc, CGColorSpaceRef space, uint32_t info) {
    size_t channels = CGColorSpaceGetNumberOfComponents(space) + (info == kCGImageAlphaNone ? 0 : 1);
    size_t bpr = (w * channels * bpc / 8 + 15) & ~(size_t)15;
    CGContextRef c = CGBitmapContextCreate(NULL, w, h, bpc, bpr, space, info);
    if (!c) return NULL;
    CGContextSetBlendMode(c, kCGBlendModeCopy);
    CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
    CGContextDrawImage(c, CGRectMake(0, 0, w, h), image);
    CGImageRef out = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    return out;
}

CGImageRef CGImageCreateByScaling(CGImageRef image, size_t width, size_t height, int options) {
    if (!image || !width || !height || width > UINT32_MAX || height > UINT32_MAX || width > IIO_MAX_PIXELS / height) return NULL;
    CGColorSpaceRef space = CGImageGetColorSpace(image);
    if (!space) return NULL;
    size_t bpc = CGImageGetBitsPerComponent(image);
    CGImageRef out = redrawn(image, width, height, bpc, space, CGImageGetBitmapInfo(image));
    if (out) return out;
    /* a format no bitmap context has (indexed, 24 bits): 8 bits of RGB with alpha */
    return redrawn(image, width, height, 8, cs_srgb(), kCGImageAlphaPremultipliedLast);
}

CGImageRef CGImageCreateByMatchingToColorSpace(CGImageRef image, CGColorSpaceRef space) {
    if (!image || !space) return NULL;
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image), bpc = CGImageGetBitsPerComponent(image);
    bool gray = CGColorSpaceGetModel(space) == kCGColorSpaceModelMonochrome;
    uint32_t alpha = CGImageGetAlphaInfo(image);
    /* a bitmap context takes premultiplied alpha only, and gray without alpha has no filler byte */
    if (alpha == kCGImageAlphaLast) alpha = kCGImageAlphaPremultipliedLast;
    if (alpha == kCGImageAlphaFirst) alpha = kCGImageAlphaPremultipliedFirst;
    if (gray && (alpha == kCGImageAlphaNoneSkipFirst || alpha == kCGImageAlphaNoneSkipLast)) alpha = kCGImageAlphaNone;
    if (gray && alpha == kCGImageAlphaPremultipliedFirst) alpha = kCGImageAlphaPremultipliedLast;
    if (!gray && alpha == kCGImageAlphaNone) alpha = kCGImageAlphaNoneSkipLast;
    if (bpc < 8) bpc = 8;
    return redrawn(image, w, h, bpc, space, alpha);
}

/* BGRA and RGBA surfaces become 8-bit RGBA, L008 gray; other formats are not read yet */
CGImageRef CGImageCreateFromIOSurface(IOSurfaceRef surface, CFDictionaryRef options) {
    if (!surface) return NULL;
    OSType format = IOSurfaceGetPixelFormat(surface);
    bool gray = format == 'L008';
    if (!gray && format != 'BGRA' && format != 'RGBA') return NULL;
    size_t w = IOSurfaceGetWidth(surface), h = IOSurfaceGetHeight(surface), stride = IOSurfaceGetBytesPerRow(surface);
    if (!w || !h || w > IIO_MAX_PIXELS / h || IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL)) return NULL;
    Pix px = { 0 };
    const uint8_t *base = IOSurfaceGetBaseAddress(surface);
    bool ok = base && pix_alloc(&px, w, h, 8, gray ? 8 : 32, gray ? kCGImageAlphaNone : kCGImageAlphaPremultipliedLast);
    for (size_t y = 0; ok && y < h; y++) {
        const uint8_t *in = base + y * stride;
        uint8_t *out = px.data + y * px.bpr;
        if (gray || format == 'RGBA') {
            memcpy(out, in, gray ? w : 4 * w);
            continue;
        }
        for (size_t x = 0; x < w; x++, in += 4, out += 4) {
            out[0] = in[2];
            out[1] = in[1];
            out[2] = in[0];
            out[3] = in[3];
        }
    }
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    if (!ok) {
        free(px.data);
        return NULL;
    }
    px.cs = gray ? cs_gray() : cs_srgb();
    return pix_image(&px);
}

/* the file name extensions of a type, of every type we read when none is given */
CFArrayRef CGImageSourceCopyTypeExtensions(CFStringRef type) {
    static const struct { const char *type, *ext; } all[] = {
        { "public.jpeg", "jpg jpeg jpe jfif jps" }, { "public.png", "png" }, { "com.compuserve.gif", "gif" },
        { "public.tiff", "tiff tif fax g3 jfx jfax efx" }, { "com.microsoft.bmp", "bmp" }, { "com.apple.icns", "icns" }, { "public.heic", "heic" }, { "com.microsoft.ico", "ico" }, { "org.webmproject.webp", "webp" },
    };
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        if (type) {
            CFStringRef name = CFStringCreateWithCString(NULL, all[i].type, kCFStringEncodingUTF8);
            bool match = CFEqual(name, type);
            CFRelease(name);
            if (!match) continue;
        }
        CFStringRef words = CFStringCreateWithCString(NULL, all[i].ext, kCFStringEncodingUTF8);
        CFArrayRef split = CFStringCreateArrayBySeparatingStrings(NULL, words, CFSTR(" "));
        CFArrayAppendArray(list, split, CFRangeMake(0, CFArrayGetCount(split)));
        CFRelease(split);
        CFRelease(words);
    }
    return list;
}
