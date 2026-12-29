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

static CGImageRef image(Doc *d, size_t index) {
    (void)index;
    Info in = { 0 };
    scan_markers(d->data, d->len, &in);
    struct jpeg_decompress_struct c;
    Err err = { .damaged = false };
    Pix px = { 0 };
    uint8_t *volatile row = NULL;
    c.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = on_error;
    err.mgr.emit_message = on_message;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&c);
        free((void *)row);
        free(px.data);
        free(in.icc.p);
        return NULL;
    }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, d->data, d->len);
    jpeg_read_header(&c, TRUE);
    int comps = c.num_components;
    c.out_color_space = comps == 1 ? JCS_GRAYSCALE : comps == 4 ? JCS_CMYK : JCS_RGB;
    jpeg_start_decompress(&c);
    size_t bpp = comps == 1 ? 8 : 32;
    uint32_t info = comps == 3 ? kCGImageAlphaNoneSkipLast : kCGImageAlphaNone;
    if (!pix_alloc(&px, c.output_width, c.output_height, 8, bpp, info)) longjmp(err.jump, 1);
    row = malloc((size_t)c.output_width * (size_t)c.output_components);
    if (!row) longjmp(err.jump, 1);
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
    if (in.icc.len) px.cs = cs_from_icc(in.icc.p, in.icc.len, (size_t)comps, NULL);
    free(in.icc.p);
    if (!px.cs) px.cs = comps == 1 ? cs_gray() : comps == 4 ? cs_cmyk() : cs_srgb();
    return pix_image(&px);
}

const Format fmt_jpeg = { "public.jpeg", sniff, parse, image, NULL };

/* ---- writing */
bool jpeg_write(Buf *out, const Item *it, double quality) {
    Raw r;
    bool cmyk = raw_cmyk(it->image, &r);
    if (!cmyk && !raw_from_image(it->image, &r, false, false)) return false;
    bool gray = r.channels <= 2;
    bool alpha = !cmyk && (r.channels == 2 || r.channels == 4);
    int comps = cmyk ? 4 : gray ? 1 : 3;
    Buf exif = { 0 };
    exif_write(&exif, it->props, r.w, r.h, gray);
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
        jpeg_set_quality(&c, quality < 0 ? 80 : (int)(quality * 100 + 0.5), TRUE);
        double dx = 72, dy = 72;
        bool unit = dict_get_double(it->props, kCGImagePropertyDPIWidth, &dx);
        dict_get_double(it->props, kCGImagePropertyDPIHeight, &dy);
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
