/* The same program runs against Apple's ImageIO and against ours; the outputs are compared.  BSD-2-Clause.
 *   iotest read FILE...            what the source says about each picture
 *   iotest write OUTDIR FILE...    decode each picture, write it again as PNG, JPEG, TIFF, GIF and ICNS
 *   iotest misc                    type lists and the error answers
 * Pixels are printed as the bytes of a premultiplied sRGB RGBA bitmap the picture is drawn into. */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <IOSurface/IOSurface.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void str(CFStringRef s, char *out, size_t n) {
    if (!s) { snprintf(out, n, "(null)"); return; }
    if (!CFStringGetCString(s, out, (CFIndex)n, kCFStringEncodingUTF8)) snprintf(out, n, "(long)");
}

static int cmpkey(const void *a, const void *b) { return (int)CFStringCompare(*(const CFStringRef *)a, *(const CFStringRef *)b, 0); }

static void value(CFTypeRef v, int depth);

static void dict(CFDictionaryRef d, int depth) {
    CFIndex n = CFDictionaryGetCount(d);
    const void **keys = malloc(sizeof(void *) * (size_t)(n + 1));
    CFDictionaryGetKeysAndValues(d, keys, NULL);
    qsort(keys, (size_t)n, sizeof(void *), cmpkey);
    for (CFIndex i = 0; i < n; i++) {
        char k[256];
        str(keys[i], k, sizeof k);
        printf("%*s%s = ", depth * 2, "", k);
        value(CFDictionaryGetValue(d, keys[i]), depth);
    }
    free(keys);
}

static void value(CFTypeRef v, int depth) {
    CFTypeID t = CFGetTypeID(v);
    if (t == CFDictionaryGetTypeID()) {
        printf("{\n");
        dict(v, depth + 1);
        printf("%*s}\n", depth * 2, "");
    } else if (t == CFArrayGetTypeID()) {
        printf("[\n");
        for (CFIndex i = 0; i < CFArrayGetCount(v); i++) {
            printf("%*s- ", depth * 2 + 2, "");
            value(CFArrayGetValueAtIndex(v, i), depth + 1);
        }
        printf("%*s]\n", depth * 2, "");
    } else if (t == CFStringGetTypeID()) {
        char s[512];
        str(v, s, sizeof s);
        printf("\"%s\"\n", s);
    } else if (t == CFBooleanGetTypeID()) {
        printf("bool %d\n", CFBooleanGetValue(v));
    } else if (t == CFNumberGetTypeID()) {
        double d = 0;
        CFNumberGetValue(v, kCFNumberDoubleType, &d);
        printf("%s %.6g\n", CFNumberIsFloatType(v) ? "float" : "int", d);
    } else if (t == CFDataGetTypeID()) {
        printf("data %ld\n", (long)CFDataGetLength(v));
    } else {
        printf("type %ld\n", (long)t);
    }
}

static void props(const char *label, CFDictionaryRef d) {
    printf("%s ", label);
    if (!d) { printf("NULL\n"); return; }
    value(d, 0);
    CFRelease(d);
}

static void image(const char *label, CGImageRef img) {
    if (!img) { printf("%s NULL\n", label); return; }
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    char name[256] = "(none)";
    int model = -1;
    size_t nc = 0;
    if (cs) {
        CFStringRef n = CGColorSpaceCopyName(cs);
        str(n, name, sizeof name);
        if (n) CFRelease(n);
        model = (int)CGColorSpaceGetModel(cs);
        nc = CGColorSpaceGetNumberOfComponents(cs);
    }
    printf("%s %zux%zu bpc %zu bpp %zu bpr %zu info 0x%x model %d nc %zu space %s\n", label, w, h,
           CGImageGetBitsPerComponent(img), CGImageGetBitsPerPixel(img), CGImageGetBytesPerRow(img),
           (unsigned)CGImageGetBitmapInfo(img), model, nc, name);
    if (w == 0 || h == 0 || w > 4096 || h > 4096) return;
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    unsigned char *px = calloc(w * h, 4);
    CGContextRef c = CGBitmapContextCreate(px, w, h, 8, w * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGContextSetInterpolationQuality(c, kCGInterpolationNone);
    CGContextDrawImage(c, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), img);
    for (size_t y = 0; y < h; y++) {
        printf("px %zu ", y);
        for (size_t x = 0; x < w * 4; x++) printf("%02x", px[y * w * 4 + x]);
        printf("\n");
    }
    CGContextRelease(c);
    CGColorSpaceRelease(rgb);
    free(px);
}

static CFDataRef slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "no file %s\n", path); exit(1); }
    CFMutableDataRef d = CFDataCreateMutable(NULL, 0);
    unsigned char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) CFDataAppendBytes(d, buf, (CFIndex)n);
    fclose(f);
    return d;
}

static const char *base(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static CFDictionaryRef opts(const void *k1, const void *v1, const void *k2, const void *v2) {
    const void *k[2] = { k1, k2 }, *v[2] = { v1, v2 };
    return CFDictionaryCreate(NULL, k, v, k2 ? 2 : 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static void do_read(const char *path) {
    CFDataRef d = slurp(path);
    CGImageSourceRef s = CGImageSourceCreateWithData(d, NULL);
    printf("== %s\n", base(path));
    if (!s) { printf("source NULL\n"); CFRelease(d); return; }
    char t[128];
    str(CGImageSourceGetType(s), t, sizeof t);
    size_t n = CGImageSourceGetCount(s);
    printf("type %s count %zu status %d status0 %d primary %zu\n", t, n, (int)CGImageSourceGetStatus(s),
           (int)CGImageSourceGetStatusAtIndex(s, 0), CGImageSourceGetPrimaryImageIndex(s));
    props("container", CGImageSourceCopyProperties(s, NULL));
    for (size_t i = 0; i < n && i < 8; i++) {
        printf("-- index %zu\n", i);
        props("properties", CGImageSourceCopyPropertiesAtIndex(s, i, NULL));
        CGImageRef img = CGImageSourceCreateImageAtIndex(s, i, NULL);
        image("image", img);
        CGImageRelease(img);
    }
    image("beyond", CGImageSourceCreateImageAtIndex(s, n, NULL));
    int size = 10;
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberIntType, &size);
    CFDictionaryRef o = opts(kCGImageSourceCreateThumbnailFromImageAlways, kCFBooleanTrue, kCGImageSourceThumbnailMaxPixelSize, num);
    image("thumbnail", CGImageSourceCreateThumbnailAtIndex(s, 0, o));
    CFRelease(o);
    o = opts(kCGImageSourceCreateThumbnailFromImageAlways, kCFBooleanTrue, kCGImageSourceCreateThumbnailWithTransform, kCFBooleanTrue);
    CGImageRef th = CGImageSourceCreateThumbnailAtIndex(s, 0, o);
    if (th) printf("oriented %zux%zu\n", CGImageGetWidth(th), CGImageGetHeight(th));
    else printf("oriented NULL\n");
    CGImageRelease(th);
    CFRelease(o);
    th = CGImageSourceCreateThumbnailAtIndex(s, 0, NULL);
    if (th) printf("embedded %zux%zu\n", CGImageGetWidth(th), CGImageGetHeight(th));
    else printf("embedded NULL\n");
    CGImageRelease(th);
    CFRelease(num);
    CFRelease(s);
    CFRelease(d);
}

static const struct { const char *ext; const char *type; } kinds[] = {
    { "png", "public.png" }, { "jpg", "public.jpeg" }, { "tif", "public.tiff" }, { "gif", "com.compuserve.gif" },
    { "icns", "com.apple.icns" }, { "bmp", "com.microsoft.bmp" },
};

/* private: resize, crop, rotate and pad, as sips does them */
extern CGImageRef CGImageCreateCopyWithParameters(CGImageRef, CGColorRef, CGAffineTransform, size_t, size_t, size_t, size_t, size_t,
                                                  CGColorSpaceRef, uint32_t, bool, CGColorRenderingIntent, CGInterpolationQuality,
                                                  bool);

static void do_copy(const char *path) {
    CFDataRef d = slurp(path);
    CGImageSourceRef s = CGImageSourceCreateWithData(d, NULL);
    CGImageRef img = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
    printf("== %s\n", base(path));
    if (!img) { printf("image NULL\n"); return; }
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img), bpc = CGImageGetBitsPerComponent(img);
    uint32_t info = CGImageGetBitmapInfo(img);
    bool opaque = CGImageGetAlphaInfo(img) == kCGImageAlphaNone || CGImageGetAlphaInfo(img) == kCGImageAlphaNoneSkipLast;
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    bool gray = CGColorSpaceGetNumberOfComponents(cs) == 1;
    size_t bpp = gray ? bpc : (opaque ? 3 : 4) * bpc;
    uint32_t want = opaque ? 0 : (uint32_t)kCGImageAlphaPremultipliedLast;
    CGColorRef red = CGColorCreateGenericRGB(1, 0, 0, 1);
    struct { const char *name; CGAffineTransform t; size_t w, h; CGColorRef fill; } cases[] = {
        {"same", CGAffineTransformIdentity, w, h, NULL},
        {"turn", CGAffineTransformMake(0, -1, 1, 0, 0, (CGFloat)w), h, w, NULL},
        {"flip", CGAffineTransformMake(-1, 0, 0, 1, (CGFloat)w, 0), w, h, NULL},
        {"crop", CGAffineTransformMake(1, 0, 0, 1, -4, -3), 6, 8, NULL},
        {"pad", CGAffineTransformMake(1, 0, 0, 1, 3, 6), w + 7, h + 13, red},
        {"half", CGAffineTransformMakeScale(0.5, 0.5), w / 2, h / 2, NULL},
        {"twice", CGAffineTransformMakeScale(2, 2), w * 2, h * 2, NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CGImageRef copy = CGImageCreateCopyWithParameters(img, cases[i].fill, cases[i].t, cases[i].w, cases[i].h, bpc, bpp,
                                                          (cases[i].w * bpp + 7) / 8, cs, want, true, kCGRenderingIntentDefault,
                                                          kCGInterpolationDefault, false);
        image(cases[i].name, copy);
    }
}

static void do_write(const char *dir, const char *path) {
    CFDataRef d = slurp(path);
    CGImageSourceRef s = CGImageSourceCreateWithData(d, NULL);
    CGImageRef img = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
    printf("== %s\n", base(path));
    if (!img) { printf("no image\n"); return; }
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        CFStringRef type = CFStringCreateWithCString(NULL, kinds[k].type, kCFStringEncodingUTF8);
        CFMutableDataRef out = CFDataCreateMutable(NULL, 0);
        CGImageDestinationRef dst = CGImageDestinationCreateWithData(out, type, 1, NULL);
        bool ok = false;
        if (dst) {
            CGImageDestinationAddImage(dst, img, NULL);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(dst);
        }
        printf("%s destination %d finalize %d\n", kinds[k].ext, dst != NULL, ok);
        if (ok) {
            char name[1024];
            snprintf(name, sizeof name, "%s/%s.%s", dir, base(path), kinds[k].ext);
            FILE *f = fopen(name, "wb");
            fwrite(CFDataGetBytePtr(out), 1, (size_t)CFDataGetLength(out), f);
            fclose(f);
        }
        CFRelease(out);
        CFRelease(type);
    }
    /* several pictures with properties, to a URL */
    for (int k = 2; k <= 3; k++) {
        char name[1024];
        snprintf(name, sizeof name, "%s/%s.multi.%s", dir, base(path), kinds[k].ext);
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)name, (CFIndex)strlen(name), false);
        CFStringRef type = CFStringCreateWithCString(NULL, kinds[k].type, kCFStringEncodingUTF8);
        CGImageDestinationRef dst = CGImageDestinationCreateWithURL(url, type, 2, NULL);
        bool ok = false;
        if (dst) {
            double dpi = 144;
            float q = 0.5f;
            int orient = 6;
            CFNumberRef ndpi = CFNumberCreate(NULL, kCFNumberDoubleType, &dpi);
            CFNumberRef nq = CFNumberCreate(NULL, kCFNumberFloatType, &q);
            CFNumberRef no = CFNumberCreate(NULL, kCFNumberIntType, &orient);
            const void *pk[] = { kCGImagePropertyDPIWidth, kCGImagePropertyDPIHeight, kCGImagePropertyOrientation,
                                 kCGImageDestinationLossyCompressionQuality };
            const void *pv[] = { ndpi, ndpi, no, nq };
            CFDictionaryRef p = CFDictionaryCreate(NULL, pk, pv, 4, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
            CGImageDestinationAddImage(dst, img, p);
            CGImageDestinationAddImageFromSource(dst, s, 0, NULL);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(p); CFRelease(ndpi); CFRelease(nq); CFRelease(no);
            CFRelease(dst);
        }
        printf("multi.%s destination %d finalize %d\n", kinds[k].ext, dst != NULL, ok);
        CFRelease(url);
        CFRelease(type);
    }
}

static void typelist(const char *label, CFArrayRef a) {
    printf("%s ", label);
    if (!a) { printf("NULL\n"); return; }
    value(a, 0);
    CFRelease(a);
}

/* private calls of macOS's programs */
extern CGImageRef CGImageCreateByScaling(CGImageRef, size_t, size_t, int);
extern CGImageRef CGImageCreateFromIOSurface(IOSurfaceRef, CFDictionaryRef);
extern CGImageRef CGImageCreateByMatchingToColorSpace(CGImageRef, CGColorSpaceRef);
extern CFArrayRef CGImageSourceCopyTypeExtensions(CFStringRef);

extern const char *CGGetImageIOVersion(void);
extern CGImageSourceRef CGImageSourceCreateWithFile(CFStringRef, CFDictionaryRef);
extern IOSurfaceRef CGImageSourceCreateIOSurfaceAtIndex(CGImageSourceRef, size_t, CFDictionaryRef);

static void do_private(void) {
    printf("version %s\n", CGGetImageIOVersion());
    {
        static const char *const files[] = { "fixtures/rgb.png", "fixtures/rgba.png", "fixtures/rgb.jpg" };
        for (int i = 0; i < 3; i++) {
            CFStringRef path = CFStringCreateWithCString(NULL, files[i], kCFStringEncodingUTF8);
            CGImageSourceRef s = CGImageSourceCreateWithFile(path, NULL);
            IOSurfaceRef f = s ? CGImageSourceCreateIOSurfaceAtIndex(s, 0, NULL) : NULL;
            printf("file %s source %d surface %d\n", files[i], s != NULL, f != NULL);
            if (f) {
                uint32_t t = IOSurfaceGetPixelFormat(f);
                IOSurfaceLock(f, kIOSurfaceLockReadOnly, NULL);
                const uint8_t *p = IOSurfaceGetBaseAddress(f);
                printf("  %zux%zu '%c%c%c%c' element %zu first %02x%02x%02x%02x\n", IOSurfaceGetWidth(f), IOSurfaceGetHeight(f),
                       t >> 24, t >> 16 & 255, t >> 8 & 255, t & 255, IOSurfaceGetBytesPerElement(f), p[0], p[1], p[2], p[3]);
                IOSurfaceUnlock(f, kIOSurfaceLockReadOnly, NULL);
            }
            CFRelease(path);
        }
    }
    const char *types[] = {"public.jpeg", "public.png", "public.tiff", "com.compuserve.gif", "com.microsoft.bmp", "com.apple.icns", "public.heic", "com.microsoft.ico", "org.webmproject.webp", "no.such"};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        CFStringRef u = CFStringCreateWithCString(NULL, types[i], kCFStringEncodingUTF8);
        CFArrayRef a = CGImageSourceCopyTypeExtensions(u);
        typelist(types[i], a);
    }
    uint32_t infos[] = {kCGImageAlphaPremultipliedLast, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little,
                        kCGImageAlphaNoneSkipLast, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little};
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB), p3 = CGColorSpaceCreateWithName(kCGColorSpaceDisplayP3),
                    gray = CGColorSpaceCreateWithName(kCGColorSpaceGenericGrayGamma2_2);
    for (int i = 0; i < 4; i++) {
        CGContextRef c = CGBitmapContextCreate(NULL, 20, 10, 8, 0, srgb, infos[i]);
        CGContextSetRGBFillColor(c, 1, 0.5, 0.25, 0.5);
        CGContextFillRect(c, CGRectMake(0, 0, 10, 10));
        CGImageRef img = CGBitmapContextCreateImage(c);
        image("scale", CGImageCreateByScaling(img, 7, 5, 0));
        image("grow", CGImageCreateByScaling(img, 40, 20, 0));
        image("p3", CGImageCreateByMatchingToColorSpace(img, p3));
        image("gray", CGImageCreateByMatchingToColorSpace(img, gray));
        image("same", CGImageCreateByMatchingToColorSpace(img, srgb));
        CGImageRelease(img);
        CGContextRelease(c);
    }
    static const uint32_t formats[] = {'BGRA', 'RGBA', 'L008', 'ARGB'};
    for (size_t i = 0; i < 4; i++) {
        int w = 6, h = 4, bpe = formats[i] == 'L008' ? 1 : 4;
        CFNumberRef n[4] = {CFNumberCreate(NULL, kCFNumberIntType, &w), CFNumberCreate(NULL, kCFNumberIntType, &h),
                            CFNumberCreate(NULL, kCFNumberIntType, &bpe), CFNumberCreate(NULL, kCFNumberSInt32Type, &formats[i])};
        const void *k[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
        CFDictionaryRef d = CFDictionaryCreate(NULL, k, (const void **)n, 4, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
        IOSurfaceRef s = IOSurfaceCreate(d);
        printf("== surface %zu %d\n", i, s != NULL);
        if (!s) continue;
        IOSurfaceLock(s, 0, NULL);
        uint8_t *p = IOSurfaceGetBaseAddress(s);
        for (size_t x = 0; x < IOSurfaceGetBytesPerRow(s) * 4; x++) p[x] = (uint8_t)(x * 3);
        IOSurfaceUnlock(s, 0, NULL);
        image("surface", CGImageCreateFromIOSurface(s, NULL));
    }
}

static void do_misc(void) {
    typelist("source-types", CGImageSourceCopyTypeIdentifiers());
    typelist("destination-types", CGImageDestinationCopyTypeIdentifiers());
    CFMutableDataRef out = CFDataCreateMutable(NULL, 0);
    CGImageDestinationRef d = CGImageDestinationCreateWithData(out, CFSTR("public.nothing"), 1, NULL);
    printf("unknown-type destination %d\n", d != NULL);
    d = CGImageDestinationCreateWithData(out, CFSTR("public.png"), 1, NULL);
    printf("finalize-empty %d\n", d ? CGImageDestinationFinalize(d) : -1);
    CGImageSourceRef s = CGImageSourceCreateIncremental(NULL);
    printf("incremental %d status %d count %zu\n", s != NULL, (int)CGImageSourceGetStatus(s), CGImageSourceGetCount(s));
    CFDataRef png = slurp("fixtures/rgba.png");
    long lens[] = { 0, 4, 20, 40, 120, (long)CFDataGetLength(png) };
    for (int i = 0; i < 6; i++) {
        CFDataRef part = CFDataCreate(NULL, CFDataGetBytePtr(png), lens[i]);
        CGImageSourceUpdateData(s, part, i == 5);
        char t[128];
        str(CGImageSourceGetType(s), t, sizeof t);
        printf("update %ld type %s status %d status0 %d count %zu\n", lens[i], t, (int)CGImageSourceGetStatus(s),
               (int)CGImageSourceGetStatusAtIndex(s, 0), CGImageSourceGetCount(s));
        CFRelease(part);
    }
    CGImageRef img = CGImageSourceCreateImageAtIndex(s, 0, NULL);
    image("incremental-image", img);
    CFStringRef (*ext)(CFStringRef) = (CFStringRef (*)(CFStringRef))dlsym(RTLD_DEFAULT, "CGImageSourceGetTypeWithExtension");
    CFStringRef (*dat)(CFDataRef, CFDictionaryRef) = (CFStringRef (*)(CFDataRef, CFDictionaryRef))dlsym(RTLD_DEFAULT, "CGImageSourceGetTypeWithData");
    const char *exts[] = { "png", "jpg", "jpeg", "tif", "tiff", "gif", "icns", "bmp", "PNG", "heic", "webp", "zzz" };
    for (int i = 0; i < 12 && ext; i++) {
        CFStringRef e = CFStringCreateWithCString(NULL, exts[i], kCFStringEncodingUTF8);
        char t[128];
        str(ext(e), t, sizeof t);
        printf("ext %s %s\n", exts[i], t);
    }
    if (dat) {
        char t[128];
        str(dat(png, NULL), t, sizeof t);
        printf("data-type %s\n", t);
    }
    printf("typeid-distinct %d\n", CGImageSourceGetTypeID() != CGImageDestinationGetTypeID());
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    Dl_info info;
    if (dladdr((const void *)CGImageSourceCreateWithData, &info)) fprintf(stderr, "ImageIO from %s\n", info.dli_fname);
    if (strcmp(argv[1], "read") == 0)
        for (int i = 2; i < argc; i++) do_read(argv[i]);
    else if (strcmp(argv[1], "write") == 0 && argc > 2)
        for (int i = 3; i < argc; i++) do_write(argv[2], argv[i]);
    else if (strcmp(argv[1], "copy") == 0)
        for (int i = 2; i < argc; i++) do_copy(argv[i]);
    else if (strcmp(argv[1], "private") == 0)
        do_private();
    else if (strcmp(argv[1], "misc") == 0)
        do_misc();
    return 0;
}
