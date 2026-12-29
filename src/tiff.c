/* TIFF through libtiff, on a buffer in memory.  BSD-2-Clause. */
#include "internal.h"
#include <stdio.h>
#include <tiffio.h>

static bool sniff(const uint8_t *p, size_t n) {
    return n >= 8 && (!memcmp(p, "II*\0", 4) || !memcmp(p, "MM\0*", 4));
}

typedef struct { const uint8_t *in; size_t inlen; Buf *out; size_t at; } Io;

static tmsize_t io_read(thandle_t h, void *p, tmsize_t n) {
    Io *io = (Io *)h;
    const uint8_t *data = io->out ? io->out->p : io->in;
    size_t len = io->out ? io->out->len : io->inlen;
    if (io->at >= len) return 0;
    if ((size_t)n > len - io->at) n = (tmsize_t)(len - io->at);
    memcpy(p, data + io->at, (size_t)n);
    io->at += (size_t)n;
    return n;
}

static tmsize_t io_write(thandle_t h, void *p, tmsize_t n) {
    Io *io = (Io *)h;
    if (!io->out) return 0;
    io->out->pos = io->at;
    buf_write_at(io->out, p, (size_t)n);
    io->at += (size_t)n;
    return io->out->failed ? 0 : n;
}

static toff_t io_seek(thandle_t h, toff_t off, int whence) {
    Io *io = (Io *)h;
    size_t len = io->out ? io->out->len : io->inlen;
    if (whence == SEEK_SET) io->at = (size_t)off;
    else if (whence == SEEK_CUR) io->at += (size_t)off;
    else io->at = len + (size_t)off;
    return (toff_t)io->at;
}

static int io_close(thandle_t h) { (void)h; return 0; }
static toff_t io_size(thandle_t h) {
    Io *io = (Io *)h;
    return (toff_t)(io->out ? io->out->len : io->inlen);
}

static TIFF *tiff_open(Io *io, const char *mode) {
    TIFFSetErrorHandler(NULL);
    TIFFSetWarningHandler(NULL);
    return TIFFClientOpen("memory", mode, (thandle_t)io, io_read, io_write, io_seek, io_close, io_size, NULL, NULL);
}

static bool alpha_of(TIFF *t, int *associated) {
    uint16_t n = 0, *types = NULL;
    TIFFGetFieldDefaulted(t, TIFFTAG_EXTRASAMPLES, &n, &types);
    if (associated) *associated = n && types[0] == EXTRASAMPLE_ASSOCALPHA;
    return n > 0;
}

static bool parse(Doc *d) {
    Io io = { d->data, d->len, NULL, 0 };
    TIFF *t = tiff_open(&io, "rm");
    if (!t) return false;
    size_t count = 0;
    do count++; while (count < 4096 && TIFFReadDirectory(t));
    bool ok = doc_frames(d, count);
    for (size_t i = 0; ok && i < count; i++) {
        if (!TIFFSetDirectory(t, (tdir_t)i)) { ok = false; break; }
        CFMutableDictionaryRef p = d->props[i];
        uint32_t w = 0, h = 0;
        uint16_t bps = 1, comp = 1, photo = 1, orient = 0, unit = 0;
        TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &w);
        TIFFGetField(t, TIFFTAG_IMAGELENGTH, &h);
        TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bps);
        TIFFGetFieldDefaulted(t, TIFFTAG_COMPRESSION, &comp);
        TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &photo);
        if (!w || !h) { ok = false; break; }
        /* the strips or tiles must be inside the file */
        bool tiled = TIFFIsTiled(t);
        uint32_t chunks = tiled ? TIFFNumberOfTiles(t) : TIFFNumberOfStrips(t);
        for (uint32_t k = 0; k < chunks; k++)
            if (TIFFGetStrileOffset(t, k) + TIFFGetStrileByteCount(t, k) > d->len) ok = false;
        if (!ok) break;
        CFMutableDictionaryRef s = dict_sub(p, kCGImagePropertyTIFFDictionary);
        dict_int(s, kCGImagePropertyTIFFCompression, comp);
        dict_int(s, kCGImagePropertyTIFFPhotometricInterpretation, photo);
        float xr = 0, yr = 0;
        bool res = TIFFGetField(t, TIFFTAG_XRESOLUTION, &xr) && TIFFGetField(t, TIFFTAG_YRESOLUTION, &yr);
        if (TIFFGetField(t, TIFFTAG_RESOLUTIONUNIT, &unit)) dict_int(s, kCGImagePropertyTIFFResolutionUnit, unit);
        if (res) {
            dict_float(s, kCGImagePropertyTIFFXResolution, xr);
            dict_float(s, kCGImagePropertyTIFFYResolution, yr);
            double k = unit == RESUNIT_CENTIMETER ? 2.54 : 1;
            if (unit != RESUNIT_NONE) {
                dict_float(p, kCGImagePropertyDPIWidth, xr * k);
                dict_float(p, kCGImagePropertyDPIHeight, yr * k);
            }
        }
        if (TIFFGetField(t, TIFFTAG_ORIENTATION, &orient)) {
            dict_int(s, kCGImagePropertyTIFFOrientation, orient);
            dict_int(p, kCGImagePropertyOrientation, orient);
        }
        static const struct { uint32_t tag; const CFStringRef *key; } text[] = {
            { TIFFTAG_MAKE, &kCGImagePropertyTIFFMake }, { TIFFTAG_MODEL, &kCGImagePropertyTIFFModel },
            { TIFFTAG_SOFTWARE, &kCGImagePropertyTIFFSoftware }, { TIFFTAG_DATETIME, &kCGImagePropertyTIFFDateTime },
            { TIFFTAG_ARTIST, &kCGImagePropertyTIFFArtist }, { TIFFTAG_COPYRIGHT, &kCGImagePropertyTIFFCopyright },
            { TIFFTAG_IMAGEDESCRIPTION, &kCGImagePropertyTIFFImageDescription },
        };
        for (size_t k = 0; k < sizeof text / sizeof *text; k++) {
            char *v = NULL;
            if (TIFFGetField(t, text[k].tag, &v) && v) dict_cstr(s, *text[k].key, v, strlen(v));
        }
        bool gray = photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE;
        props_basic(p, gray ? kCGImagePropertyColorModelGray
                       : photo == PHOTOMETRIC_SEPARATED ? kCGImagePropertyColorModelCMYK
                                                        : kCGImagePropertyColorModelRGB,
                    bps, w, h, alpha_of(t, NULL));
        if (photo == PHOTOMETRIC_PALETTE) {
            dict_bool(p, kCGImagePropertyIsIndexed, true);
            CFDictionarySetValue(p, kCGImagePropertyProfileName, CFSTR("sRGB IEC61966-2.1"));
        }
        uint32_t icclen = 0;
        void *icc = NULL;
        if (TIFFGetField(t, TIFFTAG_ICCPROFILE, &icclen, &icc)) {
            CFStringRef name = NULL;
            CGColorSpaceRelease(cs_from_icc(icc, icclen, gray ? 1 : photo == PHOTOMETRIC_SEPARATED ? 4 : 3, &name));
            if (name) {
                CFDictionarySetValue(p, kCGImagePropertyProfileName, name);
                CFRelease(name);
            }
        }
    }
    TIFFClose(t);
    /* camera files keep {Exif} and {GPS} in directories of the same file */
    if (ok) exif_read(d->data, d->len, d->props[0]);
    return ok;
}

static CGColorSpaceRef embedded(TIFF *t, size_t comps) {
    uint32_t n = 0;
    void *p = NULL;
    return TIFFGetField(t, TIFFTAG_ICCPROFILE, &n, &p) ? cs_from_icc(p, n, comps, NULL) : NULL;
}

/* whole lines of 8 or 16 bit samples, gray, RGB, CMYK or palette, not tiled, one plane */
static bool read_lines(TIFF *t, Pix *px) {
    uint32_t w = 0, h = 0;
    uint16_t bps = 1, spp = 1, photo = 1, planar = 1;
    TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(t, TIFFTAG_IMAGELENGTH, &h);
    TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(t, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &photo);
    if (TIFFIsTiled(t) || planar != PLANARCONFIG_CONTIG) return false;
    int assoc = 0;
    bool alpha = alpha_of(t, &assoc);
    bool gray = photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE;
    size_t colors = gray || photo == PHOTOMETRIC_PALETTE ? 1 : photo == PHOTOMETRIC_SEPARATED ? 4 : 3;
    if (photo != PHOTOMETRIC_RGB && photo != PHOTOMETRIC_SEPARATED && photo != PHOTOMETRIC_PALETTE && !gray) return false;
    if (spp != colors + (alpha ? 1 : 0)) return false;
    if (!(bps == 8 || bps == 16 || (bps == 1 && gray && !alpha))) return false;
    if (photo == PHOTOMETRIC_PALETTE && (bps != 8 || alpha)) return false;
    if (photo == PHOTOMETRIC_SEPARATED && alpha) return false;

    size_t out_bits = bps == 16 ? 16 : 8, out_channels = spp;
    uint32_t info = alpha ? (assoc ? kCGImageAlphaPremultipliedLast : kCGImageAlphaLast) : kCGImageAlphaNone;
    if (photo == PHOTOMETRIC_RGB && !alpha && bps == 8) {
        out_channels = 4;
        info = kCGImageAlphaNoneSkipLast;
    }
    if (bps == 16) info |= kCGImageByteOrder16Little;
    if (!pix_alloc(px, w, h, out_bits, out_bits * out_channels, info)) return false;
    tmsize_t line = TIFFScanlineSize(t);
    uint8_t *row = malloc((size_t)line);
    if (!row) return false;
    for (uint32_t y = 0; y < h; y++) {
        if (TIFFReadScanline(t, row, y, 0) < 0) { free(row); return false; }
        uint8_t *out = px->data + px->bpr * y;
        if (bps == 1) {
            for (uint32_t x = 0; x < w; x++) {
                bool bit = row[x / 8] >> (7 - x % 8) & 1;
                out[x] = (bit != (photo == PHOTOMETRIC_MINISWHITE)) ? 255 : 0;
            }
        } else if (out_channels != spp) {
            for (uint32_t x = 0; x < w; x++) {
                memcpy(out + 4 * x, row + 3 * x, 3);
                out[4 * x + 3] = 255;
            }
        } else {
            memcpy(out, row, (size_t)line < px->bpr ? (size_t)line : px->bpr);
            if (photo == PHOTOMETRIC_MINISWHITE)
                for (size_t i = 0; i < px->bpr; i++) out[i] = (uint8_t)~out[i];
        }
    }
    free(row);
    if (photo == PHOTOMETRIC_PALETTE) {
        uint16_t *r, *g, *b;
        if (!TIFFGetField(t, TIFFTAG_COLORMAP, &r, &g, &b)) return false;
        unsigned char table[768];
        for (int i = 0; i < 256; i++) {
            table[3 * i] = (unsigned char)(r[i] >> 8);
            table[3 * i + 1] = (unsigned char)(g[i] >> 8);
            table[3 * i + 2] = (unsigned char)(b[i] >> 8);
        }
        CGColorSpaceRef base = cs_srgb();
        px->cs = CGColorSpaceCreateIndexed(base, 255, table);
        CGColorSpaceRelease(base);
    } else {
        px->cs = embedded(t, colors);
        if (!px->cs) px->cs = gray ? cs_gray() : colors == 4 ? cs_cmyk() : cs_srgb();
    }
    return true;
}

static CGImageRef image(Doc *d, size_t index) {
    Io io = { d->data, d->len, NULL, 0 };
    TIFF *t = tiff_open(&io, "rm");
    if (!t) return NULL;
    CGImageRef img = NULL;
    Pix px = { 0 };
    if (TIFFSetDirectory(t, (tdir_t)index)) {
        if (read_lines(t, &px)) {
            img = pix_image(&px);
        } else {
            /* everything else (tiles, planes, YCbCr, 4-bit ...): libtiff's own RGBA conversion */
            free(px.data);
            uint32_t w = 0, h = 0;
            TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &w);
            TIFFGetField(t, TIFFTAG_IMAGELENGTH, &h);
            bool alpha = alpha_of(t, NULL);
            if (pix_alloc(&px, w, h, 8, 32, alpha ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNoneSkipLast) &&
                TIFFReadRGBAImageOriented(t, w, h, (uint32_t *)(void *)px.data, ORIENTATION_TOPLEFT, 1)) {
                px.cs = cs_srgb();
                img = pix_image(&px);
            } else {
                free(px.data);
            }
        }
    }
    TIFFClose(t);
    return img;
}

const Format fmt_tiff = { "public.tiff", sniff, parse, image, NULL };

/* ---- writing */
static bool has_dict(CFDictionaryRef props, CFStringRef key) {
    CFTypeRef d = props ? CFDictionaryGetValue(props, key) : NULL;
    return d && CFGetTypeID(d) == CFDictionaryGetTypeID() && CFDictionaryGetCount(d);
}

static void put32(uint8_t *p, uint32_t v) {
    for (int k = 0; k < 4; k++) p[k] = (uint8_t)(v >> 8 * k);
}

/* append the Exif and GPS directories of picture `index` and point its place holders at them */
static void append_exif(Buf *out, size_t index, const Item *it, CGImageRef img) {
    if (out->failed || !(has_dict(it->props, kCGImagePropertyExifDictionary) || has_dict(it->props, kCGImagePropertyGPSDictionary)))
        return;
    uint32_t exif_at = 0, gps_at = 0;
    exif_append(out, it->props, CGImageGetWidth(img), CGImageGetHeight(img), &exif_at, &gps_at);
    if (out->failed) return;
    size_t at = le32(out->p + 4);
    for (size_t i = 0; at && at + 2 <= out->len; i++) {
        size_t n = le16(out->p + at);
        if (at + 2 + 12 * n + 4 > out->len) return;
        if (i == index) {
            for (size_t k = 0; k < n; k++) {
                uint8_t *entry = out->p + at + 2 + 12 * k;
                if (le16(entry) == 0x8769) put32(entry + 8, exif_at);
                if (le16(entry) == 0x8825) put32(entry + 8, gps_at);
            }
            return;
        }
        at = le32(out->p + at + 2 + 12 * n);
    }
}
bool tiff_write(Buf *out, const Item *items, size_t count) {
    Io io = { NULL, 0, out, 0 };
    TIFF *t = tiff_open(&io, "w");
    if (!t) return false;
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++) {
        const Item *it = &items[i];
        Raw r;
        bool cmyk = raw_cmyk(it->image, &r);
        if (!cmyk && !raw_from_image(it->image, &r, true, false)) { ok = false; break; }
        bool alpha = !cmyk && (r.channels == 2 || r.channels == 4);
        CFDictionaryRef s = it->props ? CFDictionaryGetValue(it->props, kCGImagePropertyTIFFDictionary) : NULL;
        double v = 1, orient = 1, xd = 0, yd = 0;
        dict_get_double(s, kCGImagePropertyTIFFCompression, &v);
        if (!dict_get_double(it->props, kCGImagePropertyOrientation, &orient))
            dict_get_double(s, kCGImagePropertyTIFFOrientation, &orient);
        int comp = (int)v;
        if (comp != COMPRESSION_LZW && comp != COMPRESSION_PACKBITS && comp != COMPRESSION_ADOBE_DEFLATE)
            comp = COMPRESSION_NONE;
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, (uint32_t)r.w);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, (uint32_t)r.h);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, r.depth);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, r.channels);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, cmyk ? PHOTOMETRIC_SEPARATED : r.channels <= 2 ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(t, TIFFTAG_COMPRESSION, comp);
        TIFFSetField(t, TIFFTAG_ORIENTATION, (int)orient);
        TIFFSetField(t, TIFFTAG_RESOLUTIONUNIT, RESUNIT_INCH);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(t, 0));
        if (dict_get_double(it->props, kCGImagePropertyDPIWidth, &xd) &&
            dict_get_double(it->props, kCGImagePropertyDPIHeight, &yd)) {
            TIFFSetField(t, TIFFTAG_XRESOLUTION, (float)xd);
            TIFFSetField(t, TIFFTAG_YRESOLUTION, (float)yd);
        }
        static const struct { uint32_t tag; const CFStringRef *key; } text[] = {
            { TIFFTAG_MAKE, &kCGImagePropertyTIFFMake }, { TIFFTAG_MODEL, &kCGImagePropertyTIFFModel },
            { TIFFTAG_SOFTWARE, &kCGImagePropertyTIFFSoftware }, { TIFFTAG_DATETIME, &kCGImagePropertyTIFFDateTime },
            { TIFFTAG_ARTIST, &kCGImagePropertyTIFFArtist }, { TIFFTAG_COPYRIGHT, &kCGImagePropertyTIFFCopyright },
            { TIFFTAG_IMAGEDESCRIPTION, &kCGImagePropertyTIFFImageDescription },
        };
        for (size_t k = 0; s && k < sizeof text / sizeof *text; k++) {
            CFTypeRef value = CFDictionaryGetValue(s, *text[k].key);
            char c[1024];
            if (value && CFGetTypeID(value) == CFStringGetTypeID() &&
                CFStringGetCString(value, c, sizeof c, kCFStringEncodingUTF8))
                TIFFSetField(t, text[k].tag, c);
        }
        if (alpha) {
            uint16_t extra = EXTRASAMPLE_UNASSALPHA;
            TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &extra);
        }
        bool srgb = false;
        CFDataRef icc = cmyk ? CGColorSpaceCopyICCData(CGImageGetColorSpace(it->image)) : icc_of(it->image, &srgb);
        if (it->xmp)
            TIFFSetField(t, TIFFTAG_XMLPACKET, (uint32_t)CFDataGetLength(it->xmp), CFDataGetBytePtr(it->xmp));
        /* place holders: the {Exif} and {GPS} directories are appended when the file is closed */
        bool exif = has_dict(it->props, kCGImagePropertyExifDictionary), gps = has_dict(it->props, kCGImagePropertyGPSDictionary);
        if (exif || gps) TIFFSetField(t, TIFFTAG_EXIFIFD, (uint64_t)0);
        if (gps) TIFFSetField(t, TIFFTAG_GPSIFD, (uint64_t)0);
        if (icc) TIFFSetField(t, TIFFTAG_ICCPROFILE, (uint32_t)CFDataGetLength(icc), CFDataGetBytePtr(icc));
        size_t row = r.w * (size_t)r.channels * (size_t)r.depth / 8;
        uint8_t *line = malloc(row);
        for (size_t y = 0; ok && y < r.h; y++) {
            memcpy(line, r.data + y * row, row);   /* libtiff may change the buffer */
            ok = TIFFWriteScanline(t, line, (uint32_t)y, 0) >= 0;
        }
        free(line);
        free(r.data);
        if (icc) CFRelease(icc);
        if (ok) ok = TIFFWriteDirectory(t);
    }
    TIFFClose(t);
    for (size_t i = 0; ok && i < count; i++) append_exif(out, i, &items[i], items[i].image);
    return ok && !out->failed;
}
