/* ImageIO of pearOS: shared declarations.  BSD-2-Clause. */
#ifndef PEAR_IMAGEIO_INTERNAL_H
#define PEAR_IMAGEIO_INTERNAL_H

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define IIO_HIDDEN __attribute__((visibility("hidden")))
#define IIO_MAX_PIXELS ((size_t)1 << 28)   /* 268 million pixels: larger headers are refused */

/* ---- growable byte buffer (writers) */
typedef struct { uint8_t *p; size_t len, cap, pos; bool failed; } Buf;
IIO_HIDDEN void buf_add(Buf *b, const void *data, size_t n);
IIO_HIDDEN void buf_write_at(Buf *b, const void *data, size_t n);  /* at b->pos, growing */

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[1] << 8 | p[0]); }
static inline uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }

/* ---- property dictionaries */
IIO_HIDDEN CFMutableDictionaryRef dict_new(void);
IIO_HIDDEN CFMutableDictionaryRef dict_sub(CFMutableDictionaryRef d, CFStringRef key);  /* creates it */
IIO_HIDDEN void dict_int(CFMutableDictionaryRef d, CFStringRef key, long v);
IIO_HIDDEN void dict_float(CFMutableDictionaryRef d, CFStringRef key, double v);
IIO_HIDDEN void dict_bool(CFMutableDictionaryRef d, CFStringRef key, bool v);
IIO_HIDDEN void dict_cstr(CFMutableDictionaryRef d, CFStringRef key, const void *s, size_t n);
IIO_HIDDEN void array_int(CFMutableArrayRef a, long v);
IIO_HIDDEN bool dict_get_double(CFDictionaryRef d, CFStringRef key, double *out);

/* ---- decoded pixels */
typedef struct {
    size_t w, h, bpc, bpp, bpr;
    CGBitmapInfo info;
    CGColorSpaceRef cs;   /* owned */
    uint8_t *data;        /* owned, malloc */
} Pix;
IIO_HIDDEN bool pix_alloc(Pix *px, size_t w, size_t h, size_t bpc, size_t bpp, CGBitmapInfo info);
IIO_HIDDEN CGImageRef pix_image(Pix *px);   /* consumes px */
IIO_HIDDEN CGColorSpaceRef cs_srgb(void);
IIO_HIDDEN CGColorSpaceRef cs_gray(void);
IIO_HIDDEN CGColorSpaceRef cs_cmyk(void);
IIO_HIDDEN CGColorSpaceRef cs_from_icc(const uint8_t *p, size_t n, size_t components, CFStringRef *name);

/* ---- a parsed picture file */
typedef struct Doc Doc;
typedef struct Format {
    const char *uti;
    bool (*sniff)(const uint8_t *p, size_t n);
    /* fills count, container and props[]; false when the file cannot be read (damaged, truncated) */
    bool (*parse)(Doc *d);
    CGImageRef (*image)(Doc *d, size_t index);
    void (*close)(Doc *d);
} Format;

struct Doc {
    const uint8_t *data;
    size_t len;
    const Format *fmt;
    size_t count;
    CFMutableDictionaryRef container;
    CFMutableDictionaryRef *props;
    void *priv;
};
IIO_HIDDEN bool doc_frames(Doc *d, size_t count);  /* allocate props[count] */

IIO_HIDDEN extern const Format fmt_png, fmt_jpeg, fmt_gif, fmt_tiff, fmt_bmp, fmt_icns, fmt_heic, fmt_webp, fmt_ico;

IIO_HIDDEN CGImageRef png_decode(const uint8_t *p, size_t n);
IIO_HIDDEN bool png_props(const uint8_t *p, size_t n, CFMutableDictionaryRef props);

/* the common keys every format fills: ColorModel, Depth, PixelWidth, PixelHeight, HasAlpha, ProfileName */
IIO_HIDDEN void props_basic(CFMutableDictionaryRef p, CFStringRef model, long depth, long w, long h, bool alpha);

/* ---- EXIF (a TIFF block) */
IIO_HIDDEN bool exif_read(const uint8_t *p, size_t n, CFMutableDictionaryRef props);
IIO_HIDDEN void exif_thumbnail(const uint8_t *p, size_t n, const uint8_t **jpeg, size_t *len);
/* props: the image properties ({TIFF}, {Exif}, {GPS}, Orientation, DPI); w, h: the size written */
IIO_HIDDEN void exif_write(Buf *out, CFDictionaryRef props, size_t w, size_t h, bool gray);
/* only the Exif and GPS directories, at the end of a little-endian TIFF file held by `out` */
IIO_HIDDEN void exif_append(Buf *out, CFDictionaryRef props, size_t w, size_t h, uint32_t *exif_at, uint32_t *gps_at);

/* ---- pixels of a CGImage for the writers: straight (not premultiplied) alpha, big enough for every format */
typedef struct {
    size_t w, h;
    int channels;   /* 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA */
    int depth;      /* 8 or 16 (host order) */
    uint8_t *data;  /* w * channels * depth/8 per row, owned */
} Raw;
IIO_HIDDEN bool raw_from_image(CGImageRef img, Raw *r, bool allow16, bool force_rgb);
IIO_HIDDEN void raw_orient(Raw *r, int orientation);

typedef struct {
    CGImageRef image;
    CFDictionaryRef props;   /* may be NULL */
    CFDataRef xmp;           /* may be NULL: the packet of CGImageDestinationAddImageAndMetadata */
} Item;
/* CMYK pictures stay CMYK in JPEG and TIFF: 4 samples of 8 bits, 0 = no ink */
IIO_HIDDEN bool raw_cmyk(CGImageRef img, Raw *r);
IIO_HIDDEN bool png_write(Buf *out, const Item *it);
IIO_HIDDEN bool jpeg_write(Buf *out, const Item *it, double quality);
IIO_HIDDEN bool tiff_write(Buf *out, const Item *items, size_t count);
IIO_HIDDEN bool gif_write(Buf *out, const Item *items, size_t count, CFDictionaryRef file_props);
IIO_HIDDEN bool bmp_write(Buf *out, const Item *it);
IIO_HIDDEN bool icns_write(Buf *out, const Item *items, size_t count);
IIO_HIDDEN CFDataRef icc_of(CGImageRef img, bool *srgb);

/* ---- CF objects */
IIO_HIDDEN CFTypeID iio_class(const char *name, void (*finalize)(CFTypeRef));
IIO_HIDDEN void *iio_instance(CFTypeID type, size_t extra);
#define IIO_BASE_SIZE 16   /* CFRuntimeBase */

/* source internals used by the destination and by metadata */
IIO_HIDDEN CGImageMetadataRef metadata_from_properties(CFDictionaryRef props);

#endif
