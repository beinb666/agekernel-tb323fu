#!/bin/bash
# Builds the AGE controller APK without Gradle: javac + d8 + aapt2 + apksigner.
#
# Output: build/age-apk/age-controller.apk (debug signed, installable with
# `adb install -r`).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
BT="${BUILD_TOOLS:-$SDK/build-tools/36.0.0}"
PLATFORM="${ANDROID_JAR:-$SDK/platforms/android-36/android.jar}"
CC="${NDK_CC:-$SDK/ndk/29.0.14206865/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang}"
OUT="$ROOT/build/age-apk"
APK="$OUT/age-controller.apk"
# keystore 必须跨构建保留，否则每次重签都会换签名，只能先卸载旧包才能安装。
KEYSTORE="$ROOT/build/age-apk-debug.keystore"

for tool in "$BT/d8" "$BT/aapt2" "$BT/zipalign" "$BT/apksigner"; do
	[ -x "$tool" ] || { echo "missing build tool: $tool" >&2; exit 1; }
done
[ -f "$PLATFORM" ] || { echo "missing android.jar: $PLATFORM" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/assets"

echo "==> native bridge"
"$CC" --target=aarch64-linux-android30 -O2 -static \
	-I "$ROOT/include" -I "$ROOT" \
	"$ROOT/host/age-ring/age_bridge.c" -o "$OUT/assets/age_bridge"

if [ -n "${RINGMAP_KO:-}" ] && [ -f "$RINGMAP_KO" ]; then
	echo "==> bundle ringmap ko: $RINGMAP_KO"
	cp "$RINGMAP_KO" "$OUT/assets/age_ring_map.ko"
fi

echo "==> aapt2 compile"
"$BT/aapt2" compile --dir "$ROOT/host/age-apk/res" -o "$OUT/res.zip"

echo "==> aapt2 link (gen R.java)"
mkdir -p "$OUT/gen"
"$BT/aapt2" link -o "$OUT/base.apk" \
	-I "$PLATFORM" \
	--manifest "$ROOT/host/age-apk/AndroidManifest.xml" \
	-A "$OUT/assets" \
	"$OUT/res.zip" \
	--java "$OUT/gen" \
	--min-sdk-version 31 --target-sdk-version 34

echo "==> javac"
javac --release 11 -classpath "$PLATFORM" -d "$OUT/classes" \
	$(find "$ROOT/host/age-apk/src" "$OUT/gen" -name '*.java')

echo "==> d8"
"$BT/d8" --min-api 31 --lib "$PLATFORM" --output "$OUT" \
	$(find "$OUT/classes" -name '*.class')

echo "==> aapt2 compile"
"$BT/aapt2" compile --dir "$ROOT/host/age-apk/res" -o "$OUT/res.zip"

echo "==> aapt2 link"
"$BT/aapt2" link -o "$OUT/base.apk" \
	-I "$PLATFORM" \
	--manifest "$ROOT/host/age-apk/AndroidManifest.xml" \
	-A "$OUT/assets" \
	"$OUT/res.zip" \
	--min-sdk-version 31 --target-sdk-version 34

echo "==> package dex"
python3 - "$OUT/base.apk" "$OUT/classes.dex" <<'PY'
import sys
import zipfile

apk, dex = sys.argv[1], sys.argv[2]
data = open(dex, 'rb').read()
with zipfile.ZipFile(apk, 'a', zipfile.ZIP_DEFLATED) as archive:
    archive.writestr('classes.dex', data)
PY

echo "==> zipalign"
"$BT/zipalign" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"

if [ ! -f "$KEYSTORE" ]; then
	echo "==> keystore"
	keytool -genkeypair -keystore "$KEYSTORE" \
		-storepass android -keypass android -alias age -keyalg RSA \
		-keysize 2048 -validity 10000 -dname "CN=AGE Controller"
fi

echo "==> apksigner"
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
	--key-pass pass:android --out "$APK" "$OUT/aligned.apk"

ls -l "$APK"
echo "built: $APK"
