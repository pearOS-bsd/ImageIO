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

[ -s "$WORK/codecs/lib/libgif.a" ] || ARCH=$ARCH MINOS=$MINOS sh "$HERE/codecs.sh" "$WORK/codecs"
python3 "$HERE/tools/gen.py" "$HERE/docs/symbols.tsv" "$HERE/src" "$WORK/gen"

mkdir -p "$WORK/obj"
for f in "$HERE"/src/*.c; do
	$CC -O2 -std=gnu11 -fblocks -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations \
		-I"$WORK/codecs/include" -I"$HERE/src" -c "$f" -o "$WORK/obj/$(basename "$f" .c).o"
done
for f in constants stubs; do
	$CC -O1 -w -c "$WORK/gen/$f.c" -o "$WORK/obj/$f.o"
done

F=$WORK/ImageIO.framework
mkdir -p "$F/Versions/A/Resources/Licenses"
L=$WORK/codecs/lib
$CC -dynamiclib -o "$F/Versions/A/ImageIO" \
	-install_name /System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO \
	-compatibility_version 1 -current_version 1 -Wl,-exported_symbols_list,"$WORK/gen/exports.txt" \
	"$WORK"/obj/*.o "$L/libpng.a" "$L/libtiff.a" "$L/libjpeg.a" "$L/libgif.a" -lz -lexpat \
	-framework CoreFoundation -framework CoreGraphics -framework IOSurface
cp "$WORK/codecs/licences"/* "$F/Versions/A/Resources/Licenses/"
cp "$HERE/LICENSE" "$F/Versions/A/Resources/Licenses/ImageIO.LICENSE"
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
