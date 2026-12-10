#!/bin/sh
# 原生 ES 模块加载宿主机冒烟测试：编译并运行 test/native_modules_test.c。
#
# 用途：在没有 Android 设备/模拟器时，验证 NAPISetModuleLoader / NAPISetModuleSource /
# NAPIRunModule 在宿主上的行为（静态 import、动态 import、预置模块表、import.meta、
# 中断停止 drain）。只做最小验证，不替代 Android 设备验收。
#
# 依赖（与 tools/test-t58-win.sh 相同）：
# - zig 0.17+：只用来把 C 源码编成 COFF 目标文件（ZIG 环境变量可覆盖）
# - MinGW-w64 gcc：只用来链接成 Windows 可执行文件，提供 msvcrt/启动文件（MINGW_GCC 可覆盖）
# - sys/queue.h：NAPI 桥依赖；从 MSYS2 的 usr/include 复制到构建目录（MSYS_INCLUDE 可覆盖）
# - QuickJS 来自分叉仓 third_party/quickjs（ws 分支）：复制子模块到构建目录，
#   不修改 third_party/quickjs 工作区
#
# 运行：sh tools/test-native-modules-win.sh
# 期望：全部 PASS，退出码 0。Windows 宿主机不做 16 KB 对齐；Android 行为仍要设备验收。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ZIG=${ZIG:-"D:/Tools/msys64/clang64/bin/zig.exe"}
MINGW_GCC=${MINGW_GCC:-"D:/Tools/msys64/mingw64/bin/gcc.exe"}
MSYS_INCLUDE=${MSYS_INCLUDE:-"D:/Tools/msys64/usr/include"}
QJS_SRC="$ROOT/third_party/quickjs"
OUT="$ROOT/.tooling/native-modules-test"

[ -f "$ZIG" ] || { echo "MISSING: zig（$ZIG）" >&2; exit 1; }
[ -f "$MINGW_GCC" ] || { echo "MISSING: MinGW gcc（$MINGW_GCC）" >&2; exit 1; }
[ -f "$MSYS_INCLUDE/sys/queue.h" ] || { echo "MISSING: sys/queue.h（$MSYS_INCLUDE）" >&2; exit 1; }
[ -f "$QJS_SRC/quickjs.c" ] || { echo "MISSING: quickjs 子模块（$QJS_SRC）" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/include/sys"
cp "$MSYS_INCLUDE/sys/queue.h" "$OUT/include/sys/queue.h"

# QuickJS 源码副本：分叉仓当前子模块分支
QJS="$OUT/quickjs-src"
sh "$ROOT/tools/prepare-qjs-source.sh" "$QJS"

# 与 build-qjs-win.sh 使用同一版本号；宿主机不做 16 KB 对齐。
# E10：打开 CONFIG_QUICKJS_JSX，确认 JSX 解析编入后原生模块加载、动态 import、
# 中断等既有语义不受影响。
CFLAGS="-fno-sanitize=all -target x86_64-windows-gnu -O1 -g -DNDEBUG \
-DCONFIG_QUICKJS_JSX \
-DCONFIG_VERSION=\"2026-06-04\" -I$ROOT/include -I$QJS -I$OUT/include"

SOURCES="$QJS/quickjs.c $QJS/dtoa.c $QJS/cutils.c $QJS/libunicode.c $QJS/libregexp.c \
$ROOT/src/js_native_api_common.c $ROOT/src/js_native_api_qjs.c \
$ROOT/test/native_modules_test.c"

OBJS=""
for src in $SOURCES; do
  obj="$OUT/$(basename "$src" .c).o"
  echo "== cc $(basename "$src")"
  # zig 会注入 -fno-rtlib-defaultlib，未使用警告直接过滤
  "$ZIG" cc $CFLAGS -c "$src" -o "$obj" 2>&1 | grep -v "argument unused during compilation" || true
  [ -f "$obj" ] || { echo "FAILED: $src" >&2; exit 1; }
  OBJS="$OBJS $obj"
done

echo "== link"
"$MINGW_GCC" $OBJS -o "$OUT/native_modules_test.exe" -lm

echo "== run"
"$OUT/native_modules_test.exe"
