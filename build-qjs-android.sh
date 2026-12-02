#
#构建Android quickjs 引擎
#
# sh build-qjs-android.sh
#
# QuickJS 源码使用上游 3d5e064 加 patches/quickjs/*.patch：先把子模块复制到
# .tooling/qjs-gn-src（.gitignore 忽略）并打补丁，再通过 qjs_src_dir 传给 GN，
# 不修改 third_party/quickjs 工作区。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
QJS_SRC="$ROOT/.tooling/qjs-gn-src"
sh "$ROOT/tools/prepare-qjs-source.sh" "$QJS_SRC"

rm -rf armv7
rm -rf arm64
rm -rf i386
rm -rf x86_64

gn gen armv7 --args="build_android=true cross_compile_target=\"armv7\" qjs_src_dir=\"//.tooling/qjs-gn-src\""
gn gen arm64 --args="build_android=true cross_compile_target=\"arm64\" qjs_src_dir=\"//.tooling/qjs-gn-src\""
gn gen i386 --args="build_android=true cross_compile_target=\"i386\" qjs_src_dir=\"//.tooling/qjs-gn-src\""
gn gen x86_64 --args="build_android=true cross_compile_target=\"x86_64\" qjs_src_dir=\"//.tooling/qjs-gn-src\""

ninja -C armv7 qjs  && ninja -C arm64 qjs  && ninja -C i386 qjs  && ninja -C x86_64 qjs

mkdir -p napi/libs/armeabi-v7a && mkdir -p napi/libs/arm64-v8a && mkdir -p napi/libs/x86 && mkdir -p napi/libs/x86_64

cp armv7/obj/lib{hermes,qjs}.so napi/libs/armeabi-v7a
cp arm64/obj/lib{hermes,qjs}.so napi/libs/arm64-v8a
cp i386/obj/lib{hermes,qjs}.so napi/libs/x86
cp x86_64/obj/lib{hermes,qjs}.so napi/libs/x86_64


cp -r include napi
cp -r third_party/react-native/ReactCommon/cxxreact/MessageQueueThread.h include/napi


tar czvf napi_qjs_android.tar.gz -C napi .


