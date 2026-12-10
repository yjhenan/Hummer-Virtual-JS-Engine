#!/bin/sh
# 准备用于编译的 QuickJS 源码副本。
#
# third_party/quickjs 指向 QuickJS 分叉仓 yjhenan/quickjs 的 ws 分支：上游
# 3d5e064（2026-06-04）+ T58 r7 中断快路径。仓库自己的 QuickJS 改动已经在
# 分叉仓里，本脚本只把子模块工作树复制到目标目录，不再应用补丁文件。
#
# 用法：sh tools/prepare-qjs-source.sh <目标目录>
# 目标目录会被整个删除重建，调用方应放在构建/输出目录下，且该目录已被 .gitignore 忽略。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/third_party/quickjs"
DEST=${1:-}

[ -n "$DEST" ] || { echo "用法: sh tools/prepare-qjs-source.sh <目标目录>" >&2; exit 1; }
[ -f "$SRC/quickjs.c" ] || {
  echo "MISSING: QuickJS 子模块源码（$SRC）；请先初始化子模块 third_party/quickjs" >&2
  exit 1
}

rm -rf "$DEST"
mkdir -p "$DEST"
# 复制整个工作树后去掉 .git（子模块里 .git 是指向父仓库的指针文件）。
cp -R "$SRC/." "$DEST/"
rm -rf "$DEST/.git"

echo "== quickjs 源码已准备：$DEST"
