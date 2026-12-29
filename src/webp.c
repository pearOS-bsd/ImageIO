/* WebP, read with libwebp (BSD), as macOS 26.7.2 reports it; macOS does not write it.  BSD-2-Clause. */
#include "internal.h"
#include <webp/decode.h>
#include <webp/demux.h>

static bool sniff(const uint8_t *p, size_t n) { return n >= 16 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4); }

static void put(CFMutableDictionaryRef d, CFStringRef key, CFTypeRef value) {   /* consumes value */
    CFDictionarySetValue(d, key, value);
    CFRelease(value);
}

/* milliseconds of a frame as seconds; a picture that does not move has 0.1 and 0 unclamped */
static void delays(CFMutableDictionaryRef d, bool animated, int duration) {
    dict_float(d, CFSTR("DelayTime"), animated ? duration / 1000.0 : 0.1);
    dict_float(d, CFSTR("UnclampedDelayTime"), animated ? duration / 1000.0 : 0);
}

static bool parse(Doc *d) {
    WebPData file = { d->data, d->len };
    WebPDemuxer *x = WebPDemux(&file);   /* NULL for a file cut short */
    if (!x) return false;
    d->priv = x;
    uint32_t count = WebPDemuxGetI(x, WEBP_FF_FRAME_COUNT), flags = WebPDemuxGetI(x, WEBP_FF_FORMAT_FLAGS);
    long w = (long)WebPDemuxGetI(x, WEBP_FF_CANVAS_WIDTH), h = (long)WebPDemuxGetI(x, WEBP_FF_CANVAS_HEIGHT);
    bool animated = flags & ANIMATION_FLAG;
    if (w <= 0 || h <= 0 || (size_t)w > IIO_MAX_PIXELS / (size_t)h || !count || count > 4096 || !doc_frames(d, count)) return false;

    bool alpha = flags & ALPHA_FLAG;
    WebPIterator it;
    CFMutableDictionaryRef webp = dict_sub(d->container, CFSTR("{WebP}"));
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (uint32_t i = 0; i < count; i++) {
        if (!WebPDemuxGetFrame(x, (int)i + 1, &it)) {
            CFRelease(list);
            return false;
        }
        WebPBitstreamFeatures f;
        if (!animated && WebPGetFeatures(it.fragment.bytes, it.fragment.size, &f) == VP8_STATUS_OK && f.has_alpha) alpha = true;
        CFMutableDictionaryRef one = dict_new();
        delays(one, animated, it.duration);
        CFArrayAppendValue(list, one);
        CFRelease(one);
        WebPDemuxReleaseIterator(&it);
    }
    dict_int(webp, CFSTR("CanvasPixelWidth"), w);
    dict_int(webp, CFSTR("CanvasPixelHeight"), h);
    dict_int(webp, CFSTR("LoopCount"), animated ? (long)WebPDemuxGetI(x, WEBP_FF_LOOP_COUNT) : 1);
    put(webp, CFSTR("FrameInfo"), list);

    CFStringRef profile = NULL;
    WebPChunkIterator chunk;
    if ((flags & ICCP_FLAG) && WebPDemuxGetChunk(x, "ICCP", 1, &chunk)) {
        CGColorSpaceRelease(cs_from_icc(chunk.chunk.bytes, chunk.chunk.size, 3, &profile));
        WebPDemuxReleaseChunkIterator(&chunk);
    }
    for (uint32_t i = 0; i < count; i++) {
        CFMutableDictionaryRef p = d->props[i];
        if ((flags & EXIF_FLAG) && WebPDemuxGetChunk(x, "EXIF", 1, &chunk)) {
            const uint8_t *e = chunk.chunk.bytes;
            size_t n = chunk.chunk.size;
            if (n > 6 && !memcmp(e, "Exif\0\0", 6)) {
                e += 6;
                n -= 6;
            }
            exif_read(e, n, p);
            WebPDemuxReleaseChunkIterator(&chunk);
        }
        props_basic(p, kCGImagePropertyColorModelRGB, 8, w, h, alpha);
        if (profile) CFDictionarySetValue(p, kCGImagePropertyProfileName, profile);
        if (animated && WebPDemuxGetFrame(x, (int)i + 1, &it)) {
            delays(dict_sub(p, CFSTR("{WebP}")), true, it.duration);
            WebPDemuxReleaseIterator(&it);
        }
    }
    if (profile) CFRelease(profile);
    return true;
}

/* picture `index` as it looks on the canvas, frames before it composed; straight alpha */
static CGImageRef image(Doc *d, size_t index) {
    WebPDemuxer *x = d->priv;
    if (!x || index >= d->count) return NULL;
    size_t w = WebPDemuxGetI(x, WEBP_FF_CANVAS_WIDTH), h = WebPDemuxGetI(x, WEBP_FF_CANVAS_HEIGHT);
    uint32_t flags = WebPDemuxGetI(x, WEBP_FF_FORMAT_FLAGS);
    bool alpha = CFDictionaryContainsKey(d->props[index], kCGImagePropertyHasAlpha);
    Pix px;
    if (!pix_alloc(&px, w, h, 8, 32, alpha ? kCGImageAlphaLast : kCGImageAlphaNoneSkipLast))
        return NULL;
    bool ok = false;
    if (flags & ANIMATION_FLAG) {
        WebPData file = { d->data, d->len };
        WebPAnimDecoderOptions o;
        WebPAnimDecoder *a = NULL;
        if (WebPAnimDecoderOptionsInit(&o)) {
            o.color_mode = MODE_RGBA;
            a = WebPAnimDecoderNew(&file, &o);
        }
        uint8_t *canvas = NULL;
        int time;
        ok = a != NULL;
        for (size_t i = 0; ok && i <= index; i++) ok = WebPAnimDecoderGetNext(a, &canvas, &time);
        for (size_t y = 0; ok && y < h; y++) memcpy(px.data + y * px.bpr, canvas + y * w * 4, w * 4);
        WebPAnimDecoderDelete(a);
    } else {
        WebPIterator it;
        if (WebPDemuxGetFrame(x, 1, &it)) {
            ok = WebPDecodeRGBAInto(it.fragment.bytes, it.fragment.size, px.data, px.bpr * h, (int)px.bpr) != NULL;
            WebPDemuxReleaseIterator(&it);
        }
    }
    if (!ok) {
        free(px.data);
        return NULL;
    }
    CFStringRef profile = NULL;
    WebPChunkIterator chunk;
    if ((flags & ICCP_FLAG) && WebPDemuxGetChunk(x, "ICCP", 1, &chunk)) {
        px.cs = cs_from_icc(chunk.chunk.bytes, chunk.chunk.size, 3, &profile);
        WebPDemuxReleaseChunkIterator(&chunk);
        if (profile) CFRelease(profile);
    }
    if (!px.cs) px.cs = cs_srgb();
    return pix_image(&px);
}

static void close_webp(Doc *d) {
    WebPDemuxDelete(d->priv);
    d->priv = NULL;
}

const Format fmt_webp = { "org.webmproject.webp", sniff, parse, image, close_webp };
