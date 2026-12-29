#!/bin/sh
# Build ImageIO.framework (macOS with the command line tools).  usage: build.sh WORK    BSD-2-Clause
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
WORK=$(cd "$1" && pwd)
ARCH=${ARCH:-x86_64}
MINOS=${MINOS:-26.0}
SDK=$(xcrun --sdk macosx --show-sdk-path)
CC="$(xcrun --sdk macosx --find clang) -arch $ARCH -mmacosx-version-min=$MINOS -isysroot $SDK"

[ -s "$WORK/codecs/lib/libwebp.a" ] || ARCH=$ARCH MINOS=$MINOS sh "$HERE/codecs.sh" "$WORK/codecs"
python3 "$HERE/tools/gen.py" "$HERE/docs/symbols.tsv" "$HERE/src" "$WORK/gen"

# libde265 (LGPL), unmodified, as a library of its own that can be replaced
HEVC=$HERE/upstream/libde265/libde265
CXX="$(xcrun --sdk macosx --find clang++) -arch $ARCH -mmacosx-version-min=$MINOS -isysroot $SDK"
if [ ! -s "$WORK/libde265.dylib" ]; then
	mkdir -p "$WORK/hevc"
	def="-DHAVE_STDINT_H -DHAVE_STDBOOL_H -DHAVE_POSIX_MEMALIGN -DLIBDE265_EXPORTS -DNDEBUG"
	files=$(cd "$HEVC" && ls *.cc | grep -v -e '^en265' -e '^visualize' -e '^image-io' -e '^quality' -e '^configparam')
	if [ "$ARCH" = x86_64 ]; then
		def="$def -DHAVE_SSE4_1"
		files="$files x86/sse.cc x86/sse-motion.cc x86/sse-dct.cc"
	fi
	for f in $files; do
		$CXX -O3 -std=c++11 -w $def -msse4.1 -I"$HEVC" -I"$HEVC/.." -c "$HEVC/$f" -o "$WORK/hevc/$(basename "$f" .cc).o" 2>/dev/null ||
			$CXX -O3 -std=c++11 -w $def -I"$HEVC" -I"$HEVC/.." -c "$HEVC/$f" -o "$WORK/hevc/$(basename "$f" .cc).o"
	done
	$CXX -dynamiclib -o "$WORK/libde265.dylib" -install_name @loader_path/Resources/libde265.dylib "$WORK"/hevc/*.o
fi

mkdir -p "$WORK/obj"
for f in "$HERE"/src/*.c; do
	$CC -O2 -std=gnu11 -fblocks -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations \
		-I"$WORK/codecs/include" -I"$HERE/src" -I"$HERE/upstream/libde265" -c "$f" -o "$WORK/obj/$(basename "$f" .c).o"
done
for f in constants stubs; do
	$CC -O1 -w -c "$WORK/gen/$f.c" -o "$WORK/obj/$f.o"
done

F=$WORK/ImageIO.framework
mkdir -p "$F/Versions/A/Resources/Licenses"
L=$WORK/codecs/lib
$CC -dynamiclib -o "$F/Versions/A/ImageIO" \
	-install_name /System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO \
	-compatibility_version 1 -current_version 1 -Wl,-not_for_dyld_shared_cache -Wl,-exported_symbols_list,"$WORK/gen/exports.txt" \
	"$WORK"/obj/*.o "$L/libpng.a" "$L/libtiff.a" "$L/libjpeg.a" "$L/libgif.a" "$L/libwebp.a" -lz -lexpat \
	"$WORK/libde265.dylib" \
	-framework CoreFoundation -framework CoreGraphics -framework IOSurface
cp "$WORK/codecs/licences"/* "$F/Versions/A/Resources/Licenses/"
cp "$HERE/LICENSE" "$F/Versions/A/Resources/Licenses/ImageIO.LICENSE"
cp "$HERE/upstream/libde265/COPYING" "$F/Versions/A/Resources/Licenses/libde265.COPYING"
cp "$WORK/libde265.dylib" "$F/Versions/A/Resources/libde265.dylib"
codesign -f -s - "$F/Versions/A/Resources/libde265.dylib"
cat > "$F/Versions/A/Resources/Info.plist" <<'END'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>ImageIO</string>
	<key>CFBundleIdentifier</key><string>com.apple.ImageIO</string>
	<key>CFBundleName</key><string>ImageIO</string>
	<key>CFBundlePackageType</key><string>FMWK</string>
	<key>CFBundleShortVersionString</key><string>3.3.0</string>
	<key>CFBundleVersion</key><string>1</string>
</dict>
</plist>
END
ln -sfn A "$F/Versions/Current"
ln -sfn Versions/Current/ImageIO "$F/ImageIO"
ln -sfn Versions/Current/Resources "$F/Resources"
codesign -f -s - "$F/Versions/A/ImageIO"
echo "built $F"
