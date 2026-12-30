#!/bin/bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "usage: $0 <32|64>" >&2
    exit 2
fi

case "$1" in
  64)
    ABI=arm64-v8a
    ARCH_DIR=arm64-build
    HOST=aarch64-linux-android
    TARGET=aarch64-none-linux-android24
    TC_GCC_DIR=aarch64-linux-android-4.9
    PLATFORM_ARCH=arm64
    SYSROOT_INC=aarch64-linux-android
    TC_BIN_PREFIX=aarch64-linux-android
    VENDOR_LIB=/home/me/aprog/cxvendor/vendor/lib/arm64-v8a
    GC_H=/opt/devsys-arm64/include/gc.h
    LIBGC="$VENDOR_LIB/libgc.so"
    LIBSIGSEGV="$VENDOR_LIB/libsigsegv.so"
    EXECINFO_LIB="$VENDOR_LIB/libandroid-execinfo.so"
    ;;
  32)
    ABI=armeabi-v7a
    ARCH_DIR=arm32-build
    HOST=arm-linux-androideabi
    TARGET=armv7a-linux-androideabi24
    TC_GCC_DIR=arm-linux-androideabi-4.9
    PLATFORM_ARCH=arm
    SYSROOT_INC=arm-linux-androideabi
    TC_BIN_PREFIX=arm-linux-androideabi
    VENDOR_LIB=/home/me/aprog/cxvendor/vendor/lib/armeabi-v7a
    GC_H=/opt/vcpkg/installed/arm-neon-android/include/gc.h
    LIBGC=/opt/vcpkg/installed/arm-neon-android/lib/libgc.a
    LIBSIGSEGV="$VENDOR_LIB/libsigsegv.so"
    ;;
  *)
    echo "usage: $0 <32|64>" >&2
    exit 2
    ;;
esac

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="$ROOT/$ARCH_DIR"
STAGE="$BUILD_DIR/stage-include"
STUB_LIB="$BUILD_DIR/stub-lib"
CX_VENDOR=/home/me/aprog/cxvendor/vendor
CX_VENDOR_ANDROID="$CX_VENDOR/android"
NDK=/opt/android-ndk
URCU_SRC="$ROOT/3rdparty/userspace-rcu"
URCU_BUILD="$BUILD_DIR/urcu"
URCU_CC="$BUILD_DIR/urcu-cc.sh"
URCU_MARK="$URCU_BUILD/.pic-built"
URCU_AR="$NDK/toolchains/$TC_GCC_DIR/prebuilt/linux-x86_64/bin/$TC_BIN_PREFIX-ar"
URCU_RANLIB="$NDK/toolchains/$TC_GCC_DIR/prebuilt/linux-x86_64/bin/$TC_BIN_PREFIX-ranlib"

for f in \
    "$LIBGC" \
    "$VENDOR_LIB/libevent-2.1.so" \
    "$VENDOR_LIB/libevent_pthreads-2.1.so" \
    "$LIBSIGSEGV" \
    "$GC_H"
do
    if [ ! -e "$f" ]; then
        echo "missing dependency: $f" >&2
        exit 1
    fi
done
if [ "$1" = "64" ] && [ ! -e "$EXECINFO_LIB" ]; then
    echo "missing dependency: $EXECINFO_LIB" >&2
    exit 1
fi
if [ "$1" = "32" ] && [ ! -e "$CX_VENDOR_ANDROID/execinfo.c" ]; then
    echo "missing dependency: $CX_VENDOR_ANDROID/execinfo.c" >&2
    exit 1
fi

mkdir -p "$BUILD_DIR" "$STAGE/event2" "$URCU_BUILD" "$STUB_LIB"
cp -a /usr/include/event.h "$STAGE/event.h"
cp -a /usr/include/event2/. "$STAGE/event2/"
rm -f "$STUB_LIB/libpthread.a"
"$URCU_AR" rcs "$STUB_LIB/libpthread.a"

cat > "$URCU_CC" <<EOF
#!/bin/bash
exec "$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" \\
  --target=$TARGET \\
  --gcc-toolchain="$NDK/toolchains/$TC_GCC_DIR/prebuilt/linux-x86_64" \\
  --sysroot="$NDK/platforms/android-24/arch-$PLATFORM_ARCH" \\
  -isystem "$NDK/sysroot/usr/include/$SYSROOT_INC" \\
  -isystem "$NDK/sysroot/usr/include" "\$@"
EOF
chmod +x "$URCU_CC"

if [ "$1" = "32" ]; then
    EXECINFO_LIB="$BUILD_DIR/libandroid-execinfo.so"
    "$URCU_CC" -shared -fPIC -D_PATH_TMP='"/tmp/"' \
        -I"$CX_VENDOR_ANDROID" \
        -o "$EXECINFO_LIB" \
        "$CX_VENDOR_ANDROID/execinfo.c" -ldl
fi

if [ ! -f "$URCU_MARK" ]; then
    rm -rf "$URCU_BUILD"
    mkdir -p "$URCU_BUILD"
    (
        cd "$URCU_BUILD"
        "$URCU_SRC/configure" \
            --host="$HOST" \
            --prefix="$URCU_BUILD/inst" \
            --disable-shared --enable-static \
            CC="$URCU_CC" \
            CFLAGS="-fPIC" \
            AR="$URCU_AR" \
            RANLIB="$URCU_RANLIB"
    )
    make -C "$URCU_BUILD/src" -j1
    touch "$URCU_MARK"
fi

cmake --fresh -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" \
  -DANDROID_PLATFORM=android-24 \
  -DCMAKE_SHARED_LINKER_FLAGS="-L$STUB_LIB -Wl,-rpath-link,$VENDOR_LIB" \
  -DCMAKE_EXE_LINKER_FLAGS="-L$STUB_LIB -Wl,-rpath-link,$VENDOR_LIB" \
  -DCMAKE_C_FLAGS="-I$CX_VENDOR -I$CX_VENDOR_ANDROID" \
  -DZIG_EXECUTABLE= \
  -DC3_EXECUTABLE= \
  -DLIBGC="$LIBGC" \
  -DLIBEVENT1="$VENDOR_LIB/libevent_pthreads-2.1.so" \
  -DLIBEVENT2="$VENDOR_LIB/libevent-2.1.so" \
  -DLIBSIGSEGV="$LIBSIGSEGV" \
  -DCRN_EXECINFO_LIB="$EXECINFO_LIB" \
  -DLIBURCU_QSBR="$URCU_BUILD/src/.libs/liburcu-qsbr.a" \
  -DLIBURCU_CDS="$URCU_BUILD/src/.libs/liburcu-cds.a" \
  -DLIBURCU_COMMON="$URCU_BUILD/src/.libs/liburcu-common.a" \
  -DGC_H="$GC_H" \
  -DEVENT_H="$STAGE/event.h"

cmake --build "$BUILD_DIR" \
  --target cxrt crn_st crn_sh corona corona2 \
  -- -j1
