#ifndef SRC_JS_NATIVE_API_H_
#define SRC_JS_NATIVE_API_H_

#include <napi/js_native_api_types.h>

EXTERN_C_START

#include <stdbool.h> // NOLINT(modernize-deprecated-headers)
#include <stddef.h>  // NOLINT(modernize-deprecated-headers)
#include <stdint.h>  // NOLINT(modernize-deprecated-headers)

NAPI_EXPORT NAPICommonStatus napi_get_undefined(NAPIEnv env, NAPIValue *result);

NAPI_EXPORT NAPICommonStatus napi_get_null(NAPIEnv env, NAPIValue *result);

// JavaScriptCore 不清楚是否会返回空指针，QuickJS 可能返回异常 JSValue
NAPI_EXPORT NAPIErrorStatus napi_get_global(NAPIEnv env, NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus napi_get_boolean(NAPIEnv env, bool value, NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus napi_create_double(NAPIEnv env, double value, NAPIValue *result);

// 推荐实现层针对 str 为空情况做处理，比如当做 ""
NAPI_EXPORT NAPIExceptionStatus napi_create_string_utf8(NAPIEnv env, const char *str, NAPIValue *result);

// 推荐实现层针对 utf8name 为空情况做处理，比如当做 ""
// data 可空
NAPI_EXPORT NAPIExceptionStatus napi_create_function(NAPIEnv env, const char *utf8name, NAPICallback cb, void *data,
                                                     NAPIValue *result);

// 传入 Symbol 等 ES6 及以后的类型会提示 NAPIErrorInvalidArg 错误
NAPI_EXPORT NAPICommonStatus napi_typeof(NAPIEnv env, NAPIValue value, NAPIValueType *result);

NAPI_EXPORT NAPIErrorStatus napi_get_value_double(NAPIEnv env, NAPIValue value, double *result);

NAPI_EXPORT NAPIErrorStatus napi_get_value_bool(NAPIEnv env, NAPIValue value, bool *result);

NAPI_EXPORT NAPIExceptionStatus napi_coerce_to_bool(NAPIEnv env, NAPIValue value, NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_coerce_to_number(NAPIEnv env, NAPIValue value, NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_coerce_to_string(NAPIEnv env, NAPIValue value, NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_set_property(NAPIEnv env, NAPIValue object, NAPIValue key, NAPIValue value);

NAPI_EXPORT NAPIExceptionStatus napi_has_property(NAPIEnv env, NAPIValue object, NAPIValue key, bool *result);

NAPI_EXPORT NAPIExceptionStatus napi_get_property(NAPIEnv env, NAPIValue object, NAPIValue key, NAPIValue *result);

// result 可空
NAPI_EXPORT NAPIExceptionStatus napi_delete_property(NAPIEnv env, NAPIValue object, NAPIValue key, bool *result);

NAPI_EXPORT NAPICommonStatus napi_is_array(NAPIEnv env, NAPIValue value, bool *result);

// thisValue/result 可空
NAPI_EXPORT NAPIExceptionStatus napi_call_function(NAPIEnv env, NAPIValue thisValue, NAPIValue func, size_t argc,
                                                   const NAPIValue *argv, NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_new_instance(NAPIEnv env, NAPIValue constructor, size_t argc,
                                                  const NAPIValue *argv, NAPIValue *result);

// instanceof 本身就可能引发异常
NAPI_EXPORT NAPIExceptionStatus napi_instanceof(NAPIEnv env, NAPIValue object, NAPIValue constructor, bool *result);

// argv/thisArg/data 可空，当 argv 非空时，argc 也必须非空
// env callbackInfo 入参，argc 为 inout，其他出参
NAPI_EXPORT NAPICommonStatus napi_get_cb_info(NAPIEnv env, NAPICallbackInfo callbackInfo, size_t *argc, NAPIValue *argv,
                                              NAPIValue *thisArg, void **data);

NAPI_EXPORT NAPICommonStatus napi_get_new_target(NAPIEnv env, NAPICallbackInfo callbackInfo, NAPIValue *result);

// finalizeCB/data/finalizeHint 可空
NAPI_EXPORT NAPIExceptionStatus napi_create_external(NAPIEnv env, void *data, NAPIFinalize finalizeCB,
                                                     void *finalizeHint, NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus napi_get_value_external(NAPIEnv env, NAPIValue value, void **result);

// Set initial_refcount to 0 for a weak reference, >0 for a strong reference.
// QuickJS 和 JavaScriptCore 实现弱引用会产生异常
NAPI_EXPORT NAPIExceptionStatus napi_create_reference(NAPIEnv env, NAPIValue value, uint32_t initialRefCount,
                                                      NAPIRef *result);

NAPI_EXPORT NAPIExceptionStatus napi_delete_reference(NAPIEnv env, NAPIRef ref);

// result 可空
NAPI_EXPORT NAPIExceptionStatus napi_reference_ref(NAPIEnv env, NAPIRef ref, uint32_t *result);

// result 可空
NAPI_EXPORT NAPIExceptionStatus napi_reference_unref(NAPIEnv env, NAPIRef ref, uint32_t *result);

NAPI_EXPORT NAPIExceptionStatus napi_get_reference_value(NAPIEnv env, NAPIRef ref, NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus napi_open_handle_scope(NAPIEnv env, NAPIHandleScope *result);

NAPI_EXPORT NAPICommonStatus napi_close_handle_scope(NAPIEnv env, NAPIHandleScope scope);

NAPI_EXPORT NAPIErrorStatus napi_open_escapable_handle_scope(NAPIEnv env, NAPIEscapableHandleScope *result);

NAPI_EXPORT NAPICommonStatus napi_close_escapable_handle_scope(NAPIEnv env, NAPIEscapableHandleScope scope);

NAPI_EXPORT NAPIErrorStatus napi_escape_handle(NAPIEnv env, NAPIEscapableHandleScope scope, NAPIValue escapee,
                                               NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_throw(NAPIEnv env, NAPIValue error);

NAPI_EXPORT NAPIErrorStatus napi_get_and_clear_last_exception(NAPIEnv env, NAPIValue *result);

NAPI_EXPORT NAPICommonStatus NAPIClearLastException(NAPIEnv env);

// 自定义函数
// utf8Script/utf8SourceUrl/result 可空
NAPI_EXPORT NAPIExceptionStatus NAPIRunScript(NAPIEnv env, const char *script, const char *sourceUrl,
                                              NAPIValue *result);

// 推荐实现层针对 utf8name 为空情况做处理，比如当做 ""
// data 可空
NAPI_EXPORT NAPIExceptionStatus NAPIDefineClass(NAPIEnv env, const char *utf8name, NAPICallback constructor, void *data,
                                                NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus NAPICreateRuntime(NAPIRuntime *runtime);

// 以下为 fork 扩展，不属于 Node-API 标准，Hummer 的 Java 层通过 JNI 间接调用。

// 设置 runtime 的内存上限（字节，按 QuickJS 的分配口径统计）。
// 超过上限后 QuickJS 抛 InternalError: out of memory；该异常可以被作者 try/catch 接住，
// 所以宿主要用 NAPIQueryAndClearMemoryLimitExceeded 判断是否真的触发过上限。
// limit 传 (size_t)-1 表示不限制；上限按进程内整个 runtime 统计（多个上下文共用）。
NAPI_EXPORT NAPICommonStatus NAPISetRuntimeMemoryLimit(NAPIRuntime runtime, size_t limit);

// 请求中断 runtime 上当前正在执行的那一次 JS 执行。
// 只做原子置位，可从其他线程（例如看门狗线程）安全调用。
// T58 r7 起同时置位 QuickJS runtime 的快路径标志：下一个字节码检查点就会
// 进入中断回调，不再等到 interrupt_counter 走完 10000 次轮询；每轮检查点少、
// 轮内又长时间停在原生内建（如大数组 fill）的脚本也能很快停下。
// 回调读到标志后清零并抛 InternalError: interrupted，该异常作者 try/catch 接不住；
// 清标志保证只停当前这一次执行，下一次不受影响。
// 如果没有执行正在跑，标志会留到下一次执行；宿主应只在确认有执行进行中时调用。
NAPI_EXPORT NAPICommonStatus NAPIRequestInterrupt(NAPIRuntime runtime);

// 清除尚未被消费的中断请求（原子清零，可从任意线程调用）。
// 用途：中断请求若落在两次执行之间，标志会留到下一次执行。宿主应在每次执行开始前
// 调用一次，避免上一次遗留的请求打断这一次无关的执行。
NAPI_EXPORT NAPICommonStatus NAPIClearInterrupt(NAPIRuntime runtime);

// 查询并清除“自上次查询以来是否触发过内存上限”的标志。
// 标志由 NAPICreateRuntime 安装的自定义分配器在 QuickJS 分配超限时置位；
// 返回 true 表示触发过，同时把标志清零，供下一次执行重新统计。
// runtime/exceeded 为空返回 NAPICommonInvalidArg。
NAPI_EXPORT NAPICommonStatus NAPIQueryAndClearMemoryLimitExceeded(NAPIRuntime runtime, bool *exceeded);

// 立即跑一次 QuickJS 的完整 GC（JS_RunGC）。只能在 JS 线程调用：runtime 是线程私有的。
// 用途：Hummer 被移除的视图树要等 JS 包装对象回收后才从 ObjectPool 释放；JS 堆本身很小、
// 原生视图很多时，QuickJS 按 js_malloc 触发的 GC 会来得很晚，进程 RSS 先到看门狗上限。
// 宿主在 RSS 越过软水位、或看门狗准备按超限杀进程之前主动调用，把可回收的旧视图树收掉。
// 一次调用只收当前可达性已经断开的对象；Hummer 的 onDestroy 还会逐层 post 解保护，
// 所以通常要隔一会儿再调用一次（2–3 轮）才能收完整棵旧树。
NAPI_EXPORT NAPICommonStatus NAPICollectGarbage(NAPIRuntime runtime);

// 读当前 runtime 的 QuickJS 堆分项（JS_ComputeMemoryUsage）。只能在 JS 线程调用。
// 用途：调试时看 JS 堆里是字符串、对象还是数组占了大头（T60 r39）；遍历整个堆，
// 堆大时要几十毫秒，不要放在热路径上。
// out 按下面的下标依次写入，最多写 count 个；count 小于 NAPI_MEMORY_USAGE_COUNT 时只写前 count 个。
enum
{
    NAPI_MEMORY_MALLOC_SIZE = 0,   // QuickJS 分配器统计的总字节（与内存上限同口径）
    NAPI_MEMORY_MALLOC_LIMIT,      // 当前上限，-1 为不限制
    NAPI_MEMORY_MALLOC_COUNT,
    NAPI_MEMORY_ATOM_COUNT,
    NAPI_MEMORY_ATOM_SIZE,
    NAPI_MEMORY_STR_COUNT,
    NAPI_MEMORY_STR_SIZE,
    NAPI_MEMORY_OBJ_COUNT,
    NAPI_MEMORY_OBJ_SIZE,
    NAPI_MEMORY_PROP_COUNT,
    NAPI_MEMORY_PROP_SIZE,
    NAPI_MEMORY_SHAPE_COUNT,
    NAPI_MEMORY_SHAPE_SIZE,
    NAPI_MEMORY_JS_FUNC_COUNT,
    NAPI_MEMORY_JS_FUNC_SIZE,      // 含字节码
    NAPI_MEMORY_C_FUNC_COUNT,
    NAPI_MEMORY_ARRAY_COUNT,
    NAPI_MEMORY_FAST_ARRAY_COUNT,
    NAPI_MEMORY_FAST_ARRAY_ELEMENTS,
    NAPI_MEMORY_BINARY_OBJECT_COUNT,
    NAPI_MEMORY_BINARY_OBJECT_SIZE, // ArrayBuffer/TypedArray 的数据
    NAPI_MEMORY_USAGE_COUNT
};
NAPI_EXPORT NAPICommonStatus NAPIGetMemoryUsage(NAPIRuntime runtime, int64_t *out, size_t count);

// ---- fork 扩展：原生 ES 模块加载 ----
// C 侧不读文件系统。模块名规范化与源码都由宿主提供（Hummer JNI 转给 Java/Kotlin）；
// 宿主也可以先用 NAPISetModuleSource 预置整张模块表，加载器先查表，未命中再回调。
// 所有回调都在 JS 线程、一次求值的过程中同步调用。

// 规范化模块名。base_name 是引用方模块名（入口或已规范化名），module_name 是 import 原始说明符。
// 把以 NUL 结尾的 UTF-8 规范名写进 out（容量 out_capacity 含结尾 NUL），长度写进 out_length。
// 返回 NAPICommonOK 表示成功；返回其它状态或超长时，加载器会向 JS 抛 cannot load module。
typedef NAPICommonStatus (*NAPIModuleNormalizeFunc)(void *opaque, NAPIEnv env, const char *base_name,
                                                    const char *module_name, char *out, size_t out_capacity,
                                                    size_t *out_length);

// 按规范化模块名取源码。成功时 *source 指向 UTF-8 源码，*source_len 为字节数；
// 源码只需在回调返回后、加载器完成本次 JS_Eval 前保持有效。取不到时返回非 OK。
typedef NAPICommonStatus (*NAPIModuleLoadFunc)(void *opaque, NAPIEnv env, const char *module_name,
                                               const char **source, size_t *source_len);

// 给 runtime 安装模块加载回调。normalize 为空时按原样返回说明符（宿主需保证说明符已是规范名）；
// load 为空时只查 NAPISetModuleSource 预置表。opaque 原样回传给两个回调。
NAPI_EXPORT NAPICommonStatus NAPISetModuleLoader(NAPIRuntime runtime, NAPIModuleNormalizeFunc normalize,
                                                 NAPIModuleLoadFunc load, void *opaque);

// 预置一条“模块名 → 源码”。runtime 会复制名字与源码，直到 NAPIClearModuleSources 或 runtime 释放。
// 同名重复设置会覆盖。用于宿主一次性注入整张模块图，避免每次 import 都过 JNI。
NAPI_EXPORT NAPICommonStatus NAPISetModuleSource(NAPIRuntime runtime, const char *module_name,
                                                 const char *source, size_t source_len);

// 清空预置模块表。不影响已求值的模块。
NAPI_EXPORT NAPICommonStatus NAPIClearModuleSources(NAPIRuntime runtime);

// 以 ES 模块语义求值入口源码（JS_EVAL_TYPE_MODULE），返回入口模块的命名空间对象。
// 支持静态 import/export、动态 import() 与 import.meta.url；顶层 await 产生的 Promise
// 作业会在返回前排空，中断/异常时停止排空并保留异常（带模块名与行列号）。
// 现有 NAPIRunScript 的脚本模式行为不变。
NAPI_EXPORT NAPIExceptionStatus NAPIRunModule(NAPIEnv env, const char *source, const char *sourceUrl,
                                              NAPIValue *result);

NAPI_EXPORT NAPIErrorStatus NAPICreateEnv(NAPIEnv *env, NAPIRuntime runtime);

NAPI_EXPORT NAPICommonStatus NAPIFreeEnv(NAPIEnv env);

NAPI_EXPORT NAPICommonStatus NAPIFreeRuntime(NAPIRuntime runtime);

NAPI_EXPORT NAPIErrorStatus NAPIGetValueStringUTF8(NAPIEnv env, NAPIValue value, const char **result);

NAPI_EXPORT NAPICommonStatus NAPIFreeUTF8String(NAPIEnv env, const char *cString);

NAPI_EXPORT NAPIExceptionStatus NAPICompileToByteBuffer(NAPIEnv env, const char *script, const char *sourceUrl,
                                                        const uint8_t **byteBuffer, size_t *bufferSize);

NAPI_EXPORT NAPICommonStatus NAPIFreeByteBuffer(NAPIEnv env, const uint8_t *byteBuffer);

NAPI_EXPORT NAPIExceptionStatus NAPIRunByteBuffer(NAPIEnv env, const uint8_t *byteBuffer, size_t bufferSize,
                                                  NAPIValue *result);

#pragma mark - 间接函数

NAPI_EXPORT NAPIExceptionStatus napi_set_named_property(NAPIEnv env, NAPIValue object, const char *utf8name,
                                                        NAPIValue value);

NAPI_EXPORT NAPIExceptionStatus napi_get_named_property(NAPIEnv env, NAPIValue object, const char *utf8name,
                                                        NAPIValue *result);

NAPI_EXPORT NAPIExceptionStatus napi_strict_equals(NAPIEnv env, NAPIValue lhs, NAPIValue rhs, bool *result);

NAPI_EXPORT NAPIExceptionStatus NAPIParseUTF8JSONString(NAPIEnv env, const char *utf8String, NAPIValue *result);

EXTERN_C_END

#endif // SRC_JS_NATIVE_API_H_
