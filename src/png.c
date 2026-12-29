/* PNG and animated PNG: properties from the chunks, pixels through libpng.  BSD-2-Clause. */
#include "internal.h"
#include <png.h>
#include <zlib.h>

static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };

static bool sniff(const uint8_t *p, size_t n) { return n >= 8 && !memcmp(p, signature, 8); }

/* ---- decoding one still picture */
typedef struct { const uint8_t *p; size_t n, at; } Mem;

static void read_mem(png_structp png, png_bytep out, png_size_t n) {
    Mem *m = png_get_io_ptr(png);
    if (n > m->n - m->at) png_error(png, "short");
    memcpy(out, m->p + m->at, n);
    m->at += n;
}

static void quiet(png_structp png, png_const_charp msg) { (void)png; (void)msg; }
static void fail(png_structp png, png_const_charp msg) { (void)msg; png_longjmp(png, 1); }

/* rgba: always 8-bit RGBA with straight alpha (animation frames) */
static bool decode(const uint8_t *p, size_t n, Pix *px, bool rgba) {
    memset(px, 0, sizeof *px);
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, fail, quiet);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    png_bytep *volatile rows = NULL;
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, NULL);
        free((void *)rows);
        free(px->data);
        CGColorSpaceRelease(px->cs);
        memset(px, 0, sizeof *px);
        return false;
    }
    Mem m = { p, n, 0 };
    png_set_read_fn(png, &m, read_mem);
    png_read_info(png, info);
    png_uint_32 w, h;
    int depth, color;
    png_get_IHDR(png, info, &w, &h, &depth, &color, NULL, NULL, NULL);
    bool trns = png_get_valid(png, info, PNG_INFO_tRNS) != 0;
    bool indexed = color == PNG_COLOR_TYPE_PALETTE && !trns && !rgba;
    if (indexed) {
        png_set_packing(png);
    } else {
        if (color == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
        if (color == PNG_COLOR_TYPE_GRAY && depth < 8) png_set_expand_gray_1_2_4_to_8(png);
        if (trns) png_set_tRNS_to_alpha(png);
        if (rgba) {
            if (depth == 16) png_set_strip_16(png);
            if (!(color & PNG_COLOR_MASK_COLOR)) png_set_gray_to_rgb(png);
            if (!(color & PNG_COLOR_MASK_ALPHA) && !trns) png_set_add_alpha(png, 0xff, PNG_FILLER_AFTER);
        } else {
            if (depth == 16) png_set_swap(png);
            if (color == PNG_COLOR_TYPE_RGB && !trns) png_set_filler(png, 0xffff, PNG_FILLER_AFTER);
        }
    }
    png_set_interlace_handling(png);
    png_read_update_info(png, info);
    int channels = png_get_channels(png, info), bits = png_get_bit_depth(png, info);
    bool has_alpha = png_get_color_type(png, info) & PNG_COLOR_MASK_ALPHA || (rgba && channels == 4);
    bool gray = !rgba && !(png_get_color_type(png, info) & PNG_COLOR_MASK_COLOR);
    uint32_t bi;
    if (indexed || channels == 1) bi = kCGImageAlphaNone;
    else if (channels == 2) bi = kCGImageAlphaLast;
    else bi = has_alpha || rgba ? kCGImageAlphaLast : kCGImageAlphaNoneSkipLast;
    /* 16-bit RGB without alpha stays 48 bits per pixel on macOS: drop the filler again */
    bool rgb48 = bits == 16 && channels == 4 && !has_alpha;
    if (rgb48) bi = kCGImageAlphaNone;
    if (bits == 16) bi |= kCGImageByteOrder16Little;
    size_t rowbytes = png_get_rowbytes(png, info);
    if (!pix_alloc(px, w, h, (size_t)bits, (size_t)bits * (size_t)(rgb48 ? 3 : channels), bi)) png_error(png, "size");
    uint8_t *tmp = px->data;
    if (rgb48) {
        tmp = calloc(h, rowbytes);
        if (!tmp) png_error(png, "memory");
    }
    rows = malloc(sizeof *rows * h);
    if (!rows) png_error(png, "memory");
    for (png_uint_32 y = 0; y < h; y++) rows[y] = tmp + (rgb48 ? rowbytes : px->bpr) * y;
    png_read_image(png, (png_bytepp)rows);
    png_read_end(png, NULL);
    if (rgb48) {
        for (size_t i = 0; i < (size_t)w * h; i++) memcpy(px->data + i * 6, tmp + i * 8, 6);
        free(tmp);
    }
    /* colour space: an ICC profile of the file, else sRGB or the generic gray */
    png_charp iccname;
    png_bytep icc;
    png_uint_32 icclen;
    int ctype;
    if (png_get_iCCP(png, info, &iccname, &ctype, &icc, &icclen))
        px->cs = cs_from_icc(icc, icclen, gray ? 1 : 3, NULL);
    if (!px->cs) px->cs = gray ? cs_gray() : cs_srgb();
    if (indexed) {
        png_colorp pal;
        int np = 0;
        png_get_PLTE(png, info, &pal, &np);
        unsigned char table[768] = { 0 };
        for (int i = 0; i < np && i < 256; i++) {
            table[3 * i] = pal[i].red;
            table[3 * i + 1] = pal[i].green;
            table[3 * i + 2] = pal[i].blue;
        }
        CGColorSpaceRef base = px->cs;
        px->cs = CGColorSpaceCreateIndexed(base, (size_t)(np ? np - 1 : 0), table);
        CGColorSpaceRelease(base);
    }
    png_destroy_read_struct(&png, &info, NULL);
    free((void *)rows);
    return true;
}

CGImageRef png_decode(const uint8_t *p, size_t n) {
    Pix px;
    return decode(p, n, &px, false) ? pix_image(&px) : NULL;
}

/* ---- chunks */
typedef struct {
    uint32_t w, h, x, y;
    uint8_t dispose, blend;
    double delay;
    size_t first, last;   /* byte range of the data chunks of the frame */
} Frame;
typedef struct { size_t n; Frame *f; uint32_t w, h; } Anim;

/* calls fn for every chunk; false when the file ends before IEND */
static bool walk(const uint8_t *p, size_t n, bool (^fn)(const uint8_t *type, const uint8_t *data, size_t len, size_t at)) {
    for (size_t at = 8; at + 12 <= n; ) {
        size_t len = be32(p + at);
        if (len > n - at - 12) return false;
        if (!fn(p + at + 4, p + at + 8, len, at)) return true;
        if (!memcmp(p + at + 4, "IEND", 4)) return true;
        at += 12 + len;
    }
    return false;
}

static void text_chunk(CFMutableDictionaryRef props, const char *key, const uint8_t *value, size_t len) {
    static const struct { const char *name; const CFStringRef *png, *iptc; } map[] = {
        { "Author", &kCGImagePropertyPNGAuthor, NULL },
        { "Comment", &kCGImagePropertyPNGComment, NULL },
        { "Copyright", &kCGImagePropertyPNGCopyright, NULL },
        { "Creation Time", &kCGImagePropertyPNGCreationTime, NULL },
        { "Description", &kCGImagePropertyPNGDescription, &kCGImagePropertyIPTCCaptionAbstract },
        { "Disclaimer", &kCGImagePropertyPNGDisclaimer, NULL },
        { "Software", &kCGImagePropertyPNGSoftware, NULL },
        { "Source", &kCGImagePropertyPNGSource, NULL },
        { "Title", &kCGImagePropertyPNGTitle, &kCGImagePropertyIPTCObjectName },
        { "Warning", &kCGImagePropertyPNGWarning, NULL },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) {
        if (strcmp(key, map[i].name)) continue;
        dict_cstr(dict_sub(props, kCGImagePropertyPNGDictionary), *map[i].png, value, len);
        if (map[i].iptc) dict_cstr(dict_sub(props, kCGImagePropertyIPTCDictionary), *map[i].iptc, value, len);
    }
}

bool png_props(const uint8_t *p, size_t n, CFMutableDictionaryRef props) {
    if (!sniff(p, n) || n < 33 || memcmp(p + 12, "IHDR", 4)) return false;
    uint32_t w = be32(p + 16), h = be32(p + 20);
    int depth = p[24], color = p[25], interlace = p[28];
    __block bool trns = false, srgb = false, gama = false, iccp = false;
    __block double gamma = 0;
    __block CFStringRef iccname = NULL;
    bool gray = color == 0 || color == 4;
    bool complete = walk(p, n, ^bool(const uint8_t *type, const uint8_t *d, size_t len, size_t at) {
        (void)at;
        if (!memcmp(type, "tRNS", 4)) {
            trns = true;
        } else if (!memcmp(type, "sRGB", 4) && len >= 1) {
            srgb = true;
            dict_int(dict_sub(props, kCGImagePropertyPNGDictionary), kCGImagePropertyPNGsRGBIntent, d[0]);
        } else if (!memcmp(type, "gAMA", 4) && len >= 4) {
            gama = true;
            gamma = be32(d) / 100000.0;
        } else if (!memcmp(type, "iCCP", 4)) {
            size_t k = strnlen((const char *)d, len);
            if (k + 2 < len) {
                uLongf out = 4u << 20;
                uint8_t *icc = malloc(out);
                if (icc && uncompress(icc, &out, d + k + 2, len - k - 2) == Z_OK) {
                    CFStringRef name = NULL;
                    CGColorSpaceRelease(cs_from_icc(icc, out, gray ? 1 : 3, &name));
                    iccname = name;
                    iccp = true;
                }
                free(icc);
            }
        } else if (!memcmp(type, "pHYs", 4) && len >= 9) {
            uint32_t x = be32(d), y = be32(d + 4);
            if (d[8] == 1) {
                CFMutableDictionaryRef s = dict_sub(props, kCGImagePropertyPNGDictionary);
                dict_int(s, kCGImagePropertyPNGXPixelsPerMeter, x);
                dict_int(s, kCGImagePropertyPNGYPixelsPerMeter, y);
                /* whole dots per inch: 5669 per meter is 144 */
                dict_float(props, kCGImagePropertyDPIWidth, (double)(long)(x * 0.0254 + 0.5));
                dict_float(props, kCGImagePropertyDPIHeight, (double)(long)(y * 0.0254 + 0.5));
            }
        } else if (!memcmp(type, "tEXt", 4) || !memcmp(type, "iTXt", 4)) {
            char key[80] = { 0 };
            size_t k = strnlen((const char *)d, len);
            if (k >= sizeof key || k >= len) return true;
            memcpy(key, d, k);
            size_t at_value = k + 1;
            if (type[0] == 'i') {
                if (at_value + 2 > len || d[at_value] != 0) return true;   /* compressed text is skipped */
                at_value += 2;
                for (int skip = 0; skip < 2 && at_value < len; skip++)
                    at_value += strnlen((const char *)d + at_value, len - at_value) + 1;
            }
            if (at_value <= len) text_chunk(props, key, d + at_value, len - at_value);
        } else if (!memcmp(type, "eXIf", 4)) {
            exif_read(d, len, props);
        }
        return true;
    });
    if (!complete) {
        if (iccname) CFRelease(iccname);
        return false;
    }
    CFMutableDictionaryRef s = dict_sub(props, kCGImagePropertyPNGDictionary);
    dict_int(s, kCGImagePropertyPNGInterlaceType, interlace);
    /* the EXIF block's Software is shown with the PNG keys too */
    CFDictionaryRef tiff = CFDictionaryGetValue(props, kCGImagePropertyTIFFDictionary);
    CFTypeRef software = tiff ? CFDictionaryGetValue(tiff, kCGImagePropertyTIFFSoftware) : NULL;
    if (software && !CFDictionaryContainsKey(s, kCGImagePropertyPNGSoftware))
        CFDictionarySetValue(s, kCGImagePropertyPNGSoftware, software);
    if (srgb) {
        static const double chroma[8] = { 0.3127, 0.329, 0.64, 0.33, 0.3, 0.6, 0.15, 0.06 };
        CFMutableArrayRef a = CFArrayCreateMutable(NULL, 8, &kCFTypeArrayCallBacks);
        for (int i = 0; i < 8; i++) {
            CFNumberRef v = CFNumberCreate(NULL, kCFNumberDoubleType, &chroma[i]);
            CFArrayAppendValue(a, v);
            CFRelease(v);
        }
        CFDictionarySetValue(s, kCGImagePropertyPNGChromaticities, a);
        CFRelease(a);
        gamma = 0.45455;
    }
    if (srgb || gama) dict_float(s, kCGImagePropertyPNGGamma, gamma);
    props_basic(props, gray ? kCGImagePropertyColorModelGray : kCGImagePropertyColorModelRGB, depth, w, h,
                trns || color == 4 || color == 6);
    bool indexed = color == 3 && !trns;
    if (indexed) dict_bool(props, kCGImagePropertyIsIndexed, true);
    if (iccname) {
        CFDictionarySetValue(props, kCGImagePropertyProfileName, iccname);
        CFRelease(iccname);
    } else if (!iccp && (srgb || gama || indexed)) {
        CFDictionarySetValue(props, kCGImagePropertyProfileName,
                             gray ? CFSTR("Generic Gray Gamma 2.2 Profile") : CFSTR("sRGB IEC61966-2.1"));
    }
    return true;
}

static bool parse(Doc *d) {
    const uint8_t *p = d->data;
    size_t n = d->len;
    if (n < 33 || memcmp(p + 12, "IHDR", 4)) return false;
    __block Anim a = { 0, NULL, be32(p + 16), be32(p + 20) };
    __block uint32_t plays = 0, declared = 0;
    walk(p, n, ^bool(const uint8_t *type, const uint8_t *c, size_t len, size_t at) {
        if (!memcmp(type, "acTL", 4) && len >= 8) {
            declared = be32(c);
            plays = be32(c + 4);
            if (declared && declared < 65536) a.f = calloc(declared, sizeof *a.f);
        } else if (!memcmp(type, "fcTL", 4) && len >= 26 && a.f && a.n < declared) {
            Frame *f = &a.f[a.n++];
            f->w = be32(c + 4);
            f->h = be32(c + 8);
            f->x = be32(c + 12);
            f->y = be32(c + 16);
            uint16_t num = be16(c + 20), den = be16(c + 22);
            f->delay = (double)num / (den ? den : 100);
            f->dispose = c[24];
            f->blend = c[25];
        } else if ((!memcmp(type, "IDAT", 4) || !memcmp(type, "fdAT", 4)) && a.n) {
            Frame *f = &a.f[a.n - 1];
            if (!f->first) f->first = at;
            f->last = at + 12 + len;
        }
        return true;
    });
    if (!doc_frames(d, a.n > 1 ? a.n : 1)) {
        free(a.f);
        return false;
    }
    for (size_t i = 0; i < d->count; i++)
        if (!png_props(p, n, d->props[i])) {
            free(a.f);
            return false;
        }
    if (a.n <= 1) {
        free(a.f);
        return true;
    }
    CFMutableDictionaryRef c = dict_sub(d->container, kCGImagePropertyPNGDictionary);
    dict_int(c, kCGImagePropertyAPNGCanvasPixelWidth, a.w);
    dict_int(c, kCGImagePropertyAPNGCanvasPixelHeight, a.h);
    dict_int(c, kCGImagePropertyAPNGLoopCount, plays);
    CFMutableArrayRef info = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < a.n; i++) {
        double shown = a.f[i].delay < 0.05 ? 0.05 : a.f[i].delay;
        CFMutableDictionaryRef fi = dict_new();
        dict_float(fi, kCGImagePropertyAPNGDelayTime, shown);
        CFArrayAppendValue(info, fi);
        CFRelease(fi);
        CFMutableDictionaryRef s = dict_sub(d->props[i], kCGImagePropertyPNGDictionary);
        dict_float(s, kCGImagePropertyAPNGDelayTime, shown);
        dict_float(s, kCGImagePropertyAPNGUnclampedDelayTime, a.f[i].delay);
    }
    CFDictionarySetValue(c, kCGImagePropertyAPNGFrameInfoArray, info);
    CFRelease(info);
    d->priv = malloc(sizeof a);
    memcpy(d->priv, &a, sizeof a);
    return true;
}

/* one frame as a PNG file of its own: the header with the frame's size, the palette chunks, the frame's data */
static bool frame_png(const Doc *d, const Frame *f, Buf *out) {
    const uint8_t *p = d->data;
    void (^chunk)(const char *, const uint8_t *, size_t) = ^(const char *type, const uint8_t *data, size_t len) {
        uint8_t h[4] = { (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len };
        buf_add(out, h, 4);
        buf_add(out, type, 4);
        buf_add(out, data, len);
        uint32_t crc = (uint32_t)crc32(crc32(0, (const Bytef *)type, 4), data, (uInt)len);
        uint8_t c[4] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc };
        buf_add(out, c, 4);
    };
    uint8_t ihdr[13];
    memcpy(ihdr, p + 16, 13);
    for (int i = 0; i < 4; i++) {
        ihdr[i] = (uint8_t)(f->w >> (24 - 8 * i));
        ihdr[4 + i] = (uint8_t)(f->h >> (24 - 8 * i));
    }
    buf_add(out, signature, 8);
    chunk("IHDR", ihdr, 13);
    walk(p, d->len, ^bool(const uint8_t *type, const uint8_t *c, size_t len, size_t at) {
        (void)at;
        if (!memcmp(type, "PLTE", 4)) chunk("PLTE", c, len);
        if (!memcmp(type, "tRNS", 4)) chunk("tRNS", c, len);
        return memcmp(type, "IDAT", 4) != 0;
    });
    for (size_t at = f->first; at && at < f->last; ) {
        size_t len = be32(p + at);
        if (!memcmp(p + at + 4, "IDAT", 4)) chunk("IDAT", p + at + 8, len);
        else if (!memcmp(p + at + 4, "fdAT", 4) && len >= 4) chunk("IDAT", p + at + 12, len - 4);
        at += 12 + len;
    }
    chunk("IEND", (const uint8_t *)"", 0);
    return !out->failed;
}

static CGImageRef image(Doc *d, size_t index) {
    Anim *a = d->priv;
    if (!a) return png_decode(d->data, d->len);
    if (index >= a->n) return NULL;
    Pix canvas;
    if (!pix_alloc(&canvas, a->w, a->h, 8, 32, kCGImageAlphaLast)) return NULL;
    uint8_t *saved = NULL;
    for (size_t i = 0; i <= index; i++) {
        Frame *f = &a->f[i];
        if ((uint64_t)f->x + f->w > a->w || (uint64_t)f->y + f->h > a->h) break;
        if (i) {
            Frame *q = &a->f[i - 1];
            for (uint32_t y = 0; q->dispose && y < q->h; y++) {
                size_t off = (q->y + y) * canvas.bpr + q->x * 4;
                if (q->dispose == 2 && saved) memcpy(canvas.data + off, saved + off, q->w * 4);
                else memset(canvas.data + off, 0, q->w * 4);
            }
        }
        if (f->dispose == 2) {
            if (!saved) saved = malloc(canvas.bpr * canvas.h);
            if (saved) memcpy(saved, canvas.data, canvas.bpr * canvas.h);
        }
        Buf b = { 0 };
        Pix px;
        if (frame_png(d, f, &b) && decode(b.p, b.len, &px, true)) {
            for (uint32_t y = 0; y < f->h; y++) {
                uint8_t *out = canvas.data + (f->y + y) * canvas.bpr + f->x * 4;
                const uint8_t *in = px.data + y * px.bpr;
                for (uint32_t x = 0; x < f->w; x++, in += 4, out += 4) {
                    if (!f->blend || in[3] == 255 || !out[3]) {
                        memcpy(out, in, 4);
                    } else if (in[3]) {
                        unsigned sa = in[3], da = out[3] * (255 - sa) / 255, ra = sa + da;
                        for (int k = 0; k < 3; k++) out[k] = (uint8_t)((in[k] * sa + out[k] * da) / ra);
                        out[3] = (uint8_t)ra;
                    }
                }
            }
            free(px.data);
            CGColorSpaceRelease(px.cs);
        }
        free(b.p);
    }
    free(saved);
    canvas.cs = cs_srgb();
    return pix_image(&canvas);
}

static void close_doc(Doc *d) {
    Anim *a = d->priv;
    if (a) free(a->f);
    free(a);
}

const Format fmt_png = { "public.png", sniff, parse, image, close_doc };

/* ---- writing */
static void write_mem(png_structp png, png_bytep data, png_size_t n) { buf_add(png_get_io_ptr(png), data, n); }
static void flush_mem(png_structp png) { (void)png; }

/* an 8-bit picture with an RGB table is written as a palette PNG, as macOS does */
static bool write_indexed(Buf *out, const Item *it) {
    CGImageRef img = it->image;
    CGColorSpaceRef cs = CGImageGetColorSpace(img);
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img), bpr = CGImageGetBytesPerRow(img);
    size_t n = CGColorSpaceGetColorTableCount(cs);
    CGColorSpaceRef base = CGColorSpaceGetBaseColorSpace(cs);
    if (!n || n > 256 || !base || CGColorSpaceGetModel(base) != kCGColorSpaceModelRGB) return false;
    unsigned char table[768];
    CGColorSpaceGetColorTable(cs, table);
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(img));
    if (!data || (size_t)CFDataGetLength(data) < (h - 1) * bpr + w) {
        if (data) CFRelease(data);
        return false;
    }
    png_color pal[256];
    for (size_t i = 0; i < n; i++) pal[i] = (png_color){ table[3 * i], table[3 * i + 1], table[3 * i + 2] };
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, fail, quiet);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    bool ok = false;
    if (info && !setjmp(png_jmpbuf(png))) {
        png_set_write_fn(png, out, write_mem, flush_mem);
        png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_PALETTE, PNG_INTERLACE_NONE,
                     PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
        png_set_PLTE(png, info, pal, (int)n);
        png_write_info(png, info);
        for (size_t y = 0; y < h; y++) png_write_row(png, CFDataGetBytePtr(data) + y * bpr);
        png_write_end(png, info);
        ok = !out->failed;
    }
    png_destroy_write_struct(&png, &info);
    CFRelease(data);
    return ok;
}

bool png_write(Buf *out, const Item *it) {
    CGColorSpaceRef space = CGImageGetColorSpace(it->image);
    if (space && CGColorSpaceGetModel(space) == kCGColorSpaceModelIndexed && CGImageGetBitsPerPixel(it->image) == 8 &&
        write_indexed(out, it))
        return true;
    Raw r;
    if (!raw_from_image(it->image, &r, true, false)) return false;
    bool srgb = false;
    CFDataRef icc = icc_of(it->image, &srgb);
    if (space && CGColorSpaceGetModel(space) == kCGColorSpaceModelCMYK) srgb = true;   /* converted to sRGB */
    Buf exif = { 0 };
    exif_write(&exif, it->props, r.w, r.h, r.channels <= 2);
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, fail, quiet);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    bool ok = false;
    if (info && !setjmp(png_jmpbuf(png))) {
        static const int types[] = { 0, PNG_COLOR_TYPE_GRAY, PNG_COLOR_TYPE_GRAY_ALPHA, PNG_COLOR_TYPE_RGB,
                                     PNG_COLOR_TYPE_RGB_ALPHA };
        png_set_write_fn(png, out, write_mem, flush_mem);
        png_set_IHDR(png, info, (png_uint_32)r.w, (png_uint_32)r.h, r.depth, types[r.channels], PNG_INTERLACE_NONE,
                     PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
        if (srgb) png_set_sRGB_gAMA_and_cHRM(png, info, 0);
        else if (icc)
            png_set_iCCP(png, info, "ICC Profile", 0, CFDataGetBytePtr(icc), (png_uint_32)CFDataGetLength(icc));
        double dx = 0, dy = 0;
        if (dict_get_double(it->props, kCGImagePropertyDPIWidth, &dx) &&
            dict_get_double(it->props, kCGImagePropertyDPIHeight, &dy))
            png_set_pHYs(png, info, (png_uint_32)(dx / 0.0254 + 0.5), (png_uint_32)(dy / 0.0254 + 0.5),
                         PNG_RESOLUTION_METER);
        if (exif.len) png_set_eXIf_1(png, info, (png_uint_32)exif.len, exif.p);
        if (it->xmp) {
            Buf text = { 0 };
            buf_add(&text, CFDataGetBytePtr(it->xmp), (size_t)CFDataGetLength(it->xmp));
            buf_add(&text, "", 1);
            png_text t = { .compression = PNG_ITXT_COMPRESSION_NONE, .key = (png_charp)"XML:com.adobe.xmp", .text = (png_charp)text.p };
            if (!text.failed) png_set_text(png, info, &t, 1);   /* libpng copies it */
            free(text.p);
        }
        png_write_info(png, info);
        if (r.depth == 16) png_set_swap(png);
        size_t row = r.w * (size_t)r.channels * (size_t)r.depth / 8;
        for (size_t y = 0; y < r.h; y++) png_write_row(png, r.data + y * row);
        png_write_end(png, info);
        ok = !out->failed;
    }
    png_destroy_write_struct(&png, &info);
    free(exif.p);
    if (icc) CFRelease(icc);
    free(r.data);
    return ok;
}
