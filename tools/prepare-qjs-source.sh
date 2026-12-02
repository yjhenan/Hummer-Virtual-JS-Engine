#!/bin/sh
# 准备用于编译的 QuickJS 源码副本。
#
# third_party/quickjs 固定指向上游 3d5e064（2026-06-04），仓库自己的改动放在
# patches/quickjs/*.patch。本脚本把子模块工作树复制到目标目录，按文件名顺序
# 应用全部补丁；补丁打不上时打印补丁路径并退出，不继续编译。
#
# 用法：sh tools/prepare-qjs-source.sh <目标目录>
# 目标目录会被整个删除重建，调用方应放在构建/输出目录下，且该目录已被 .gitignore 忽略。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/third_party/quickjs"
PATCH_DIR="$ROOT/patches/quickjs"
DEST=${1:-}

[ -n "$DEST" ] || { echo "用法: sh tools/prepare-qjs-source.sh <目标目录>" >&2; exit 1; }
[ -f "$SRC/quickjs.c" ] || {
  echo "MISSING: QuickJS 子模块源码（$SRC）；请先初始化子模块 third_party/quickjs" >&2
  exit 1
}

rm -rf "$DEST"
mkdir -p "$DEST"
# 复制整个工作树后去掉 .git（子模块里 .git 是指向父仓库的指针文件）。
# 目标目录若被当成子模块工作区，git apply 会把补丁路径解析到父仓库根，导致改动被忽略。
cp -R "$SRC/." "$DEST/"
rm -rf "$DEST/.git"

# 目标目录位于父仓库工作树内时，git 默认向上找到父仓库，把补丁里的 a/quickjs.c
# 当成仓库根相对路径，实际什么也不改。把仓库发现上界设为目标目录的父目录，
# 让 git apply 按“仓库外”处理，以目标目录为基准应用补丁。
CEILING=$(CDPATH= cd -- "$DEST/.." && pwd)

for p in "$PATCH_DIR"/*.patch; do
  [ -f "$p" ] || continue
  echo "== patch $(basename "$p")"
  if ! GIT_CEILING_DIRECTORIES="$CEILING" git -C "$DEST" apply --whitespace=nowarn "$p"; then
    echo "FAILED: 补丁打不上：$p" >&2
    echo "        补丁基线是 third_party/quickjs 的上游 3d5e064；子模块指针或上游源码变化后需重新生成补丁。" >&2
    exit 1
  fi
done

echo "== quickjs 源码已准备：$DEST"
