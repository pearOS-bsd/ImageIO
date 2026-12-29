#!/bin/sh
# macOS: run the test program against Apple's ImageIO.  usage: run-apple.sh OUTDIR
cd "$(dirname "$0")" || exit 1
out=$1
mkdir -p "$out/files"
clang -O1 -o "$out/iotest" iotest.c -framework ImageIO -framework CoreGraphics -framework CoreFoundation || exit 1
"$out/iotest" read fixtures/* > "$out/read.txt" 2> "$out/read.err" || echo "read failed $?"
"$out/iotest" misc > "$out/misc.txt" 2> "$out/misc.err" || echo "misc failed $?"
"$out/iotest" write "$out/files" fixtures/rgba.png fixtures/rgb.png fixtures/gray.png fixtures/graya.png fixtures/pal.png fixtures/rgb16.png fixtures/cmyk.jpg fixtures/exif.jpg fixtures/anim.gif > "$out/write.txt" 2> "$out/write.err" || echo "write failed $?"
"$out/iotest" read "$out"/files/* > "$out/written.txt" 2> "$out/written.err" || echo "read of written files failed $?"
wc -l "$out"/*.txt
