# ImageIO

ImageIO.framework for pearOS: image decoding, encoding, properties and metadata, with Apple's API and install name.

**Status: first pass, not installed by the image.**  Reading, writing and metadata of PNG (and APNG), JPEG, TIFF, GIF, BMP and icns work.  It cannot replace Apple's framework of the dyld cache yet: 267 private functions are stubs that answer 0.

## Build and test (macOS)

    sh build.sh WORK          # fetches the codecs (codecs.sh), writes WORK/ImageIO.framework
    sh tests/run.sh WORK OUT  # the same programs with Apple's ImageIO and with ours, then tests/gate.py

`tests/iotest.c` and `tests/metatest.c` print everything they see; `tests/run.sh` also lets Apple read the files we write.
`tools/dumpsyms.c` and `tools/imports.py` made `docs/symbols.tsv` (Apple's exports and string values) and `docs/imports.tsv` (who imports them), measured on macOS 26.7.2 (25G332).  `tools/gen.py` turns the first into the constants, the stubs and the export list.
CI (`.github/workflows/imageio.yml`) builds and compares on macos-26 and macos-15-intel.

## Measured against Apple's (macOS 26.7.2, x86_64)

The same Mac-built programs give the same numbers under darwinator on FreeBSD 14.5 (Apple's cache, `DYLD_FRAMEWORK_PATH` to ours); with Apple's own ImageIO of the cache every line there equals the Mac.

| Test | Equal lines | Equal pixel rows |
|---|---|---|
| reading the fixtures | 1219 of 1227 | 774 of 943 (815 within 3 of 255) |
| metadata | 44 of 45 | - |
| writing (answers) | 81 of 115 | - |
| reading back what we wrote | 2051 of 2222 | 553 of 1429 |
| misc (type lists and helpers) | 38 of 112 | 17 of 17 |

## Known differences

- `CGImageCreateCopyWithParameters` and other private functions are stubs: Apple's `sips` reads through our framework but cannot convert or resize.
- JPEG pixels differ (libjpeg-turbo, Apple has AppleJPEG); thumbnails are resampled differently.
- CMYK is written as RGB.  No Exif in written TIFF.  Animated GIF orientation, canvas and quantization differ.
- `CGImageDestinationAddImageAndMetadata` does not embed XMP.  No auxiliary data (depth, gain maps).
- No HEIC, WebP, JPEG 2000, RAW or ICO; the type lists name only what we decode.

## Licences

Our code: BSD-2-Clause (LICENSE).  No upstream source is in this repository: `codecs.sh` downloads pinned releases (checked by sha256), builds them into the framework and copies their licences into `Resources/Licenses`: libjpeg-turbo 2.1.5.1 (IJG, BSD), libpng 1.6.50 (PNG Reference Library), libtiff 4.7.0 (libtiff), giflib 5.2.2 (MIT).  zlib and expat come from the system.
