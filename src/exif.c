/* EXIF: the TIFF directory block inside JPEG and PNG files, read and written.  BSD-2-Clause. */
#include "internal.h"
#include <math.h>

enum { IFD0, EXIF, GPS };
enum { AUTO, ALWAYS_ARRAY, VERSION, COMMENT, DEGREES };

typedef struct { int ifd; uint16_t tag, type; int how; const CFStringRef *key; } Tag;
/* type: the TIFF type written (1 byte, 2 ascii, 3 short, 4 long, 5 rational, 7 undefined, 10 signed rational) */
static const Tag tags[] = {
    { IFD0, 0x010e, 2, AUTO, &kCGImagePropertyTIFFImageDescription },
    { IFD0, 0x010f, 2, AUTO, &kCGImagePropertyTIFFMake },
    { IFD0, 0x0110, 2, AUTO, &kCGImagePropertyTIFFModel },
    { IFD0, 0x0112, 3, AUTO, &kCGImagePropertyTIFFOrientation },
    { IFD0, 0x011a, 5, AUTO, &kCGImagePropertyTIFFXResolution },
    { IFD0, 0x011b, 5, AUTO, &kCGImagePropertyTIFFYResolution },
    { IFD0, 0x0128, 3, AUTO, &kCGImagePropertyTIFFResolutionUnit },
    { IFD0, 0x0131, 2, AUTO, &kCGImagePropertyTIFFSoftware },
    { IFD0, 0x0132, 2, AUTO, &kCGImagePropertyTIFFDateTime },
    { IFD0, 0x013b, 2, AUTO, &kCGImagePropertyTIFFArtist },
    { IFD0, 0x8298, 2, AUTO, &kCGImagePropertyTIFFCopyright },
    { EXIF, 0x829a, 5, AUTO, &kCGImagePropertyExifExposureTime },
    { EXIF, 0x829d, 5, AUTO, &kCGImagePropertyExifFNumber },
    { EXIF, 0x8822, 3, AUTO, &kCGImagePropertyExifExposureProgram },
    { EXIF, 0x8827, 3, ALWAYS_ARRAY, &kCGImagePropertyExifISOSpeedRatings },
    { EXIF, 0x9000, 7, VERSION, &kCGImagePropertyExifVersion },
    { EXIF, 0x9003, 2, AUTO, &kCGImagePropertyExifDateTimeOriginal },
    { EXIF, 0x9004, 2, AUTO, &kCGImagePropertyExifDateTimeDigitized },
    { EXIF, 0x9010, 2, AUTO, &kCGImagePropertyExifOffsetTime },
    { EXIF, 0x9011, 2, AUTO, &kCGImagePropertyExifOffsetTimeOriginal },
    { EXIF, 0x9201, 10, AUTO, &kCGImagePropertyExifShutterSpeedValue },
    { EXIF, 0x9202, 5, AUTO, &kCGImagePropertyExifApertureValue },
    { EXIF, 0x9203, 10, AUTO, &kCGImagePropertyExifBrightnessValue },
    { EXIF, 0x9204, 10, AUTO, &kCGImagePropertyExifExposureBiasValue },
    { EXIF, 0x9205, 5, AUTO, &kCGImagePropertyExifMaxApertureValue },
    { EXIF, 0x9207, 3, AUTO, &kCGImagePropertyExifMeteringMode },
    { EXIF, 0x9209, 3, AUTO, &kCGImagePropertyExifFlash },
    { EXIF, 0x920a, 5, AUTO, &kCGImagePropertyExifFocalLength },
    { EXIF, 0x9286, 7, COMMENT, &kCGImagePropertyExifUserComment },
    { EXIF, 0x9290, 2, AUTO, &kCGImagePropertyExifSubsecTime },
    { EXIF, 0x9291, 2, AUTO, &kCGImagePropertyExifSubsecTimeOriginal },
    { EXIF, 0xa000, 7, VERSION, &kCGImagePropertyExifFlashPixVersion },
    { EXIF, 0xa001, 3, AUTO, &kCGImagePropertyExifColorSpace },
    { EXIF, 0xa002, 4, AUTO, &kCGImagePropertyExifPixelXDimension },
    { EXIF, 0xa003, 4, AUTO, &kCGImagePropertyExifPixelYDimension },
    { EXIF, 0xa402, 3, AUTO, &kCGImagePropertyExifExposureMode },
    { EXIF, 0xa403, 3, AUTO, &kCGImagePropertyExifWhiteBalance },
    { EXIF, 0xa405, 3, AUTO, &kCGImagePropertyExifFocalLenIn35mmFilm },
    { EXIF, 0xa406, 3, AUTO, &kCGImagePropertyExifSceneCaptureType },
    { EXIF, 0xa433, 2, AUTO, &kCGImagePropertyExifLensMake },
    { EXIF, 0xa434, 2, AUTO, &kCGImagePropertyExifLensModel },
    { GPS, 0x0000, 1, AUTO, &kCGImagePropertyGPSVersion },
    { GPS, 0x0001, 2, AUTO, &kCGImagePropertyGPSLatitudeRef },
    { GPS, 0x0002, 5, DEGREES, &kCGImagePropertyGPSLatitude },
    { GPS, 0x0003, 2, AUTO, &kCGImagePropertyGPSLongitudeRef },
    { GPS, 0x0004, 5, DEGREES, &kCGImagePropertyGPSLongitude },
    { GPS, 0x0005, 1, AUTO, &kCGImagePropertyGPSAltitudeRef },
    { GPS, 0x0006, 5, AUTO, &kCGImagePropertyGPSAltitude },
    { GPS, 0x0010, 2, AUTO, &kCGImagePropertyGPSImgDirectionRef },
    { GPS, 0x0011, 5, AUTO, &kCGImagePropertyGPSImgDirection },
    { GPS, 0x001d, 2, AUTO, &kCGImagePropertyGPSDateStamp },
};
#define NTAGS (sizeof tags / sizeof *tags)

static const int sizes[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8 };

typedef struct { const uint8_t *p; size_t n; bool big; } Tiff;
static uint16_t r16(const Tiff *t, const uint8_t *p) { return t->big ? be16(p) : le16(p); }
static uint32_t r32(const Tiff *t, const uint8_t *p) { return t->big ? be32(p) : le32(p); }

static bool open_block(const uint8_t *p, size_t n, Tiff *t) {
    if (n < 8) return false;
    t->p = p;
    t->n = n;
    t->big = p[0] == 'M';
    return (p[0] == 'I' || p[0] == 'M') && p[0] == p[1] && r16(t, p + 2) == 42;
}

static double number(const Tiff *t, int type, const uint8_t *d, uint32_t i) {
    switch (type) {
    case 1: case 7: return d[i];
    case 3: return r16(t, d + 2 * i);
    case 4: return r32(t, d + 4 * i);
    case 8: return (int16_t)r16(t, d + 2 * i);
    case 9: return (int32_t)r32(t, d + 4 * i);
    case 5: {
        double den = r32(t, d + 8 * i + 4);
        return den ? r32(t, d + 8 * i) / den : 0;
    }
    case 10: {
        double den = (int32_t)r32(t, d + 8 * i + 4);
        return den ? (int32_t)r32(t, d + 8 * i) / den : 0;
    }
    default: return 0;
    }
}

static CFNumberRef cfnumber(int type, double v) {
    if (type == 5 || type == 10 || type == 11 || type == 12) return CFNumberCreate(NULL, kCFNumberDoubleType, &v);
    long l = (long)v;
    return CFNumberCreate(NULL, kCFNumberLongType, &l);
}

static void value(const Tiff *t, const Tag *tag, int type, uint32_t count, const uint8_t *d, CFMutableDictionaryRef dict) {
    CFStringRef key = *tag->key;
    if (tag->how == VERSION) {
        CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        if (count == 4) {
            array_int(a, (d[0] - '0') * 10 + (d[1] - '0'));
            array_int(a, d[2] - '0');
            if (d[3] != '0') array_int(a, d[3] - '0');
            else array_int(a, 0);
            if (d[3] == '0') CFArrayRemoveValueAtIndex(a, 2);
        }
        CFDictionarySetValue(dict, key, a);
        CFRelease(a);
    } else if (tag->how == COMMENT) {
        if (count >= 8) dict_cstr(dict, key, d + 8, count - 8);
    } else if (tag->how == DEGREES && count == 3) {
        dict_float(dict, key, number(t, type, d, 0) + number(t, type, d, 1) / 60 + number(t, type, d, 2) / 3600);
    } else if (type == 2) {
        dict_cstr(dict, key, d, count);
    } else if (count == 1 && tag->how != ALWAYS_ARRAY) {
        CFNumberRef v = cfnumber(type, number(t, type, d, 0));
        CFDictionarySetValue(dict, key, v);
        CFRelease(v);
    } else {
        CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (uint32_t i = 0; i < count && i < 1024; i++) {
            CFNumberRef v = cfnumber(type, number(t, type, d, i));
            CFArrayAppendValue(a, v);
            CFRelease(v);
        }
        CFDictionarySetValue(dict, key, a);
        CFRelease(a);
    }
}

/* returns the offset of the next directory */
static uint32_t read_ifd(const Tiff *t, uint32_t at, int which, CFMutableDictionaryRef props, uint32_t sub[2]) {
    if (at < 8 || at + 2 > t->n) return 0;
    uint16_t n = r16(t, t->p + at);
    if ((size_t)at + 2 + 12 * (size_t)n > t->n) return 0;
    CFStringRef name = which == IFD0 ? kCGImagePropertyTIFFDictionary
                     : which == EXIF ? kCGImagePropertyExifDictionary : kCGImagePropertyGPSDictionary;
    for (uint16_t i = 0; i < n; i++) {
        const uint8_t *e = t->p + at + 2 + 12 * i;
        uint16_t tag = r16(t, e), type = r16(t, e + 2);
        uint32_t count = r32(t, e + 4);
        if (type == 0 || type > 12 || !count || count > t->n) continue;
        size_t bytes = (size_t)count * (size_t)sizes[type];
        const uint8_t *d = e + 8;
        if (bytes > 4) {
            uint32_t off = r32(t, e + 8);
            if (off > t->n || bytes > t->n - off) continue;
            d = t->p + off;
        }
        if (which == IFD0 && sub && tag == 0x8769) { sub[0] = r32(t, e + 8); continue; }
        if (which == IFD0 && sub && tag == 0x8825) { sub[1] = r32(t, e + 8); continue; }
        for (size_t k = 0; k < NTAGS; k++)
            if (tags[k].ifd == which && tags[k].tag == tag)
                value(t, &tags[k], type, count, d, dict_sub(props, name));
    }
    size_t next = (size_t)at + 2 + 12 * (size_t)n;
    return next + 4 <= t->n ? r32(t, t->p + next) : 0;
}

bool exif_read(const uint8_t *p, size_t n, CFMutableDictionaryRef props) {
    Tiff t;
    if (!open_block(p, n, &t)) return false;
    uint32_t sub[2] = { 0, 0 };
    read_ifd(&t, r32(&t, p + 4), IFD0, props, sub);
    if (sub[0]) read_ifd(&t, sub[0], EXIF, props, NULL);
    if (sub[1]) read_ifd(&t, sub[1], GPS, props, NULL);
    CFDictionaryRef tiff = CFDictionaryGetValue(props, kCGImagePropertyTIFFDictionary);
    if (tiff) {
        CFTypeRef o = CFDictionaryGetValue(tiff, kCGImagePropertyTIFFOrientation);
        if (o) CFDictionarySetValue(props, kCGImagePropertyOrientation, o);
        double unit = 2, x = 0, y = 0;
        dict_get_double(tiff, kCGImagePropertyTIFFResolutionUnit, &unit);
        if (unit > 1 && dict_get_double(tiff, kCGImagePropertyTIFFXResolution, &x) &&
            dict_get_double(tiff, kCGImagePropertyTIFFYResolution, &y)) {
            double k = unit == 3 ? 2.54 : 1;
            dict_float(props, kCGImagePropertyDPIWidth, x * k);
            dict_float(props, kCGImagePropertyDPIHeight, y * k);
        }
    }
    return true;
}

void exif_thumbnail(const uint8_t *p, size_t n, const uint8_t **jpeg, size_t *len) {
    Tiff t;
    if (!open_block(p, n, &t)) return;
    uint32_t at = r32(&t, p + 4);
    if (at < 8 || at + 2 > n) return;
    size_t next = (size_t)at + 2 + 12 * (size_t)r16(&t, p + at);
    if (next + 4 > n) return;
    at = r32(&t, p + next);
    if (at < 8 || (size_t)at + 2 > n) return;
    uint16_t count = r16(&t, p + at);
    uint32_t off = 0, l = 0;
    for (uint16_t i = 0; i < count && (size_t)at + 14 + 12 * (size_t)i <= n; i++) {
        const uint8_t *e = p + at + 2 + 12 * i;
        if (r16(&t, e) == 0x0201) off = r32(&t, e + 8);
        if (r16(&t, e) == 0x0202) l = r32(&t, e + 8);
    }
    if (off && l && off <= n && l <= n - off) {
        *jpeg = p + off;
        *len = l;
    }
}

/* ---- writing (little endian) */
typedef struct { uint16_t tag, type; uint32_t count; Buf data; } Field;
typedef struct { Field f[64]; int n; } Ifd;

static void le(Buf *b, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; i++) {
        uint8_t c = (uint8_t)(v >> (8 * i));
        buf_add(b, &c, 1);
    }
}

static void rational(Buf *b, double v, bool sign) {
    int64_t den = 1;
    while (den < 1000000 && fabs(v * (double)den - llround(v * (double)den)) > 1e-7) den *= 10;
    le(b, (uint64_t)(sign ? llround(v * (double)den) : llround(fabs(v) * (double)den)), 4);
    le(b, (uint64_t)den, 4);
}

static void field(Ifd *ifd, const Tag *tag, CFTypeRef v) {
    if (ifd->n >= 64) return;
    Field *f = &ifd->f[ifd->n];
    memset(f, 0, sizeof *f);
    f->tag = tag->tag;
    f->type = tag->type;
    if (tag->how == VERSION) {
        if (CFGetTypeID(v) != CFArrayGetTypeID() || CFArrayGetCount(v) < 2) return;
        long part[3] = { 0, 0, 0 };
        for (CFIndex i = 0; i < CFArrayGetCount(v) && i < 3; i++)
            CFNumberGetValue(CFArrayGetValueAtIndex(v, i), kCFNumberLongType, &part[i]);
        char s[4] = { (char)('0' + part[0] / 10), (char)('0' + part[0] % 10), (char)('0' + part[1]), (char)('0' + part[2]) };
        buf_add(&f->data, s, 4);
        f->count = 4;
    } else if (tag->type == 2 || tag->how == COMMENT) {
        if (CFGetTypeID(v) != CFStringGetTypeID()) return;
        char s[2048];
        if (!CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8)) return;
        if (tag->how == COMMENT) buf_add(&f->data, "ASCII\0\0\0", 8);
        buf_add(&f->data, s, strlen(s) + (tag->how == COMMENT ? 0 : 1));
        f->count = (uint32_t)f->data.len;
    } else {
        CFIndex count = CFGetTypeID(v) == CFArrayGetTypeID() ? CFArrayGetCount(v) : 1;
        for (CFIndex i = 0; i < count && i < 1024; i++) {
            CFTypeRef n = CFGetTypeID(v) == CFArrayGetTypeID() ? CFArrayGetValueAtIndex(v, i) : v;
            double d = 0;
            if (CFGetTypeID(n) != CFNumberGetTypeID() || !CFNumberGetValue(n, kCFNumberDoubleType, &d)) return;
            if (tag->how == DEGREES) {
                d = fabs(d);
                double deg = floor(d), min = floor((d - deg) * 60);
                rational(&f->data, deg, false);
                rational(&f->data, min, false);
                rational(&f->data, (d - deg - min / 60) * 3600, false);
                f->count = 3;
            } else if (tag->type == 5 || tag->type == 10) {
                rational(&f->data, d, tag->type == 10);
                f->count++;
            } else {
                le(&f->data, (uint64_t)llround(d), sizes[tag->type]);
                f->count++;
            }
        }
    }
    if (f->count) ifd->n++;
}

static int by_tag(const void *a, const void *b) { return ((const Field *)a)->tag - ((const Field *)b)->tag; }

static void number_field(Ifd *ifd, uint16_t tag, uint16_t type, uint32_t v) {
    Field *f = &ifd->f[ifd->n++];
    memset(f, 0, sizeof *f);
    f->tag = tag;
    f->type = type;
    f->count = 1;
    le(&f->data, v, sizes[type]);
}

static size_t ifd_size(const Ifd *ifd) {
    size_t n = 2 + 12 * (size_t)ifd->n + 4;
    for (int i = 0; i < ifd->n; i++)
        if (ifd->f[i].data.len > 4) n += (ifd->f[i].data.len + 1) & ~(size_t)1;
    return n;
}

static void emit(Buf *out, Ifd *ifd) {
    qsort(ifd->f, (size_t)ifd->n, sizeof *ifd->f, by_tag);
    size_t data_at = out->len + 2 + 12 * (size_t)ifd->n + 4;
    Buf data = { 0 };
    le(out, (uint64_t)ifd->n, 2);
    for (int i = 0; i < ifd->n; i++) {
        Field *f = &ifd->f[i];
        le(out, f->tag, 2);
        le(out, f->type, 2);
        le(out, f->count, 4);
        if (f->data.len > 4) {
            le(out, data_at + data.len, 4);
            buf_add(&data, f->data.p, f->data.len);
            if (data.len & 1) buf_add(&data, "", 1);
        } else {
            uint8_t v[4] = { 0 };
            memcpy(v, f->data.p, f->data.len);
            buf_add(out, v, 4);
        }
        free(f->data.p);
    }
    le(out, 0, 4);
    buf_add(out, data.p, data.len);
    free(data.p);
}

/* the fields of the three directories from the image properties */
static void collect(Ifd *ifd, CFDictionaryRef props) {
    CFStringRef names[3] = { kCGImagePropertyTIFFDictionary, kCGImagePropertyExifDictionary, kCGImagePropertyGPSDictionary };
    CFTypeRef orientation = props ? CFDictionaryGetValue(props, kCGImagePropertyOrientation) : NULL;
    for (size_t k = 0; props && k < NTAGS; k++) {
        CFDictionaryRef d = CFDictionaryGetValue(props, names[tags[k].ifd]);
        CFTypeRef v = d && CFGetTypeID(d) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(d, *tags[k].key) : NULL;
        if (tags[k].ifd == IFD0 && tags[k].tag == 0x0112 && orientation) v = orientation;
        /* the size is that of the picture written */
        if (tags[k].ifd == EXIF && (tags[k].tag == 0xa002 || tags[k].tag == 0xa003)) v = NULL;
        if (v) field(&ifd[tags[k].ifd], &tags[k], v);
    }
}

void exif_append(Buf *out, CFDictionaryRef props, size_t w, size_t h, uint32_t *exif_at, uint32_t *gps_at) {
    Ifd *ifd = calloc(3, sizeof *ifd);
    if (!ifd) return;
    collect(ifd, props);
    for (int i = 0; i < ifd[IFD0].n; i++) free(ifd[IFD0].f[i].data.p);   /* the TIFF writer has its own */
    number_field(&ifd[EXIF], 0xa002, 4, (uint32_t)w);
    number_field(&ifd[EXIF], 0xa003, 4, (uint32_t)h);
    bool gps = ifd[GPS].n > 0;
    if (out->len & 1) buf_add(out, "", 1);
    *exif_at = (uint32_t)out->len;
    emit(out, &ifd[EXIF]);
    if (gps) {
        if (out->len & 1) buf_add(out, "", 1);
        *gps_at = (uint32_t)out->len;
        emit(out, &ifd[GPS]);
    }
    free(ifd);
}

void exif_write(Buf *out, CFDictionaryRef props, size_t w, size_t h, bool gray) {
    Ifd *ifd = calloc(3, sizeof *ifd);
    if (!ifd) return;
    collect(ifd, props);
    static const Tag color = { EXIF, 0xa001, 3, AUTO, NULL };
    bool have_color = false;
    for (int i = 0; i < ifd[EXIF].n; i++) have_color |= ifd[EXIF].f[i].tag == color.tag;
    if (!have_color && !gray) number_field(&ifd[EXIF], 0xa001, 3, 1);
    number_field(&ifd[EXIF], 0xa002, 4, (uint32_t)w);
    number_field(&ifd[EXIF], 0xa003, 4, (uint32_t)h);
    bool gps = ifd[GPS].n > 0;
    int exif_slot = ifd[IFD0].n;
    number_field(&ifd[IFD0], 0x8769, 4, 0);
    int gps_slot = ifd[IFD0].n;
    if (gps) number_field(&ifd[IFD0], 0x8825, 4, 0);
    uint32_t exif_at = (uint32_t)(8 + ifd_size(&ifd[IFD0]));
    uint32_t gps_at = exif_at + (uint32_t)ifd_size(&ifd[EXIF]);
    ifd[IFD0].f[exif_slot].data.len = 0;
    le(&ifd[IFD0].f[exif_slot].data, exif_at, 4);
    if (gps) {
        ifd[IFD0].f[gps_slot].data.len = 0;
        le(&ifd[IFD0].f[gps_slot].data, gps_at, 4);
    }
    buf_add(out, "II*\0\x08\0\0\0", 8);
    emit(out, &ifd[IFD0]);
    emit(out, &ifd[EXIF]);
    if (gps) emit(out, &ifd[GPS]);
    free(ifd);
}
