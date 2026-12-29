/* HEIC: our own reader of the HEIF container (ISO/IEC 23008-12), pictures decoded by libde265 (upstream/libde265, a
 * library of its own in Resources).  BSD-2-Clause.
 *
 * Read: still pictures (one or several), grids of tiles, an alpha picture, irot/imir as the Orientation property (the
 * pixels are not turned, as macOS does), ICC or nclx colour, Exif.  Not read: depth and gain maps, thumbnails,
 * sequences, AVIF. */
#include "internal.h"
#include <dispatch/dispatch.h>
#include <libde265/de265.h>

#define FOUR(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define MAX_ITEMS 4096
#define MAX_PROPS 1024

typedef struct { const uint8_t *p; size_t n; uint32_t type; } Box;

typedef struct {
    uint32_t id, type;
    bool hidden, xmp;
    /* where its bytes are: extents inside the file, or inside the idat box */
    int method;
    size_t nextents;
    const uint8_t *extents;   /* the iloc entry's extent list */
    uint8_t offset_size, length_size, index_size;
    uint64_t base;
    uint16_t props[32];
    int nprops;
} HItem;

typedef struct { uint32_t type, from, to; } Ref;

typedef struct {
    HItem *items;
    size_t nitems;
    Box *props;
    size_t nprops;
    Ref *refs;
    size_t nrefs, caprefs;
    uint32_t primary;
    Box idat;
    uint32_t *images;   /* indices into items: what CGImageSource counts */
    size_t nimages;
} Heif;

static uint64_t be_n(const uint8_t *p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | p[i];
    return v;
}

/* the next box of [*at, end); false at the end or when the size does not fit */
static bool next_box(const uint8_t **at, const uint8_t *end, Box *b) {
    const uint8_t *p = *at;
    if (end - p < 8) return false;
    uint64_t size = be32(p), header = 8;
    b->type = be32(p + 4);
    if (size == 1) {
        if (end - p < 16) return false;
        size = be_n(p + 8, 8);
        header = 16;
    } else if (size == 0) {
        size = (uint64_t)(end - p);
    }
    if (size < header || size > (uint64_t)(end - p)) return false;
    b->p = p + header;
    b->n = (size_t)(size - header);
    *at = p + size;
    return true;
}

static bool find_box(const uint8_t *p, size_t n, uint32_t type, Box *out) {
    const uint8_t *end = p + n;
    while (next_box(&p, end, out))
        if (out->type == type) return true;
    return false;
}

static bool sniff(const uint8_t *p, size_t n) {
    if (n < 16 || memcmp(p + 4, "ftyp", 4)) return false;
    size_t size = be32(p);
    if (size < 16 || size > n) size = n < 64 ? n : 64;
    for (size_t at = 8; at + 4 <= size; at += 4) {
        if (at == 12) continue;   /* the minor version */
        uint32_t brand = be32(p + at);
        if (brand == FOUR('h', 'e', 'i', 'c') || brand == FOUR('h', 'e', 'i', 'x')) return true;
    }
    return false;
}

static HItem *item_of(const Heif *h, uint32_t id) {
    for (size_t i = 0; i < h->nitems; i++)
        if (h->items[i].id == id) return &h->items[i];
    return NULL;
}

static const Box *prop_of(const Heif *h, const HItem *it, uint32_t type) {
    for (int i = 0; i < it->nprops; i++)
        if (it->props[i] < h->nprops && h->props[it->props[i]].type == type) return &h->props[it->props[i]];
    return NULL;
}

static bool read_iinf(Heif *h, Box iinf) {
    if (iinf.n < 6) return false;
    size_t head = iinf.p[0] ? 8 : 6;
    const uint8_t *at = iinf.p + head, *end = iinf.p + iinf.n;
    if (at > end) return false;
    h->items = calloc(MAX_ITEMS, sizeof *h->items);
    if (!h->items) return false;
    Box e;
    while (h->nitems < MAX_ITEMS && next_box(&at, end, &e)) {
        if (e.type != FOUR('i', 'n', 'f', 'e') || e.n < 12 || e.p[0] < 2) continue;
        int idlen = e.p[0] == 2 ? 2 : 4;
        if (e.n < (size_t)(4 + idlen + 2 + 4)) continue;
        HItem *it = &h->items[h->nitems++];
        it->id = (uint32_t)be_n(e.p + 4, idlen);
        it->type = be32(e.p + 4 + idlen + 2);
        it->hidden = e.p[3] & 1;
        if (it->type == FOUR('m', 'i', 'm', 'e')) {
            const uint8_t *s = e.p + 4 + idlen + 6, *stop = e.p + e.n;
            const uint8_t *nul = memchr(s, 0, (size_t)(stop - s));   /* the name, then the content type */
            static const char xmp[] = "application/rdf+xml";
            it->xmp = nul && (size_t)(stop - nul - 1) >= sizeof xmp - 1 && !memcmp(nul + 1, xmp, sizeof xmp - 1);
        }
    }
    return h->nitems > 0;
}

static bool read_iloc(Heif *h, Box b) {
    if (b.n < 8) return false;
    int version = b.p[0];
    int offset_size = b.p[4] >> 4, length_size = b.p[4] & 15, base_size = b.p[5] >> 4, index_size = version ? b.p[5] & 15 : 0;
    const uint8_t *at = b.p + 6, *end = b.p + b.n;
    int idlen = version < 2 ? 2 : 4;
    if (end - at < idlen) return false;
    uint32_t count = (uint32_t)be_n(at, idlen);
    at += idlen;
    for (uint32_t i = 0; i < count; i++) {
        size_t fixed = (size_t)idlen + (version ? 2 : 0) + 2 + (size_t)base_size + 2;
        if ((size_t)(end - at) < fixed) return false;
        uint32_t id = (uint32_t)be_n(at, idlen);
        at += idlen;
        int method = 0;
        if (version) {
            method = at[1] & 15;
            at += 2;
        }
        at += 2;   /* data reference index */
        uint64_t base = be_n(at, base_size);
        at += base_size;
        size_t extents = be16(at);
        at += 2;
        size_t each = (size_t)(index_size + offset_size + length_size);
        if (each && extents > (size_t)(end - at) / each) return false;
        HItem *it = item_of(h, id);
        if (it) {
            it->method = method;
            it->base = base;
            it->nextents = extents;
            it->extents = at;
            it->offset_size = (uint8_t)offset_size;
            it->length_size = (uint8_t)length_size;
            it->index_size = (uint8_t)index_size;
        }
        at += extents * each;
    }
    return true;
}

/* the bytes of an item, its extents joined (malloc); NULL when they are not all in the file */
static uint8_t *item_data(const Doc *d, const Heif *h, const HItem *it, size_t *len) {
    const uint8_t *base = it->method == 1 ? h->idat.p : d->data;
    size_t size = it->method == 1 ? h->idat.n : d->len;
    if (!base || it->method > 1 || !it->nextents) return NULL;
    Buf out = { 0 };
    const uint8_t *at = it->extents;
    for (size_t i = 0; i < it->nextents; i++) {
        at += it->index_size;
        uint64_t off = be_n(at, it->offset_size);
        at += it->offset_size;
        uint64_t n = be_n(at, it->length_size);
        at += it->length_size;
        off += it->base;
        if (off > size || n > size - off || out.len > d->len) {
            free(out.p);
            return NULL;
        }
        buf_add(&out, base + off, (size_t)(n ? n : size - off));
    }
    if (out.failed || !out.len) {
        free(out.p);
        return NULL;
    }
    *len = out.len;
    return out.p;
}

static void add_ref(Heif *h, uint32_t type, uint32_t from, uint32_t to) {
    if (h->nrefs == h->caprefs) {
        size_t cap = h->caprefs ? h->caprefs * 2 : 64;
        Ref *r = cap <= 65536 ? realloc(h->refs, cap * sizeof *r) : NULL;
        if (!r) return;
        h->refs = r;
        h->caprefs = cap;
    }
    h->refs[h->nrefs++] = (Ref){ type, from, to };
}

static void read_iref(Heif *h, Box b) {
    if (b.n < 4) return;
    int idlen = b.p[0] ? 4 : 2;
    const uint8_t *at = b.p + 4, *end = b.p + b.n;
    Box e;
    while (next_box(&at, end, &e)) {
        if (e.n < (size_t)idlen + 2) continue;
        uint32_t from = (uint32_t)be_n(e.p, idlen);
        size_t count = be16(e.p + idlen);
        if (count > (e.n - (size_t)idlen - 2) / (size_t)idlen) continue;
        for (size_t i = 0; i < count; i++) add_ref(h, e.type, from, (uint32_t)be_n(e.p + idlen + 2 + i * (size_t)idlen, idlen));
    }
}

static bool read_iprp(Heif *h, Box iprp) {
    Box ipco, e;
    if (!find_box(iprp.p, iprp.n, FOUR('i', 'p', 'c', 'o'), &ipco)) return false;
    h->props = calloc(MAX_PROPS, sizeof *h->props);
    if (!h->props) return false;
    const uint8_t *at = ipco.p, *end = ipco.p + ipco.n;
    while (h->nprops < MAX_PROPS && next_box(&at, end, &e)) h->props[h->nprops++] = e;
    at = iprp.p;
    end = iprp.p + iprp.n;
    while (next_box(&at, end, &e)) {
        if (e.type != FOUR('i', 'p', 'm', 'a') || e.n < 8) continue;
        int version = e.p[0], wide = e.p[3] & 1, idlen = version ? 4 : 2;
        uint32_t count = be32(e.p + 4);
        const uint8_t *p = e.p + 8, *stop = e.p + e.n;
        for (uint32_t i = 0; i < count && stop - p >= idlen + 1; i++) {
            HItem *it = item_of(h, (uint32_t)be_n(p, idlen));
            p += idlen;
            int n = *p++;
            for (int k = 0; k < n && stop - p >= 1 + wide; k++) {
                int index = wide ? be16(p) & 0x7fff : p[0] & 0x7f;
                p += 1 + wide;
                if (it && index && it->nprops < 32) it->props[it->nprops++] = (uint16_t)(index - 1);
            }
        }
    }
    return true;
}

static void heif_free(Heif *h) {
    if (!h) return;
    free(h->items);
    free(h->props);
    free(h->refs);
    free(h->images);
    free(h);
}

/* ---- what one picture is */
typedef struct {
    size_t w, h, tile_w, tile_h;
    size_t full_w, full_h, left, top;   /* the coded picture and where clap's part of it starts */
    int orientation;
    bool gray;
    const HItem *alpha;
} Info;

static bool size_of(const Heif *h, const HItem *it, size_t *w, size_t *hh) {
    const Box *ispe = prop_of(h, it, FOUR('i', 's', 'p', 'e'));
    if (!ispe || ispe->n < 12) return false;
    *w = be32(ispe->p + 4);
    *hh = be32(ispe->p + 8);
    return *w && *hh && *w <= IIO_MAX_PIXELS / *hh;
}

/* irot turns by quarters anticlockwise, then imir mirrors (axis 1: left to right) */
static int orientation_of(const Heif *h, const HItem *it) {
    static const int plain[4] = { 1, 8, 3, 6 }, axis0[4] = { 4, 5, 2, 7 }, axis1[4] = { 2, 7, 4, 5 };
    const Box *r = prop_of(h, it, FOUR('i', 'r', 'o', 't')), *m = prop_of(h, it, FOUR('i', 'm', 'i', 'r'));
    int a = r && r->n ? r->p[0] & 3 : 0;
    if (!m || !m->n) return plain[a];
    return m->p[0] & 1 ? axis1[a] : axis0[a];
}

/* the first coded picture of an image item: itself, or the first tile of a grid */
static const HItem *coded_of(const Heif *h, const HItem *it) {
    if (it->type != FOUR('g', 'r', 'i', 'd')) return it;
    for (size_t i = 0; i < h->nrefs; i++)
        if (h->refs[i].type == FOUR('d', 'i', 'm', 'g') && h->refs[i].from == it->id) return item_of(h, h->refs[i].to);
    return NULL;
}

/* a gray picture is coded as such, or coded with colour and given a gray profile (macOS does the second) */
static bool gray_of(const Heif *h, const HItem *it, const Box *hvcc) {
    if (!(hvcc->p[16] & 3)) return true;
    const Box *c = prop_of(h, it, FOUR('c', 'o', 'l', 'r'));
    /* "prof", then the ICC header: the data colour space is at byte 16 */
    return c && c->n >= 24 && (be32(c->p) == FOUR('p', 'r', 'o', 'f') || be32(c->p) == FOUR('r', 'I', 'C', 'C')) &&
           be32(c->p + 20) == FOUR('G', 'R', 'A', 'Y');
}

/* clap: the part of the coded picture that is shown, as fractions around the centre */
static void clean_aperture(const Heif *h, const HItem *it, Info *in) {
    const Box *c = prop_of(h, it, FOUR('c', 'l', 'a', 'p'));
    in->full_w = in->w;
    in->full_h = in->h;
    if (!c || c->n < 32) return;
    double v[4];
    for (int i = 0; i < 4; i++) {
        uint32_t num = be32(c->p + 8 * i), den = be32(c->p + 8 * i + 4);
        if (!den) return;
        v[i] = i < 2 ? (double)num / den : (double)(int32_t)num / den;
    }
    double left = (in->w - v[0]) / 2 + v[2], top = (in->h - v[1]) / 2 + v[3];
    if (v[0] < 1 || v[1] < 1 || left < -0.5 || top < -0.5 || left + v[0] > in->w + 0.5 || top + v[1] > in->h + 0.5) return;
    in->left = (size_t)(left + 0.5);
    in->top = (size_t)(top + 0.5);
    in->w = (size_t)v[0];
    in->h = (size_t)v[1];
}

static bool info_of(const Heif *h, const HItem *it, Info *in) {
    memset(in, 0, sizeof *in);
    if (!size_of(h, it, &in->w, &in->h)) return false;
    const HItem *coded = coded_of(h, it);
    if (!coded || coded->type != FOUR('h', 'v', 'c', '1')) return false;
    if (!size_of(h, coded, &in->tile_w, &in->tile_h)) return false;
    const Box *hvcc = prop_of(h, coded, FOUR('h', 'v', 'c', 'C'));
    if (!hvcc || hvcc->n < 23) return false;
    clean_aperture(h, it, in);
    if (coded == it) {
        in->tile_w = in->w;
        in->tile_h = in->h;
    }
    in->gray = gray_of(h, coded, hvcc);
    in->orientation = orientation_of(h, it);
    for (size_t i = 0; i < h->nrefs; i++) {
        if (h->refs[i].type != FOUR('a', 'u', 'x', 'l') || h->refs[i].to != it->id) continue;
        const HItem *aux = item_of(h, h->refs[i].from);
        const Box *c = aux ? prop_of(h, aux, FOUR('a', 'u', 'x', 'C')) : NULL;
        /* urn:mpeg:hevc:2015:auxid:1 and urn:mpeg:mpegB:cicp:systems:auxiliary:alpha */
        if (c && c->n > 4 && (memmem(c->p + 4, c->n - 4, "auxid:1", 7) || memmem(c->p + 4, c->n - 4, "auxiliary:alpha", 15)))
            in->alpha = aux;
    }
    return true;
}

/* the colour of a picture: its space, the names macOS gives it, and how YCbCr becomes RGB (-1: ask the stream) */
typedef struct { CGColorSpaceRef cs; CFStringRef profile, named; int matrix, full; } Colour;

static Colour colour_of(const Heif *h, const HItem *it, bool gray) {
    Colour c = { NULL, NULL, NULL, -1, -1 };
    const HItem *coded = coded_of(h, it);
    const HItem *holders[2] = { it, coded };
    int primaries = 2;
    for (int k = 0; k < 2; k++) {
        for (int i = 0; holders[k] && i < holders[k]->nprops; i++) {
            if (holders[k]->props[i] >= h->nprops) continue;
            const Box *b = &h->props[holders[k]->props[i]];
            if (b->type != FOUR('c', 'o', 'l', 'r') || b->n < 4) continue;
            uint32_t kind = be32(b->p);
            if (kind == FOUR('n', 'c', 'l', 'x') && b->n >= 11 && c.matrix < 0) {
                primaries = be16(b->p + 4);
                c.matrix = be16(b->p + 8);
                c.full = b->p[10] >> 7;
            } else if ((kind == FOUR('p', 'r', 'o', 'f') || kind == FOUR('r', 'I', 'C', 'C')) && !c.cs) {
                c.cs = cs_from_icc(b->p + 4, b->n - 4, gray ? 1 : 3, &c.profile);
            }
        }
    }
    if (c.cs) {
        if (c.profile && CFEqual(c.profile, CFSTR("Display P3"))) c.named = kCGColorSpaceDisplayP3;
        if (c.profile && CFEqual(c.profile, CFSTR("sRGB IEC61966-2.1"))) c.named = kCGColorSpaceSRGB;
        if (gray) c.named = kCGColorSpaceGenericGrayGamma2_2;
        return c;
    }
    if (gray) {
        c.cs = cs_gray();
        c.profile = CFRetain(CFSTR("Generic Gray Gamma 2.2 Profile"));
        c.named = kCGColorSpaceGenericGrayGamma2_2;
    } else if (primaries == 12) {
        c.cs = CGColorSpaceCreateWithName(kCGColorSpaceDisplayP3);
        c.profile = CFRetain(CFSTR("Display P3"));
        c.named = kCGColorSpaceDisplayP3;
    } else {
        c.cs = cs_srgb();
        c.profile = CFRetain(CFSTR("sRGB IEC61966-2.1"));
        c.named = kCGColorSpaceSRGB;
    }
    return c;
}

/* ---- the list of pictures and their properties */
static bool is_image(const Heif *h, const HItem *it) {
    if (it->hidden || (it->type != FOUR('h', 'v', 'c', '1') && it->type != FOUR('g', 'r', 'i', 'd'))) return false;
    for (size_t i = 0; i < h->nrefs; i++) {
        const Ref *r = &h->refs[i];
        if (r->from == it->id && (r->type == FOUR('a', 'u', 'x', 'l') || r->type == FOUR('t', 'h', 'm', 'b'))) return false;
        if (r->to == it->id && r->type == FOUR('d', 'i', 'm', 'g')) return false;
    }
    return true;
}

static void add_exif(const Doc *d, const Heif *h, const HItem *image, CFMutableDictionaryRef props) {
    for (size_t i = 0; i < h->nrefs; i++) {
        if (h->refs[i].type != FOUR('c', 'd', 's', 'c') || h->refs[i].to != image->id) continue;
        const HItem *e = item_of(h, h->refs[i].from);
        if (!e || e->type != FOUR('E', 'x', 'i', 'f')) continue;
        size_t n = 0;
        uint8_t *p = item_data(d, h, e, &n);
        /* 4 bytes: where the TIFF header is after them */
        if (p && n > 4 && be32(p) < n - 4) exif_read(p + 4 + be32(p), n - 4 - be32(p), props);
        free(p);
    }
}

static void put(CFMutableDictionaryRef d, CFStringRef key, CFTypeRef value) {   /* consumes value */
    CFDictionarySetValue(d, key, value);
    CFRelease(value);
}

static bool parse(Doc *d) {
    Box meta, b;
    if (!find_box(d->data, d->len, FOUR('m', 'e', 't', 'a'), &meta) || meta.n < 4) return false;
    const uint8_t *m = meta.p + 4;
    size_t mn = meta.n - 4;
    Heif *h = calloc(1, sizeof *h);
    if (!h) return false;
    d->priv = h;
    if (!find_box(m, mn, FOUR('i', 'i', 'n', 'f'), &b) || !read_iinf(h, b)) return false;
    if (!find_box(m, mn, FOUR('i', 'l', 'o', 'c'), &b) || !read_iloc(h, b)) return false;
    if (!find_box(m, mn, FOUR('i', 'p', 'r', 'p'), &b) || !read_iprp(h, b)) return false;
    if (find_box(m, mn, FOUR('i', 'r', 'e', 'f'), &b)) read_iref(h, b);
    if (find_box(m, mn, FOUR('i', 'd', 'a', 't'), &b)) h->idat = b;
    if (find_box(m, mn, FOUR('p', 'i', 't', 'm'), &b) && b.n >= 6) h->primary = (uint32_t)be_n(b.p + 4, b.p[0] && b.n >= 8 ? 4 : 2);

    h->images = calloc(h->nitems, sizeof *h->images);
    if (!h->images) return false;
    Info in;
    for (size_t i = 0; i < h->nitems; i++)
        if (is_image(h, &h->items[i]) && info_of(h, &h->items[i], &in)) h->images[h->nimages++] = (uint32_t)i;
    if (!h->nimages || !doc_frames(d, h->nimages)) return false;

    CFMutableDictionaryRef contents = dict_sub(d->container, kCGImagePropertyFileContentsDictionary);
    dict_int(contents, kCGImagePropertyImageCount, (long)h->nimages);
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    dict_bool(d->container, CFSTR("CanAnimate"), false);

    for (size_t i = 0; i < h->nimages; i++) {
        const HItem *it = &h->items[h->images[i]];
        info_of(h, it, &in);
        /* a file cut short is refused whole */
        size_t len = 0;
        uint8_t *data = item_data(d, h, it->type == FOUR('g', 'r', 'i', 'd') ? coded_of(h, it) : it, &len);
        if (!data) return false;
        free(data);
        Colour c = colour_of(h, it, in.gray);
        CFMutableDictionaryRef p = d->props[i];
        add_exif(d, h, it, p);
        props_basic(p, in.gray ? kCGImagePropertyColorModelGray : kCGImagePropertyColorModelRGB, 8, (long)in.w, (long)in.h,
                    in.alpha != NULL);
        if (c.profile) CFDictionarySetValue(p, kCGImagePropertyProfileName, c.profile);
        dict_int(p, kCGImagePropertyOrientation, in.orientation);
        dict_float(p, CFSTR("Headroom"), 1);
        if (it->id == h->primary) dict_bool(p, CFSTR("PrimaryImage"), true);
        CFMutableDictionaryRef tiff = dict_sub(p, kCGImagePropertyTIFFDictionary);
        dict_int(tiff, kCGImagePropertyTIFFOrientation, in.orientation);
        dict_int(tiff, kCGImagePropertyTIFFTileWidth, (long)in.tile_w);
        dict_int(tiff, kCGImagePropertyTIFFTileLength, (long)in.tile_h);

        CFMutableDictionaryRef e = dict_new();
        const HItem *coded = coded_of(h, it);
        const Box *hvcc = prop_of(h, coded, FOUR('h', 'v', 'c', 'C'));
        static const char *const sampling[4] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
        if (!in.gray) put(e, CFSTR("ChromaSubsampling"), CFStringCreateWithCString(NULL, sampling[hvcc->p[16] & 3], kCFStringEncodingUTF8));
        else CFDictionarySetValue(e, CFSTR("ChromaSubsampling"), CFSTR("4:2:0"));
        dict_int(e, kCGImagePropertyWidth, (long)in.w);
        dict_int(e, kCGImagePropertyHeight, (long)in.h);
        dict_int(e, kCGImagePropertyImageIndex, (long)i);
        dict_int(e, kCGImagePropertyOrientation, in.orientation);
        if (c.named) CFDictionarySetValue(e, CFSTR("NamedColorSpace"), c.named);
        if (in.alpha) {
            Info ain;
            if (info_of(h, in.alpha, &ain)) {
                CFMutableDictionaryRef x = dict_new();
                dict_int(x, kCGImagePropertyWidth, (long)ain.w);
                dict_int(x, kCGImagePropertyHeight, (long)ain.h);
                dict_int(x, kCGImagePropertyOrientation, in.orientation);
                dict_int(x, CFSTR("PixelFormat"), FOUR('L', '0', '0', '8'));
                CFMutableArrayRef aux = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
                CFArrayAppendValue(aux, x);
                CFRelease(x);
                put(e, CFSTR("AuxiliaryData"), aux);
            }
        }
        put(e, CFSTR("ThumbnailImages"), CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks));
        CFArrayAppendValue(list, e);
        CFRelease(e);
        if (h->nimages > 1 && it->id == h->primary) dict_int(d->container, CFSTR("PrimaryImage"), (long)i);
        CGColorSpaceRelease(c.cs);
        if (c.profile) CFRelease(c.profile);
    }
    put(contents, kCGImagePropertyImages, list);
    return true;
}

/* ---- decoding */
typedef struct { uint8_t *p[3]; size_t w, h, cw, ch, tile_w, tile_h; int matrix, full; bool gray, cropped; } Planes;

/* one coded item decoded into its place of the planes of the whole picture */
static bool decode_tile(const Doc *d, const Heif *h, const HItem *it, Planes *to, size_t x, size_t y, int threads) {
    const Box *hvcc = prop_of(h, it, FOUR('h', 'v', 'c', 'C'));
    size_t n = 0;
    uint8_t *data = hvcc && hvcc->n >= 23 ? item_data(d, h, it, &n) : NULL;
    if (!data) return false;
    de265_decoder_context *ctx = de265_new_decoder();
    bool ok = false;
    if (ctx) {
        if (threads > 1) de265_start_worker_threads(ctx, threads);
        /* the parameter sets of hvcC */
        const uint8_t *p = hvcc->p + 23, *end = hvcc->p + hvcc->n;
        for (int a = 0; a < hvcc->p[22] && end - p >= 3; a++) {
            int count = be16(p + 1);
            p += 3;
            for (int k = 0; k < count && end - p >= 2; k++) {
                size_t len = be16(p);
                p += 2;
                if (len > (size_t)(end - p)) break;
                de265_push_NAL(ctx, p, (int)len, 0, NULL);
                p += len;
            }
        }
        size_t prefix = (size_t)(hvcc->p[21] & 3) + 1;
        for (size_t at = 0; at + prefix <= n; ) {
            uint64_t len = be_n(data + at, (int)prefix);
            at += prefix;
            if (len > n - at || len > INT32_MAX) break;
            de265_push_NAL(ctx, data + at, (int)len, 0, NULL);
            at += (size_t)len;
        }
        de265_flush_data(ctx);
        const struct de265_image *img = NULL;
        for (int more = 1; more && !img; ) {
            de265_error err = de265_decode(ctx, &more);
            img = de265_get_next_picture(ctx);
            if (err != DE265_OK) break;
        }
        if (img) {
            enum de265_chroma chroma = de265_get_chroma_format(img);
            size_t sx = chroma == de265_chroma_420 || chroma == de265_chroma_422 ? 2 : 1, sy = chroma == de265_chroma_420 ? 2 : 1;
            if (!x && !y && to->matrix < 0) to->matrix = de265_get_image_matrix_coefficients(img);
            if (!x && !y && to->full < 0) to->full = de265_get_image_full_range_flag(img);
            ok = true;
            for (int k = 0; k < (to->gray ? 1 : 3); k++) {
                int stride = 0;
                const uint8_t *src = chroma == de265_chroma_mono && k ? NULL : de265_get_image_plane(img, k, &stride);
                if (!src) {
                    ok = false;
                    break;
                }
                int bits = de265_get_bits_per_pixel(img, k);
                size_t w = (size_t)de265_get_image_width(img, k), hh = (size_t)de265_get_image_height(img, k);
                size_t dx = k ? x / sx : x, dy = k ? y / sy : y;
                size_t pw = k ? to->cw : to->w, ph = k ? to->ch : to->h;
                for (size_t row = 0; row < hh && dy + row < ph; row++) {
                    const uint8_t *in = src + row * (size_t)stride;
                    uint8_t *out = to->p[k] + (dy + row) * pw + dx;
                    size_t count = dx < pw ? (w < pw - dx ? w : pw - dx) : 0;
                    if (bits <= 8) {
                        memcpy(out, in, count);
                    } else {   /* 10 and 12 bits become 8 */
                        const uint16_t *wide = (const uint16_t *)(const void *)in;
                        for (size_t i = 0; i < count; i++) {
                            unsigned v = (wide[i] + (1u << (bits - 9))) >> (bits - 8);
                            out[i] = (uint8_t)(v > 255 ? 255 : v);
                        }
                    }
                }
            }
        }
        de265_free_decoder(ctx);
    }
    free(data);
    return ok;
}

/* an image item (one coded picture or a grid) as planes; the caller frees p[] */
static bool decode_item(const Doc *d, const Heif *h, const HItem *it, const Info *in, Planes *to) {
    const HItem *coded = coded_of(h, it);
    const Box *hvcc = coded ? prop_of(h, coded, FOUR('h', 'v', 'c', 'C')) : NULL;
    if (!hvcc || hvcc->n < 23) return false;
    int chroma = hvcc->p[16] & 3;
    to->gray = chroma == 0;
    to->w = in->full_w;
    to->h = in->full_h;
    to->cw = chroma == 1 || chroma == 2 ? (to->w + 1) / 2 : to->w;
    to->ch = chroma == 1 ? (to->h + 1) / 2 : to->h;
    to->cropped = in->w != in->full_w || in->h != in->full_h;
    to->tile_w = to->w;
    to->tile_h = to->h;
    if (it->type == FOUR('g', 'r', 'i', 'd') && !size_of(h, coded, &to->tile_w, &to->tile_h)) return false;
    for (int k = 0; k < (to->gray ? 1 : 3); k++) {
        to->p[k] = calloc(k ? to->cw : to->w, k ? to->ch : to->h);
        if (!to->p[k]) return false;
    }
    if (it->type != FOUR('g', 'r', 'i', 'd')) return decode_tile(d, h, it, to, 0, 0, 4);

    size_t n = 0;
    uint8_t *g = item_data(d, h, it, &n);
    bool ok = g && n >= 8;
    size_t rows = ok ? (size_t)g[2] + 1 : 0, cols = ok ? (size_t)g[3] + 1 : 0;
    free(g);
    uint32_t *tiles = ok ? calloc(rows * cols, sizeof *tiles) : NULL;
    size_t count = 0;
    for (size_t i = 0; tiles && i < h->nrefs && count < rows * cols; i++)
        if (h->refs[i].type == FOUR('d', 'i', 'm', 'g') && h->refs[i].from == it->id) tiles[count++] = h->refs[i].to;
    ok = tiles && count == rows * cols;
    size_t tw = 0, th = 0;
    if (ok) ok = size_of(h, coded, &tw, &th);
    if (ok) {
        /* the first tile settles matrix and range, the others are decoded side by side */
        HItem *first = item_of(h, tiles[0]);
        ok = first && decode_tile(d, h, first, to, 0, 0, 1);
    }
    if (ok && count > 1) {
        __block bool all = true;
        dispatch_apply(count - 1, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t i) {
            HItem *t = item_of(h, tiles[i + 1]);
            if (!t || !decode_tile(d, h, t, to, (i + 1) % cols * tw, (i + 1) / cols * th, 1)) all = false;
        });
        ok = all;
    }
    free(tiles);
    return ok;
}

static inline uint8_t level(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* The chroma of luma position (x, y), as macOS 26.7.2 does it (measured over pictures of many sizes): up to
 * 40000 pixels the sample is repeated; above, the chroma is sited on the even column and row, the odd ones are the mean
 * of the two samples around them, never across the edge of a grid tile.  A picture that clap cuts (an odd width or
 * height) repeats whatever its size. */
static inline int chroma_at(const Planes *p, int k, size_t x, size_t y) {
    bool halved_x = p->cw < p->w, halved_y = p->ch < p->h;
    size_t cx = halved_x ? x / 2 : x, cy = halved_y ? y / 2 : y, nx = cx, ny = cy;
    if (p->w * p->h > 40000 && !p->cropped) {
        if (halved_x && (x & 1) && cx + 1 < p->cw && (x + 1) % p->tile_w) nx = cx + 1;
        if (halved_y && (y & 1) && cy + 1 < p->ch && (y + 1) % p->tile_h) ny = cy + 1;
    }
    const uint8_t *a = p->p[k] + cy * p->cw, *b = p->p[k] + ny * p->cw;
    return (a[cx] + a[nx] + b[cx] + b[nx] + 2) >> 2;
}

static void to_rgba(const Planes *p, const Info *in, uint8_t *out, size_t bpr) {
    size_t width = in->w, left = in->left, top = in->top;
    /* 16.16 factors of Cr to R, Cb to G, Cr to G, Cb to B */
    int rv = 91881, gu = 22554, gv = 46802, bu = 116130;   /* BT.601, also when the file says nothing */
    if (p->matrix == 1) { rv = 103206; gu = 12276; gv = 30679; bu = 121609; }
    if (p->matrix == 9 || p->matrix == 10) { rv = 96639; gu = 10784; gv = 37444; bu = 123299; }
    int black = p->full ? 0 : 16, ys = p->full ? 65536 : 76309, cs = p->full ? 65536 : 74606;
    dispatch_apply(in->h, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t row) {
        uint8_t *o = out + bpr * row;
        size_t y = row + top;
        for (size_t x = left; x < left + width; x++, o += 4) {
            /* all of it fits 32 bits */
            int luma = (p->p[0][y * p->w + x] - black) * ys;
            int u = (chroma_at(p, 1, x, y) - 128) * cs / 65536, v = (chroma_at(p, 2, x, y) - 128) * cs / 65536;
            o[0] = level((luma + rv * v + 32768) >> 16);
            o[1] = level((luma - gu * u - gv * v + 32768) >> 16);
            o[2] = level((luma + bu * u + 32768) >> 16);
            o[3] = 255;
        }
    });
}

static void planes_free(Planes *p) {
    for (int k = 0; k < 3; k++) free(p->p[k]);
}

static CGImageRef image(Doc *d, size_t index) {
    const Heif *h = d->priv;
    if (!h || index >= h->nimages) return NULL;
    const HItem *it = &h->items[h->images[index]];
    Info in, ain;
    if (!info_of(h, it, &in)) return NULL;
    Colour c = colour_of(h, it, in.gray);
    if (c.profile) CFRelease(c.profile);
    Planes p = { .matrix = c.matrix, .full = c.full }, a = { .matrix = 1, .full = 1 };
    bool ok = decode_item(d, h, it, &in, &p);
    bool alpha = ok && in.alpha && info_of(h, in.alpha, &ain) && ain.w == in.w && ain.h == in.h &&
                 decode_item(d, h, in.alpha, &ain, &a);
    Pix px = { 0 };
    size_t channels = in.gray ? (alpha ? 2 : 1) : 4;
    uint32_t info = alpha ? kCGImageAlphaLast : in.gray ? kCGImageAlphaNone : kCGImageAlphaNoneSkipLast;
    ok = ok && pix_alloc(&px, in.w, in.h, 8, 8 * channels, info);
    if (ok) {
        if (in.gray) {
            for (size_t y = 0; y < in.h; y++)
                for (size_t x = 0; x < in.w; x++) {
                    int v = p.p[0][(y + in.top) * p.w + x + in.left];
                    px.data[y * px.bpr + x * channels] = p.full ? (uint8_t)v : level((v - 16) * 255 / 219);
                }
        } else {
            to_rgba(&p, &in, px.data, px.bpr);
        }
        if (alpha)
            for (size_t y = 0; y < in.h; y++)
                for (size_t x = 0; x < in.w; x++) {
                    int v = a.p[0][(y + ain.top) * a.w + x + ain.left];
                    px.data[y * px.bpr + x * channels + channels - 1] = a.full ? (uint8_t)v : level((v - 16) * 255 / 219);
                }
    }
    planes_free(&p);
    planes_free(&a);
    if (!ok) {
        free(px.data);
        CGColorSpaceRelease(c.cs);
        return NULL;
    }
    px.cs = c.cs;
    return pix_image(&px);
}

static void close_heif(Doc *d) {
    heif_free(d->priv);
    d->priv = NULL;
}

const Format fmt_heic = { "public.heic", sniff, parse, image, close_heif };
