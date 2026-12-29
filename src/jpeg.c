/* JPEG: properties from the markers, pixels through libjpeg.  BSD-2-Clause. */
#include "internal.h"
#include <setjmp.h>
#include <stdio.h>
#include <jpeglib.h>

static bool sniff(const uint8_t *p, size_t n) { return n >= 3 && p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff; }

typedef struct {
    int width, height, components, precision;
    bool progressive, adobe, jfif;
    uint8_t unit, major, minor;
    int xd, yd;
    const uint8_t *exif;
    size_t exif_len;
    Buf icc;
    bool scan, end;
} Info;

static void scan_markers(const uint8_t *p, size_t n, Info *in) {
    size_t at = 2;
    while (at + 4 <= n && p[at] == 0xff) {
        uint8_t m = p[at + 1];
        if (m == 0xff) { at++; continue; }
        if (m == 0xd9) break;
        size_t len = be16(p + at + 2);
        if (len < 2 || at + 2 + len > n) break;
        const uint8_t *d = p + at + 4;
        size_t dl = len - 2;
        if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc && dl >= 6) {
            in->precision = d[0];
            in->height = be16(d + 1);
            in->width = be16(d + 3);
            in->components = d[5];
            in->progressive = m == 0xc2 || m == 0xca;
        } else if (m == 0xe0 && dl >= 12 && !memcmp(d, "JFIF\0", 5)) {
            in->jfif = true;
            in->major = d[5];
            in->minor = d[6];
            in->unit = d[7];
            in->xd = be16(d + 8);
            in->yd = be16(d + 10);
        } else if (m == 0xe1 && dl > 6 && !memcmp(d, "Exif\0\0", 6)) {
            in->exif = d + 6;
            in->exif_len = dl - 6;
        } else if (m == 0xe2 && dl > 14 && !memcmp(d, "ICC_PROFILE\0", 12)) {
            buf_add(&in->icc, d + 14, dl - 14);   /* the parts come in order */
        } else if (m == 0xee && dl >= 12 && !memcmp(d, "Adobe", 5)) {
            in->adobe = true;
        } else if (m == 0xda) {
            in->scan = true;
            break;
        }
        at += 2 + len;
    }
    in->end = n >= 2 && p[n - 2] == 0xff && p[n - 1] == 0xd9;
    for (size_t i = at; !in->end && i + 1 < n; i++)
        if (p[i] == 0xff && p[i + 1] == 0xd9) in->end = true;
}

static bool parse(Doc *d) {
    Info in = { 0 };
    scan_markers(d->data, d->len, &in);
    bool ok = in.width && in.height && in.scan && in.end &&
              (in.components == 1 || in.components == 3 || in.components == 4) && doc_frames(d, 1);
    if (ok) {
        CFMutableDictionaryRef p = d->props[0];
        if (in.exif) exif_read(in.exif, in.exif_len, p);
        CFStringRef model = in.components == 1 ? kCGImagePropertyColorModelGray
                          : in.components == 4 ? kCGImagePropertyColorModelCMYK : kCGImagePropertyColorModelRGB;
        props_basic(p, model, in.precision, in.width, in.height, false);
        CFStringRef name = NULL;
        if (in.icc.len) CGColorSpaceRelease(cs_from_icc(in.icc.p, in.icc.len, (size_t)in.components, &name));
        if (!name)
            name = CFRetain(in.components == 1 ? CFSTR("Generic Gray Gamma 2.2 Profile")
                            : in.components == 4 ? CFSTR("Generic CMYK Profile") : CFSTR("sRGB IEC61966-2.1"));
        CFDictionarySetValue(p, kCGImagePropertyProfileName, name);
        CFRelease(name);
        if (in.jfif) {
            CFMutableDictionaryRef j = dict_sub(p, kCGImagePropertyJFIFDictionary);
            CFMutableArrayRef v = CFArrayCreateMutable(NULL, 3, &kCFTypeArrayCallBacks);
            array_int(v, in.major);
            array_int(v, in.minor / 10);
            array_int(v, in.minor % 10);
            CFDictionarySetValue(j, kCGImagePropertyJFIFVersion, v);
            CFRelease(v);
            dict_int(j, kCGImagePropertyJFIFDensityUnit, in.unit);
            dict_int(j, kCGImagePropertyJFIFXDensity, in.xd);
            dict_int(j, kCGImagePropertyJFIFYDensity, in.yd);
            if (in.progressive) dict_bool(j, kCGImagePropertyJFIFIsProgressive, true);
            if (in.unit && !CFDictionaryContainsKey(p, kCGImagePropertyDPIWidth)) {
                double k = in.unit == 2 ? 2.54 : 1;
                dict_float(p, kCGImagePropertyDPIWidth, in.xd * k);
                dict_float(p, kCGImagePropertyDPIHeight, in.yd * k);
            }
        }
    }
    free(in.icc.p);
    return ok;
}

typedef struct { struct jpeg_error_mgr mgr; jmp_buf jump; bool damaged; } Err;

static void on_error(j_common_ptr c) { longjmp(((Err *)c->err)->jump, 1); }
static void on_message(j_common_ptr c, int level) {
    if (level < 0) ((Err *)c->err)->damaged = true;   /* a warning: corrupt or short data */
}

/* AppleJPEG upsamples chroma inside each 8x8 block: the neighbour past a block edge is the edge sample itself.
 * libjpeg-turbo takes it from the next block (up to 78 levels off on macOS 26.7.2's answers), so subsampled pictures
 * are decoded to planes and put together here. */
static bool subsampled(const struct jpeg_decompress_struct *c) {
    if (c->num_components != 3 || c->jpeg_color_space != JCS_YCbCr) return false;
    for (int k = 1; k < 3; k++)
        if (c->comp_info[k].h_samp_factor != 1 || c->comp_info[k].v_samp_factor != 1) return false;
    int h = c->comp_info[0].h_samp_factor, v = c->comp_info[0].v_samp_factor;
    return h >= 1 && h <= 2 && v >= 1 && v <= 2 && h * v > 1;
}

static inline uint8_t level(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* the other sample that takes part in position `at` of a doubled axis: the next or previous one of the same block */
static inline size_t other(size_t at, size_t near) {
    if (at & 1) return (near & 7) == 7 ? near : near + 1;
    return (near & 7) == 0 ? near : near - 1;
}

/* px: 4 bytes a pixel, the size of the picture.  Called between jpeg_start_decompress and jpeg_finish_decompress;
 * planes[] are allocated by the caller. */
static void read_planes(struct jpeg_decompress_struct *c, uint8_t *const planes[3], const size_t stride[3], Pix *px) {
    JSAMPROW rows[3][16];
    JSAMPARRAY list[3] = { rows[0], rows[1], rows[2] };
    for (size_t pass = 0; c->output_scanline < c->output_height; pass++) {
        for (int k = 0; k < 3; k++) {
            size_t n = (size_t)c->comp_info[k].v_samp_factor * 8;
            for (size_t i = 0; i < n; i++) rows[k][i] = planes[k] + (pass * n + i) * stride[k];
        }
        jpeg_read_raw_data(c, list, (JDIMENSION)c->comp_info[0].v_samp_factor * 8);
    }
    size_t hs = (size_t)c->comp_info[0].h_samp_factor, vs = (size_t)c->comp_info[0].v_samp_factor;
    for (size_t y = 0; y < px->h; y++) {
        uint8_t *out = px->data + px->bpr * y;
        size_t cy = y / vs, oy = vs == 2 ? other(y, cy) : cy;
        for (size_t x = 0; x < px->w; x++, out += 4) {
            size_t cx = x / hs, ox = hs == 2 ? other(x, cx) : cx;
            int chroma[2];
            for (int k = 1; k < 3; k++) {
                const uint8_t *a = planes[k] + cy * stride[k], *b = planes[k] + oy * stride[k];
                /* weights 9 3 3 1 (3 1 along one axis when only that one is halved) */
                chroma[k - 1] = ((3 * a[cx] + b[cx]) * 3 + 3 * a[ox] + b[ox] + 8) >> 4;
            }
            int luma = planes[0][y * stride[0] + x], cb = chroma[0] - 128, cr = chroma[1] - 128;
            out[0] = level(luma + ((91881 * cr + 32768) >> 16));
            out[1] = level(luma + ((-22554 * cb - 46802 * cr + 32768) >> 16));
            out[2] = level(luma + ((116130 * cb + 32768) >> 16));
            out[3] = 255;
        }
    }
}

static CGImageRef image(Doc *d, size_t index) {
    (void)index;
    Info in = { 0 };
    scan_markers(d->data, d->len, &in);
    struct jpeg_decompress_struct c;
    Err err = { .damaged = false };
    Pix px = { 0 };
    uint8_t *volatile row = NULL;
    uint8_t *volatile planes[3] = { NULL, NULL, NULL };
    c.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = on_error;
    err.mgr.emit_message = on_message;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&c);
        free((void *)row);
        for (int k = 0; k < 3; k++) free((void *)planes[k]);
        free(px.data);
        free(in.icc.p);
        return NULL;
    }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, d->data, d->len);
    jpeg_read_header(&c, TRUE);
    int comps = c.num_components;
    c.out_color_space = comps == 1 ? JCS_GRAYSCALE : comps == 4 ? JCS_CMYK : JCS_RGB;
    c.dct_method = JDCT_FLOAT;   /* the closest to AppleJPEG's */
    bool raw = subsampled(&c);
    c.raw_data_out = raw ? TRUE : FALSE;
    jpeg_start_decompress(&c);
    size_t bpp = comps == 1 ? 8 : 32;
    uint32_t info = comps == 3 ? kCGImageAlphaNoneSkipLast : kCGImageAlphaNone;
    if (!pix_alloc(&px, c.output_width, c.output_height, 8, bpp, info)) longjmp(err.jump, 1);
    row = malloc((size_t)c.output_width * (size_t)c.output_components);
    if (!row) longjmp(err.jump, 1);
    if (raw) {
        uint8_t *set[3];
        size_t stride[3];
        for (int k = 0; k < 3; k++) {
            /* whole iMCUs are written: room past the picture */
            stride[k] = ((size_t)c.comp_info[k].width_in_blocks + 2) * 8;
            planes[k] = calloc(stride[k], ((size_t)c.comp_info[k].height_in_blocks + 2) * 8);
            if (!planes[k]) longjmp(err.jump, 1);
            set[k] = planes[k];
        }
        read_planes(&c, set, stride, &px);
    }
    while (c.output_scanline < c.output_height) {
        uint8_t *out = px.data + px.bpr * c.output_scanline;
        JSAMPROW r = (JSAMPROW)row;
        jpeg_read_scanlines(&c, &r, 1);
        if (comps == 3) {
            for (size_t x = 0; x < c.output_width; x++) {
                memcpy(out + 4 * x, row + 3 * x, 3);
                out[4 * x + 3] = 255;
            }
        } else if (comps == 4 && c.saw_Adobe_marker) {
            for (size_t x = 0; x < 4 * (size_t)c.output_width; x++) out[x] = (uint8_t)(255 - row[x]);
        } else {
            memcpy(out, (const void *)row, (size_t)c.output_width * (size_t)comps);
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    free((void *)row);
    for (int k = 0; k < 3; k++) free((void *)planes[k]);
    if (in.icc.len) px.cs = cs_from_icc(in.icc.p, in.icc.len, (size_t)comps, NULL);
    free(in.icc.p);
    if (!px.cs) px.cs = comps == 1 ? cs_gray() : comps == 4 ? cs_cmyk() : cs_srgb();
    return pix_image(&px);
}

const Format fmt_jpeg = { "public.jpeg", sniff, parse, image, NULL };

/* ---- writing */
/* libjpeg's quality that quantizes like macOS 26.7.2 at 0, 0.05 ... 1 (measured on its files); 0.75 when none is asked,
 * and only at 1 is the chroma not halved */
static int ijg_quality(double q) {
    static const int step[21] = { 23, 23, 24, 26, 29, 35, 43, 55, 65, 73, 79, 83, 86, 89, 91, 93, 94, 95, 96, 96, 100 };
    double at = q < 0 ? 15 : q > 1 ? 20 : q * 20;
    int i = (int)at;
    return i >= 20 ? step[20] : (int)(step[i] + (step[i + 1] - step[i]) * (at - i) + 0.5);
}

bool jpeg_write(Buf *out, const Item *it, double quality) {
    Raw r;
    bool cmyk = raw_cmyk(it->image, &r);
    if (!cmyk && !raw_from_image(it->image, &r, false, false)) return false;
    bool gray = r.channels <= 2;
    bool alpha = !cmyk && (r.channels == 2 || r.channels == 4);
    int comps = cmyk ? 4 : gray ? 1 : 3;
    Buf exif = { 0 };
    exif_write(&exif, it->props, r.w, r.h, gray || cmyk);   /* no {Exif} ColorSpace for CMYK */
    bool srgb = false;
    CFDataRef icc = cmyk ? CGColorSpaceCopyICCData(CGImageGetColorSpace(it->image)) : icc_of(it->image, &srgb);
    struct jpeg_compress_struct c;
    Err err = { .damaged = false };
    unsigned char *mem = NULL;
    unsigned long memlen = 0;
    uint8_t *volatile row = NULL;
    bool ok = false;
    c.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = on_error;
    err.mgr.emit_message = on_message;
    if (!setjmp(err.jump)) {
        jpeg_create_compress(&c);
        jpeg_mem_dest(&c, &mem, &memlen);
        c.image_width = (JDIMENSION)r.w;
        c.image_height = (JDIMENSION)r.h;
        c.input_components = comps;
        c.in_color_space = cmyk ? JCS_CMYK : gray ? JCS_GRAYSCALE : JCS_RGB;
        jpeg_set_defaults(&c);
        jpeg_set_quality(&c, ijg_quality(quality), TRUE);
        if (quality >= 1)
            for (int k = 0; k < c.num_components; k++) c.comp_info[k].h_samp_factor = c.comp_info[k].v_samp_factor = 1;
        c.dct_method = JDCT_FLOAT;
        double dx = 72, dy = 72;
        bool unit = dict_get_double(it->props, kCGImagePropertyDPIWidth, &dx);
        dict_get_double(it->props, kCGImagePropertyDPIHeight, &dy);
        if (cmyk) c.write_JFIF_header = TRUE;   /* macOS writes one beside the Adobe marker */
        c.density_unit = unit ? 1 : 0;
        c.X_density = (UINT16)(dx + 0.5);
        c.Y_density = (UINT16)(dy + 0.5);
        jpeg_start_compress(&c, TRUE);
        if (exif.len && exif.len < 65500) {
            Buf m = { 0 };
            buf_add(&m, "Exif\0\0", 6);
            buf_add(&m, exif.p, exif.len);
            jpeg_write_marker(&c, JPEG_APP0 + 1, m.p, (unsigned)m.len);
            free(m.p);
        }
        if (it->xmp) {
            static const char id[] = "http://ns.adobe.com/xap/1.0/";
            Buf m = { 0 };
            buf_add(&m, id, sizeof id);
            buf_add(&m, CFDataGetBytePtr(it->xmp), (size_t)CFDataGetLength(it->xmp));
            if (!m.failed && m.len < 65500) jpeg_write_marker(&c, JPEG_APP0 + 1, m.p, (unsigned)m.len);
            free(m.p);
        }
        if (icc && !srgb && !gray) jpeg_write_icc_profile(&c, CFDataGetBytePtr(icc), (unsigned)CFDataGetLength(icc));
        row = malloc(r.w * (size_t)comps);
        if (!row) longjmp(err.jump, 1);
        for (size_t y = 0; y < r.h; y++) {
            const uint8_t *in = r.data + y * r.w * (size_t)r.channels;
            for (size_t x = 0; x < r.w; x++, in += r.channels) {
                unsigned a = alpha ? in[r.channels - 1] : 255;
                /* no alpha in JPEG: transparent parts become white */
                for (int k = 0; k < comps; k++)
                    row[x * (size_t)comps + (size_t)k] = cmyk ? (uint8_t)(255 - in[k])   /* Adobe: inverted */
                                                              : (uint8_t)((in[k] * a + 255 * (255 - a) + 127) / 255);
            }
            JSAMPROW rp = (JSAMPROW)row;
            jpeg_write_scanlines(&c, &rp, 1);
        }
        jpeg_finish_compress(&c);
        buf_add(out, mem, memlen);
        ok = !out->failed;
    }
    jpeg_destroy_compress(&c);
    free(mem);
    free((void *)row);
    free(exif.p);
    free(r.data);
    if (icc) CFRelease(icc);
    return ok;
}
