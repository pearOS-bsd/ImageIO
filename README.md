# ImageIO

ImageIO.framework for pearOS: image decoding, encoding, properties and metadata, with Apple's API and install name.

**Status: not installed by the image.**  Reading, writing and metadata of PNG (and APNG), JPEG, TIFF, GIF, BMP and icns work, and Apple's `sips` converts, resizes, crops, pads, rotates and flips through it.  It cannot replace Apple's framework of the dyld cache for the desktop: no HEIC (13 of macOS's desktop pictures), RAW, WebP or PDF, and 262 private functions, 51 of them imported by someone, are stubs that answer 0.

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
| reading the fixtures | 1219 of 1227 | 775 of 943 (918 within 3 of 255) |
| metadata, XMP written and read | 97 of 101 | - |
| writing (answers) | 81 of 115 | - |
| reading back what we wrote | 2079 of 2221 | 548 of 1429 (842 within 3 of 255) |
| `CGImageCreateCopyWithParameters` | 47 of 48 | 119 of 119 |
| scaling, colour matching, IOSurface images | 56 of 58 | 22 of 32 (differences up to 15 of 255) |
| misc (type lists and helpers) | 38 of 112 | 17 of 17 |

## What was measured

- JPEG: AppleJPEG upsamples chroma inside each 8x8 block; libjpeg-turbo takes the neighbour from the next block.  `jpeg.c` does it Apple's way (largest difference on the fixtures 78 before, 3 after; 10 on the progressive one).
- JPEG quality: Apple's 0 to 1 scale was mapped to libjpeg's by the quantization tables of its files; no quality asked is 0.75; only 1.0 keeps full chroma.
- Thumbnails: CoreGraphics' high quality gives Apple's pixels up to a reduction by 2; past that no method tried does.

## Known differences

- The stubs above, `CGImageCreateThumb`, `CGImageCreateCopyWithAlphaInfo` and `CGImageSourceCreateWithFile` among them.
- CMYK stays CMYK in JPEG and TIFF only.  Animated GIF orientation, canvas and quantization differ.
- Metadata is not turned into Exif/TIFF fields when written with `CGImageDestinationAddImageAndMetadata` (the XMP packet is embedded).  No auxiliary data (depth, gain maps).
- No HEIC, WebP, JPEG 2000, RAW or ICO; the type lists name only what we decode.

## Licences

Our code: BSD-2-Clause (LICENSE).  No upstream source is in this repository: `codecs.sh` downloads pinned releases (checked by sha256), builds them into the framework and copies their licences into `Resources/Licenses`: libjpeg-turbo 2.1.5.1 (IJG, BSD), libpng 1.6.50 (PNG Reference Library), libtiff 4.7.0 (libtiff), giflib 5.2.2 (MIT).  zlib and expat come from the system.
