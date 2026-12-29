/* CGImageSource.  The behaviour (status values, what a damaged or partial file answers, thumbnail formats)
 * follows what tests/iotest.c printed on macOS 26.7.2.  BSD-2-Clause. */
#include "internal.h"
#include <dispatch/dispatch.h>

struct CGImageSource {
    uint8_t base[IIO_BASE_SIZE];
    CFDataRef data;
    bool final;
    bool incremental;
    bool parsed;       /* parse() succeeded */
    Doc doc;
};

static const Format *const formats[] = { &fmt_png, &fmt_jpeg, &fmt_gif, &fmt_tiff, &fmt_icns, &fmt_bmp, &fmt_heic, &fmt_webp, &fmt_ico };
#define NFORMATS (sizeof formats / sizeof *formats)

static CFArrayRef allowed;   /* CGImageSourceSetAllowableTypes */

static const Format *sniff(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < NFORMATS; i++) {
        if (!formats[i]->sniff(p, n)) continue;
        if (allowed) {
            CFStringRef u = CFStringCreateWithCString(NULL, formats[i]->uti, kCFStringEncodingUTF8);
            bool ok = CFArrayContainsValue(allowed, CFRangeMake(0, CFArrayGetCount(allowed)), u);
            CFRelease(u);
            if (!ok) continue;
        }
        return formats[i];
    }
    return NULL;
}

static void doc_clear(struct CGImageSource *s) {
    Doc *d = &s->doc;
    if (d->fmt && d->fmt->close) d->fmt->close(d);
    for (size_t i = 0; d->props && i < d->count; i++)
        if (d->props[i]) CFRelease(d->props[i]);
    free(d->props);
    if (d->container) CFRelease(d->container);
    memset(d, 0, sizeof *d);
    s->parsed = false;
}

static void source_finalize(CFTypeRef cf) {
    struct CGImageSource *s = (struct CGImageSource *)cf;
    doc_clear(s);
    if (s->data) CFRelease(s->data);
}

CFTypeID CGImageSourceGetTypeID(void) {
    static CFTypeID type;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ type = iio_class("CGImageSource", source_finalize); });
    return type;
}

static void load(struct CGImageSource *s, CFDataRef data, bool final) {
    doc_clear(s);
    CFDataRef old = s->data;
    s->data = data ? CFDataCreateCopy(NULL, data) : NULL;
    if (old) CFRelease(old);
    s->final = final;
    if (!s->data) return;
    Doc *d = &s->doc;
    d->data = CFDataGetBytePtr(s->data);
    d->len = (size_t)CFDataGetLength(s->data);
    d->fmt = sniff(d->data, d->len);
    if (!d->fmt) return;
    d->container = dict_new();
    s->parsed = d->fmt->parse(d);
    if (!s->parsed) {
        /* the type is known but the file cannot be read: one image with no properties */
        const Format *f = d->fmt;
        const uint8_t *p = d->data;
        size_t n = d->len;
        CFMutableDictionaryRef c = d->container;
        d->container = NULL;
        doc_clear(s);
        d->fmt = f;
        d->data = p;
        d->len = n;
        d->container = c;
        CFDictionaryRemoveAllValues(c);
        doc_frames(d, 1);
        d->fmt = f;
    }
    dict_int(d->container, kCGImagePropertyFileSize, (long)d->len);
}

static struct CGImageSource *source_new(void) {
    return iio_instance(CGImageSourceGetTypeID(), sizeof(struct CGImageSource) - IIO_BASE_SIZE);
}

CGImageSourceRef CGImageSourceCreateWithData(CFDataRef data, CFDictionaryRef options) {
    (void)options;
    if (!data) return NULL;
    struct CGImageSource *s = source_new();
    if (s) load(s, data, true);
    return s;
}

CGImageSourceRef CGImageSourceCreateWithDataProvider(CGDataProviderRef provider, CFDictionaryRef options) {
    if (!provider) return NULL;
    CFDataRef data = CGDataProviderCopyData(provider);
    if (!data) return NULL;
    CGImageSourceRef s = CGImageSourceCreateWithData(data, options);
    CFRelease(data);
    return s;
}

static CFDataRef read_url(CFURLRef url) {
    CFReadStreamRef r = url ? CFReadStreamCreateWithFile(NULL, url) : NULL;
    if (!r) return NULL;
    CFMutableDataRef d = NULL;
    if (CFReadStreamOpen(r)) {
        d = CFDataCreateMutable(NULL, 0);
        uint8_t chunk[65536];
        CFIndex n;
        while ((n = CFReadStreamRead(r, chunk, sizeof chunk)) > 0) CFDataAppendBytes(d, chunk, n);
        CFReadStreamClose(r);
        if (n < 0) {
            CFRelease(d);
            d = NULL;
        }
    }
    CFRelease(r);
    return d;
}

CGImageSourceRef CGImageSourceCreateWithURL(CFURLRef url, CFDictionaryRef options) {
    CFDataRef data = read_url(url);
    if (!data) return NULL;
    CGImageSourceRef s = CGImageSourceCreateWithData(data, options);
    CFRelease(data);
    return s;
}

CGImageSourceRef CGImageSourceCreateIncremental(CFDictionaryRef options) {
    (void)options;
    struct CGImageSource *s = source_new();
    if (s) s->incremental = true;
    return s;
}

void CGImageSourceUpdateData(CGImageSourceRef isrc, CFDataRef data, bool final) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (s && s->incremental && data) load(s, data, final);
}

void CGImageSourceUpdateDataProvider(CGImageSourceRef isrc, CGDataProviderRef provider, bool final) {
    CFDataRef data = provider ? CGDataProviderCopyData(provider) : NULL;
    if (data) {
        CGImageSourceUpdateData(isrc, data, final);
        CFRelease(data);
    }
}

CFStringRef CGImageSourceGetType(CGImageSourceRef isrc) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || !s->doc.fmt) return NULL;
    static CFStringRef names[NFORMATS];
    for (size_t i = 0; i < NFORMATS; i++) {
        if (formats[i] != s->doc.fmt) continue;
        if (!names[i]) names[i] = CFStringCreateWithCString(NULL, formats[i]->uti, kCFStringEncodingUTF8);
        return names[i];
    }
    return NULL;
}

size_t CGImageSourceGetCount(CGImageSourceRef isrc) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    return s ? s->doc.count : 0;
}

size_t CGImageSourceGetPrimaryImageIndex(CGImageSourceRef isrc) {
    (void)isrc;
    return 0;
}

CGImageSourceStatus CGImageSourceGetStatus(CGImageSourceRef isrc) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s) return kCGImageStatusInvalidData;
    if (!s->doc.fmt) return kCGImageStatusInvalidData;
    if (!s->final) return kCGImageStatusIncomplete;
    return kCGImageStatusComplete;
}

CGImageSourceStatus CGImageSourceGetStatusAtIndex(CGImageSourceRef isrc, size_t index) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s) return kCGImageStatusInvalidData;
    if (!s->doc.fmt) return s->final ? kCGImageStatusUnexpectedEOF : kCGImageStatusReadingHeader;
    if (index >= s->doc.count) return kCGImageStatusReadingHeader;
    return s->final ? kCGImageStatusComplete : kCGImageStatusIncomplete;
}

CFDictionaryRef CGImageSourceCopyProperties(CGImageSourceRef isrc, CFDictionaryRef options) {
    (void)options;
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || !s->doc.container) return NULL;
    return CFDictionaryCreateCopy(NULL, s->doc.container);
}

CFDictionaryRef CGImageSourceCopyPropertiesAtIndex(CGImageSourceRef isrc, size_t index, CFDictionaryRef options) {
    (void)options;
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || index >= s->doc.count) return NULL;
    return CFDictionaryCreateCopy(NULL, s->doc.props[index]);
}

CGImageRef CGImageSourceCreateImageAtIndex(CGImageSourceRef isrc, size_t index, CFDictionaryRef options) {
    (void)options;
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || !s->parsed || index >= s->doc.count) return NULL;
    return s->doc.fmt->image(&s->doc, index);
}

static bool option_true(CFDictionaryRef o, CFStringRef key) {
    double v = 0;
    return dict_get_double(o, key, &v) && v != 0;
}

/* the picture drawn into a bitmap of the kind macOS makes thumbnails in, turned by the EXIF orientation */
static CGImageRef thumbnail_of(CGImageRef img, size_t max, int orientation) {
    size_t sw = CGImageGetWidth(img), sh = CGImageGetHeight(img);
    size_t w = sw, h = sh;
    if (max && (sw > max || sh > max)) {
        if (sw >= sh) {
            w = max;
            h = (size_t)((double)sh * (double)max / (double)sw + 0.5);
        } else {
            h = max;
            w = (size_t)((double)sw * (double)max / (double)sh + 0.5);
        }
        if (!w) w = 1;
        if (!h) h = 1;
    }
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    CGColorSpaceModel model = cs ? CGColorSpaceGetModel(cs) : kCGColorSpaceModelRGB;
    CGImageAlphaInfo a = CGImageGetAlphaInfo(img);
    bool alpha = !(a == kCGImageAlphaNone || a == kCGImageAlphaNoneSkipFirst || a == kCGImageAlphaNoneSkipLast);
    bool deep = CGImageGetBitsPerComponent(img) == 16;
    size_t bpc = deep ? 16 : 8, channels;
    uint32_t info;
    if (model == kCGColorSpaceModelMonochrome) {
        channels = alpha ? 2 : 1;
        info = alpha ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNone;
        CGColorSpaceRetain(cs);
    } else {
        channels = 4;
        info = deep ? (alpha ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNoneSkipLast)
                    : (alpha ? kCGImageAlphaPremultipliedFirst : kCGImageAlphaNoneSkipFirst);
        if (model == kCGColorSpaceModelRGB && cs) CGColorSpaceRetain(cs);
        else cs = cs_srgb();
    }
    if (deep) info |= kCGImageByteOrder16Little;
    bool swap = orientation >= 5 && orientation <= 8;
    size_t ow = swap ? h : w, oh = swap ? w : h;
    size_t bpr = (ow * channels * bpc / 8 + 15) & ~(size_t)15;
    CGContextRef c = CGBitmapContextCreate(NULL, ow, oh, bpc, bpr, cs, info);
    CGColorSpaceRelease(cs);
    if (!c) return NULL;
    CGFloat fw = (CGFloat)w, fh = (CGFloat)h;
    CGAffineTransform t = CGAffineTransformIdentity;
    switch (orientation) {
    case 2: t = CGAffineTransformMake(-1, 0, 0, 1, fw, 0); break;
    case 3: t = CGAffineTransformMake(-1, 0, 0, -1, fw, fh); break;
    case 4: t = CGAffineTransformMake(1, 0, 0, -1, 0, fh); break;
    case 5: t = CGAffineTransformMake(0, -1, -1, 0, fh, fw); break;
    case 6: t = CGAffineTransformMake(0, -1, 1, 0, 0, fw); break;
    case 7: t = CGAffineTransformMake(0, 1, 1, 0, 0, 0); break;
    case 8: t = CGAffineTransformMake(0, 1, -1, 0, fh, 0); break;
    default: break;
    }
    CGContextConcatCTM(c, t);
    /* up to a reduction by 2 macOS's pixels are those of CoreGraphics' high quality; past that Medium is the closest */
    CGContextSetInterpolationQuality(c, w * 2 >= sw && h * 2 >= sh ? kCGInterpolationHigh : kCGInterpolationMedium);
    CGContextDrawImage(c, CGRectMake(0, 0, fw, fh), img);
    CGImageRef out = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    return out;
}

CGImageRef CGImageSourceCreateThumbnailAtIndex(CGImageSourceRef isrc, size_t index, CFDictionaryRef options) {
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || !s->parsed || index >= s->doc.count) return NULL;
    double max = 0, orientation = 1;
    dict_get_double(options, kCGImageSourceThumbnailMaxPixelSize, &max);
    if (option_true(options, kCGImageSourceCreateThumbnailWithTransform))
        dict_get_double(s->doc.props[index], kCGImagePropertyOrientation, &orientation);
    CGImageRef img = NULL;
    /* an embedded (EXIF) thumbnail, unless the caller wants one made from the picture */
    if (s->doc.fmt == &fmt_jpeg && !option_true(options, kCGImageSourceCreateThumbnailFromImageAlways)) {
        for (size_t at = 2; at + 4 <= s->doc.len && s->doc.data[at] == 0xff; ) {
            size_t len = be16(s->doc.data + at + 2);
            if (s->doc.data[at + 1] == 0xda || len < 2 || at + 2 + len > s->doc.len) break;
            if (s->doc.data[at + 1] == 0xe1 && len > 8 && !memcmp(s->doc.data + at + 4, "Exif\0\0", 6)) {
                const uint8_t *j = NULL;
                size_t jn = 0;
                exif_thumbnail(s->doc.data + at + 10, len - 8, &j, &jn);
                if (j) {
                    CFDataRef d = CFDataCreate(NULL, j, (CFIndex)jn);
                    CGImageSourceRef ts = CGImageSourceCreateWithData(d, NULL);
                    img = CGImageSourceCreateImageAtIndex(ts, 0, NULL);
                    if (ts) CFRelease(ts);
                    CFRelease(d);
                }
                break;
            }
            at += 2 + len;
        }
    }
    /* a HEIC has a thumbnail only when one is asked to be made */
    if (!img && s->doc.fmt == &fmt_heic && !option_true(options, kCGImageSourceCreateThumbnailFromImageAlways) &&
        !option_true(options, kCGImageSourceCreateThumbnailFromImageIfAbsent))
        return NULL;
    if (!img) img = s->doc.fmt->image(&s->doc, index);
    if (!img) return NULL;
    CGImageRef out = thumbnail_of(img, max > 0 ? (size_t)max : 0, (int)orientation);
    CGImageRelease(img);
    return out;
}

void CGImageSourceRemoveCacheAtIndex(CGImageSourceRef isrc, size_t index) {
    /* nothing is cached: every image is decoded when asked for */
    (void)isrc;
    (void)index;
}

CFDictionaryRef CGImageSourceCopyAuxiliaryDataInfoAtIndex(CGImageSourceRef isrc, size_t index, CFStringRef type) {
    /* depth, mattes and gain maps are not read yet */
    (void)isrc;
    (void)index;
    (void)type;
    return NULL;
}

CGImageMetadataRef CGImageSourceCopyMetadataAtIndex(CGImageSourceRef isrc, size_t index, CFDictionaryRef options) {
    (void)options;
    struct CGImageSource *s = (struct CGImageSource *)isrc;
    if (!s || !s->parsed || index >= s->doc.count) return NULL;
    CGImageMetadataRef m = metadata_from_properties(s->doc.props[index]);
    /* a packet of the file (APP1, iTXt or tag 700, all stored plain) adds its tags */
    if (index || s->doc.count != 1) return m;
    const uint8_t *from = memmem(s->doc.data, s->doc.len, "<x:xmpmeta", 10);
    const uint8_t *to = from ? memmem(from, s->doc.len - (size_t)(from - s->doc.data), "</x:xmpmeta>", 12) : NULL;
    if (!to) return m;
    CFDataRef packet = CFDataCreate(NULL, from, to + 12 - from);
    CGImageMetadataRef x = packet ? CGImageMetadataCreateFromXMPData(packet) : NULL;
    if (packet) CFRelease(packet);
    if (!x) return m;
    CGMutableImageMetadataRef both = m ? CGImageMetadataCreateMutableCopy(m) : CGImageMetadataCreateMutable();
    CFArrayRef tags = CGImageMetadataCopyTags(x);
    for (CFIndex i = 0; both && tags && i < CFArrayGetCount(tags); i++) {
        CGImageMetadataTagRef t = (CGImageMetadataTagRef)CFArrayGetValueAtIndex(tags, i);
        CFStringRef prefix = CGImageMetadataTagCopyPrefix(t), name = CGImageMetadataTagCopyName(t),
                    ns = CGImageMetadataTagCopyNamespace(t);
        CFStringRef path = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@:%@"), prefix, name);
        CGImageMetadataRegisterNamespaceForPrefix(both, ns, prefix, NULL);
        CFStringRef comment = CFEqual(path, CFSTR("exif:UserComment")) && CGImageMetadataTagGetType(t) == kCGImageMetadataTypeAlternateText
                                  ? CGImageMetadataCopyStringValueWithPath(x, NULL, CFSTR("exif:UserComment[x-default]"))
                                  : NULL;
        if (comment) {
            CGImageMetadataSetValueWithPath(both, NULL, path, comment);
            CFRelease(comment);
        } else {
            CGImageMetadataSetTagWithPath(both, NULL, path, t);
        }
        CFRelease(path);
        CFRelease(prefix);
        CFRelease(name);
        CFRelease(ns);
    }
    if (tags) CFRelease(tags);
    CFRelease(x);
    if (m) CFRelease(m);
    return both;
}

CFArrayRef CGImageSourceCopyTypeIdentifiers(void) {
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, NFORMATS, &kCFTypeArrayCallBacks);
    static const char *const order[] = { "public.jpeg", "public.png", "com.compuserve.gif", "public.tiff",
                                         "com.microsoft.bmp", "com.apple.icns", "public.heic",
        "com.microsoft.ico", "org.webmproject.webp" };
    for (size_t i = 0; i < sizeof order / sizeof *order; i++) {
        CFStringRef u = CFStringCreateWithCString(NULL, order[i], kCFStringEncodingUTF8);
        CFArrayAppendValue(a, u);
        CFRelease(u);
    }
    return a;
}

OSStatus CGImageSourceSetAllowableTypes(CFArrayRef types) {
    if (!types || allowed) return -50;   /* paramErr: it can be set once */
    allowed = CFArrayCreateCopy(NULL, types);
    return 0;
}

/* private names programs import: the type of a file extension and of bytes */
CFStringRef CGImageSourceGetTypeWithExtension(CFStringRef extension) {
    static const struct { CFStringRef ext, uti; } map[] = {
        { CFSTR("png"), CFSTR("public.png") }, { CFSTR("jpg"), CFSTR("public.jpeg") },
        { CFSTR("jpeg"), CFSTR("public.jpeg") }, { CFSTR("jpe"), CFSTR("public.jpeg") },
        { CFSTR("tif"), CFSTR("public.tiff") }, { CFSTR("tiff"), CFSTR("public.tiff") },
        { CFSTR("gif"), CFSTR("com.compuserve.gif") }, { CFSTR("icns"), CFSTR("com.apple.icns") },
        { CFSTR("bmp"), CFSTR("com.microsoft.bmp") },
    };
    for (size_t i = 0; extension && i < sizeof map / sizeof *map; i++)
        if (CFStringCompare(extension, map[i].ext, kCFCompareCaseInsensitive) == 0) return map[i].uti;
    return NULL;
}

CFStringRef CGImageSourceGetTypeWithData(CFDataRef data, CFDictionaryRef options) {
    (void)options;
    if (!data) return NULL;
    const Format *f = sniff(CFDataGetBytePtr(data), (size_t)CFDataGetLength(data));
    if (!f) return NULL;
    if (f == &fmt_png) return CFSTR("public.png");
    if (f == &fmt_jpeg) return CFSTR("public.jpeg");
    if (f == &fmt_gif) return CFSTR("com.compuserve.gif");
    if (f == &fmt_tiff) return CFSTR("public.tiff");
    if (f == &fmt_bmp) return CFSTR("com.microsoft.bmp");
    return CFSTR("com.apple.icns");
}

/* CGAnimateImage*: the pictures of an animation, each after its delay, on the main queue */
static void animate_step(CGImageSourceRef s, size_t index, long loops, CFStringRef dictname,
                         CGImageSourceAnimationBlock block) {
    CGImageRef img = CGImageSourceCreateImageAtIndex(s, index, NULL);
    bool stop = img == NULL;
    if (img) block(index, img, &stop);
    CGImageRelease(img);
    size_t next = index + 1;
    if (next >= CGImageSourceGetCount(s)) {
        next = 0;
        if (loops > 0 && --loops == 0) stop = true;
    }
    double delay = 0.1;
    struct CGImageSource *src = (struct CGImageSource *)s;
    if (dictname && index < src->doc.count)
        dict_get_double(CFDictionaryGetValue(src->doc.props[index], dictname), kCGImagePropertyGIFDelayTime, &delay);
    if (stop) {
        CFRelease(s);
        Block_release(block);
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        animate_step(s, next, loops, dictname, block);
    });
}

static OSStatus animate(CGImageSourceRef s, CFDictionaryRef options, CGImageSourceAnimationBlock block) {
    struct CGImageSource *src = (struct CGImageSource *)s;
    if (!src || !src->parsed || !block) {
        if (s) CFRelease(s);
        return kCGImageAnimationStatus_CorruptInputImage;
    }
    CFStringRef dictname = src->doc.fmt == &fmt_gif ? kCGImagePropertyGIFDictionary
                         : src->doc.fmt == &fmt_png ? kCGImagePropertyPNGDictionary : NULL;
    if (!dictname || src->doc.count < 2) {
        CFRelease(s);
        return kCGImageAnimationStatus_UnsupportedFormat;
    }
    double start = 0, loops = 0;
    CFDictionaryRef anim = CFDictionaryGetValue(src->doc.container, dictname);
    dict_get_double(anim, kCGImagePropertyGIFLoopCount, &loops);
    dict_get_double(options, kCGImageAnimationLoopCount, &loops);
    dict_get_double(options, kCGImageAnimationStartIndex, &start);
    CGImageSourceAnimationBlock copy = Block_copy(block);
    size_t first = start >= 0 && start < (double)src->doc.count ? (size_t)start : 0;
    long n = (long)loops;
    dispatch_async(dispatch_get_main_queue(), ^{ animate_step(s, first, n, dictname, copy); });
    return 0;
}

OSStatus CGAnimateImageAtURLWithBlock(CFURLRef url, CFDictionaryRef options, CGImageSourceAnimationBlock block) {
    CGImageSourceRef s = CGImageSourceCreateWithURL(url, NULL);
    if (!s) return kCGImageAnimationStatus_ParameterError;
    return animate(s, options, block);
}

OSStatus CGAnimateImageDataWithBlock(CFDataRef data, CFDictionaryRef options, CGImageSourceAnimationBlock block) {
    CGImageSourceRef s = CGImageSourceCreateWithData(data, NULL);
    if (!s) return kCGImageAnimationStatus_ParameterError;
    return animate(s, options, block);
}
