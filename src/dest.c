/* CGImageDestination, and the pixels the writers take from a CGImage.  BSD-2-Clause. */
#include "internal.h"
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

/* CoreGraphics exports it; its header does not declare it */
extern size_t CGDataConsumerPutBytes(CGDataConsumerRef consumer, const void *buffer, size_t count);

/* ---- pixels */
CFDataRef icc_of(CGImageRef img, bool *srgb) {
    *srgb = false;
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    if (!cs) return NULL;
    if (CGColorSpaceGetModel(cs) == kCGColorSpaceModelIndexed) cs = CGColorSpaceGetBaseColorSpace(cs);
    CFStringRef name = CGColorSpaceCopyName(cs);
    if (name) {
        *srgb = CFEqual(name, kCGColorSpaceSRGB);
        CFRelease(name);
    }
    CGColorSpaceModel m = CGColorSpaceGetModel(cs);
    if (m != kCGColorSpaceModelRGB && m != kCGColorSpaceModelMonochrome) return NULL;
    return CGColorSpaceCopyICCData(cs);
}

/* the usual layouts are copied byte for byte; everything else is drawn into an sRGB bitmap */
static bool direct(CGImageRef img, Raw *r, bool allow16, bool force_rgb) {
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    if (!cs || CGImageGetDecode(img)) return false;
    CGColorSpaceModel m = CGColorSpaceGetModel(cs);
    size_t bpc = CGImageGetBitsPerComponent(img), bpp = CGImageGetBitsPerPixel(img);
    uint32_t info = CGImageGetBitmapInfo(img);
    uint32_t order = info & kCGBitmapByteOrderMask;
    CGImageAlphaInfo a = CGImageGetAlphaInfo(img);
    int colors = m == kCGColorSpaceModelMonochrome ? 1 : m == kCGColorSpaceModelRGB ? 3 : 0;
    if (!colors || (info & kCGBitmapFloatComponents)) return false;
    if (bpc == 8) {
        if (order && !(order == kCGBitmapByteOrder32Big && bpp == 32)) return false;
    } else if (bpc != 16 || !allow16 || order != kCGBitmapByteOrder16Little) {
        return false;
    }
    bool alpha = a == kCGImageAlphaLast || a == kCGImageAlphaPremultipliedLast;
    bool skip = a == kCGImageAlphaNoneSkipLast;
    if (!(alpha || skip || a == kCGImageAlphaNone)) return false;
    size_t channels = (size_t)colors + (alpha || skip ? 1 : 0);
    if (bpp != channels * bpc) return false;
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(img));
    if (!data) return false;
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img), bpr = CGImageGetBytesPerRow(img);
    size_t unit = bpc / 8;
    int out = force_rgb ? (alpha ? 4 : 3) : colors + (alpha ? 1 : 0);
    r->w = w;
    r->h = h;
    r->channels = out;
    r->depth = (int)bpc;
    bool ok = (size_t)CFDataGetLength(data) >= (h - 1) * bpr + w * channels * unit;
    r->data = ok ? malloc(w * h * (size_t)out * unit) : NULL;
    ok = r->data != NULL;
    for (size_t y = 0; ok && y < h; y++) {
        const uint8_t *in = CFDataGetBytePtr(data) + y * bpr;
        uint8_t *o = r->data + y * w * (size_t)out * unit;
        for (size_t x = 0; x < w; x++, in += channels * unit, o += (size_t)out * unit) {
            for (int k = 0; k < out; k++) {
                bool is_alpha = alpha && k == out - 1;
                size_t src = is_alpha ? (size_t)colors : colors == 1 ? 0 : (size_t)k;
                memcpy(o + (size_t)k * unit, in + src * unit, unit);
            }
            if (a == kCGImageAlphaPremultipliedLast) {
                unsigned max = unit == 1 ? 255 : 65535;
                unsigned av = unit == 1 ? in[colors] : (unsigned)(in[2 * colors] | in[2 * colors + 1] << 8);
                for (int k = 0; av && k < out - 1; k++) {
                    unsigned v = unit == 1 ? o[k] : (unsigned)(o[2 * k] | o[2 * k + 1] << 8);
                    v = (unsigned)(((uint64_t)v * max + av / 2) / av);
                    if (v > max) v = max;
                    o[(size_t)k * unit] = (uint8_t)v;
                    if (unit == 2) o[2 * k + 1] = (uint8_t)(v >> 8);
                }
            }
        }
    }
    CFRelease(data);
    return ok;
}

bool raw_cmyk(CGImageRef img, Raw *r) {
    memset(r, 0, sizeof *r);
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img), bpr = CGImageGetBytesPerRow(img);
    if (!cs || CGColorSpaceGetModel(cs) != kCGColorSpaceModelCMYK || CGImageGetDecode(img) || CGImageGetBitsPerComponent(img) != 8 ||
        CGImageGetBitsPerPixel(img) != 32 || CGImageGetBitmapInfo(img) != kCGImageAlphaNone || !w || !h || w > IIO_MAX_PIXELS / h)
        return false;
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(img));
    if (!data) return false;
    r->data = (size_t)CFDataGetLength(data) >= (h - 1) * bpr + w * 4 ? malloc(w * h * 4) : NULL;
    for (size_t y = 0; r->data && y < h; y++) memcpy(r->data + y * w * 4, CFDataGetBytePtr(data) + y * bpr, w * 4);
    CFRelease(data);
    r->w = w;
    r->h = h;
    r->channels = 4;
    r->depth = 8;
    return r->data != NULL;
}

bool raw_from_image(CGImageRef img, Raw *r, bool allow16, bool force_rgb) {
    memset(r, 0, sizeof *r);
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
    if (!w || !h || w > IIO_MAX_PIXELS / h) return false;
    if (direct(img, r, allow16, force_rgb)) return true;
    CGImageAlphaInfo a = CGImageGetAlphaInfo(img);
    CGColorSpaceRef src = CGImageGetColorSpace(img);
    bool indexed = src && CGColorSpaceGetModel(src) == kCGColorSpaceModelIndexed;
    bool alpha = !(a == kCGImageAlphaNone || a == kCGImageAlphaNoneSkipFirst || a == kCGImageAlphaNoneSkipLast) && !indexed;
    CGColorSpaceRef cs = cs_srgb();
    uint8_t *px = calloc(h, w * 4);
    CGContextRef c = px ? CGBitmapContextCreate(px, w, h, 8, w * 4, cs, (uint32_t)kCGImageAlphaPremultipliedLast) : NULL;
    CGColorSpaceRelease(cs);
    if (!c) {
        free(px);
        return false;
    }
    CGContextSetBlendMode(c, kCGBlendModeCopy);
    CGContextDrawImage(c, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), img);
    CGContextRelease(c);
    r->w = w;
    r->h = h;
    r->depth = 8;
    r->channels = alpha ? 4 : 3;
    r->data = px;
    uint8_t *o = px;
    for (size_t i = 0; i < w * h; i++) {
        uint8_t p[4];
        memcpy(p, px + 4 * i, 4);
        for (int k = 0; alpha && p[3] && k < 3; k++) {
            unsigned v = (p[k] * 255u + p[3] / 2u) / p[3];
            p[k] = (uint8_t)(v > 255 ? 255 : v);
        }
        memcpy(o, p, (size_t)r->channels);
        o += r->channels;
    }
    return true;
}

void raw_orient(Raw *r, int orientation) {
    if (orientation < 2 || orientation > 8) return;
    size_t w = r->w, h = r->h, px = (size_t)r->channels * (size_t)r->depth / 8;
    bool swap = orientation >= 5;
    size_t ow = swap ? h : w, oh = swap ? w : h;
    uint8_t *out = malloc(ow * oh * px);
    if (!out) return;
    for (size_t y = 0; y < oh; y++)
        for (size_t x = 0; x < ow; x++) {
            size_t sx = x, sy = y;
            switch (orientation) {
            case 2: sx = w - 1 - x; break;
            case 3: sx = w - 1 - x; sy = h - 1 - y; break;
            case 4: sy = h - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = h - 1 - x; break;
            case 7: sx = w - 1 - y; sy = h - 1 - x; break;
            case 8: sx = w - 1 - y; sy = x; break;
            }
            memcpy(out + (y * ow + x) * px, r->data + (sy * w + sx) * px, px);
        }
    free(r->data);
    r->data = out;
    r->w = ow;
    r->h = oh;
}

/* ---- the destination */
enum { D_PNG, D_JPEG, D_GIF, D_TIFF, D_BMP, D_ICNS, D_COUNT };
static const char *const utis[D_COUNT] = { "public.png", "public.jpeg", "com.compuserve.gif", "public.tiff",
                                           "com.microsoft.bmp", "com.apple.icns" };

struct CGImageDestination {
    uint8_t base[IIO_BASE_SIZE];
    int kind;
    size_t max, n;
    Item *items;
    CFMutableDataRef data;
    CFURLRef url;
    CGDataConsumerRef consumer;
    CFDictionaryRef props;
    bool done;
};

static void dest_finalize(CFTypeRef cf) {
    struct CGImageDestination *d = (struct CGImageDestination *)cf;
    for (size_t i = 0; i < d->n; i++) {
        CGImageRelease(d->items[i].image);
        if (d->items[i].props) CFRelease(d->items[i].props);
        if (d->items[i].xmp) CFRelease(d->items[i].xmp);
    }
    free(d->items);
    if (d->data) CFRelease(d->data);
    if (d->url) CFRelease(d->url);
    if (d->consumer) CGDataConsumerRelease(d->consumer);
    if (d->props) CFRelease(d->props);
}

CFTypeID CGImageDestinationGetTypeID(void) {
    static CFTypeID type;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ type = iio_class("CGImageDestination", dest_finalize); });
    return type;
}

CFArrayRef CGImageDestinationCopyTypeIdentifiers(void) {
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, D_COUNT, &kCFTypeArrayCallBacks);
    static const int order[D_COUNT] = { D_JPEG, D_PNG, D_GIF, D_TIFF, D_BMP, D_ICNS };
    for (int i = 0; i < D_COUNT; i++) {
        CFStringRef u = CFStringCreateWithCString(NULL, utis[order[i]], kCFStringEncodingUTF8);
        CFArrayAppendValue(a, u);
        CFRelease(u);
    }
    return a;
}

static struct CGImageDestination *dest_new(CFStringRef type, size_t count) {
    char name[64];
    if (!type || !count || count > 65536 || !CFStringGetCString(type, name, sizeof name, kCFStringEncodingUTF8))
        return NULL;
    int kind = 0;
    while (kind < D_COUNT && strcmp(name, utis[kind])) kind++;
    if (kind == D_COUNT) return NULL;
    struct CGImageDestination *d =
        iio_instance(CGImageDestinationGetTypeID(), sizeof *d - IIO_BASE_SIZE);
    if (!d) return NULL;
    d->kind = kind;
    d->max = count;
    d->items = calloc(count, sizeof *d->items);
    return d;
}

CGImageDestinationRef CGImageDestinationCreateWithData(CFMutableDataRef data, CFStringRef type, size_t count,
                                                       CFDictionaryRef options) {
    (void)options;
    struct CGImageDestination *d = data ? dest_new(type, count) : NULL;
    if (d) d->data = (CFMutableDataRef)CFRetain(data);
    return d;
}

CGImageDestinationRef CGImageDestinationCreateWithURL(CFURLRef url, CFStringRef type, size_t count,
                                                      CFDictionaryRef options) {
    (void)options;
    struct CGImageDestination *d = url ? dest_new(type, count) : NULL;
    if (d) d->url = CFRetain(url);
    return d;
}

CGImageDestinationRef CGImageDestinationCreateWithDataConsumer(CGDataConsumerRef consumer, CFStringRef type,
                                                               size_t count, CFDictionaryRef options) {
    (void)options;
    struct CGImageDestination *d = consumer ? dest_new(type, count) : NULL;
    if (d) d->consumer = CGDataConsumerRetain(consumer);
    return d;
}

void CGImageDestinationSetProperties(CGImageDestinationRef idst, CFDictionaryRef properties) {
    struct CGImageDestination *d = (struct CGImageDestination *)idst;
    if (!d || d->done) return;
    if (d->props) CFRelease(d->props);
    d->props = properties ? CFDictionaryCreateCopy(NULL, properties) : NULL;
}

/* later keys win; kCFNull removes; the {…} dictionaries are merged key by key */
static void merge(CFMutableDictionaryRef into, CFDictionaryRef from) {
    if (!from) return;
    CFIndex n = CFDictionaryGetCount(from);
    const void **k = malloc(sizeof *k * (size_t)(2 * n + 1)), **v = k + n;
    CFDictionaryGetKeysAndValues(from, k, v);
    for (CFIndex i = 0; i < n; i++) {
        CFTypeRef old = CFDictionaryGetValue(into, k[i]);
        if (v[i] == kCFNull) {
            CFDictionaryRemoveValue(into, k[i]);
        } else if (old && CFGetTypeID(old) == CFDictionaryGetTypeID() && CFGetTypeID(v[i]) == CFDictionaryGetTypeID()) {
            CFMutableDictionaryRef sub = CFDictionaryCreateMutableCopy(NULL, 0, old);
            merge(sub, v[i]);
            CFDictionarySetValue(into, k[i], sub);
            CFRelease(sub);
        } else {
            CFDictionarySetValue(into, k[i], v[i]);
        }
    }
    free(k);
}

static void add(struct CGImageDestination *d, CGImageRef image, CFDictionaryRef base, CFDictionaryRef props) {
    if (!d || d->done || !image || d->n >= d->max) return;
    CFMutableDictionaryRef p = dict_new();
    merge(p, base);
    merge(p, props);
    d->items[d->n].image = CGImageRetain(image);
    d->items[d->n].props = p;
    d->items[d->n].xmp = NULL;
    d->n++;
}

void CGImageDestinationAddImage(CGImageDestinationRef idst, CGImageRef image, CFDictionaryRef properties) {
    add((struct CGImageDestination *)idst, image, NULL, properties);
}

void CGImageDestinationAddImageFromSource(CGImageDestinationRef idst, CGImageSourceRef isrc, size_t index,
                                          CFDictionaryRef properties) {
    CGImageRef img = CGImageSourceCreateImageAtIndex(isrc, index, NULL);
    CFDictionaryRef base = CGImageSourceCopyPropertiesAtIndex(isrc, index, NULL);
    add((struct CGImageDestination *)idst, img, base, properties);
    if (base) CFRelease(base);
    CGImageRelease(img);
}

void CGImageDestinationAddImageAndMetadata(CGImageDestinationRef idst, CGImageRef image, CGImageMetadataRef metadata,
                                           CFDictionaryRef options) {
    struct CGImageDestination *d = (struct CGImageDestination *)idst;
    size_t before = d ? d->n : 0;
    add(d, image, NULL, options);
    if (d && d->n > before && metadata) d->items[before].xmp = CGImageMetadataCreateXMPData(metadata, NULL);
}

void CGImageDestinationAddAuxiliaryDataInfo(CGImageDestinationRef idst, CFStringRef type, CFDictionaryRef info) {
    /* depth and gain maps are not written yet */
    (void)idst;
    (void)type;
    (void)info;
}

bool CGImageDestinationCopyImageSource(CGImageDestinationRef idst, CGImageSourceRef isrc, CFDictionaryRef options,
                                       CFErrorRef *err) {
    (void)options;
    if (err) *err = NULL;
    size_t n = isrc ? CGImageSourceGetCount(isrc) : 0;
    for (size_t i = 0; i < n; i++) CGImageDestinationAddImageFromSource(idst, isrc, i, NULL);
    bool ok = n && CGImageDestinationFinalize(idst);
    if (!ok && err) *err = CFErrorCreate(NULL, CFSTR("com.apple.ImageIO"), 1, NULL);
    return ok;
}

static bool write_url(CFURLRef url, const Buf *b) {
    char path[MAXPATHLEN], tmp[MAXPATHLEN + 16];
    if (!CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof path)) return false;
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    mode_t um = umask(0);
    umask(um);
    fchmod(fd, 0666 & ~um);
    size_t at = 0;
    while (at < b->len) {
        ssize_t n = write(fd, b->p + at, b->len - at);
        if (n <= 0) break;
        at += (size_t)n;
    }
    bool ok = close(fd) == 0 && at == b->len && rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

bool CGImageDestinationFinalize(CGImageDestinationRef idst) {
    struct CGImageDestination *d = (struct CGImageDestination *)idst;
    if (!d || d->done || !d->n) return false;
    d->done = true;
    double quality = -1;
    if (!dict_get_double(d->items[0].props, kCGImageDestinationLossyCompressionQuality, &quality))
        dict_get_double(d->props, kCGImageDestinationLossyCompressionQuality, &quality);
    Buf b = { 0 };
    bool ok = false;
    switch (d->kind) {
    case D_PNG: ok = png_write(&b, &d->items[0]); break;
    case D_JPEG: ok = jpeg_write(&b, &d->items[0], quality); break;
    case D_GIF: ok = gif_write(&b, d->items, d->n, d->props); break;
    case D_TIFF: ok = tiff_write(&b, d->items, d->n); break;
    case D_BMP: ok = bmp_write(&b, &d->items[0]); break;
    case D_ICNS: ok = icns_write(&b, d->items, d->n); break;
    }
    if (ok) {
        if (d->data) CFDataAppendBytes(d->data, b.p, (CFIndex)b.len);
        else if (d->url) ok = write_url(d->url, &b);
        else ok = CGDataConsumerPutBytes(d->consumer, b.p, b.len) == b.len;
    }
    free(b.p);
    return ok;
}
