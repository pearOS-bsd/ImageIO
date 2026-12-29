#!/bin/sh
# macOS: compare ours (WORK/ImageIO.framework) with Apple's ImageIO.  usage: run.sh WORK OUT
set -u
here=$(cd "$(dirname "$0")" && pwd)
work=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
cd "$here" || exit 1
clang -O1 -w -o "$out/iotest" iotest.c -framework ImageIO -framework CoreGraphics -framework CoreFoundation -framework IOSurface || exit 1
clang -O1 -w -o "$out/metatest" metatest.c -framework ImageIO -framework CoreGraphics -framework CoreFoundation || exit 1

# side NAME [framework directory]
side() {
	d=$out/$1
	mkdir -p "$d/files"
	for mode in read misc; do
		if [ $mode = read ]; then set_args="read fixtures/*"; else set_args=misc; fi
		DYLD_FRAMEWORK_PATH=${2:-} "$out/iotest" $set_args > "$d/$mode.txt" 2> "$d/$mode.err" || echo "$1 $mode failed $?"
	done
	DYLD_FRAMEWORK_PATH=${2:-} "$out/iotest" write "$d/files" fixtures/rgba.png fixtures/rgb.png fixtures/gray.png \
		fixtures/graya.png fixtures/pal.png fixtures/rgb16.png fixtures/cmyk.jpg fixtures/exif.jpg fixtures/anim.gif \
		> "$d/write.txt" 2> "$d/write.err" || echo "$1 write failed $?"
	DYLD_FRAMEWORK_PATH=${2:-} "$out/iotest" read "$d"/files/* > "$d/written.txt" 2> "$d/written.err" || echo "$1 written failed $?"
	DYLD_FRAMEWORK_PATH=${2:-} "$out/iotest" copy fixtures/rgba.png fixtures/rgb.png fixtures/gray.png fixtures/graya.png \
		fixtures/pal.png fixtures/rgb16.png > "$d/copy.txt" 2> "$d/copy.err" || echo "$1 copy failed $?"
	DYLD_FRAMEWORK_PATH=${2:-} "$out/iotest" private > "$d/private.txt" 2> "$d/private.err" || echo "$1 private failed $?"
	DYLD_FRAMEWORK_PATH=${2:-} "$out/metatest" > "$d/meta.txt" 2> "$d/meta.err" || echo "$1 meta failed $?"
}
side apple
side ours "$work"
"$out/iotest" read "$out"/ours/files/* > "$out/ours/cross.txt" 2> "$out/ours/cross.err" || echo "Apple reading ours failed $?"
grep -q "$work" "$out/ours/read.err" || { echo "ours was not loaded"; exit 1; }

for f in read misc meta write written copy private; do
	echo "## $f"
	python3 compare.py "$out/apple/$f.txt" "$out/ours/$f.txt"
done
echo "## cross (Apple reading our files)"
python3 compare.py "$out/apple/written.txt" "$out/ours/cross.txt"
python3 gate.py "$out"
