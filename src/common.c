/* Buffers, property dictionaries, pixel buffers, colour spaces and CF classes.  BSD-2-Clause. */
#include "internal.h"

void buf_write_at(Buf *b, const void *data, size_t n) {
    if (b->failed) return;
    size_t end = b->pos + n;
    if (end > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < end) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) { b->failed = true; return; }
        b->p = p;
        b->cap = cap;
    }
    if (b->pos > b->len) memset(b->p + b->len, 0, b->pos - b->len);
    if (data) memcpy(b->p + b->pos, data, n);
    else memset(b->p + b->pos, 0, n);
    b->pos = end;
    if (end > b->len) b->len = end;
}

void buf_add(Buf *b, const void *data, size_t n) {
    b->pos = b->len;
    buf_write_at(b, data, n);
}

CFMutableDictionaryRef dict_new(void) {
    return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

CFMutableDictionaryRef dict_sub(CFMutableDictionaryRef d, CFStringRef key) {
    CFMutableDictionaryRef s = (CFMutableDictionaryRef)CFDictionaryGetValue(d, key);
    if (!s) {
        s = dict_new();
        CFDictionarySetValue(d, key, s);
        CFRelease(s);
    }
    return s;
}

static void set_number(CFMutableDictionaryRef d, CFStringRef key, CFNumberType t, const void *v) {
    CFNumberRef n = CFNumberCreate(NULL, t, v);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

void dict_int(CFMutableDictionaryRef d, CFStringRef key, long v) { set_number(d, key, kCFNumberLongType, &v); }
void dict_float(CFMutableDictionaryRef d, CFStringRef key, double v) { set_number(d, key, kCFNumberDoubleType, &v); }
void dict_bool(CFMutableDictionaryRef d, CFStringRef key, bool v) {
    CFDictionarySetValue(d, key, v ? kCFBooleanTrue : kCFBooleanFalse);
}

void dict_cstr(CFMutableDictionaryRef d, CFStringRef key, const void *s, size_t n) {
    size_t len = strnlen(s, n);
    CFStringRef v = CFStringCreateWithBytes(NULL, s, (CFIndex)len, kCFStringEncodingUTF8, false);
    if (!v) v = CFStringCreateWithBytes(NULL, s, (CFIndex)len, kCFStringEncodingISOLatin1, false);
    if (!v) return;
    CFDictionarySetValue(d, key, v);
    CFRelease(v);
}

void array_int(CFMutableArrayRef a, long v) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberLongType, &v);
    CFArrayAppendValue(a, n);
    CFRelease(n);
}

bool dict_get_double(CFDictionaryRef d, CFStringRef key, double *out) {
    if (!d) return false;
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (!v) return false;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) return CFNumberGetValue(v, kCFNumberDoubleType, out);
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) { *out = CFBooleanGetValue(v); return true; }
    if (CFGetTypeID(v) == CFStringGetTypeID()) { *out = CFStringGetDoubleValue(v); return true; }
    return false;
}

void props_basic(CFMutableDictionaryRef p, CFStringRef model, long depth, long w, long h, bool alpha) {
    CFDictionarySetValue(p, kCGImagePropertyColorModel, model);
    dict_int(p, kCGImagePropertyDepth, depth);
    dict_int(p, kCGImagePropertyPixelWidth, w);
    dict_int(p, kCGImagePropertyPixelHeight, h);
    if (alpha) dict_bool(p, kCGImagePropertyHasAlpha, true);
}

bool doc_frames(Doc *d, size_t count) {
    d->props = calloc(count ? count : 1, sizeof *d->props);
    if (!d->props) return false;
    d->count = count;
    for (size_t i = 0; i < count; i++) d->props[i] = dict_new();
    return true;
}

bool pix_alloc(Pix *px, size_t w, size_t h, size_t bpc, size_t bpp, CGBitmapInfo info) {
    memset(px, 0, sizeof *px);
    if (!w || !h || w > IIO_MAX_PIXELS || h > IIO_MAX_PIXELS / w) return false;
    px->w = w;
    px->h = h;
    px->bpc = bpc;
    px->bpp = bpp;
    px->bpr = (w * bpp + 7) / 8;
    px->info = info;
    px->data = calloc(h, px->bpr);
    return px->data != NULL;
}

static void free_data(void *info, const void *data, size_t size) {
    (void)info;
    (void)size;
    free((void *)data);
}

CGImageRef pix_image(Pix *px) {
    CGImageRef img = NULL;
    if (px->data && px->cs) {
        CGDataProviderRef prov = CGDataProviderCreateWithData(NULL, px->data, px->bpr * px->h, free_data);
        if (prov) {
            img = CGImageCreate(px->w, px->h, px->bpc, px->bpp, px->bpr, px->cs, px->info, prov, NULL, true,
                                kCGRenderingIntentDefault);
            CGDataProviderRelease(prov);
            px->data = NULL;
        }
    }
    free(px->data);
    px->data = NULL;
    CGColorSpaceRelease(px->cs);
    px->cs = NULL;
    return img;
}

CGColorSpaceRef cs_srgb(void) { return CGColorSpaceCreateWithName(kCGColorSpaceSRGB); }
CGColorSpaceRef cs_gray(void) { return CGColorSpaceCreateWithName(kCGColorSpaceGenericGrayGamma2_2); }
CGColorSpaceRef cs_cmyk(void) { return CGColorSpaceCreateWithName(kCGColorSpaceGenericCMYK); }

/* the description tag of an ICC profile: 'desc' (version 2) or 'mluc' (version 4) */
static CFStringRef icc_name(const uint8_t *p, size_t n) {
    if (n < 132) return NULL;
    uint32_t tags = be32(p + 128);
    for (uint32_t i = 0; i < tags && 132 + 12 * (size_t)(i + 1) <= n; i++) {
        const uint8_t *t = p + 132 + 12 * i;
        if (memcmp(t, "desc", 4)) continue;
        size_t off = be32(t + 4), len = be32(t + 8);
        if (off > n || len > n - off || len < 12) return NULL;
        const uint8_t *d = p + off;
        if (!memcmp(d, "desc", 4)) {
            size_t c = be32(d + 8);
            if (c > len - 12 || !c) return NULL;
            return CFStringCreateWithBytes(NULL, d + 12, (CFIndex)strnlen((const char *)d + 12, c),
                                           kCFStringEncodingISOLatin1, false);
        }
        if (!memcmp(d, "mluc", 4) && len >= 28) {
            size_t slen = be32(d + 20), soff = be32(d + 24);
            if (soff > len || slen > len - soff) return NULL;
            return CFStringCreateWithBytes(NULL, d + soff, (CFIndex)slen, kCFStringEncodingUTF16BE, false);
        }
    }
    return NULL;
}

CGColorSpaceRef cs_from_icc(const uint8_t *p, size_t n, size_t components, CFStringRef *name) {
    if (name) *name = NULL;
    CFDataRef data = CFDataCreate(NULL, p, (CFIndex)n);
    if (!data) return NULL;
    CGColorSpaceRef cs = CGColorSpaceCreateWithICCData(data);
    CFRelease(data);
    if (cs && CGColorSpaceGetNumberOfComponents(cs) != components) {
        CGColorSpaceRelease(cs);
        return NULL;
    }
    if (cs && name) *name = icc_name(p, n);
    return cs;
}

/* CF classes of our own (CFRuntime, as CoreFoundation exports it) */
typedef struct {
    CFIndex version;
    const char *className;
    void (*init)(CFTypeRef);
    CFTypeRef (*copy)(CFAllocatorRef, CFTypeRef);
    void (*finalize)(CFTypeRef);
    Boolean (*equal)(CFTypeRef, CFTypeRef);
    CFHashCode (*hash)(CFTypeRef);
    CFStringRef (*copyFormattingDesc)(CFTypeRef, CFDictionaryRef);
    CFStringRef (*copyDebugDesc)(CFTypeRef);
    void *rest[4];
} RuntimeClass;
extern CFTypeID _CFRuntimeRegisterClass(const RuntimeClass *cls);
extern CFTypeRef _CFRuntimeCreateInstance(CFAllocatorRef allocator, CFTypeID type, CFIndex extra, unsigned char *category);

CFTypeID iio_class(const char *name, void (*finalize)(CFTypeRef)) {
    RuntimeClass *c = calloc(1, sizeof *c);
    c->className = name;
    c->finalize = finalize;
    return _CFRuntimeRegisterClass(c);
}

void *iio_instance(CFTypeID type, size_t extra) {
    void *o = (void *)_CFRuntimeCreateInstance(NULL, type, (CFIndex)extra, NULL);
    if (o) memset((char *)o + IIO_BASE_SIZE, 0, extra);
    return o;
}
