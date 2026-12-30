#!/usr/bin/env bash
# Build a self-contained APK with Android SDK tools and the same sources as subi.
set -euo pipefail
cd "$(dirname "$0")/.."
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}
: "${sdk:?Set ANDROID_HOME to your Android SDK}"
ndk=${ANDROID_NDK_HOME:-"$sdk/ndk/27.3.13750724"}
tools="$sdk/build-tools/35.0.0"
jar="$sdk/platforms/android-35/android.jar"
out="$PWD/android/build"
mkdir -p "$out"
work=$(mktemp -d "$out/package.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work"/{assets/stdlib,classes,lib}
cp -R android/resources "$work/res"
mkdir -p "$work/res/drawable-nodpi"
cp installer/linux/icons/sub-lang-512.png "$work/res/drawable-nodpi/sub.png"
# Keep the original prototype's ID for debug builds and its existing drafts.
app_id=dev.sublang.pocket
if [[ -n ${SUB_KEYSTORE:-} ]]; then
    : "${SUB_STORE_PASS:?Set the release keystore password}"
    app_id=dev.sublang.android
fi
cp stdlib/*.sb "$work/assets/stdlib/"
sources=$(sed -n 's/^INTERP_SRC = //p' Makefile)
test -n "$sources"
for abi in ${SUB_ABIS:-arm64-v8a x86_64 armeabi-v7a}; do
    case "$abi" in
        arm64-v8a) triple=aarch64-linux-android ;;
        x86_64) triple=x86_64-linux-android ;;
        armeabi-v7a) triple=armv7a-linux-androideabi ;;
        *) echo "Unsupported ABI: $abi" >&2; exit 1 ;;
    esac
    mkdir -p "$work/lib/$abi"
    echo "Building subi for $abi"
    # Android extracts packaged lib*.so files to the read-only native library
    # directory. This one is a PIE executable started in its own process.
    "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/${triple}28-clang" \
        -std=gnu11 -O2 -fPIE -pie -DLINUX -DSUB_DISABLE_ASM -ffunction-sections -fdata-sections \
        -Isrc/include -Isrc/core -Isrc/codegen -Isrc/native -I. \
        $sources src/core/sub_fast_fallback.c -Wl,--gc-sections,-z,max-page-size=16384 \
        -Wl,-z,relro,-z,now -s -lm -ldl -o "$work/lib/$abi/libsubi.so"
done
"$tools/aapt2" compile --dir "$work/res" -o "$work/resources.zip"
"$tools/aapt2" link -I "$jar" --rename-manifest-package "$app_id" --manifest android/AndroidManifest.xml \
    -A "$work/assets" -o "$work/app.apk" "$work/resources.zip"
javac --release 8 -encoding UTF-8 -cp "$jar" -d "$work/classes" android/src/*.java
"$tools/d8" --min-api 28 --lib "$jar" --output "$work" "$work"/classes/dev/sublang/pocket/*.class
jar uf "$work/app.apk" -C "$work" classes.dex -C "$work" lib
"$tools/zipalign" -f -P 16 4 "$work/app.apk" "$work/aligned.apk"
key="${SUB_KEYSTORE:-$out/debug.jks}"
if [[ -z ${SUB_KEYSTORE:-} && ! -f "$key" ]]; then
    keytool -genkeypair -alias androiddebugkey -keystore "$key" -storepass android \
        -keypass android -keyalg RSA -keysize 2048 -validity 10000 -dname 'CN=Android Debug'
fi
if [[ -z ${SUB_KEYSTORE:-} ]]; then export SUB_STORE_PASS=android; fi
"$tools/apksigner" sign --ks "$key" --ks-pass env:SUB_STORE_PASS \
    --out "$out/sub-pocket.apk" "$work/aligned.apk"
"$tools/apksigner" verify --verbose "$out/sub-pocket.apk"
echo "$out/sub-pocket.apk"
