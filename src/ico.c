/* Windows icons (ico): PNG entries and bitmap entries with their masks, in the order and with the answers of macOS
 * 26.7.2 (largest first; the mask counts for palette pictures, not for 24 bits).  BSD-2-Clause. */
#include "internal.h"

typedef struct { const uint8_t *data; size_t len; uint32_t side, bits; } Entry;
typedef struct { size_t n; Entry e[]; } Icons;

typedef struct { long w, h; uint32_t header, bits, colours; const uint8_t *pal, *pixels, *mask; size_t row, maskrow; } Dib;

static bool sniff(const uint8_t *p, size_t n) {
    if (n < 6 + 16 || p[0] || p[1] || p[2] != 1 || p[3]) return false;
    size_t count = le16(p + 4);
    return count && count <= 256 && n >= 6 + 16 * count && !p[9];
}

static bool is_png(const Entry *e) { return e->len >= 24 && !memcmp(e->data, "\x89PNG", 4); }

/* a bitmap entry: a BMP without the file header, twice as high as the picture because the mask follows the pixels */
static bool dib_of(const Entry *e, Dib *b) {
    const uint8_t *p = e->data;
    if (e->len < 40) return false;
    b->header = le32(p);
    b->w = (int32_t)le32(p + 4);
    b->h = (int32_t)le32(p + 8) / 2;
    b->bits = le16(p + 14);
    if (b->header < 40 || b->header > e->len || le32(p + 16) || b->w <= 0 || b->h <= 0 || b->w > 1024 || b->h > 1024) return false;
    if (b->bits != 1 && b->bits != 4 && b->bits != 8 && b->bits != 24 && b->bits != 32) return false;
    b->colours = b->bits <= 8 ? le32(p + 32) : 0;
    if (b->bits <= 8 && (!b->colours || b->colours > 1u << b->bits)) b->colours = 1u << b->bits;
    b->row = (((size_t)b->w * b->bits + 31) / 32) * 4;
    b->maskrow = (((size_t)b->w + 31) / 32) * 4;
    size_t at = b->header + 4 * (size_t)b->colours;
    if (at > e->len || b->row * (size_t)b->h > e->len - at) return false;
    b->pal = p + b->header;
    b->pixels = p + at;
    at += b->row * (size_t)b->h;
    b->mask = b->maskrow * (size_t)b->h <= e->len - at ? p + at : NULL;
    return true;
}

static bool parse(Doc *d) {
    size_t count = le16(d->data + 4);
    Icons *ic = calloc(1, sizeof *ic + count * sizeof(Entry));
    if (!ic) return false;
    d->priv = ic;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *t = d->data + 6 + 16 * i;
        uint32_t len = le32(t + 8), off = le32(t + 12);
        if (off > d->len || len > d->len - off) return false;
        Entry e = { d->data + off, len, t[0] ? t[0] : 256, le16(t + 6) };
        if (is_png(&e)) {
            e.side = be32(e.data + 16);
        } else {
            Dib b;
            if (!dib_of(&e, &b)) return false;
            e.side = (uint32_t)b.w;
            e.bits = b.bits;
        }
        /* largest first, for one size the deepest first */
        size_t k = ic->n;
        while (k && (ic->e[k - 1].side < e.side || (ic->e[k - 1].side == e.side && ic->e[k - 1].bits < e.bits))) {
            ic->e[k] = ic->e[k - 1];
            k--;
        }
        ic->e[k] = e;
        ic->n++;
    }
    if (!ic->n || !doc_frames(d, ic->n)) return false;
    for (size_t i = 0; i < ic->n; i++) {
        const Entry *e = &ic->e[i];
        CFMutableDictionaryRef p = d->props[i];
        if (is_png(e)) {
            png_props(e->data, e->len, p);
            props_basic(p, kCGImagePropertyColorModelRGB, 8, e->side, be32(e->data + 20), true);
            continue;
        }
        Dib b;
        dib_of(e, &b);
        props_basic(p, kCGImagePropertyColorModelRGB, 8, b.w, b.h, b.bits != 24);
        if (b.bits <= 8) {
            dict_bool(p, kCGImagePropertyIsIndexed, true);
            CFDictionarySetValue(p, kCGImagePropertyProfileName, CFSTR("sRGB IEC61966-2.1"));
        }
    }
    return true;
}

static CGImageRef image(Doc *d, size_t index) {
    Icons *ic = d->priv;
    if (!ic || index >= ic->n) return NULL;
    const Entry *e = &ic->e[index];
    if (is_png(e)) return png_decode(e->data, e->len);
    Dib b;
    Pix px;
    if (!dib_of(e, &b) || !pix_alloc(&px, (size_t)b.w, (size_t)b.h, 8, 32,
                                     b.bits == 24 ? kCGImageAlphaNoneSkipLast : kCGImageAlphaLast))
        return NULL;
    for (long y = 0; y < b.h; y++) {
        const uint8_t *in = b.pixels + b.row * (size_t)(b.h - 1 - y);
        const uint8_t *mask = b.mask ? b.mask + b.maskrow * (size_t)(b.h - 1 - y) : NULL;
        uint8_t *o = px.data + px.bpr * (size_t)y;
        for (long x = 0; x < b.w; x++, o += 4) {
            const uint8_t *s;
            if (b.bits <= 8) {
                size_t bit = (size_t)x * b.bits;
                unsigned v = in[bit / 8] >> (8 - b.bits - bit % 8) & ((1u << b.bits) - 1);
                s = b.pal + 4 * (v < b.colours ? v : 0);
                if (mask && mask[x / 8] & 0x80 >> x % 8) continue;   /* left clear */
            } else {
                s = in + (size_t)x * (b.bits / 8);
            }
            o[0] = s[2];
            o[1] = s[1];
            o[2] = s[0];
            o[3] = b.bits == 32 ? s[3] : 255;
        }
    }
    px.cs = cs_srgb();
    return pix_image(&px);
}

static void close_ico(Doc *d) {
    free(d->priv);
    d->priv = NULL;
}

const Format fmt_ico = { "com.microsoft.ico", sniff, parse, image, close_ico };
