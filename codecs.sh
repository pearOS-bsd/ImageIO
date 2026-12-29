#!/bin/sh
# The open-source codecs ImageIO is built on, from pinned upstream releases, as static libraries.
# usage: codecs.sh OUT      (macOS; ARCH, default x86_64)      BSD-2-Clause
# Apple's ImageIO carries its own libPng, libJPEG, libTIFF and libGIF builds of the same projects.
set -eu
mkdir -p "$1"
OUT=$(cd "$1" && pwd)
ARCH=${ARCH:-x86_64}
SDK=$(xcrun --sdk macosx --show-sdk-path)
CC="$(xcrun --sdk macosx --find clang) -arch $ARCH -mmacosx-version-min=${MINOS:-26.0} -isysroot $SDK -O2 -fPIC -fvisibility=hidden -w"
mkdir -p "$OUT/src" "$OUT/lib" "$OUT/include" "$OUT/licences"

# fetch NAME URL SHA256
fetch() {
	[ -d "$OUT/src/$1" ] && return 0
	curl -fsSL --retry 3 --connect-timeout 30 --max-time 600 -o "$OUT/src/$1.tar.gz" "$2"
	got=$(shasum -a 256 "$OUT/src/$1.tar.gz" | cut -d' ' -f1)
	[ "$got" = "$3" ] || { echo "codecs.sh: $1: wrong checksum $got" >&2; exit 1; }
	mkdir -p "$OUT/src/$1.tmp"
	tar -C "$OUT/src/$1.tmp" --strip-components 1 -xzf "$OUT/src/$1.tar.gz"
	mv "$OUT/src/$1.tmp" "$OUT/src/$1"
}

# compile NAME SRCDIR "FLAGS" file...
compile() {
	name=$1
	dir=$2
	flags=$3
	shift 3
	mkdir -p "$OUT/obj/$name"
	for f in "$@"; do
		$CC $flags -c "$dir/$f.c" -o "$OUT/obj/$name/$f.o"
	done
	rm -f "$OUT/lib/lib$name.a"
	xcrun ar rcs "$OUT/lib/lib$name.a" "$OUT/obj/$name"/*.o
}

fetch jpeg https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/2.1.5.1.tar.gz \
	61846251941e5791005fb7face196eec24541fce04f12570c308557529e92c75
fetch png https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.50.tar.gz \
	71158e53cfdf2877bc99bcab33641d78df3f48e6e0daad030afe9cb8c031aa46
fetch tiff https://download.osgeo.org/libtiff/tiff-4.7.0.tar.gz \
	67160e3457365ab96c5b3286a0903aa6e78bdc44c4bc737d2e486bcecb6ba976
fetch webp https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.5.0.tar.gz \
	7d6fab70cf844bf6769077bd5d7a74893f8ffd4dfb42861745750c63c2a5c92c
fetch gif https://sourceforge.net/projects/giflib/files/giflib-5.2.2.tar.gz/download \
	be7ffbd057cadebe2aa144542fd90c6838c6a083b5e8a9048b8ee3b66b29d5fb

# libjpeg-turbo (IJG and BSD licences), without the assembly
J=$OUT/src/jpeg
cat > "$OUT/include/jconfig.h" <<'END'
#define JPEG_LIB_VERSION 62
#define LIBJPEG_TURBO_VERSION 2.1.5.1
#define LIBJPEG_TURBO_VERSION_NUMBER 2001005
#define C_ARITH_CODING_SUPPORTED 1
#define D_ARITH_CODING_SUPPORTED 1
#define MEM_SRCDST_SUPPORTED 1
#define BITS_IN_JSAMPLE 8
END
cat > "$OUT/include/jconfigint.h" <<'END'
#define BUILD "20261229"
#define HIDDEN __attribute__((visibility("hidden")))
#define INLINE __inline__ __attribute__((always_inline))
#define THREAD_LOCAL __thread
#define PACKAGE_NAME "libjpeg-turbo"
#define VERSION "2.1.5.1"
#define SIZEOF_SIZE_T 8
#define HAVE_BUILTIN_CTZL 1
#define FALLTHROUGH __attribute__((fallthrough));
END
sed -e 's/@COPYRIGHT_YEAR@/1991-2023/g' "$J/jversion.h.in" > "$OUT/include/jversion.h"
cp "$J/jpeglib.h" "$J/jmorecfg.h" "$J/jerror.h" "$OUT/include/"
compile jpeg "$J" "-I$OUT/include -I$J" \
	jaricom jcapimin jcapistd jcarith jccoefct jccolor jcdctmgr jchuff jcicc jcinit jcmainct jcmarker jcmaster \
	jcomapi jcparam jcphuff jcprepct jcsample jctrans jdapimin jdapistd jdarith jdatadst jdatasrc jdcoefct jdcolor \
	jddctmgr jdhuff jdicc jdinput jdmainct jdmarker jdmaster jdmerge jdphuff jdpostct jdsample jdtrans jerror \
	jfdctflt jfdctfst jfdctint jidctflt jidctfst jidctint jidctred jquant1 jquant2 jutils jmemmgr jmemnobs jsimd_none
cp "$J/LICENSE.md" "$OUT/licences/libjpeg-turbo.LICENSE"
cp "$J/README.ijg" "$OUT/licences/libjpeg.README.ijg"

# libpng (PNG Reference Library License)
P=$OUT/src/png
cp "$P/scripts/pnglibconf.h.prebuilt" "$OUT/include/pnglibconf.h"
cp "$P/png.h" "$P/pngconf.h" "$OUT/include/"
compile png "$P" "-I$OUT/include -I$P -DPNG_ARM_NEON_OPT=0" \
	png pngerror pngget pngmem pngpread pngread pngrio pngrtran pngrutil pngset pngtrans pngwio pngwrite pngwtran pngwutil
cp "$P/LICENSE" "$OUT/licences/libpng.LICENSE"

# libtiff (libtiff licence)
T=$OUT/src/tiff/libtiff
cat > "$OUT/include/tif_config.h" <<'END'
#include "tiffconf.h"
#define HAVE_ASSERT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_FSEEKO 1
#define SIZEOF_SIZE_T 8
#define STRIP_SIZE_DEFAULT 8192
#define TIFF_MAX_DIR_COUNT 1048576
#define TIFF_SIZE_FORMAT "zu"
#define TIFF_SSIZE_FORMAT PRId64
END
cat > "$OUT/include/tiffconf.h" <<'END'
#ifndef _TIFFCONF_
#define _TIFFCONF_
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#define TIFF_INT16_T int16_t
#define TIFF_INT32_T int32_t
#define TIFF_INT64_T int64_t
#define TIFF_INT8_T int8_t
#define TIFF_UINT16_T uint16_t
#define TIFF_UINT32_T uint32_t
#define TIFF_UINT64_T uint64_t
#define TIFF_UINT8_T uint8_t
#define TIFF_SSIZE_T ptrdiff_t
#define HAVE_IEEEFP 1
#define HOST_FILLORDER FILLORDER_MSB2LSB
#define HOST_BIGENDIAN 0
#define CCITT_SUPPORT 1
#define JPEG_SUPPORT 1
#define LOGLUV_SUPPORT 1
#define LZW_SUPPORT 1
#define NEXT_SUPPORT 1
#define PACKBITS_SUPPORT 1
#define THUNDER_SUPPORT 1
#define ZIP_SUPPORT 1
#define STRIPCHOP_DEFAULT TIFF_STRIPCHOP
#define SUBIFD_SUPPORT 1
#define DEFAULT_EXTRASAMPLE_AS_ALPHA 1
#define CHECK_JPEG_YCBCR_SUBSAMPLING 1
#define MDI_SUPPORT 1
#define COLORIMETRY_SUPPORT
#define YCBCR_SUPPORT
#define CMYK_SUPPORT
#define ICC_SUPPORT
#define PHOTOSHOP_SUPPORT
#define IPTC_SUPPORT
#endif
END
sed -e 's/@LIBTIFF_VERSION@/4.7.0/g' -e 's/@LIBTIFF_RELEASE_DATE@/20240911/g' -e 's/@LIBTIFF_MAJOR_VERSION@/4/g' \
	-e 's/@LIBTIFF_MINOR_VERSION@/7/g' -e 's/@LIBTIFF_MICRO_VERSION@/0/g' "$T/tiffvers.h.cmake.in" > "$OUT/include/tiffvers.h"
cp "$T/tiff.h" "$T/tiffio.h" "$OUT/include/"
compile tiff "$T" "-I$OUT/include -I$T" \
	tif_aux tif_close tif_codec tif_color tif_compress tif_dir tif_dirinfo tif_dirread tif_dirwrite tif_dumpmode \
	tif_error tif_extension tif_fax3 tif_fax3sm tif_flush tif_getimage tif_hash_set tif_jpeg tif_luv tif_lzw tif_next \
	tif_open tif_packbits tif_predict tif_print tif_read tif_strip tif_swab tif_thunder tif_tile tif_unix tif_version \
	tif_warning tif_write tif_zip
cp "$OUT/src/tiff/LICENSE.md" "$OUT/licences/libtiff.LICENSE"

# giflib (MIT)
G=$OUT/src/gif
cp "$G/gif_lib.h" "$OUT/include/"
compile gif "$G" "-I$G" dgif_lib egif_lib gifalloc gif_err gif_font gif_hash openbsd-reallocarray quantize
cp "$G/COPYING" "$OUT/licences/giflib.COPYING"
# libwebp (BSD), the decoder and the demuxer
W=$OUT/src/webp
mkdir -p "$OUT/obj/webp" "$OUT/include/webp"
for f in "$W"/src/dec/*.c "$W"/src/demux/*.c "$W"/src/dsp/*.c "$W"/src/utils/*.c; do
	$CC -I"$W" -DWEBP_USE_THREAD -c "$f" -o "$OUT/obj/webp/$(basename "$f" .c).o"
done
rm -f "$OUT/lib/libwebp.a"
xcrun ar rcs "$OUT/lib/libwebp.a" "$OUT/obj/webp"/*.o
cp "$W/src/webp/decode.h" "$W/src/webp/demux.h" "$W/src/webp/mux_types.h" "$W/src/webp/types.h" "$OUT/include/webp/"
cp "$W/COPYING" "$OUT/licences/libwebp.COPYING"
echo "codecs: $OUT/lib"
