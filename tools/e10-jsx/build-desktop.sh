#!/bin/sh
# E10 第二阶段前半：在桌面（Windows + zig cc）编出对拍用的 qjs 与
# compile-module。只在电脑上跑，不碰 Android/NDK。
#
# 用法：
#   sh tools/prepare-qjs-source.sh .tooling/e10-qjs-src-v2
#   sh tools/e10-jsx/build-desktop.sh [源码目录] [输出目录]
#
# 源码目录默认 .tooling/e10-qjs-src-v2（分叉仓 e10-jsx 分支的源码副本）；
# 输出目录默认 .tooling/e10-jsx，产物是 qjs.exe 与 compile-module.exe。
# 编译器默认用 .tooling/zigcc（zig 0.17.1 的 x86_64-windows-gnu），可用
# ZIG_CC 覆盖。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
SRC=${1:-"$ROOT/.tooling/e10-qjs-src-v2"}
OUT=${2:-"$ROOT/.tooling/e10-jsx"}
CC=${ZIG_CC:-"$ROOT/.tooling/zigcc"}

[ -f "$SRC/quickjs.c" ] || { echo "MISSING: $SRC/quickjs.c；先跑 tools/prepare-qjs-source.sh" >&2; exit 1; }
[ -x "$CC" ] || { echo "MISSING: 编译器 $CC（可设 ZIG_CC）" >&2; exit 1; }

CFLAGS="-O2 -funsigned-char -fwrapv -D_GNU_SOURCE -DCONFIG_QUICKJS_JSX \
-DCONFIG_VERSION=\"2026-06-04\" -D__USE_MINGW_ANSI_STDIO -I$SRC"
mkdir -p "$OUT/obj"

for f in quickjs dtoa cutils libunicode libregexp quickjs-libc; do
  echo "cc $f"
  $CC $CFLAGS -c "$SRC/$f.c" -o "$OUT/obj/$f.o"
done

echo "cc qjsc"
$CC $CFLAGS -c "$SRC/qjsc.c" -o "$OUT/obj/qjsc.o"
$CC -o "$OUT/qjsc.exe" "$OUT/obj/qjsc.o" "$OUT/obj/quickjs.o" \
  "$OUT/obj/dtoa.o" "$OUT/obj/cutils.o" "$OUT/obj/libunicode.o" \
  "$OUT/obj/libregexp.o" "$OUT/obj/quickjs-libc.o"

"$OUT/qjsc.exe" -c -o "$OUT/repl.c" "$SRC/repl.js"

echo "cc qjs"
$CC $CFLAGS -I"$OUT" -c "$SRC/qjs.c" -o "$OUT/obj/qjs.o"
$CC $CFLAGS -I"$OUT" -c "$OUT/repl.c" -o "$OUT/obj/repl.o"
$CC -o "$OUT/qjs.exe" "$OUT/obj/qjs.o" "$OUT/obj/repl.o" "$OUT/obj/quickjs.o" \
  "$OUT/obj/dtoa.o" "$OUT/obj/cutils.o" "$OUT/obj/libunicode.o" \
  "$OUT/obj/libregexp.o" "$OUT/obj/quickjs-libc.o"

echo "cc compile-module"
$CC $CFLAGS -c "$ROOT/tools/e10-jsx/compile-module.c" -o "$OUT/obj/compile-module.o"
$CC -o "$OUT/compile-module.exe" "$OUT/obj/compile-module.o" \
  "$OUT/obj/quickjs.o" "$OUT/obj/dtoa.o" "$OUT/obj/cutils.o" \
  "$OUT/obj/libunicode.o" "$OUT/obj/libregexp.o" "$OUT/obj/quickjs-libc.o"

"$OUT/qjs.exe" --help | head -1
echo "OK: $OUT/qjs.exe $OUT/compile-module.exe"
