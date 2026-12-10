#!/bin/sh
# 在 Windows + Android NDK 上编译 libqjs.so（四个 ABI），产出供 Hummer fork 使用的 napi 压缩包。
# 对应 GN 目标 shared_library("qjs")：quickjs/dtoa/cutils/libunicode/libregexp
# + NAPI 桥 js_native_api_common.c / js_native_api_qjs.c。
#
# 用途：T53/T58 实际使用的 qjs 构建路径。产物结构为
#   napi/libs/<abi>/libqjs.so 与 napi/include/napi/*.h
# 压缩成 napi_qjs_2026.tar.gz 后交给 D:\Code\app\hummer 的 tools/build-hummer-aar.sh
# 打进 Hummer AAR。压缩包与 napi/ 目录都不入库，只记录 SHA256。
# 与 build-qjs-android.sh（gn/ninja）不是同一条路，不要互相顶替。
#
# 版本与依赖：
# - NDK 28.2（默认 D:/Tools/android/sdk/ndk/28.2.13676358，可用 NDK 环境变量覆盖）
# - QuickJS 来自分叉仓 third_party/quickjs（分支决定内容：ws 是上游 3d5e064 + T58 r7
#   中断改动；e10-jsx 再加原生 JSX 与拒绝顶层 await）：
#   构建时把子模块复制到 napi/quickjs-src，不修改子模块工作区
# - E10 实验构件定义 CONFIG_QUICKJS_JSX，打开 QuickJS 分叉里的 JSX 解析；
#   普通 JS 解析结果不变，宏只多编入 JSX 分支。
# - CONFIG_VERSION 与 QuickJS 版本保持一致，升级时同步修改
#
# 16 KB 页：-Wl,-z,max-page-size=16384 与 -Wl,-z,common-page-size=16384 对四个 ABI 都加，
# 验证方式见 T53：llvm-readelf -l，四个 PT_LOAD 的 Align 应为 0x4000。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
NDK=${NDK:-"D:/Tools/android/sdk/ndk/28.2.13676358"}
CC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
[ -f "$CC" ] || { echo "MISSING: clang ($CC)" >&2; exit 1; }

QJS_SRC="$ROOT/third_party/quickjs"
[ -f "$QJS_SRC/quickjs.c" ] || { echo "MISSING: quickjs 子模块（$QJS_SRC）" >&2; exit 1; }

OUT="$ROOT/napi"
rm -rf "$OUT"
mkdir -p "$OUT"
cp -R "$ROOT/include" "$OUT/include"

# QuickJS 源码副本：分叉仓当前子模块分支；产物目录里的副本不进入压缩包
QJS="$OUT/quickjs-src"
sh "$ROOT/tools/prepare-qjs-source.sh" "$QJS"

# 公共编译选项：对齐 GN 的 quickjs_build / napi_build 配置。
# CONFIG_QUICKJS_JSX 是 E10 实验的开关：只有定义它，quickjs.c 才编入原生 JSX 解析；
# 引擎桥的 JS_EVAL_FLAG_JSX 在未定义时不起作用。
CFLAGS_COMMON="-Os -DNDEBUG -fPIC -funwind-tables -fstack-protector-strong \
-fdata-sections -ffunction-sections -funsigned-char -DCONFIG_QUICKJS_JSX \
-DCONFIG_VERSION=\"2026-06-04\" -I$ROOT/include -I$QJS"

SOURCES="$QJS/quickjs.c $QJS/dtoa.c $QJS/cutils.c $QJS/libunicode.c $QJS/libregexp.c \
$ROOT/src/js_native_api_common.c $ROOT/src/js_native_api_qjs.c"

# 16 KB 页对齐：arm64 与 x86_64 是必须，32 位一并加上不出错
LDFLAGS="-shared -lm -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384"

build_abi() {
  abi=$1
  target=$2
  extra=$3
  dir="$OUT/libs/$abi"
  mkdir -p "$dir"
  echo "== $abi ($target)"
  # 逐个源文件编译，避免 MSYS 对含空格的参数路径处理问题
  objs=""
  for src in $SOURCES; do
    obj="$dir/$(basename "$src" .c).o"
    "$CC" --target="$target" $extra $CFLAGS_COMMON -fvisibility=hidden -c "$src" -o "$obj"
    objs="$objs $obj"
  done
  "$CC" --target="$target" $extra $LDFLAGS $objs -o "$dir/libqjs.so"
}

build_abi arm64-v8a        aarch64-linux-android21 ""
build_abi armeabi-v7a      armv7a-linux-androideabi21 "-mthumb"
build_abi x86              i686-linux-android21    "-mstackrealign"
build_abi x86_64           x86_64-linux-android21  ""

# 打包：结构需为 ./libs/<abi>/libqjs.so 与 ./include/napi/*.h
TARBALL="$ROOT/napi_qjs_2026.tar.gz"
rm -f "$TARBALL"
tar czf "$TARBALL" -C "$OUT" --exclude=./quickjs-src .
sha256sum "$TARBALL"
echo "== wrote $TARBALL"
