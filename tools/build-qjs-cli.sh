#!/bin/sh
# Build libqjs.so for the four Android ABIs and the qjs CLI.
#
# qjs CLI 的 repl.c 必须由 qjsc 从 repl.js 生成，不使用桩。
# 需要一个能在构建机上运行的 qjsc：
#   QJSC=/path/to/qjsc NDK=/path/to/ndk sh tools/build-qjs-cli.sh
# qjsc 可用 QuickJS 自己的 Makefile 构建（make qjsc），或从 Android 设备上生成后
# 把 repl.c 放到 OUT/repl.c。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${OUT:-"$ROOT/build-qjs-cli"}
NDK=${NDK:-"/d/Program Files/Android/sdk/ndk/28.2.13676358"}
QJSC=${QJSC:-qjsc}
API=${API:-26}
CORE="quickjs.c dtoa.c libregexp.c libunicode.c cutils.c"

mkdir -p "$OUT/repl" "$OUT/libs"

if [ ! -f "$OUT/repl/repl.c" ]; then
  "$QJSC" -s -c -o "$OUT/repl/repl.c" -m "$ROOT/third_party/quickjs/repl.js"
fi

for pair in "arm64-v8a:aarch64-linux-android" "armeabi-v7a:armv7a-linux-androideabi" \
            "x86:i686-linux-android" "x86_64:x86_64-linux-android"; do
  abi=${pair%%:*}
  tool=${pair#*:}
  cc="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/${tool}${API}-clang"
  obj="$OUT/obj-$abi"
  mkdir -p "$obj" "$OUT/libs/$abi"

  for f in $CORE; do
    "$cc" -Os -fPIC -funsigned-char -D_GNU_SOURCE -DCONFIG_VERSION=\"2026-06-04\" \
      -I"$ROOT/third_party/quickjs" -c "$ROOT/third_party/quickjs/$f" -o "$obj/$f.o"
  done
  for f in src/js_native_api_common.c src/js_native_api_qjs.c; do
    "$cc" -Os -fPIC -funsigned-char -fvisibility=hidden -Wno-unused-parameter -Wno-pedantic \
      -D_GNU_SOURCE -I"$ROOT/third_party/quickjs" -I"$ROOT/include" \
      -c "$ROOT/$f" -o "$obj/$(basename "$f" .c).o"
  done
  "$cc" -shared -Wl,-soname,libqjs.so \
    -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 -Wl,--no-undefined \
    -o "$OUT/libs/$abi/libqjs.so" "$obj"/*.o -lm
  "$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip" --strip-unneeded "$OUT/libs/$abi/libqjs.so"
done

# qjs CLI（x86_64 用于设备/模拟器冒烟；需要时把 abi 改成目标架构）
cli_obj="$OUT/obj-qjs-cli"
mkdir -p "$cli_obj"
for f in $CORE third_party/quickjs/quickjs-libc.c third_party/quickjs/qjs.c "$OUT/repl/repl.c"; do
  case "$f" in
    /*) src="$f" ;;
    *) src="$ROOT/$f" ;;
  esac
  "$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/x86_64-linux-android${API}-clang" \
    -Os -fPIC -funsigned-char -D_GNU_SOURCE -DCONFIG_VERSION=\"2026-06-04\" \
    -I"$ROOT/third_party/quickjs" -c "$src" -o "$cli_obj/$(basename "$src" .c).o"
done
"$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/x86_64-linux-android${API}-clang" \
  -pie -fPIE -o "$OUT/qjs" "$cli_obj"/*.o -lm -ldl
