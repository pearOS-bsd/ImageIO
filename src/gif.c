/* GIF through giflib: frames are composed on the canvas as a viewer shows them.  BSD-2-Clause. */
#include "internal.h"
#include <gif_lib.h>

/* giflib's quantize.c; since 5.2 its header no longer declares it */
extern int GifQuantizeBuffer(unsigned int width, unsigned int height, int *size, GifByteType *red, GifByteType *green,
                             GifByteType *blue, GifByteType *out, GifColorType *map);

static bool sniff(const uint8_t *p, size_t n) { return n >= 6 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6)); }

typedef struct { const uint8_t *p; size_t n, at; } Mem;

static int read_mem(GifFileType *g, GifByteType *out, int n) {
    Mem *m = g->UserData;
    if ((size_t)n > m->n - m->at) n = (int)(m->n - m->at);
    memcpy(out, m->p + m->at, (size_t)n);
    m->at += (size_t)n;
    return n;
}

static GifFileType *load(const uint8_t *p, size_t n) {
    Mem m = { p, n, 0 };
    int err = 0;
    GifFileType *g = DGifOpen(&m, read_mem, &err);
    if (!g) return NULL;
    if (DGifSlurp(g) != GIF_OK || g->ImageCount < 1) {
        DGifCloseFile(g, &err);
        return NULL;
    }
    g->UserData = NULL;
    return g;
}

static long loop_count(GifFileType *g) {
    for (int i = 0; i <= g->ImageCount; i++) {
        int n = i < g->ImageCount ? g->SavedImages[i].ExtensionBlockCount : g->ExtensionBlockCount;
        ExtensionBlock *e = i < g->ImageCount ? g->SavedImages[i].ExtensionBlocks : g->ExtensionBlocks;
        for (int k = 0; k + 1 < n; k++)
            if (e[k].Function == APPLICATION_EXT_FUNC_CODE && e[k].ByteCount >= 11 &&
                !memcmp(e[k].Bytes, "NETSCAPE2.0", 11) && e[k + 1].ByteCount >= 3)
                return e[k + 1].Bytes[1] | e[k + 1].Bytes[2] << 8;
    }
    return 1;   /* no loop extension: played once */
}

static bool parse(Doc *d) {
    GifFileType *g = load(d->data, d->len);
    if (!g) return false;
    size_t count = (size_t)g->ImageCount;
    if (!doc_frames(d, count)) {
        DGifCloseFile(g, NULL);
        return false;
    }
    CFMutableDictionaryRef c = dict_sub(d->container, kCGImagePropertyGIFDictionary);
    dict_int(c, kCGImagePropertyGIFCanvasPixelWidth, g->SWidth);
    dict_int(c, kCGImagePropertyGIFCanvasPixelHeight, g->SHeight);
    dict_int(c, kCGImagePropertyGIFLoopCount, loop_count(g));
    dict_bool(c, kCGImagePropertyGIFHasGlobalColorMap, g->SColorMap != NULL);
    CFMutableArrayRef info = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < count; i++) {
        GraphicsControlBlock gcb = { 0, false, 0, NO_TRANSPARENT_COLOR };
        bool control = DGifSavedExtensionToGCB(g, (int)i, &gcb) == GIF_OK;
        double unclamped = gcb.DelayTime / 100.0, shown = gcb.DelayTime < 2 ? 0.1 : unclamped;
        CFMutableDictionaryRef fi = dict_new();
        dict_float(fi, kCGImagePropertyGIFDelayTime, shown);
        dict_float(fi, kCGImagePropertyGIFUnclampedDelayTime, unclamped);
        CFArrayAppendValue(info, fi);
        if (control) CFDictionarySetValue(d->props[i], kCGImagePropertyGIFDictionary, fi);
        CFRelease(fi);
        props_basic(d->props[i], kCGImagePropertyColorModelRGB, 8, g->SWidth, g->SHeight,
                    gcb.TransparentColor != NO_TRANSPARENT_COLOR);
        CFDictionarySetValue(d->props[i], kCGImagePropertyProfileName, CFSTR("sRGB IEC61966-2.1"));
    }
    CFDictionarySetValue(c, kCGImagePropertyGIFFrameInfoArray, info);
    CFRelease(info);
    d->priv = g;
    return true;
}

static CGImageRef image(Doc *d, size_t index) {
    GifFileType *g = d->priv;
    if (!g || index >= (size_t)g->ImageCount) return NULL;
    size_t w = (size_t)g->SWidth, h = (size_t)g->SHeight;
    GraphicsControlBlock gcb = { 0, false, 0, NO_TRANSPARENT_COLOR };
    DGifSavedExtensionToGCB(g, (int)index, &gcb);
    Pix px;
    if (!pix_alloc(&px, w, h, 8, 32, gcb.TransparentColor != NO_TRANSPARENT_COLOR ? kCGImageAlphaLast
                                                                                 : kCGImageAlphaNoneSkipLast))
        return NULL;
    uint8_t *saved = NULL;
    for (size_t i = 0; i <= index; i++) {
        SavedImage *s = &g->SavedImages[i];
        GraphicsControlBlock f = { 0, false, 0, NO_TRANSPARENT_COLOR }, prev = f;
        DGifSavedExtensionToGCB(g, (int)i, &f);
        if (i) {
            GifImageDesc *q = &g->SavedImages[i - 1].ImageDesc;
            DGifSavedExtensionToGCB(g, (int)i - 1, &prev);
            if (prev.DisposalMode == DISPOSE_BACKGROUND) {
                for (int y = q->Top; y < q->Top + q->Height && (size_t)y < h; y++)
                    for (int x = q->Left; x < q->Left + q->Width && (size_t)x < w; x++)
                        memset(px.data + (size_t)y * px.bpr + (size_t)x * 4, 0, 4);
            } else if (prev.DisposalMode == DISPOSE_PREVIOUS && saved) {
                memcpy(px.data, saved, px.bpr * h);
            }
        }
        if (f.DisposalMode == DISPOSE_PREVIOUS) {
            if (!saved) saved = malloc(px.bpr * h);
            if (saved) memcpy(saved, px.data, px.bpr * h);
        }
        ColorMapObject *map = s->ImageDesc.ColorMap ? s->ImageDesc.ColorMap : g->SColorMap;
        if (!map) continue;
        for (int y = 0; y < s->ImageDesc.Height && (size_t)(y + s->ImageDesc.Top) < h; y++) {
            for (int x = 0; x < s->ImageDesc.Width && (size_t)(x + s->ImageDesc.Left) < w; x++) {
                int k = s->RasterBits[(size_t)y * (size_t)s->ImageDesc.Width + (size_t)x];
                if (k == f.TransparentColor || k >= map->ColorCount) continue;
                uint8_t *o = px.data + (size_t)(y + s->ImageDesc.Top) * px.bpr + (size_t)(x + s->ImageDesc.Left) * 4;
                o[0] = map->Colors[k].Red;
                o[1] = map->Colors[k].Green;
                o[2] = map->Colors[k].Blue;
                o[3] = 255;
            }
        }
    }
    free(saved);
    px.cs = cs_srgb();
    return pix_image(&px);
}

static void close_doc(Doc *d) {
    if (d->priv) DGifCloseFile(d->priv, NULL);
}

const Format fmt_gif = { "com.compuserve.gif", sniff, parse, image, close_doc };

/* ---- writing */
static int write_mem(GifFileType *g, const GifByteType *p, int n) {
    Buf *b = g->UserData;
    buf_add(b, p, (size_t)n);
    return b->failed ? 0 : n;
}

/* a palette of at most 256 colours; index 0 is the transparent one when there is alpha */
static bool palettize(const Raw *r, uint8_t *out, GifColorType *colors, int *ncolors, int *transparent) {
    size_t n = r->w * r->h;
    bool alpha = r->channels == 4;
    /* a picture with alpha gets a transparent colour, used or not, as macOS does: index 0 */
    *transparent = NO_TRANSPARENT_COLOR;
    int count = 0;
    if (alpha) {
        *transparent = 0;
        colors[0] = (GifColorType){ 0, 0, 0 };
        count = 1;
    }
    bool exact = true;
    for (size_t i = 0; exact && i < n; i++) {
        const uint8_t *s = r->data + i * (size_t)r->channels;
        if (alpha && s[3] < 128) { out[i] = 0; continue; }
        int k = alpha ? 1 : 0;
        while (k < count && (colors[k].Red != s[0] || colors[k].Green != s[1] || colors[k].Blue != s[2])) k++;
        if (k == count) {
            if (count == 256) { exact = false; break; }
            colors[count++] = (GifColorType){ s[0], s[1], s[2] };
        }
        out[i] = (uint8_t)k;
    }
    if (!exact) {
        GifByteType *planes = malloc(n * 3), *q = malloc(n);
        if (!planes || !q) { free(planes); free(q); return false; }
        for (size_t i = 0; i < n; i++)
            for (int k = 0; k < 3; k++) planes[(size_t)k * n + i] = r->data[i * (size_t)r->channels + (size_t)k];
        int size = alpha ? 255 : 256, first = alpha ? 1 : 0;
        bool ok = GifQuantizeBuffer((unsigned)r->w, (unsigned)r->h, &size, planes, planes + n, planes + 2 * n, q,
                                    colors + first) == GIF_OK;
        for (size_t i = 0; ok && i < n; i++)
            out[i] = alpha && r->data[i * 4 + 3] < 128 ? 0 : (uint8_t)(q[i] + first);
        free(planes);
        free(q);
        if (!ok) return false;
        count = size + first;
    }
    *ncolors = count;
    return true;
}

static bool alpha_of(const Raw *r) { return r->channels == 4; }

static CFDictionaryRef gif_dict(CFDictionaryRef p) {
    return p ? CFDictionaryGetValue(p, kCGImagePropertyGIFDictionary) : NULL;
}

bool gif_write(Buf *out, const Item *items, size_t count, CFDictionaryRef file_props) {
    Raw *raws = calloc(count, sizeof *raws);
    size_t w = 0, h = 0;
    bool ok = raws != NULL;
    for (size_t i = 0; ok && i < count; i++) {
        ok = raw_from_image(items[i].image, &raws[i], false, true);
        double orient = 1;
        if (ok && dict_get_double(items[i].props, kCGImagePropertyOrientation, &orient)) raw_orient(&raws[i], (int)orient);
        if (ok) {
            if (raws[i].w > w) w = raws[i].w;
            if (raws[i].h > h) h = raws[i].h;
        }
    }
    int err = 0;
    GifFileType *g = ok && w < 65536 && h < 65536 ? EGifOpen(out, write_mem, &err) : NULL;
    ok = g != NULL;
    if (ok) EGifSetGifVersion(g, true);
    for (size_t i = 0; ok && i < count; i++) {
        Raw *r = &raws[i];
        uint8_t *idx = malloc(r->w * r->h);
        GifColorType colors[256] = { { 0, 0, 0 } };
        int nc = 0, transparent = NO_TRANSPARENT_COLOR;
        ok = idx && palettize(r, idx, colors, &nc, &transparent);
        ColorMapObject *map = NULL;
        if (ok) {
            int size = 2;
            while (size < nc) size *= 2;
            map = GifMakeMapObject(size, NULL);
            ok = map != NULL;
            if (ok) memcpy(map->Colors, colors, (size_t)nc * sizeof *colors);
        }
        if (ok) {
            double delay = 0;
            CFDictionaryRef gd = gif_dict(items[i].props);
            if (!dict_get_double(gd, kCGImagePropertyGIFUnclampedDelayTime, &delay))
                dict_get_double(gd, kCGImagePropertyGIFDelayTime, &delay);
            GraphicsControlBlock gcb = { alpha_of(r) ? DISPOSE_BACKGROUND : DISPOSE_DO_NOT, false,
                                         (int)(delay * 100 + 0.5), transparent };
            GifByteType ext[4];
            EGifGCBToExtension(&gcb, ext);
            /* the screen, with the first picture's colours as the global ones, comes before the first picture */
            if (i == 0) {
                ok = EGifPutScreenDesc(g, (int)w, (int)h, 8, 0, map) == GIF_OK;
                double loops = 1;
                if (ok && dict_get_double(gif_dict(file_props), kCGImagePropertyGIFLoopCount, &loops) && loops != 1) {
                    uint8_t l[3] = { 1, (uint8_t)(long)loops, (uint8_t)((long)loops >> 8) };
                    ok = EGifPutExtensionLeader(g, APPLICATION_EXT_FUNC_CODE) == GIF_OK &&
                         EGifPutExtensionBlock(g, 11, "NETSCAPE2.0") == GIF_OK &&
                         EGifPutExtensionBlock(g, 3, l) == GIF_OK && EGifPutExtensionTrailer(g) == GIF_OK;
                }
            }
            ok = ok && EGifPutExtension(g, GRAPHICS_EXT_FUNC_CODE, 4, ext) == GIF_OK &&
                 EGifPutImageDesc(g, 0, 0, (int)r->w, (int)r->h, false, i ? map : NULL) == GIF_OK;
            for (size_t y = 0; ok && y < r->h; y++) ok = EGifPutLine(g, idx + y * r->w, (int)r->w) == GIF_OK;
        }
        if (map) GifFreeMapObject(map);
        free(idx);
    }
    if (g && EGifCloseFile(g, &err) != GIF_OK) ok = false;
    for (size_t i = 0; raws && i < count; i++) free(raws[i].data);
    free(raws);
    return ok && !out->failed;
}
