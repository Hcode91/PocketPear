#!/bin/sh
# Builds what "Compile to Native" needs and puts it in app/src/main/jniLibs/arm64-v8a:
#   libppnative.so   the native player: the runtime the recompiled game runs on (native/runtime)
#   libopenal.so     OpenAL Soft, the games' sound
#   libppclang.so, libpplld.so and libtx_*.so   clang and lld for Android (from Termux's packages),
#                    which compile a game's code on the phone
# Usage: ./build-native.sh <android-ndk-dir>
# Needs cmake, ninja, patchelf and curl.
set -e
NDK=$1
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$HERE/app/src/main/jniLibs/arm64-v8a
WORK=$HERE/build-native
mkdir -p "$OUT" "$WORK"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/aarch64-linux-android26-clang"

# ---------------------------------------------------------------- the runtime
RT=$HERE/../native/runtime
(cd "$RT" && python3 gen_gl.py)
SRCS="core.c libc.c objc.c foundation.c uikit.c gl.c gl_gen.c pvrtc.c threads.c al.c main.c text.c nib.c audio.c cf.c net.c foundation2.c cxx.c platform_android.c"
set --
for s in $SRCS; do set -- "$@" "$RT/$s"; done
"$CC" -O2 -fPIC -shared -w -I"$RT" -I"$HERE/../native/recomp" -I"$RT/include" \
    -Wl,-soname,libppnative.so -Wl,-z,max-page-size=16384 \
    -o "$OUT/libppnative.so" "$@" -lEGL -lGLESv1_CM -landroid -llog -ldl -lm
echo "libppnative ready"

# ---------------------------------------------------------------- OpenAL Soft (LGPL; a shared library)
OPENAL_TAG=1.24.1
if [ ! -d "$WORK/openal-soft" ]; then
    git clone -q --depth 1 -b $OPENAL_TAG https://github.com/kcat/openal-soft.git "$WORK/openal-soft"
fi
cmake -S "$WORK/openal-soft" -B "$WORK/openal-build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=26 -DCMAKE_BUILD_TYPE=Release \
    -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=OFF \
    -DALSOFT_BACKEND_OPENSL=ON -DALSOFT_REQUIRE_OPENSL=ON -DALSOFT_BACKEND_OBOE=OFF \
    -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" > /dev/null
ninja -C "$WORK/openal-build" > /dev/null
cp "$WORK/openal-build/libopenal.so" "$OUT/"
"$TC/llvm-strip" "$OUT/libopenal.so"
echo "OpenAL ready"

# ---------------------------------------------------------------- clang and lld for the phone
python3 "$HERE/termux_toolchain.py" "$WORK/termux" "$OUT"
