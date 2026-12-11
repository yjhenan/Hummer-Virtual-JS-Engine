#!/bin/sh
# 构建 Windows 侧使用的 libqjs.so 压缩包（四个 Android ABI）。
#
# 产物：仓库根 napi_qjs_2026.tar.gz，内含
#   ./include/napi/*.h
#   ./libs/<abi>/libqjs.so
# Hummer 的 tools/build-hummer-aar.sh 用 QJS_TARBALL 指向它，并把 SHA256 写进 BUILD-INFO。
#
# 用法（Git Bash）：
#   NDK=/d/Program\ Files/Android/sdk/ndk/28.2.13676358 sh tools/build-qjs-win.sh
#
# QuickJS 源码来自分叉仓 third_party/quickjs（e10-jsx 分支）；脚本复制到构建目录，
# 不改子模块工作区。C 编译参数与 tools/build-qjs-cli.sh 保持一致。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${OUT:-"$ROOT/build-qjs-win"}
NDK=${NDK:-"/d/Program Files/Android/sdk/ndk/28.2.13676358"}
API=${API:-26}
TARBALL=${TARBALL:-"$ROOT/napi_qjs_2026.tar.gz"}
CORE="quickjs.c dtoa.c libregexp.c libunicode.c cutils.c"

mkdir -p "$OUT/libs"

# QuickJS 源码副本：prepare-qjs-source.sh 只复制子模块，不打补丁。
QJS="$OUT/quickjs-src"
sh "$ROOT/tools/prepare-qjs-source.sh" "$QJS"

for pair in "arm64-v8a:aarch64-linux-android" "armeabi-v7a:armv7a-linux-androideabi" \
            "x86:i686-linux-android" "x86_64:x86_64-linux-android"; do
  abi=${pair%%:*}
  tool=${pair#*:}
  cc="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/${tool}${API}-clang"
  obj="$OUT/obj-$abi"
  mkdir -p "$obj" "$OUT/libs/$abi"

  for f in $CORE; do
    # E10：打开 CONFIG_QUICKJS_JSX，JS 源码里的 JSX 由 QuickJS 原生解析。
    # 与 ws.9 构件一致，只导出 NAPI* 接口，QuickJS 内部符号一律隐藏。
    "$cc" -Os -fPIC -funsigned-char -fvisibility=hidden -D_GNU_SOURCE \
      -DCONFIG_QUICKJS_JSX -DCONFIG_VERSION=\"2026-06-04\" \
      -I"$QJS" -c "$QJS/$f" -o "$obj/$f.o"
  done
  for f in src/js_native_api_common.c src/js_native_api_qjs.c; do
    "$cc" -Os -fPIC -funsigned-char -fvisibility=hidden -Wno-unused-parameter -Wno-pedantic \
      -D_GNU_SOURCE -DCONFIG_QUICKJS_JSX -I"$QJS" -I"$ROOT/include" \
      -c "$ROOT/$f" -o "$obj/$(basename "$f" .c).o"
  done
  "$cc" -shared -Wl,-soname,libqjs.so \
    -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 -Wl,--no-undefined \
    -o "$OUT/libs/$abi/libqjs.so" "$obj"/*.o -lm
  "$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip" --strip-unneeded "$OUT/libs/$abi/libqjs.so"
done

# 打包：include/napi 与四个 ABI 的 .so，路径以 ./ 开头（build-hummer-aar.sh 按此检查）。
STAGE="$OUT/stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/include" "$STAGE/libs"
cp -R "$ROOT/include/napi" "$STAGE/include/"
for abi in arm64-v8a armeabi-v7a x86 x86_64; do
  mkdir -p "$STAGE/libs/$abi"
  cp "$OUT/libs/$abi/libqjs.so" "$STAGE/libs/$abi/libqjs.so"
done
rm -f "$TARBALL"
tar czf "$TARBALL" -C "$STAGE" .

echo "== 四 ABI 产物"
for abi in arm64-v8a armeabi-v7a x86 x86_64; do
  so="$OUT/libs/$abi/libqjs.so"
  printf '%-12s %10d bytes  sha256=%s\n' "$abi" "$(wc -c < "$so")" "$(sha256sum "$so" | awk '{print $1}')"
done
echo "== tarball: $TARBALL"
printf 'sha256=%s\n' "$(sha256sum "$TARBALL" | awk '{print $1}')"
