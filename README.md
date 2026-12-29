# ImageIO

ImageIO.framework for pearOS: image decoding, encoding, properties and metadata, with Apple's API and install name.

**Status: not installed by the image.**  Reading of PNG (and APNG), JPEG, TIFF, GIF, BMP, icns, HEIC, WebP and ICO, writing of the first six, properties and metadata work, and Apple's `sips` converts, resizes, crops, pads, rotates and flips through it.  It cannot yet replace Apple's framework of the dyld cache for the desktop: no PDF, RAW, PSD, JPEG 2000, KTX/ATX, EXR, HDR, TGA or AVIF, no HEIC writing, and 259 private functions, 48 of them imported by someone, are stubs that answer 0.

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
| reading the fixtures | 1885 of 1901 | 1131 of 2053 (2028 within 3 of 255) |
| metadata, XMP written and read | 97 of 101 | - |
| writing (answers) | 81 of 115 | - |
| reading back what we wrote | 2079 of 2221 | 548 of 1429 (842 within 3 of 255) |
| `CGImageCreateCopyWithParameters` | 47 of 48 | 119 of 119 |
| scaling, colour matching, IOSurface and other private calls | 73 of 75 | 22 of 32 (differences up to 15 of 255) |
| misc (type lists and helpers) | 39 of 112 | 17 of 17 |

## What was measured

- JPEG: AppleJPEG upsamples chroma inside each 8x8 block; libjpeg-turbo takes the neighbour from the next block.  `jpeg.c` does it Apple's way (largest difference on the fixtures 78 before, 3 after; 10 on the progressive one).
- JPEG quality: Apple's 0 to 1 scale was mapped to libjpeg's by the quantization tables of its files; no quality asked is 0.75; only 1.0 keeps full chroma.
- HEIC: our own container reader, libde265 for the pictures.  Orientation comes from `irot`/`imir`; a picture is gray when its ICC profile is.  Chroma to RGB, measured over pictures of many sizes: up to 40000 pixels, and for pictures `clap` cuts, a chroma sample is repeated; above, odd columns and rows take the mean of the two samples around them, never across a grid tile.  Result: within 2 of 255 of Apple's, the 6016x6016 desktop pictures included, in about the time Apple takes to 2.5 times it (tiles decoded in parallel, without hardware).
- ICO: largest entry first; the mask counts for palette entries, not for 24 bit ones.
- Thumbnails: CoreGraphics' high quality gives Apple's pixels up to a reduction by 2; past that no method tried does.

## Known differences

- The stubs above, `CGImageCreateThumb`, `CGImageCreateCopyWithAlphaInfo`, `CGImageCreateDataFromMetadata` and the EXIF JPEG writers among them.
- HEIC: 10 and 12 bit pictures come out as 8 bit (Apple keeps 10); no depth or gain maps, embedded thumbnails or sequences.  ICO palette entries come out as RGBA, not indexed.
- CMYK stays CMYK in JPEG and TIFF only.  Animated GIF orientation, canvas and quantization differ.
- Metadata is not turned into Exif/TIFF fields when written with `CGImageDestinationAddImageAndMetadata` (the XMP packet is embedded).  No auxiliary data (depth, gain maps).
- No HEIC writing.  The type lists name only what we decode.

## Licences

Our code: BSD-2-Clause (LICENSE).  The HEVC decoder is libde265 1.0.15 (LGPL-3.0-or-later), unmodified in `upstream/` (`upstream/PROVENANCE.md`), built as a library of its own (`Resources/libde265.dylib`) so that it can be replaced.  The other codecs are not in the repository: `codecs.sh` downloads pinned releases (checked by sha256), builds them into the framework and copies their licences into `Resources/Licenses`: libjpeg-turbo 2.1.5.1 (IJG, BSD), libpng 1.6.50 (PNG Reference Library), libtiff 4.7.0 (libtiff), giflib 5.2.2 (MIT), libwebp 1.5.0 (BSD).  zlib and expat come from the system.
