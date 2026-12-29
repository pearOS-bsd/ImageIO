/* BMP and Apple icon (icns) files.  BSD-2-Clause. */
#include "internal.h"

/* ---- BMP: uncompressed 8, 24 and 32 bit, and 32 bit with bit fields */
static bool bmp_sniff(const uint8_t *p, size_t n) { return n >= 26 && p[0] == 'B' && p[1] == 'M'; }

typedef struct { uint32_t off, header, bits, comp; long w, h; bool topdown, alpha; } Bmp;

static bool bmp_header(const Doc *d, Bmp *b) {
    const uint8_t *p = d->data;
    if (d->len < 54) return false;
    b->off = le32(p + 10);
    b->header = le32(p + 14);
    b->w = (int32_t)le32(p + 18);
    b->h = (int32_t)le32(p + 22);
    b->bits = le16(p + 28);
    b->comp = le32(p + 30);
    b->topdown = b->h < 0;
    if (b->topdown) b->h = -b->h;
    if (b->header < 40 || b->w <= 0 || b->h <= 0 || (size_t)b->w > IIO_MAX_PIXELS / (size_t)b->h) return false;
    if (!(b->bits == 8 || b->bits == 24 || b->bits == 32)) return false;
    if (!(b->comp == 0 || (b->comp == 3 && b->bits == 32))) return false;
    b->alpha = b->bits == 32 && b->header >= 56 && d->len >= 70 && le32(p + 66) != 0;
    size_t row = (((size_t)b->w * b->bits + 31) / 32) * 4;
    return b->off <= d->len && row * (size_t)b->h <= d->len - b->off;
}

static bool bmp_parse(Doc *d) {
    Bmp b;
    if (!bmp_header(d, &b) || !doc_frames(d, 1)) return false;
    CFMutableDictionaryRef p = d->props[0];
    props_basic(p, kCGImagePropertyColorModelRGB, 8, b.w, b.h, b.alpha);
    uint32_t xp = le32(d->data + 38), yp = le32(d->data + 42);
    if (xp && yp) {
        dict_float(p, kCGImagePropertyDPIWidth, (double)(long)(xp * 0.0254 + 0.5));
        dict_float(p, kCGImagePropertyDPIHeight, (double)(long)(yp * 0.0254 + 0.5));
    }
    return true;
}

static CGImageRef bmp_image(Doc *d, size_t index) {
    (void)index;
    Bmp b;
    if (!bmp_header(d, &b)) return NULL;
    Pix px;
    if (!pix_alloc(&px, (size_t)b.w, (size_t)b.h, 8, 32,
                   (uint32_t)kCGImageByteOrder32Big | (b.alpha ? kCGImageAlphaLast : kCGImageAlphaNoneSkipLast)))
        return NULL;
    size_t row = (((size_t)b.w * b.bits + 31) / 32) * 4;
    const uint8_t *pal = d->data + 14 + b.header;
    for (long y = 0; y < b.h; y++) {
        const uint8_t *in = d->data + b.off + row * (size_t)(b.topdown ? y : b.h - 1 - y);
        uint8_t *o = px.data + px.bpr * (size_t)y;
        for (long x = 0; x < b.w; x++, o += 4) {
            const uint8_t *s = in + (size_t)x * (b.bits / 8);
            if (b.bits == 8) s = pal + 4 * *s;
            o[0] = s[2];
            o[1] = s[1];
            o[2] = s[0];
            o[3] = b.alpha ? s[3] : 255;
        }
    }
    px.cs = cs_srgb();
    /* macOS hands alpha bitmaps out as 32-bit big endian, last */
    return pix_image(&px);
}

const Format fmt_bmp = { "com.microsoft.bmp", bmp_sniff, bmp_parse, bmp_image, NULL };

static void put32(Buf *b, uint32_t v) {
    uint8_t c[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    buf_add(b, c, 4);
}
static void put16(Buf *b, uint16_t v) {
    uint8_t c[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    buf_add(b, c, 2);
}

bool bmp_write(Buf *out, const Item *it) {
    Raw r;
    if (!raw_from_image(it->image, &r, false, true)) return false;
    /* gray with alpha is written opaque, colour with alpha keeps it (as macOS does) */
    CGColorSpaceRef cs = CGImageGetColorSpace(it->image);
    bool alpha = r.channels == 4 && !(cs && CGColorSpaceGetModel(cs) == kCGColorSpaceModelMonochrome);
    uint32_t bits = alpha ? 32 : 24, header = alpha ? 124 : 40;
    size_t row = ((r.w * bits + 31) / 32) * 4, size = row * r.h;
    double dx = 0, dy = 0;
    dict_get_double(it->props, kCGImagePropertyDPIWidth, &dx);
    dict_get_double(it->props, kCGImagePropertyDPIHeight, &dy);
    buf_add(out, "BM", 2);
    put32(out, (uint32_t)(14 + header + size));
    put32(out, 0);
    put32(out, 14 + header);
    put32(out, header);
    put32(out, (uint32_t)r.w);
    put32(out, (uint32_t)(alpha ? -(int32_t)r.h : (int32_t)r.h));   /* with alpha: top to bottom */
    put16(out, 1);
    put16(out, (uint16_t)bits);
    put32(out, alpha ? 3 : 0);
    put32(out, (uint32_t)size);
    put32(out, (uint32_t)(dx / 0.0254 + 0.5));
    put32(out, (uint32_t)(dy / 0.0254 + 0.5));
    put32(out, 0);
    put32(out, 0);
    if (alpha) {
        put32(out, 0x00ff0000);
        put32(out, 0x0000ff00);
        put32(out, 0x000000ff);
        put32(out, 0xff000000u);
        put32(out, 0x73524742);   /* 'sRGB' */
        for (int i = 0; i < 16; i++) put32(out, 0);
    }
    uint8_t *line = calloc(1, row);
    for (size_t y = 0; line && y < r.h; y++) {
        const uint8_t *in = r.data + (alpha ? y : r.h - 1 - y) * r.w * (size_t)r.channels;
        for (size_t x = 0; x < r.w; x++, in += r.channels) {
            uint8_t *o = line + x * (bits / 8);
            o[0] = in[2];
            o[1] = in[1];
            o[2] = in[0];
            if (alpha) o[3] = in[3];
        }
        buf_add(out, line, row);
    }
    free(line);
    free(r.data);
    return !out->failed;
}

/* ---- icns */
static bool icns_sniff(const uint8_t *p, size_t n) { return n >= 8 && !memcmp(p, "icns", 4); }

/* type, pixel size, scale, mask type of the old RGB forms */
static const struct { const char *type; uint32_t size; int scale; const char *mask; } kinds[] = {
    { "is32", 16, 1, "s8mk" }, { "il32", 32, 1, "l8mk" }, { "ih32", 48, 1, "h8mk" }, { "it32", 128, 1, "t8mk" },
    { "icp4", 16, 1, NULL }, { "icp5", 32, 1, NULL }, { "icp6", 64, 1, NULL }, { "ic07", 128, 1, NULL },
    { "ic08", 256, 1, NULL }, { "ic09", 512, 1, NULL }, { "ic10", 1024, 2, NULL }, { "ic11", 32, 2, NULL },
    { "ic12", 64, 2, NULL }, { "ic13", 256, 2, NULL }, { "ic14", 512, 2, NULL }, { "ic04", 16, 1, NULL },
    { "ic05", 32, 2, NULL },
};
#define NKINDS (sizeof kinds / sizeof *kinds)

typedef struct { int kind; const uint8_t *data, *mask; size_t len, masklen; } Entry;
typedef struct { size_t n; Entry e[NKINDS]; } Icons;

static const uint8_t *find(const Doc *d, const char *type, size_t *len) {
    for (size_t at = 8; at + 8 <= d->len; ) {
        size_t l = be32(d->data + at + 4);
        if (l < 8 || l > d->len - at) break;
        if (!memcmp(d->data + at, type, 4)) {
            *len = l - 8;
            return d->data + at + 8;
        }
        at += l;
    }
    return NULL;
}

static bool icns_parse(Doc *d) {
    Icons *ic = calloc(1, sizeof *ic);
    if (!ic) return false;
    for (size_t k = 0; k < NKINDS; k++) {
        Entry e = { (int)k, NULL, NULL, 0, 0 };
        e.data = find(d, kinds[k].type, &e.len);
        if (!e.data) continue;
        if (kinds[k].mask) e.mask = find(d, kinds[k].mask, &e.masklen);
        /* largest first; for one size the retina form first */
        size_t i = ic->n;
        while (i && (kinds[ic->e[i - 1].kind].size < kinds[k].size ||
                     (kinds[ic->e[i - 1].kind].size == kinds[k].size && kinds[ic->e[i - 1].kind].scale < kinds[k].scale))) {
            ic->e[i] = ic->e[i - 1];
            i--;
        }
        ic->e[i] = e;
        ic->n++;
    }
    d->priv = ic;
    if (!ic->n || !doc_frames(d, ic->n)) return false;
    CFMutableDictionaryRef c = dict_sub(d->container, kCGImagePropertyFileContentsDictionary);
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < ic->n; i++) {
        uint32_t size = kinds[ic->e[i].kind].size;
        long dpi = 72 * kinds[ic->e[i].kind].scale;
        const char *type = kinds[ic->e[i].kind].type;
        CFMutableDictionaryRef one = dict_new();
        dict_int(one, kCGImagePropertyDPIWidth, dpi);
        dict_int(one, kCGImagePropertyDPIHeight, dpi);
        dict_int(one, kCGImagePropertyPixelWidth, size);
        dict_int(one, kCGImagePropertyPixelHeight, size);
        dict_cstr(one, CFSTR("IconType"), type, 4);
        CFArrayAppendValue(list, one);
        CFRelease(one);
        CFMutableDictionaryRef p = d->props[i];
        bool png = ic->e[i].len >= 8 && !memcmp(ic->e[i].data, "\x89PNG", 4);
        if (png) png_props(ic->e[i].data, ic->e[i].len, p);
        props_basic(p, kCGImagePropertyColorModelRGB, 8, size, size, true);
        if (!png) CFDictionarySetValue(p, kCGImagePropertyProfileName, CFSTR("sRGB IEC61966-2.1"));
        dict_float(p, kCGImagePropertyDPIWidth, (double)dpi);
        dict_float(p, kCGImagePropertyDPIHeight, (double)dpi);
        dict_cstr(p, CFSTR("kCGImagePropertyICNSIndexSelector"), type, 4);
    }
    dict_int(c, kCGImagePropertyImageCount, (long)ic->n);
    CFDictionarySetValue(c, kCGImagePropertyImages, list);
    CFRelease(list);
    return true;
}

/* one plane of the run-length code of the old forms; returns the input used or 0 */
static size_t unpack(const uint8_t *in, size_t n, uint8_t *out, size_t count, size_t step) {
    size_t i = 0, o = 0;
    while (o < count && i < n) {
        uint8_t c = in[i++];
        if (c & 0x80) {
            size_t run = (size_t)c - 125;
            if (i >= n) return 0;
            uint8_t v = in[i++];
            while (run-- && o < count) out[step * o++] = v;
        } else {
            size_t run = (size_t)c + 1;
            while (run-- && o < count && i < n) out[step * o++] = in[i++];
        }
    }
    return o == count ? i : 0;
}

static CGImageRef icns_image(Doc *d, size_t index) {
    Icons *ic = d->priv;
    if (!ic || index >= ic->n) return NULL;
    Entry *e = &ic->e[index];
    size_t size = kinds[e->kind].size;
    if (e->len >= 8 && !memcmp(e->data, "\x89PNG", 4)) return png_decode(e->data, e->len);
    bool argb = e->len >= 4 && !memcmp(e->data, "ARGB", 4);
    if (!argb && !kinds[e->kind].mask) return NULL;   /* JPEG 2000 entries are not read */
    Pix px;
    if (!pix_alloc(&px, size, size, 8, 32, (uint32_t)kCGImageByteOrder32Big | kCGImageAlphaLast)) return NULL;
    const uint8_t *in = e->data;
    size_t left = e->len, count = size * size;
    if (argb) {
        in += 4;
        left -= 4;
    } else if (!memcmp(kinds[e->kind].type, "it32", 4) && left >= 4) {
        in += 4;
        left -= 4;
    }
    bool ok = true;
    for (int plane = argb ? -1 : 0; ok && plane < 3; plane++) {
        size_t used = unpack(in, left, px.data + (plane < 0 ? 3 : plane), count, 4);
        ok = used != 0;
        in += used;
        left -= used;
    }
    for (size_t i = 0; !argb && i < count; i++) px.data[4 * i + 3] = e->mask && i < e->masklen ? e->mask[i] : 255;
    if (!ok) {
        free(px.data);
        return NULL;
    }
    px.cs = cs_srgb();
    return pix_image(&px);
}

static void icns_close(Doc *d) { free(d->priv); }

const Format fmt_icns = { "com.apple.icns", icns_sniff, icns_parse, icns_image, icns_close };

bool icns_write(Buf *out, const Item *items, size_t count) {
    Buf body = { 0 };
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++) {
        size_t w = CGImageGetWidth(items[i].image), h = CGImageGetHeight(items[i].image);
        double dpi = 72;
        dict_get_double(items[i].props, kCGImagePropertyDPIWidth, &dpi);
        int scale = dpi >= 144 ? 2 : 1;
        const char *type = NULL;
        for (size_t k = 4; k < NKINDS - 2 && w == h; k++)
            if (kinds[k].size == w && (kinds[k].scale == scale || w == 1024 || !type)) type = kinds[k].type;
        Buf png = { 0 };
        Item it = { items[i].image, NULL, NULL };
        ok = type && png_write(&png, &it);
        if (ok) {
            uint32_t len = (uint32_t)png.len + 8;
            uint8_t l[4] = { (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len };
            buf_add(&body, type, 4);
            buf_add(&body, l, 4);
            buf_add(&body, png.p, png.len);
        }
        free(png.p);
    }
    if (ok) {
        uint32_t len = (uint32_t)body.len + 8;
        uint8_t l[4] = { (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len };
        buf_add(out, "icns", 4);
        buf_add(out, l, 4);
        buf_add(out, body.p, body.len);
    }
    free(body.p);
    return ok && !out->failed;
}
