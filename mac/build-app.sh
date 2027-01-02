#!/bin/sh
# Builds build/Mac-Lautsprecher.app on the Mac. The Command Line Tools are enough, no Xcode needed.
# APP_ID=de.example.speakers mac/build-app.sh   with your own app id
set -eu
cd "$(dirname "$0")/.."
APP=build/Mac-Lautsprecher.app
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
for ARCH in arm64 x86_64; do
    TARGET="-target $ARCH-apple-macos13.0"
    clang $TARGET -O2 -c third_party/monocypher/monocypher.c -o "$WORK/monocypher.o"
    clang++ $TARGET -std=c++20 -O2 -Wall -Wextra -Icore -Imac -c mac/app/Engine.cpp -o "$WORK/engine.o"
    swiftc $TARGET -O -swift-version 5 -module-name MacSpeaker -import-objc-header mac/app/Engine.h \
        mac/app/*.swift "$WORK/engine.o" "$WORK/monocypher.o" -lc++ -framework CoreAudio -o "$WORK/$ARCH"
done
lipo -create "$WORK/arm64" "$WORK/x86_64" -output "$APP/Contents/MacOS/Mac-Lautsprecher"
sed "s/@APP_ID@/${APP_ID:-com.example.phonespeakers.mac}/" mac/app/Info.plist > "$APP/Contents/Info.plist"
cp mac/app/AppIcon.icns "$APP/Contents/Resources/"
# Signed ad hoc, without a developer certificate: after an update macOS may ask for the local network again.
codesign --force --sign - "$APP"
echo "built $APP"
