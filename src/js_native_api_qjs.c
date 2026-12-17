// 所有函数都可能抛出 NAPIInvalidArg NAPIOK
// 当返回值为 NAPIOK 时候，必须保证 result 可用，但是发生错误的时候，result 也可能会被修改，所以建议不要对 result 做
// NULL 初始化

#include <assert.h>
#include <napi/js_native_api.h>
#include <napi/js_native_api_debugger.h>
#include <quickjs.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/queue.h>
// malloc_usable_size（Android/Linux）与 _msize（Windows，宿主机测试用）
#if defined(__APPLE__)
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

#include <limits.h>

// E10 实验（ADR-0047）：QuickJS 分叉仓 e10-jsx 分支提供这两个 flag；用 ws 分支的
// QuickJS 构建时头文件里没有它们，定义为 0 后行为与改动前完全一致，方便本分支的
// 引擎源码仍能在 ws 上编译和跑宿主机测试。e10 构建由 build-qjs-win.sh 加
// -DCONFIG_QUICKJS_JSX 真正打开 JSX 解析。
#ifndef JS_EVAL_FLAG_JSX
#define JS_EVAL_FLAG_JSX 0
#endif
#ifndef JS_EVAL_FLAG_REJECT_TLA
#define JS_EVAL_FLAG_REJECT_TLA 0
#endif

#ifndef SLIST_FOREACH_SAFE
#define SLIST_FOREACH_SAFE(var, head, field, tvar)                                                                     \
    for ((var) = SLIST_FIRST((head)); (var) && ((tvar) = SLIST_NEXT((var), field), 1); (var) = (tvar))
#endif

#ifndef LIST_FOREACH_SAFE
#define LIST_FOREACH_SAFE(var, head, field, tvar)                                                                      \
    for ((var) = LIST_FIRST((head)); (var) && ((tvar) = LIST_NEXT((var), field), 1); (var) = (tvar))
#endif

#define RETURN_STATUS_IF_FALSE(condition, status)                                                                      \
    if (__builtin_expect(!(condition), false))                                                                         \
    {                                                                                                                  \
        return status;                                                                                                 \
    }

#define CHECK_NAPI(expr, exprStatus, returnStatus)                                                                     \
    {                                                                                                                  \
        NAPI##exprStatus##Status status = expr;                                                                        \
        if (__builtin_expect(status != NAPI##exprStatus##OK, false))                                                   \
        {                                                                                                              \
            return (NAPI##returnStatus##Status)status;                                                                 \
        }                                                                                                              \
    }

#define CHECK_ARG(arg, status)                                                                                         \
    if (__builtin_expect(!(arg), false))                                                                               \
    {                                                                                                                  \
        return NAPI##status##InvalidArg;                                                                               \
    }

// JS_GetException 会转移所有权
// JS_Throw 会获取所有权
// 所以如果存在异常，先获取所有权，再交还所有权，最终所有权依旧在
// QuickJS 2026 改了 JS_GetException 的正常返回值：无异常时是 JS_UNINITIALIZED，旧版是 JS_NULL。
// 所以下面所有“无异常”判断都要同时认 JS_IsNull 和 JS_IsUninitialized。
// NAPI_PREAMBLE 同时会检查 env->context
#define NAPI_PREAMBLE(env)                                                                                             \
    {                                                                                                                  \
        CHECK_ARG(env, Exception)                                                                                      \
        JSValue exceptionValue = JS_GetException((env)->context);                                                      \
        if (__builtin_expect(!(JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)), false))                                                       \
        {                                                                                                              \
            JS_Throw((env)->context, exceptionValue);                                                                  \
                                                                                                                       \
            return NAPIExceptionPendingException;                                                                      \
        }                                                                                                              \
        RETURN_STATUS_IF_FALSE(!(env)->isThrowNull, NAPIExceptionPendingException)                                     \
    }

struct Handle
{
    JSValue value;            // size_t * 2
    SLIST_ENTRY(Handle) node; // size_t
};

struct OpaqueNAPIHandleScope
{
    LIST_ENTRY(OpaqueNAPIHandleScope) node; // size_t
    SLIST_HEAD(, Handle) handleList;        // size_t
};

struct OpaqueNAPIRef
{
    JSValue value;                  // size_t * 2
    LIST_ENTRY(OpaqueNAPIRef) node; // size_t * 2
    uint8_t referenceCount;         // 8
};

struct WeakReference
{
    LIST_ENTRY(WeakReference) node; // size_t * 2
    // 目前还有效的弱引用
    LIST_HEAD(, OpaqueNAPIRef) weakRefList; // size_t
    // NAPIFreeEnv 会 free 所有 NAPIRef，referenceFinalize() 就只需要 free 自身结构体
    bool isEnvFreed;
};

// 1. external -> 不透明指针 + finalizer + 调用一个回调
// 2. Function -> JSValue data 数组 + finalizer
// 3. Constructor -> .[[prototype]] = new External()
// 4. Reference -> 引用计数 + setWeak/clearWeak -> referenceSymbolValue

struct OpaqueNAPIEnv
{
    JSValue referenceSymbolValue;                       // size_t * 2
    NAPIRuntime runtime;                                // size_t
    JSContext *context;                                 // size_t
    LIST_HEAD(, OpaqueNAPIHandleScope) handleScopeList; // size_t
    LIST_HEAD(, WeakReference) weakReferenceList;       // size_t
    LIST_HEAD(, OpaqueNAPIRef) strongRefList;           // size_t
    LIST_HEAD(, OpaqueNAPIRef) valueList;               // size_t
    bool isThrowNull;
};

// 自定义分配器的统计信息，作为 JSMallocState.opaque 传给 QuickJS。
// JS_NewRuntime2 创建 runtime 期间就要用到它，所以内嵌在 OpaqueNAPIRuntime 里，
// 结构体本身不搬家，指针一直有效。
struct WSMemoryStats
{
    // 分配超过 JS_SetMemoryLimit 设的上限时置位；宿主查询后清零。
    // 分配在 JS 执行线程写，查询可能来自宿主其他线程，所以用原子访问。
    int limit_exceeded;
};

// 宿主导入的“模块名 → 源码”条目。名字是规范化后的模块名，源码复制一份自行持有，
// 避免宿主在求值期间改动或释放缓冲区。只在 JS 线程读写。
struct WSModuleSource
{
    char *name;
    char *source; // 以 NUL 结尾，供 JS_Eval 直接使用
    size_t source_len;
    LIST_ENTRY(WSModuleSource) node;
};

struct OpaqueNAPIRuntime
{
    JSRuntime *runtime;           // size_t
    struct WSMemoryStats memStats;
    // 中断请求标志：任意线程原子置位，QuickJS 中断回调读到后清零并返回非零。
    int interrupt_requested;
    // 本次 drain 中是否消费过中断请求。中断可能落在 Promise 作业里，被模块求值
    // 转成 Promise 拒绝而不是作业异常；只看 interrupt_requested 会漏掉这种情况。
    int interrupt_consumed;
    // processPendingTask 的嵌套深度：只有最外层负责清空上面的标记。
    int drain_depth;
    JSClassID constructorClassId; // uint32_t
    JSClassID functionClassId;    // uint32_t
    JSClassID externalClassId;    // uint32_t
    // 原生 ES 模块加载（fork 扩展）：宿主提供的规范化与取源码回调。
    // 回调里拿到的 opaque 是 module_load_opaque，env 是当前求值的 NAPIEnv。
    NAPIModuleNormalizeFunc module_normalize;
    NAPIModuleLoadFunc module_load;
    void *module_load_opaque;
    // 当前正在求值的 env，供模块回调转成 JS 上下文；只在 NAPIRunModule 与
    // processPendingTask 期间设置，退出时恢复为 NULL。
    NAPIEnv active_env;
    // 宿主通过 NAPISetModuleSource 预置的模块表；加载器先查表，未命中再回调宿主。
    LIST_HEAD(, WSModuleSource) module_sources;
};

// 模块加载内部函数的前向声明：公开的 NAPI* 接口在 NAPIRunScript 之后，
// 而具体实现在 NAPICreateRuntime 之前，先声明避免 C 的“先定义后使用”限制。
static struct WSModuleSource *ws_find_module_source(struct OpaqueNAPIRuntime *runtime, const char *module_name);
static void ws_set_import_meta_url(JSContext *ctx, JSModuleDef *module, const char *url);
static void ws_free_module_sources(struct OpaqueNAPIRuntime *runtime);

// 这个函数不会修改引用计数和所有权
// NAPIHandleScopeEmpty/NAPIMemoryError
static NAPIErrorStatus addValueToHandleScope(NAPIEnv env, JSValue value, struct Handle **result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    RETURN_STATUS_IF_FALSE(!LIST_EMPTY(&env->handleScopeList), NAPIErrorHandleScopeEmpty)
    *result = malloc(sizeof(struct Handle));
    RETURN_STATUS_IF_FALSE(*result, NAPIErrorMemoryError)
    (*result)->value = value;
    NAPIHandleScope handleScope = LIST_FIRST(&env->handleScopeList);
    SLIST_INSERT_HEAD(&handleScope->handleList, *result, node);

    return NAPIErrorOK;
}

static JSValueConst undefinedValue = JS_UNDEFINED;

NAPICommonStatus napi_get_undefined(NAPIEnv env, NAPIValue *result)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(result, Common)

    *result = (NAPIValue)&undefinedValue;

    return NAPICommonOK;
}

static JSValueConst nullValue = JS_NULL;

NAPICommonStatus napi_get_null(NAPIEnv env, NAPIValue *result)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(result, Common)

    *result = (NAPIValue)&nullValue;

    return NAPICommonOK;
}

#ifndef NDEBUG
static char *const JS_GET_GLOBAL_OBJECT_EXCEPTION = "JS_GetGlobalObject() -> JS_EXCEPTION.";
static char *const FUNCTION_CLASS_ID_ZERO = "functionClassId must not be 0.";

static char *const CONSTRUCTOR_CLASS_ID_ZERO = "constructorClassId must not be 0.";
static char *const NAPI_CLOSE_HANDLE_SCOPE_ERROR = "napi_close_handle_scope() return error.";
#endif

// NAPIGenericFailure + addValueToHandleScope
NAPIErrorStatus napi_get_global(NAPIEnv env, NAPIValue *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    // JS_GetGlobalObject 返回已经引用计数 +1
    // 实际上 globalValue 可能为 JS_EXCEPTION，但是由于不是 JS_GetGlobalObject 中发生的异常，因此返回 generic failure
    JSValue globalValue = JS_GetGlobalObject(env->context);
    if (__builtin_expect(JS_IsException(globalValue), false))
    {
        assert(false && JS_GET_GLOBAL_OBJECT_EXCEPTION);

        return NAPIErrorGenericFailure;
    }
    struct Handle *globalHandle;
    NAPIErrorStatus status = addValueToHandleScope(env, globalValue, &globalHandle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, globalValue);

        return status;
    }
    *result = (NAPIValue)&globalHandle->value;

    return NAPIErrorOK;
}

static JSValue trueValue = JS_TRUE;

static JSValue falseValue = JS_FALSE;

NAPIErrorStatus napi_get_boolean(NAPIEnv env, bool value, NAPIValue *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    *result = (NAPIValue)(value ? &trueValue : &falseValue);

    return NAPIErrorOK;
}

// + addValueToHandleScope
NAPIErrorStatus napi_create_double(NAPIEnv env, double value, NAPIValue *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    JSValue jsValue = JS_NewFloat64(env->context, value);
    struct Handle *handle;
    CHECK_NAPI(addValueToHandleScope(env, jsValue, &handle), Error, Error)
    *result = (NAPIValue)&handle->value;

    return NAPIErrorOK;
}

// NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus napi_create_string_utf8(NAPIEnv env, const char *str, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(result, Exception)

    size_t length;
    if (str)
    {
        length = strlen(str);
    }
    else
    {
        // str 依旧保持 NULL
        length = 0;
    }
    // length == 0 的情况下会返回 ""
    JSValue stringValue = JS_NewStringLen(env->context, str, length);
    RETURN_STATUS_IF_FALSE(!JS_IsException(stringValue), NAPIExceptionPendingException)
    struct Handle *stringHandle;
    NAPIErrorStatus status = addValueToHandleScope(env, stringValue, &stringHandle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, stringValue);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&stringHandle->value;

    return NAPIExceptionOK;
}

typedef struct
{
    NAPIEnv env; // size_t
    void *data;  // size_t
} BaseInfo;

typedef struct
{
    BaseInfo baseInfo;
    NAPICallback callback; // size_t
} FunctionInfo;

// classId 必须为 0 才会被分配
// static JSClassID functionClassId = 0;

struct OpaqueNAPICallbackInfo
{
    JSValueConst newTarget; // size_t * 2
    JSValueConst thisArg;   // size_t * 2
    JSValueConst *argv;     // size_t * 2
    void *data;             // size_t
    int argc;
};

static JSValue callAsFunction(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv, int magic,
                              JSValue *funcData)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    NAPIRuntime runtime = JS_GetRuntimeOpaque(rt);
    if (__builtin_expect(!runtime->functionClassId, false))
    {
        assert(false && FUNCTION_CLASS_ID_ZERO);

        return undefinedValue;
    }
    // 固定 1 参数
    // JS_GetOpaque 不会抛出异常
    FunctionInfo *functionInfo = JS_GetOpaque(funcData[0], runtime->functionClassId);
    if (__builtin_expect(!functionInfo || !functionInfo->callback || !functionInfo->baseInfo.env, false))
    {
        assert(false && "callAsFunction() body use JS_GetOpaque() return error.");

        return undefinedValue;
    }
    // thisVal 有可能为 undefined，如果直接调用函数，比如 test() 而不是 this.test() 或者 globalThis.test()
    bool useGlobalValue = false;
    if (JS_IsUndefined(thisVal))
    {
        useGlobalValue = true;
        thisVal = JS_GetGlobalObject(ctx);
        if (__builtin_expect(JS_IsException(thisVal), false))
        {
            assert(false && JS_GET_GLOBAL_OBJECT_EXCEPTION);

            return undefinedValue;
        }
    }
    struct OpaqueNAPICallbackInfo callbackInfo = {undefinedValue, thisVal, argv, functionInfo->baseInfo.data, argc};
    // napi_open_handle_scope 失败需要容错，这里需要初始化为 NULL 判断
    NAPIHandleScope handleScope = NULL;
    // 内存分配失败，由最外层做 HandleScope
    {
        NAPIErrorStatus status = napi_open_handle_scope(functionInfo->baseInfo.env, &handleScope);
        assert(status == NAPIErrorOK);
        (void)status;
    }
    // callback 调用后，返回值应当属于当前 handleScope 管理，否则业务方后果自负
    NAPIValue retVal = functionInfo->callback(functionInfo->baseInfo.env, &callbackInfo);
    if (useGlobalValue)
    {
        // 释放 thisVal = JS_GetGlobalObject(ctx); 的情况
        JS_FreeValue(ctx, thisVal);
    }
    // Check NULL
    JSValue returnValue = undefinedValue;
    if (retVal)
    {
        // 正常返回值应当是由 HandleScope 持有，所以需要引用计数 +1
        // 该代码执行后，一份所有权在 handleScope，或者是 undefinedValue
        // 一份所有权是 JS_DupValue()
        returnValue = JS_DupValue(ctx, *((JSValue *)retVal));
    }
    // handleScope
    // 关闭 handleScope 后，返回值只可能为 undefinedValue，或者 JS_DupValue() -> returnValue
    // 除非 handleScope == NULL，但是这种情况不影响后续代码的执行
    if (handleScope)
    {
        NAPICommonStatus commonStatus = napi_close_handle_scope(functionInfo->baseInfo.env, handleScope);
        if (__builtin_expect(commonStatus != NAPICommonOK, false))
        {
            JS_FreeValue(ctx, returnValue);
            assert(false && NAPI_CLOSE_HANDLE_SCOPE_ERROR);

            return undefinedValue;
        }
    }
    // Check exception
    JSValue exceptionValue = JS_GetException(ctx);
    if (!(JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
    {
        JS_FreeValue(ctx, returnValue);

        // JS_Throw() -> JS_EXCEPTION
        return JS_Throw(ctx, exceptionValue);
    }
    if (functionInfo->baseInfo.env->isThrowNull)
    {
        JS_FreeValue(ctx, returnValue);
        functionInfo->baseInfo.env->isThrowNull = false;

        return JS_EXCEPTION;
    }

    return returnValue;
}

// NAPIMemoryError/NAPIPendingException + addValueToHandleScope + napi_create_string_utf8
NAPIExceptionStatus napi_create_function(NAPIEnv env, const char *utf8name, NAPICallback cb, void *data,
                                         NAPIValue *result)
{
    NAPI_PREAMBLE(env)
    CHECK_ARG(cb, Exception)
    CHECK_ARG(result, Exception)

    // TODO(ChasonTang): napi_open_handle_scope() 并使用 bool 控制两种情况

    NAPIValue nameValue;
    CHECK_NAPI(napi_create_string_utf8(env, utf8name, &nameValue), Exception, Exception)

    // malloc
    FunctionInfo *functionInfo = malloc(sizeof(FunctionInfo));
    RETURN_STATUS_IF_FALSE(functionInfo, NAPIExceptionMemoryError)
    functionInfo->baseInfo.env = env;
    functionInfo->baseInfo.data = data;
    functionInfo->callback = cb;

    if (__builtin_expect(!env->runtime->functionClassId, false))
    {
        assert(false && FUNCTION_CLASS_ID_ZERO);
        free(functionInfo);

        return NAPIExceptionGenericFailure;
    }
    // rc: 1
    JSValue dataValue = JS_NewObjectClass(env->context, (int)env->runtime->functionClassId);
    if (__builtin_expect(JS_IsException(dataValue), false))
    {
        free(functionInfo);

        return NAPIExceptionPendingException;
    }
    // functionInfo 生命周期被 JSValue 托管
    JS_SetOpaque(dataValue, functionInfo);

    // dataValue 引用计数 +1 => rc: 2
    // 默认创建 name: ""
    JSValue functionValue = JS_NewCFunctionData(env->context, callAsFunction, 0, 0, 1, &dataValue);
    // 转移所有权
    JS_FreeValue(env->context, dataValue);
    // 如果 functionValue 创建失败，dataValue rc 不会被 +1，上面的引用计数 -1 => rc 为
    // 0，发生垃圾回收，FunctionInfo 结构体也被回收
    RETURN_STATUS_IF_FALSE(!JS_IsException(functionValue), NAPIExceptionPendingException)
    {
        // JS_DefinePropertyValueStr -> JS_DefinePropertyValue 转移所有权，并自动传入 JS_PROP_HAS_CONFIGURABLE
        int returnStatus =
            JS_DefinePropertyValueStr(env->context, functionValue, "name",
                                      JS_DupValue(env->context, *((JSValue *)nameValue)), JS_PROP_CONFIGURABLE);
        // 没有传入 JS_PROP_THROW 也不代表不会返回 -1，传入 JS_PROP_THROW 的意思是，所有 false 情况会变成 exception
        if (__builtin_expect(returnStatus == -1, false))
        {
            JS_FreeValue(env->context, functionValue);

            return NAPIExceptionPendingException;
        }
    }
    struct Handle *functionHandle;
    NAPIErrorStatus status = addValueToHandleScope(env, functionValue, &functionHandle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        // 由于 dataValue 所有权被 functionValue 持有，所以只需要对 functionValue 做引用计数 -1
        JS_FreeValue(env->context, functionValue);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&functionHandle->value;

    return NAPIExceptionOK;
}

// static JSClassID externalClassId = 0;

NAPICommonStatus napi_typeof(NAPIEnv env, NAPIValue value, NAPIValueType *result)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(value, Common)
    CHECK_ARG(result, Common)

    JSValue jsValue = *((JSValue *)value);
    if (JS_IsUndefined(jsValue))
    {
        *result = NAPIUndefined;
    }
    else if (JS_IsNull(jsValue))
    {
        *result = NAPINull;
    }
    else if (JS_IsNumber(jsValue))
    {
        *result = NAPINumber;
    }
    else if (JS_IsBool(jsValue))
    {
        *result = NAPIBoolean;
    }
    else if (JS_IsString(jsValue))
    {
        *result = NAPIString;
    }
    else if (JS_IsSymbol(jsValue))
    {
        *result = NAPISymbol;
    }
    else if (JS_IsFunction(env->context, jsValue))
    {
        *result = NAPIFunction;
    }
    else if (JS_GetOpaque(jsValue, env->runtime->externalClassId))
    {
        // JS_GetOpaque 会检查 classId
        *result = NAPIExternal;
    }
    else if (JS_IsObject(jsValue))
    {
        *result = NAPIObject;
    }
    else
    {
        return NAPICommonInvalidArg;
    }

    return NAPICommonOK;
}

// NAPINumberExpected
NAPIErrorStatus napi_get_value_double(NAPIEnv env, NAPIValue value, double *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(value, Error)
    CHECK_ARG(result, Error)

    JSValue jsValue = *((JSValue *)value);
    int tag = JS_VALUE_GET_TAG(jsValue);
    if (tag == JS_TAG_INT)
    {
        *result = JS_VALUE_GET_INT(jsValue);
    }
    else if (JS_TAG_IS_FLOAT64(tag))
    {
        *result = JS_VALUE_GET_FLOAT64(jsValue);
    }
    else
    {
        return NAPIErrorNumberExpected;
    }

    return NAPIErrorOK;
}

// NAPIBooleanExpected
NAPIErrorStatus napi_get_value_bool(NAPIEnv env, NAPIValue value, bool *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(value, Error)
    CHECK_ARG(result, Error)

    RETURN_STATUS_IF_FALSE(JS_IsBool(*((JSValue *)value)), NAPIErrorBooleanExpected)
    *result = JS_VALUE_GET_BOOL(*((JSValue *)value));

    return NAPIErrorOK;
}

// NAPIPendingException + napi_get_boolean
NAPIExceptionStatus napi_coerce_to_bool(NAPIEnv env, NAPIValue value, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(value, Exception)
    CHECK_ARG(result, Exception)

    int boolStatus = JS_ToBool(env->context, *((JSValue *)value));
    RETURN_STATUS_IF_FALSE(boolStatus != -1, NAPIExceptionPendingException)
    CHECK_NAPI(napi_get_boolean(env, boolStatus, result), Error, Exception)

    return NAPIExceptionOK;
}

// NAPIPendingException + napi_create_double
NAPIExceptionStatus napi_coerce_to_number(NAPIEnv env, NAPIValue value, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(value, Exception)
    CHECK_ARG(result, Exception)

    double doubleValue;
    // JS_ToFloat64 只有 -1 0 两种
    int floatStatus = JS_ToFloat64(env->context, &doubleValue, *((JSValue *)value));
    RETURN_STATUS_IF_FALSE(floatStatus != -1, NAPIExceptionPendingException)
    CHECK_NAPI(napi_create_double(env, doubleValue, result), Error, Exception)

    return NAPIExceptionOK;
}

// NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus napi_coerce_to_string(NAPIEnv env, NAPIValue value, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(value, Exception)
    CHECK_ARG(result, Exception)

    JSValue stringValue = JS_ToString(env->context, *((JSValue *)value));
    RETURN_STATUS_IF_FALSE(!JS_IsException(stringValue), NAPIExceptionPendingException)
    struct Handle *stringHandle;
    NAPIErrorStatus status = addValueToHandleScope(env, stringValue, &stringHandle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, stringValue);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&stringHandle->value;

    return NAPIExceptionOK;
}

// NAPIPendingException/NAPIGenericFailure
NAPIExceptionStatus napi_set_property(NAPIEnv env, NAPIValue object, NAPIValue key, NAPIValue value)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(object, Exception)
    CHECK_ARG(key, Exception)
    CHECK_ARG(value, Exception)

    JSAtom atom = JS_ValueToAtom(env->context, *((JSValue *)key));
    RETURN_STATUS_IF_FALSE(atom != JS_ATOM_NULL, NAPIExceptionPendingException)
    // TODO(ChasonTang): 检查 JS_SetProperty -> JS_SetPropertyInternal 传入的 JS_PROP_THROW 和主流 JS 引擎是否一致
    // JS_SetProperty 转移所有权
    int status =
        JS_SetProperty(env->context, *((JSValue *)object), atom, JS_DupValue(env->context, *((JSValue *)value)));
    if (__builtin_expect(!status, false))
    {
        assert(false && "JS_SetProperty() -> false");

        return NAPIExceptionGenericFailure;
    }
    JS_FreeAtom(env->context, atom);
    RETURN_STATUS_IF_FALSE(status != -1, NAPIExceptionPendingException)

    return NAPIExceptionOK;
}

// NAPIPendingException
NAPIExceptionStatus napi_has_property(NAPIEnv env, NAPIValue object, NAPIValue key, bool *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(object, Exception)
    CHECK_ARG(key, Exception)
    CHECK_ARG(result, Exception)

    JSAtom atom = JS_ValueToAtom(env->context, *((JSValue *)key));
    RETURN_STATUS_IF_FALSE(atom != JS_ATOM_NULL, NAPIExceptionPendingException)
    int status = JS_HasProperty(env->context, *((JSValue *)object), atom);
    JS_FreeAtom(env->context, atom);
    RETURN_STATUS_IF_FALSE(status != -1, NAPIExceptionPendingException)
    *result = status;

    return NAPIExceptionOK;
}

// NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus napi_get_property(NAPIEnv env, NAPIValue object, NAPIValue key, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(object, Exception)
    CHECK_ARG(key, Exception)
    CHECK_ARG(result, Exception)

    JSAtom atom = JS_ValueToAtom(env->context, *((JSValue *)key));
    RETURN_STATUS_IF_FALSE(atom != JS_ATOM_NULL, NAPIExceptionPendingException)
    // JS_GetProperty -> JS_GetPropertyInternal 传入 throw_ref_error = 0，不代表不会抛出异常
    // 正常 JS 引擎，当引用不存在的时候，不会抛出异常 '%s' is not defined
    JSValue value = JS_GetProperty(env->context, *((JSValue *)object), atom);
    JS_FreeAtom(env->context, atom);
    RETURN_STATUS_IF_FALSE(!JS_IsException(value), NAPIExceptionPendingException)
    struct Handle *handle;
    NAPIErrorStatus status = addValueToHandleScope(env, value, &handle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, value);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&handle->value;

    return NAPIExceptionOK;
}

// NAPIPendingException
NAPIExceptionStatus napi_delete_property(NAPIEnv env, NAPIValue object, NAPIValue key, bool *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(object, Exception)
    CHECK_ARG(key, Exception)

    JSAtom atom = JS_ValueToAtom(env->context, *((JSValue *)key));
    RETURN_STATUS_IF_FALSE(atom != JS_ATOM_NULL, NAPIExceptionPendingException)
    // 不抛出 could not delete property 异常
    // 正常 JS 引擎 delete configurable: false 的属性，会直接返回 false，而不是抛出异常
    int status = JS_DeleteProperty(env->context, *((JSValue *)object), atom, JS_PROP_NORMAL);
    JS_FreeAtom(env->context, atom);
    RETURN_STATUS_IF_FALSE(status != -1, NAPIExceptionPendingException)
    if (result)
    {
        *result = status;
    }

    return NAPIExceptionOK;
}

NAPICommonStatus napi_is_array(NAPIEnv env, NAPIValue value, bool *result)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(value, Common)
    CHECK_ARG(result, Common)

    // 正常情况下 napi_is_array 不会检查 Proxy 的情况
    int isArrayStatus = JS_IsArray(env->context, *((JSValue *)value));
    if (isArrayStatus == -1)
    {
        CHECK_NAPI(NAPIClearLastException(env), Common, Common)
    }
    *result = isArrayStatus;

    return NAPICommonOK;
}

// 执行 Promise/动态 import 产生的作业队列。
// 返回 0：队列 drain 完；1：有未消费的中断请求，主动停止；-1：某个作业抛异常，
// 异常留在 env->context，由调用方按普通 JS 异常处理（动态 import 失败也走这里）。
// 与旧实现的区别：遇到中断或异常立即停止，不再吞掉异常继续 drain。
static int processPendingTask(NAPIEnv env)
{
    if (__builtin_expect(!env, false))
    {
        return 0;
    }

    struct OpaqueNAPIRuntime *runtime = (struct OpaqueNAPIRuntime *)env->runtime;
    // 动态 import 的作业可能在此时触发新的模块加载，回调需要拿到 env 才能转成 JS 上下文。
    // 作业里若再调用宿主并递归进入这里，退出时恢复外层值，不把外层的 env 清掉。
    NAPIEnv saved_active_env = runtime->active_env;
    runtime->active_env = env;
    // 只有最外层负责清零“本次 drain 消费过中断”的标记；嵌套调用的结果会作为
    // 作业异常向上传播，不能把外层的标记清掉。
    int outermost = runtime->drain_depth == 0;
    if (outermost)
    {
        __atomic_store_n(&runtime->interrupt_consumed, 0, __ATOMIC_SEQ_CST);
    }
    runtime->drain_depth++;
    int result = 0;
    for (;;)
    {
        // 中断请求还没被 QuickJS 检查点消费时，主动停止 drain，把请求留给宿主/看门狗。
        if (__atomic_load_n(&runtime->interrupt_requested, __ATOMIC_SEQ_CST) != 0)
        {
            result = 1;
            break;
        }
        JSContext *context = NULL;
        int error = JS_ExecutePendingJob(JS_GetRuntime(env->context), &context);
        if (error == 0)
        {
            // 队列已空。若某个作业里的中断被模块求值转成了 Promise 拒绝（没有让
            // 作业本身抛异常），仍要按中断失败返回，不能当成成功。
            result = __atomic_load_n(&runtime->interrupt_consumed, __ATOMIC_SEQ_CST) != 0 ? 1 : 0;
            break;
        }
        if (error < 0)
        {
            // 作业抛异常（含动态 import 失败、中断）：停止 drain，异常留在 context。
            result = -1;
            break;
        }
        // error > 0：执行了一个作业。中断也可能在这个作业里被消费，立即停止。
        if (__atomic_load_n(&runtime->interrupt_consumed, __ATOMIC_SEQ_CST) != 0)
        {
            result = 1;
            break;
        }
    }
    runtime->drain_depth--;
    runtime->active_env = saved_active_env;
    return result;
}

// 把 processPendingTask 的结果转成 NAPI 状态，供 5 个“先求值再 drain”的入口复用。
static NAPIExceptionStatus dispatchPendingTask(NAPIEnv env)
{
    int status = processPendingTask(env);
    if (status > 0)
    {
        // 两种中断都按失败返回：请求在 drain 前到达但还没有 JS 检查点消费；
        // 或请求在 Promise 作业里被消费、却只把 Promise 拒绝而没有让作业抛异常。
        // 这里补一个与 QuickJS 检查点一致的 InternalError: interrupted；
        // 未消费的请求本身留给宿主 NAPIClearInterrupt 清理。
        JS_ThrowInternalError(env->context, "interrupted");
        JS_SetUncatchableException(env->context, 1);
        return NAPIExceptionPendingException;
    }
    if (status < 0)
    {
        JSValue exceptionValue = JS_GetException(env->context);
        if (JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue))
        {
            env->isThrowNull = true;
        }
        else
        {
            JS_Throw(env->context, exceptionValue);
        }
        return NAPIExceptionPendingException;
    }
    return NAPIExceptionOK;
}

// NAPIMemoryError/NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus napi_call_function(NAPIEnv env, NAPIValue thisValue, NAPIValue func, size_t argc,
                                       const NAPIValue *argv, NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(func, Exception)

    // TODO(ChasonTang): napi_open_handle_scope()

    if (!thisValue)
    {
        CHECK_NAPI(napi_get_global(env, &thisValue), Error, Exception)
    }

    JSValue *internalArgv = NULL;
    if (argc > 0)
    {
        RETURN_STATUS_IF_FALSE(argc <= INT_MAX, NAPIExceptionInvalidArg)
        CHECK_ARG(argv, Exception)
        internalArgv = malloc(sizeof(JSValue) * argc);
        RETURN_STATUS_IF_FALSE(internalArgv, NAPIExceptionMemoryError)
        for (size_t i = 0; i < argc; ++i)
        {
            internalArgv[i] = *((JSValue *)argv[i]);
        }
    }

    // JS_Call 返回值带所有权
    JSValue returnValue = JS_Call(env->context, *((JSValue *)func), *((JSValue *)thisValue), (int)argc, internalArgv);
    free(internalArgv);
    if (JS_IsException(returnValue))
    {
        // 异常时不 drain 作业队列：动态 import 等任务可能再抛异常，交给调用方处理即可。
        JSValue exceptionValue = JS_GetException(env->context);
        if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
        {
            env->isThrowNull = true;
        }
        else
        {
            JS_Throw(env->context, exceptionValue);
        }

        return NAPIExceptionPendingException;
    }
    if (dispatchPendingTask(env) != NAPIExceptionOK)
    {
        JS_FreeValue(env->context, returnValue);
        return NAPIExceptionPendingException;
    }
    if (result)
    {
        struct Handle *handle;
        NAPIErrorStatus status = addValueToHandleScope(env, returnValue, &handle);
        if (__builtin_expect(status != NAPIErrorOK, false))
        {
            JS_FreeValue(env->context, returnValue);

            return (NAPIExceptionStatus)status;
        }
        *result = (NAPIValue)&handle->value;
    }
    else
    {
        JS_FreeValue(env->context, returnValue);
    }

    return NAPIExceptionOK;
}

// NAPIPendingException/NAPIMemoryError + addValueToHandleScope
NAPIExceptionStatus napi_new_instance(NAPIEnv env, NAPIValue constructor, size_t argc, const NAPIValue *argv,
                                      NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(constructor, Exception)
    CHECK_ARG(result, Exception)

    JSValue *internalArgv = NULL;
    if (argc > 0)
    {
        RETURN_STATUS_IF_FALSE(argc <= INT_MAX, NAPIExceptionInvalidArg)
        CHECK_ARG(argv, Exception)
        internalArgv = malloc(sizeof(JSValue) * argc);
        RETURN_STATUS_IF_FALSE(internalArgv, NAPIExceptionMemoryError)
        for (size_t i = 0; i < argc; ++i)
        {
            internalArgv[i] = *((JSValue *)argv[i]);
        }
    }

    JSValue returnValue = JS_CallConstructor(env->context, *((JSValue *)constructor), (int)argc, internalArgv);
    free(internalArgv);
    if (JS_IsException(returnValue))
    {
        // 异常时不 drain 作业队列：动态 import 等任务可能再抛异常，交给调用方处理即可。
        JSValue exceptionValue = JS_GetException(env->context);
        if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
        {
            env->isThrowNull = true;
        }
        else
        {
            JS_Throw(env->context, exceptionValue);
        }

        return NAPIExceptionPendingException;
    }
    if (dispatchPendingTask(env) != NAPIExceptionOK)
    {
        JS_FreeValue(env->context, returnValue);
        return NAPIExceptionPendingException;
    }
    struct Handle *handle;
    NAPIErrorStatus status = addValueToHandleScope(env, returnValue, &handle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, returnValue);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&handle->value;

    return NAPIExceptionOK;
}

// NAPIPendingException
NAPIExceptionStatus napi_instanceof(NAPIEnv env, NAPIValue object, NAPIValue constructor, bool *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(object, Exception)
    CHECK_ARG(constructor, Exception)
    CHECK_ARG(result, Exception)

    int status = JS_IsInstanceOf(env->context, *((JSValue *)object), *((JSValue *)constructor));
    RETURN_STATUS_IF_FALSE(status != -1, NAPIExceptionPendingException)
    *result = status;

    return NAPIExceptionOK;
}

NAPICommonStatus napi_get_cb_info(NAPIEnv env, NAPICallbackInfo callbackInfo, size_t *argc, NAPIValue *argv,
                                  NAPIValue *thisArg, void **data)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(callbackInfo, Common)

    if (argv)
    {
        CHECK_ARG(argc, Common)
        size_t i = 0;
        size_t min = callbackInfo->argc < 0 || *argc > (size_t)callbackInfo->argc ? callbackInfo->argc : *argc;
        for (; i < min; ++i)
        {
            argv[i] = (NAPIValue)&callbackInfo->argv[i];
        }
        if (i < *argc)
        {
            for (; i < *argc; ++i)
            {
                argv[i] = (NAPIValue)&undefinedValue;
            }
        }
    }
    if (argc)
    {
        *argc = callbackInfo->argc;
    }
    if (thisArg)
    {
        *thisArg = (NAPIValue)&callbackInfo->thisArg;
    }
    if (data)
    {
        *data = callbackInfo->data;
    }

    return NAPICommonOK;
}

NAPICommonStatus napi_get_new_target(NAPIEnv env, NAPICallbackInfo callbackInfo, NAPIValue *result)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(callbackInfo, Common)
    CHECK_ARG(result, Common)

    if (!JS_IsUndefined(callbackInfo->newTarget))
    {
        *result = (NAPIValue)&callbackInfo->newTarget;
    }
    else
    {
        *result = NULL;
    }

    return NAPICommonOK;
}

typedef struct
{
    void *data;                    // size_t
    void *finalizeHint;            // size_t
    NAPIFinalize finalizeCallback; // size_t
} ExternalInfo;

// NAPIMemoryError/NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus napi_create_external(NAPIEnv env, void *data, NAPIFinalize finalizeCB, void *finalizeHint,
                                         NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(result, Exception)

    ExternalInfo *externalInfo = malloc(sizeof(ExternalInfo));
    RETURN_STATUS_IF_FALSE(externalInfo, NAPIExceptionMemoryError)
    externalInfo->data = data;
    externalInfo->finalizeHint = finalizeHint;
    externalInfo->finalizeCallback = NULL;
    if (__builtin_expect(!env->runtime->externalClassId, false))
    {
        assert(false && "externalClassId must not be 0.");
        free(externalInfo);

        return NAPIExceptionGenericFailure;
    }
    JSValue object = JS_NewObjectClass(env->context, (int)env->runtime->externalClassId);
    if (__builtin_expect(JS_IsException(object), false))
    {
        free(externalInfo);

        return NAPIExceptionPendingException;
    }
    JS_SetOpaque(object, externalInfo);
    struct Handle *handle;
    NAPIErrorStatus status = addValueToHandleScope(env, object, &handle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, object);

        return (NAPIExceptionStatus)status;
    }
    *result = (NAPIValue)&handle->value;
    // 不能先设置回调，万一出错，业务方也会收到回调
    externalInfo->finalizeCallback = finalizeCB;

    return NAPIExceptionOK;
}

NAPIErrorStatus napi_get_value_external(NAPIEnv env, NAPIValue value, void **result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(value, Error)
    CHECK_ARG(result, Error)

    if (__builtin_expect(!env->runtime->externalClassId, false))
    {
        assert(false && "externalClassId must not be 0.");

        return NAPIErrorGenericFailure;
    }
    ExternalInfo *externalInfo = JS_GetOpaque(*((JSValue *)value), env->runtime->externalClassId);
    *result = externalInfo ? externalInfo->data : NULL;

    return NAPIErrorOK;
}

// static uint8_t contextCount = 0;

static void referenceFinalize(void *finalizeData, void *finalizeHint)
{
    // finalizeHint => env 不可靠
    if (!finalizeData)
    {
        assert(false);

        return;
    }
    struct WeakReference *referenceInfo = finalizeData;
    // isEnvFreed 需要存在，因为有三种情况
    // 1. env 被析构
    // 2. env 还在，也有 referenceInfo，但是没有 weakRef
    // 3. env 还在，也有 referenceInfo，也有 weakRef
    if (!referenceInfo->isEnvFreed)
    {
        NAPIRef reference, temp;
        LIST_FOREACH_SAFE(reference, &referenceInfo->weakRefList, node, temp)
        {
            // 如果进入循环，说明 env 是有效的
            assert(!reference->referenceCount);
            reference->value = undefinedValue;
            LIST_REMOVE(reference, node);
            // 所以这里 finalizeHint 还是有效的 env
            LIST_INSERT_HEAD(&((NAPIEnv)finalizeHint)->valueList, reference, node);
        }
        // 当前不是 last GC
        // LIST_REMOVE 会影响 env 结构体
        LIST_REMOVE(referenceInfo, node);
    }

    free(referenceInfo);
}

// NAPINameExpected/NAPIMemoryError/NAPIGenericFailure + napi_create_string_utf8 + napi_get_property + napi_typeof +
// napi_create_external
// + napi_get_value_external + napi_set_property
static NAPIExceptionStatus setWeak(NAPIEnv env, NAPIValue value, NAPIRef ref)
{
    NAPI_PREAMBLE(env)
    CHECK_ARG(value, Exception)
    CHECK_ARG(ref, Exception)

    RETURN_STATUS_IF_FALSE(JS_IsSymbol(env->referenceSymbolValue), NAPIExceptionNameExpected)

    // TODO(ChasonTang): napi_open_handle_scope()

    NAPIValue referenceValue;
    CHECK_NAPI(napi_get_property(env, value, (NAPIValue)&env->referenceSymbolValue, &referenceValue), Exception,
               Exception)
    NAPIValueType valueType;
    CHECK_NAPI(napi_typeof(env, referenceValue, &valueType), Common, Exception)
    RETURN_STATUS_IF_FALSE(valueType == NAPIUndefined || valueType == NAPIExternal, NAPIExceptionGenericFailure)
    struct WeakReference *referenceInfo;
    if (valueType == NAPIUndefined)
    {
        referenceInfo = malloc(sizeof(struct WeakReference));
        RETURN_STATUS_IF_FALSE(referenceInfo, NAPIExceptionMemoryError)
        referenceInfo->isEnvFreed = false;
        LIST_INIT(&referenceInfo->weakRefList);
        {
            NAPIExceptionStatus status =
                napi_create_external(env, referenceInfo, referenceFinalize, env, &referenceValue);
            if (__builtin_expect(status != NAPIExceptionOK, false))
            {
                free(referenceInfo);

                return status;
            }
        }
        CHECK_NAPI(napi_set_property(env, value, (NAPIValue)&env->referenceSymbolValue, referenceValue), Exception,
                   Exception)
        LIST_INSERT_HEAD(&env->weakReferenceList, referenceInfo, node);
    }
    else
    {
        CHECK_NAPI(napi_get_value_external(env, referenceValue, (void **)&referenceInfo), Error, Exception)
        if (__builtin_expect(!referenceInfo, false))
        {
            assert(false);

            return NAPIExceptionGenericFailure;
        }
    }
    LIST_INSERT_HEAD(&referenceInfo->weakRefList, ref, node);

    return NAPIExceptionOK;
}

// NAPIMemoryError + setWeak
NAPIExceptionStatus napi_create_reference(NAPIEnv env, NAPIValue value, uint32_t initialRefCount, NAPIRef *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(value, Exception)
    CHECK_ARG(result, Exception)

    *result = malloc(sizeof(struct OpaqueNAPIRef));
    RETURN_STATUS_IF_FALSE(*result, NAPIExceptionMemoryError)
    // 标量 && 弱引用
    if (!JS_IsObject(*((JSValue *)value)) && !initialRefCount)
    {
        (*result)->referenceCount = 0;
        (*result)->value = undefinedValue;
        LIST_INSERT_HEAD(&env->valueList, *result, node);

        return NAPIExceptionOK;
    }
    // 对象 || 强引用
    (*result)->value = *((JSValue *)value);
    (*result)->referenceCount = initialRefCount;
    // 强引用
    if (initialRefCount)
    {
        (*result)->value = JS_DupValue(env->context, (*result)->value);
        LIST_INSERT_HEAD(&env->strongRefList, *result, node);

        return NAPIExceptionOK;
    }
    // 对象 && 弱引用
    // setWeak
    NAPIExceptionStatus status = setWeak(env, value, *result);
    if (__builtin_expect(status != NAPIExceptionOK, false))
    {
        free(*result);

        return status;
    }

    return NAPIExceptionOK;
}

// NAPINameExpected/NAPIGenericFailure + napi_create_string_utf8 + napi_get_property + napi_get_value_external +
// napi_delete_property
static NAPIExceptionStatus clearWeak(NAPIEnv env, NAPIRef ref)
{
    NAPI_PREAMBLE(env)
    CHECK_ARG(ref, Exception)

    RETURN_STATUS_IF_FALSE(JS_IsSymbol(env->referenceSymbolValue), NAPIExceptionNameExpected)

    // TODO(ChasonTang): napi_open_handle_scope()

    NAPIValue externalValue;
    CHECK_NAPI(napi_get_property(env, (NAPIValue)&ref->value, (NAPIValue)&env->referenceSymbolValue, &externalValue),
               Exception, Exception)
    struct WeakReference *referenceInfo;
    CHECK_NAPI(napi_get_value_external(env, externalValue, (void **)&referenceInfo), Error, Exception)
    if (__builtin_expect(!referenceInfo, false))
    {
        assert(false);

        return NAPIExceptionGenericFailure;
    }
    bool needDelete = LIST_FIRST(&referenceInfo->weakRefList) == ref && !LIST_NEXT(ref, node);
    LIST_REMOVE(ref, node);
    if (needDelete)
    {
        bool deleteResult;
        // 一定不会在这里触发 GC
        CHECK_NAPI(
            napi_delete_property(env, (NAPIValue)&ref->value, (NAPIValue)&env->referenceSymbolValue, &deleteResult),
            Exception, Exception)
        RETURN_STATUS_IF_FALSE(deleteResult, NAPIExceptionGenericFailure)
    }

    return NAPIExceptionOK;
}

// NAPIGenericFailure + clearWeak
NAPIExceptionStatus napi_delete_reference(NAPIEnv env, NAPIRef ref)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(ref, Exception)

    // 标量 && 弱引用（被 GC 也会这样）
    if (!JS_IsObject(ref->value) && !ref->referenceCount)
    {
        LIST_REMOVE(ref, node);
        free(ref);

        return NAPIExceptionOK;
    }
    // 对象 || 强引用
    if (ref->referenceCount)
    {
        LIST_REMOVE(ref, node);
        JS_FreeValue(env->context, ref->value);
        free(ref);

        return NAPIExceptionOK;
    }
    // 对象 && 弱引用
    CHECK_NAPI(clearWeak(env, ref), Exception, Exception)
    free(ref);

    return NAPIExceptionOK;
}

// NAPIGenericFailure + clearWeak
NAPIExceptionStatus napi_reference_ref(NAPIEnv env, NAPIRef ref, uint32_t *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(ref, Exception)

    if (!ref->referenceCount)
    {
        // 弱引用
        JSValue value = JS_DupValue(env->context, ref->value);
        if (JS_IsObject(ref->value))
        {
            CHECK_NAPI(clearWeak(env, ref), Exception, Exception)
        }
        else
        {
            LIST_REMOVE(ref, node);
        }
        LIST_INSERT_HEAD(&env->strongRefList, ref, node);
        ref->value = value;
    }
    uint8_t count = ++ref->referenceCount;
    if (result)
    {
        *result = count;
    }

    return NAPIExceptionOK;
}

// NAPIGenericFailure + setWeak
NAPIExceptionStatus napi_reference_unref(NAPIEnv env, NAPIRef ref, uint32_t *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(ref, Exception)

    RETURN_STATUS_IF_FALSE(ref->referenceCount, NAPIExceptionGenericFailure)

    if (ref->referenceCount == 1)
    {
        LIST_REMOVE(ref, node);
        if (JS_IsObject(ref->value))
        {
            CHECK_NAPI(setWeak(env, (NAPIValue)&ref->value, ref), Exception, Exception)
            JS_FreeValue(env->context, ref->value);
        }
        else
        {
            LIST_INSERT_HEAD(&env->valueList, ref, node);
            JS_FreeValue(env->context, ref->value);
            ref->value = undefinedValue;
        }
    }
    uint8_t count = --ref->referenceCount;
    if (result)
    {
        *result = count;
    }

    return NAPIExceptionOK;
}

NAPIExceptionStatus napi_get_reference_value(NAPIEnv env, NAPIRef ref, NAPIValue *result)
{

    CHECK_ARG(env, Exception)
    CHECK_ARG(ref, Exception)
    CHECK_ARG(result, Exception)

    if (!ref->referenceCount && JS_IsUndefined(ref->value))
    {
        *result = NULL;
    }
    else
    {
        JSValue strongValue = JS_DupValue(env->context, ref->value);
        struct Handle *handleScope;
        NAPIErrorStatus errorStatus = addValueToHandleScope(env, strongValue, &handleScope);
        if (__builtin_expect(errorStatus != NAPIErrorOK, false))
        {
            JS_FreeValue(env->context, strongValue);

            return NAPIExceptionHandleScopeEmpty;
        }
        *result = (NAPIValue)&handleScope->value;
    }

    return NAPIExceptionOK;
}

// NAPIMemoryError
NAPIErrorStatus napi_open_handle_scope(NAPIEnv env, NAPIHandleScope *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    NAPIHandleScope handleScope = malloc(sizeof(struct OpaqueNAPIHandleScope));
    RETURN_STATUS_IF_FALSE(handleScope, NAPIErrorMemoryError)
    *result = handleScope;
    SLIST_INIT(&(*result)->handleList);
    LIST_INSERT_HEAD(&env->handleScopeList, *result, node);

    return NAPIErrorOK;
}

NAPICommonStatus napi_close_handle_scope(NAPIEnv env, NAPIHandleScope scope)
{

    CHECK_ARG(env, Common)
    CHECK_ARG(scope, Common)

    // 先入后出 stack 规则
    assert(LIST_FIRST(&env->handleScopeList) == scope &&
           "napi_close_handle_scope() or napi_close_escapable_handle_scope() should follow FILO rule.");
    struct Handle *handle, *tempHandle;
    SLIST_FOREACH_SAFE(handle, &scope->handleList, node, tempHandle)
    {
        JS_FreeValue(env->context, handle->value);
        free(handle);
    }
    // 这里和前面的 assert 要求 env->handleScopeList 必须是 LIST 双向链表
    LIST_REMOVE(scope, node);
    free(scope);

    return NAPICommonOK;
}

struct OpaqueNAPIEscapableHandleScope
{
    struct OpaqueNAPIHandleScope handleScope;
    bool escapeCalled;
};

// NAPIMemoryError
NAPIErrorStatus napi_open_escapable_handle_scope(NAPIEnv env, NAPIEscapableHandleScope *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    // 万一前面的 handleScope 被 close 了，会导致当前 EscapableHandleScope 变成最上层
    // handleScope，这里的判断就没有意义了
    //    RETURN_STATUS_IF_FALSE(LIST_FIRST(&env->handleScopeList), NAPIHandleScopeMismatch);
    *result = malloc(sizeof(struct OpaqueNAPIEscapableHandleScope));
    RETURN_STATUS_IF_FALSE(*result, NAPIErrorMemoryError)
    (*result)->escapeCalled = false;
    SLIST_INIT(&(*result)->handleScope.handleList);
    LIST_INSERT_HEAD(&env->handleScopeList, &(*result)->handleScope, node);

    return NAPIErrorOK;
}

NAPICommonStatus napi_close_escapable_handle_scope(NAPIEnv env, NAPIEscapableHandleScope scope)
{
    return napi_close_handle_scope(env, (NAPIHandleScope)scope);
}

// NAPIMemoryError/NAPIEscapeCalledTwice/NAPIHandleScopeEmpty
NAPIErrorStatus napi_escape_handle(NAPIEnv env, NAPIEscapableHandleScope scope, NAPIValue escapee, NAPIValue *result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(scope, Error)
    CHECK_ARG(escapee, Error)
    CHECK_ARG(result, Error)

    RETURN_STATUS_IF_FALSE(!scope->escapeCalled, NAPIErrorEscapeCalledTwice)

    NAPIHandleScope handleScope = LIST_NEXT(&scope->handleScope, node);
    RETURN_STATUS_IF_FALSE(handleScope, NAPIErrorHandleScopeEmpty)
    struct Handle *handle = malloc(sizeof(struct Handle));
    RETURN_STATUS_IF_FALSE(handle, NAPIErrorMemoryError)
    scope->escapeCalled = true;
    handle->value = JS_DupValue(env->context, *((JSValue *)escapee));
    SLIST_INSERT_HEAD(&handleScope->handleList, handle, node);
    *result = (NAPIValue)&handle->value;

    return NAPIErrorOK;
}

NAPIExceptionStatus napi_throw(NAPIEnv env, NAPIValue error)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(error, Exception)

    if (!JS_IsNull(*((JSValue *)error)))
    {
        JS_Throw(env->context, JS_DupValue(env->context, *((JSValue *)error)));
    }
    else
    {
        env->isThrowNull = true;
    }

    return NAPIExceptionOK;
}

// + addValueToHandleScope
NAPIErrorStatus napi_get_and_clear_last_exception(NAPIEnv env, NAPIValue *result)
{

    // 这里不能用 NAPI_PREAMBLE(env)
    CHECK_ARG(env, Error)
    CHECK_ARG(result, Error)

    // JS_GetException
    CHECK_ARG(env->context, Error)

    JSValue exceptionValue = JS_GetException(env->context);
    if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)) && !env->isThrowNull)
    {
        *result = (NAPIValue)&undefinedValue;

        return NAPIErrorOK;
    }
    if (env->isThrowNull)
    {
        env->isThrowNull = false;
        *result = (NAPIValue)&nullValue;

        return NAPIErrorOK;
    }
    struct Handle *exceptionHandle;
    NAPIErrorStatus status = addValueToHandleScope(env, exceptionValue, &exceptionHandle);
    if (__builtin_expect(status != NAPIErrorOK, false))
    {
        JS_Throw(env->context, exceptionValue);

        return status;
    }
    *result = (NAPIValue)&exceptionHandle->value;

    return NAPIErrorOK;
}

NAPICommonStatus NAPIClearLastException(NAPIEnv env)
{

    // 这里不能用 NAPI_PREAMBLE(env)
    CHECK_ARG(env, Common)

    JS_FreeValue(env->context, JS_GetException(env->context));

    return NAPICommonOK;
}

// NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus NAPIRunScript(NAPIEnv env, const char *script, const char *sourceUrl, NAPIValue *result)
{

    NAPI_PREAMBLE(env)

    // script 传入 NULL 会崩
    if (!script)
    {
        script = "";
    }
    // utf8SourceUrl 传入 NULL 会导致崩溃，JS_NewAtom 调用 strlen，因此不能传入 NULL
    if (!sourceUrl)
    {
        sourceUrl = "";
    }
    // E10：全局脚本也允许 JSX 解析。普通 JS（Hummer 自带脚本、宿主 Web API、vendor）在
    // JSX 解析打开时与关闭时解析结果相同，桌面 QuickJS 自测已逐字节对拍。
    JSValue returnValue =
        JS_Eval(env->context, script, strlen(script), sourceUrl, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_JSX);
    if (JS_IsException(returnValue))
    {
        // 异常时不 drain 作业队列：动态 import 等任务可能再抛异常，交给调用方处理即可。
        JSValue exceptionValue = JS_GetException(env->context);
        if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
        {
            env->isThrowNull = true;
        }
        else
        {
            JS_Throw(env->context, exceptionValue);
        }

        return NAPIExceptionPendingException;
    }
    if (dispatchPendingTask(env) != NAPIExceptionOK)
    {
        JS_FreeValue(env->context, returnValue);
        return NAPIExceptionPendingException;
    }
    if (result)
    {
        struct Handle *returnHandle;
        NAPIErrorStatus status = addValueToHandleScope(env, returnValue, &returnHandle);
        if (__builtin_expect(status != NAPIErrorOK, false))
        {
            JS_FreeValue(env->context, returnValue);

            return (NAPIExceptionStatus)status;
        }
        *result = (NAPIValue)&returnHandle->value;
    }
    else
    {
        JS_FreeValue(env->context, returnValue);
    }

    return NAPIExceptionOK;
}

// ---- fork 扩展：原生 ES 模块加载 API ----

NAPICommonStatus NAPISetModuleLoader(NAPIRuntime runtime, NAPIModuleNormalizeFunc normalize,
                                     NAPIModuleLoadFunc load, void *opaque)
{
    CHECK_ARG(runtime, Common)

    runtime->module_normalize = normalize;
    runtime->module_load = load;
    runtime->module_load_opaque = opaque;

    return NAPICommonOK;
}

NAPICommonStatus NAPISetModuleSource(NAPIRuntime runtime, const char *module_name, const char *source,
                                     size_t source_len)
{
    CHECK_ARG(runtime, Common)
    CHECK_ARG(module_name, Common)

    if (!source)
    {
        source = "";
        source_len = 0;
    }

    size_t name_len = strlen(module_name);
    char *name_copy = (char *)malloc(name_len + 1);
    RETURN_STATUS_IF_FALSE(name_copy, NAPICommonInvalidArg)
    memcpy(name_copy, module_name, name_len + 1);

    char *source_copy = (char *)malloc(source_len + 1);
    if (!source_copy)
    {
        free(name_copy);
        return NAPICommonInvalidArg;
    }
    memcpy(source_copy, source, source_len);
    source_copy[source_len] = '\0';

    // 同名覆盖：保留原位置，替换内容。
    struct WSModuleSource *entry = ws_find_module_source(runtime, module_name);
    if (entry)
    {
        free(entry->name);
        free(entry->source);
        entry->name = name_copy;
        entry->source = source_copy;
        entry->source_len = source_len;
        return NAPICommonOK;
    }

    entry = (struct WSModuleSource *)malloc(sizeof(struct WSModuleSource));
    if (!entry)
    {
        free(name_copy);
        free(source_copy);
        return NAPICommonInvalidArg;
    }
    entry->name = name_copy;
    entry->source = source_copy;
    entry->source_len = source_len;
    LIST_INSERT_HEAD(&runtime->module_sources, entry, node);

    return NAPICommonOK;
}

NAPICommonStatus NAPIClearModuleSources(NAPIRuntime runtime)
{
    CHECK_ARG(runtime, Common)

    ws_free_module_sources(runtime);
    return NAPICommonOK;
}

// 以 ES 模块语义求值入口源码，返回入口模块的命名空间（default 即入口表）。
// 静态 import/export、动态 import() 与 import.meta.url 都走同一条原生加载路径。
// 不含顶层 await 的入口在返回时命名空间已求值完成；含顶层 await 的模块仍返回 Promise，
// 需要等待的宿主另行处理（本轮不承诺顶层 await）。
NAPIExceptionStatus NAPIRunModule(NAPIEnv env, const char *source, const char *sourceUrl, NAPIValue *result)
{
    NAPI_PREAMBLE(env)

    if (!source)
    {
        source = "";
    }
    if (!sourceUrl)
    {
        sourceUrl = "";
    }

    struct OpaqueNAPIRuntime *runtime = (struct OpaqueNAPIRuntime *)env->runtime;
    NAPIEnv saved_active_env = runtime->active_env;
    runtime->active_env = env;

    // 先编译成模块对象。QuickJS 在编译阶段就会 resolve 静态依赖并调用模块加载器。
    // E10：合成入口本身不含 JSX，但同一条编译路径也打开 JSX 与“拒绝顶层 await”，
    // 规则与作者模块一致；构建时未定义 CONFIG_QUICKJS_JSX 时 flag 为 0（见文件头）。
    JSValue module_func = JS_Eval(env->context, source, strlen(source), sourceUrl,
                                  JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_FLAG_JSX |
                                      JS_EVAL_FLAG_REJECT_TLA);
    if (JS_IsException(module_func))
    {
        goto exceptionHandler;
    }
    JSModuleDef *module = JS_VALUE_GET_PTR(module_func);
    ws_set_import_meta_url(env->context, module, sourceUrl);

    // 链接并求值；返回值是模块求值 Promise。
    JSValue returnValue = JS_EvalFunction(env->context, module_func);
    if (JS_IsException(returnValue))
    {
        goto exceptionHandler;
    }

    // 动态 import、Promise 作业在此 drain；中断/异常时停止。
    if (dispatchPendingTask(env) != NAPIExceptionOK)
    {
        JS_FreeValue(env->context, returnValue);
        runtime->active_env = saved_active_env;
        return NAPIExceptionPendingException;
    }

    // 模块求值错误体现在 Promise 上（例如顶层 throw），不会让 JS_EvalFunction 返回异常。
    // drain 之后再检查一次，拒绝时把原因按普通 JS 异常抛给调用方。
    if (JS_PromiseState(env->context, returnValue) == JS_PROMISE_REJECTED)
    {
        JSValue reason = JS_PromiseResult(env->context, returnValue);
        JS_FreeValue(env->context, returnValue);
        if (JS_IsNull(reason) || JS_IsUninitialized(reason))
        {
            env->isThrowNull = true;
            JS_FreeValue(env->context, reason);
        }
        else
        {
            // JS_Throw 取得 reason 的所有权
            JS_Throw(env->context, reason);
        }
        runtime->active_env = saved_active_env;
        return NAPIExceptionPendingException;
    }

    // 入口模块的命名空间（default 即入口表）。
    JSValue namespaceValue = JS_GetModuleNamespace(env->context, module);
    JS_FreeValue(env->context, returnValue);
    if (JS_IsException(namespaceValue))
    {
        goto exceptionHandler;
    }
    runtime->active_env = saved_active_env;

    if (result)
    {
        struct Handle *returnHandle;
        NAPIErrorStatus status = addValueToHandleScope(env, namespaceValue, &returnHandle);
        if (__builtin_expect(status != NAPIErrorOK, false))
        {
            JS_FreeValue(env->context, namespaceValue);

            return (NAPIExceptionStatus)status;
        }
        *result = (NAPIValue)&returnHandle->value;
    }
    else
    {
        JS_FreeValue(env->context, namespaceValue);
    }

    return NAPIExceptionOK;

exceptionHandler:
    runtime->active_env = saved_active_env;
    {
        JSValue exceptionValue = JS_GetException(env->context);
        if (JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue))
        {
            env->isThrowNull = true;
        }
        else
        {
            JS_Throw(env->context, exceptionValue);
        }
    }
    return NAPIExceptionPendingException;
}

static void functionFinalizer(JSRuntime *rt, JSValue val)
{
    NAPIRuntime runtime = JS_GetRuntimeOpaque(rt);
    if (__builtin_expect(!runtime->functionClassId, false))
    {
        assert(false && FUNCTION_CLASS_ID_ZERO);

        return;
    }
    FunctionInfo *functionInfo = JS_GetOpaque(val, runtime->functionClassId);
    free(functionInfo);
}

static void externalFinalizer(JSRuntime *rt, JSValue val)
{
    NAPIRuntime runtime = JS_GetRuntimeOpaque(rt);
    if (__builtin_expect(!runtime->externalClassId, false))
    {
        assert(false && FUNCTION_CLASS_ID_ZERO);

        return;
    }
    ExternalInfo *externalInfo = JS_GetOpaque(val, runtime->externalClassId);
    if (externalInfo && externalInfo->finalizeCallback)
    {
        externalInfo->finalizeCallback(externalInfo->data, externalInfo->finalizeHint);
    }
    free(externalInfo);
}

// static JSRuntime *runtime = NULL;

typedef struct
{
    FunctionInfo functionInfo;
    JSClassID classId; // uint32_t
} ConstructorInfo;

// static JSClassID constructorClassId = 0;

static void constructorFinalizer(JSRuntime *rt, JSValue val)
{
    NAPIRuntime runtime = JS_GetRuntimeOpaque(rt);
    if (__builtin_expect(!runtime->constructorClassId, false))
    {
        assert(false && CONSTRUCTOR_CLASS_ID_ZERO);

        return;
    }
    ConstructorInfo *constructorInfo = JS_GetOpaque(val, runtime->constructorClassId);
    free(constructorInfo);
}

static JSValue callAsConstructor(JSContext *ctx, JSValueConst newTarget, int argc, JSValueConst *argv)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    NAPIRuntime runtime = JS_GetRuntimeOpaque(rt);
    JSValue prototypeValue = JS_GetPropertyStr(ctx, newTarget, "prototype");
    if (JS_IsException(prototypeValue))
    {
        assert(false && "callAsConstructor() use JS_GetPropertyStr() to get 'prototype' raise a exception.");

        return prototypeValue;
    }
    if (__builtin_expect(!runtime->constructorClassId, false))
    {
        assert(false && CONSTRUCTOR_CLASS_ID_ZERO);

        return undefinedValue;
    }
    ConstructorInfo *constructorInfo = JS_GetOpaque(prototypeValue, runtime->constructorClassId);
    JS_FreeValue(ctx, prototypeValue);
    if (__builtin_expect(!constructorInfo || !constructorInfo->functionInfo.baseInfo.env ||
                             !constructorInfo->functionInfo.callback || !constructorInfo->classId,
                         false))
    {
        assert(false);

        return undefinedValue;
    }
    JSValue thisValue = JS_NewObjectClass(ctx, (int)constructorInfo->classId);
    if (__builtin_expect(JS_IsException(thisValue), false))
    {
        return thisValue;
    }
    struct OpaqueNAPICallbackInfo callbackInfo = {newTarget, thisValue, argv,
                                                  constructorInfo->functionInfo.baseInfo.data, argc};
    NAPIHandleScope handleScope = NULL;
    {
        NAPIErrorStatus status = napi_open_handle_scope(constructorInfo->functionInfo.baseInfo.env, &handleScope);
        assert(status == NAPIErrorOK);
        (void)status;
    }
    NAPIValue retVal =
        constructorInfo->functionInfo.callback(constructorInfo->functionInfo.baseInfo.env, &callbackInfo);
    if (retVal && JS_IsObject(*((JSValue *)retVal)))
    {
        JSValue returnValue = JS_DupValue(ctx, *((JSValue *)retVal));
        JS_FreeValue(ctx, thisValue);
        thisValue = returnValue;
    }
    if (handleScope)
    {
        NAPICommonStatus commonStatus =
            napi_close_handle_scope(constructorInfo->functionInfo.baseInfo.env, handleScope);
        if (__builtin_expect(commonStatus != NAPICommonOK, false))
        {
            JS_FreeValue(ctx, thisValue);
            assert(false && NAPI_CLOSE_HANDLE_SCOPE_ERROR);

            // TODO(ChasonTang): 验证 undefined 的情况
            return undefinedValue;
        }
    }
    // 异常处理
    JSValue exceptionValue = JS_GetException(ctx);
    if (!(JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
    {
        JS_FreeValue(ctx, thisValue);

        return JS_Throw(ctx, exceptionValue);
    }
    if (constructorInfo->functionInfo.baseInfo.env->isThrowNull)
    {
        JS_FreeValue(ctx, thisValue);
        constructorInfo->functionInfo.baseInfo.env->isThrowNull = false;

        return JS_EXCEPTION;
    }

    return thisValue;
}

// NAPIMemoryError/NAPIPendingException + addValueToHandleScope
NAPIExceptionStatus NAPIDefineClass(NAPIEnv env, const char *utf8name, NAPICallback constructor, void *data,
                                    NAPIValue *result)
{

    NAPI_PREAMBLE(env)
    CHECK_ARG(constructor, Exception)
    CHECK_ARG(result, Exception)

    ConstructorInfo *constructorInfo = malloc(sizeof(ConstructorInfo));
    RETURN_STATUS_IF_FALSE(constructorInfo, NAPIExceptionMemoryError)
    constructorInfo->functionInfo.baseInfo.env = env;
    constructorInfo->functionInfo.baseInfo.data = data;
    constructorInfo->functionInfo.callback = constructor;
    constructorInfo->classId = 0;
    JS_NewClassID(&constructorInfo->classId);
    JSClassDef classDef = {utf8name ?: "", NULL, NULL, NULL, NULL};
    int status = JS_NewClass(env->runtime->runtime, constructorInfo->classId, &classDef);
    if (__builtin_expect(status == -1, false))
    {
        free(constructorInfo);

        return NAPIExceptionPendingException;
    }
    if (__builtin_expect(!env->runtime->constructorClassId, false))
    {
        assert(false && CONSTRUCTOR_CLASS_ID_ZERO);

        return NAPIExceptionGenericFailure;
    }
    JSValue prototype = JS_NewObjectClass(env->context, (int)env->runtime->constructorClassId);
    if (__builtin_expect(JS_IsException(prototype), false))
    {
        free(constructorInfo);

        return NAPIExceptionPendingException;
    }
    JS_SetOpaque(prototype, constructorInfo);
    // JS_NewCFunction2 -> JS_NewCFunction3 会正确处理 utf8name 为空情况
    JSValue constructorValue = JS_NewCFunction2(env->context, callAsConstructor, utf8name, 0, JS_CFUNC_constructor, 0);
    if (__builtin_expect(JS_IsException(constructorValue), false))
    {
        // prototype 会自己 free ConstructorInfo 结构体
        JS_FreeValue(env->context, prototype);

        return NAPIExceptionPendingException;
    }
    struct Handle *handle;
    NAPIErrorStatus addStatus = addValueToHandleScope(env, constructorValue, &handle);
    if (__builtin_expect(addStatus != NAPIErrorOK, false))
    {
        JS_FreeValue(env->context, constructorValue);
        JS_FreeValue(env->context, prototype);

        return status;
    }
    *result = (NAPIValue)&handle->value;
    // .prototype .constructor
    // 会自动引用计数 +1
    // QuickJS 2026 把返回值从 void 改成 int，失败要按异常处理，不能静默忽略。
    int constructorStatus = JS_SetConstructor(env->context, constructorValue, prototype);
    if (__builtin_expect(constructorStatus == -1, false))
    {
        JS_FreeValue(env->context, prototype);

        return NAPIExceptionPendingException;
    }
    // context -> class_proto
    // 转移所有权
    JS_SetClassProto(env->context, constructorInfo->classId, prototype);

    return NAPIExceptionOK;
}

// ---------------------------------------------------------------------------
// 中断与内存上限（fork 扩展，见 include/napi/js_native_api.h 的说明）
//
// 内存上限：QuickJS 超限时抛的 out of memory 作者能 try/catch 接住，不能只看执行结果。
// 这里用 JS_NewRuntime2 传入自己的分配器，语义照抄 quickjs.c 的默认分配器
// （js_def_malloc/js_def_free/js_def_realloc/js_def_malloc_usable_size），
// 只在“因 malloc_limit 拒绝分配”时额外置位 WSMemoryStats.limit_exceeded。
// 代价：QuickJS 升级时要对照 quickjs.c 同步这几十行；MALLOC_OVERHEAD 口径与默认实现一致
// （非 Apple 平台为 8，见 quickjs.c 顶部），否则统计值会与 JS_ComputeMemoryUsage 不一致。
// ---------------------------------------------------------------------------

#if defined(__APPLE__)
#define WS_MALLOC_OVERHEAD 0
#else
#define WS_MALLOC_OVERHEAD 8
#endif

static size_t ws_malloc_usable_size(const void *ptr)
{
#if defined(__APPLE__)
    return malloc_size(ptr);
#elif defined(_WIN32)
    return _msize((void *)ptr);
#elif defined(__EMSCRIPTEN__)
    return 0;
#else
    return malloc_usable_size((void *)ptr);
#endif
}

// 因内存上限拒绝分配时置位；s->opaque 由 JS_NewRuntime2 的 opaque 参数带进来。
static void ws_mark_limit_exceeded(JSMallocState *s)
{
    struct WSMemoryStats *stats = (struct WSMemoryStats *)s->opaque;
    if (stats)
    {
        __atomic_store_n(&stats->limit_exceeded, 1, __ATOMIC_RELAXED);
    }
}

static void *ws_malloc(JSMallocState *s, size_t size)
{
    void *ptr;

    // 与 QuickJS 默认分配器一致：不分配 0 字节
    assert(size != 0);

    if (__builtin_expect(s->malloc_size + size > s->malloc_limit, 0))
    {
        ws_mark_limit_exceeded(s);
        return NULL;
    }
    ptr = malloc(size);
    if (!ptr)
        return NULL;

    s->malloc_count++;
    s->malloc_size += ws_malloc_usable_size(ptr) + WS_MALLOC_OVERHEAD;
    return ptr;
}

static void ws_free(JSMallocState *s, void *ptr)
{
    if (!ptr)
        return;

    s->malloc_count--;
    s->malloc_size -= ws_malloc_usable_size(ptr) + WS_MALLOC_OVERHEAD;
    free(ptr);
}

static void *ws_realloc(JSMallocState *s, void *ptr, size_t size)
{
    size_t old_size;

    if (!ptr)
    {
        if (size == 0)
            return NULL;
        return ws_malloc(s, size);
    }
    old_size = ws_malloc_usable_size(ptr);
    if (size == 0)
    {
        s->malloc_count--;
        s->malloc_size -= old_size + WS_MALLOC_OVERHEAD;
        free(ptr);
        return NULL;
    }
    if (__builtin_expect(s->malloc_size + size - old_size > s->malloc_limit, 0))
    {
        ws_mark_limit_exceeded(s);
        return NULL;
    }

    ptr = realloc(ptr, size);
    if (!ptr)
        return NULL;

    s->malloc_size += ws_malloc_usable_size(ptr) - old_size;
    return ptr;
}

static const JSMallocFunctions ws_malloc_funcs = {
    ws_malloc,
    ws_free,
    ws_realloc,
    ws_malloc_usable_size,
};

// QuickJS 在字节码检查点调用。正常情况下 interrupt_counter 每 10000 次轮询
// 触发一次；NAPIRuntime 在请求中断时会同时置位 JSRuntime 的快路径标志
// （T58 r7），此后每个检查点都会调用这里，不必等计数走完。
// 读到中断请求就清零并返回非零，QuickJS 随即抛 InternalError: interrupted。
static int ws_interrupt_handler(JSRuntime *rt, void *opaque)
{
    struct OpaqueNAPIRuntime *runtime = (struct OpaqueNAPIRuntime *)opaque;
    // 用 exchange 原子地“读并清零”，保证同一请求只停一次执行
    int requested = __atomic_exchange_n(&runtime->interrupt_requested, 0, __ATOMIC_SEQ_CST) != 0;
    if (requested)
    {
        // 记录“本次 drain 确实消费过中断”，供 processPendingTask 判断 Promise 作业
        // 把中断转成拒绝后是否仍要按失败返回。
        __atomic_store_n(&runtime->interrupt_consumed, 1, __ATOMIC_SEQ_CST);
    }
    // T58 r7：同步清掉 runtime 上的快路径标志。漏清会让 js_poll_interrupts
    // 此后每次检查都进这个非行内回调，轮询开销明显变大。
    JS_ClearInterruptFlag(rt);
    return requested;
}

// ---- fork 扩展：原生 ES 模块加载 ----
// 设计约定：
// - C 侧不读文件系统；模块名规范化与源码都来自宿主回调（Hummer JNI 再转给 Java/Kotlin）。
// - 宿主可先用 NAPISetModuleSource 预置整张模块表，加载器先查表，未命中再回调。
// - 回调里的字符串只在调用期间有效；本文件立即复制/编译，不保留宿主指针。

// QuickJS 在 JS 线程调用，要求返回 js_malloc 分配的字符串。
static char *ws_module_normalize(JSContext *ctx, const char *base_name, const char *module_name, void *opaque)
{
    struct OpaqueNAPIRuntime *runtime = (struct OpaqueNAPIRuntime *)opaque;
    if (__builtin_expect(!module_name, false))
    {
        return NULL;
    }

    // 宿主没提供规范化器时原样返回：只适用于说明符已经是规范名（例如预置表）
    // 或宿主自己保证 import 写法固定的场景。相对路径与路径校验由宿主负责。
    if (!runtime->module_normalize)
    {
        return js_strdup(ctx, module_name);
    }

    // 缓冲区足够放常见模块名；超长视为无法解析，避免在 C 侧动态管理宿主字符串。
    char buffer[1024];
    size_t out_len = 0;
    NAPICommonStatus status = runtime->module_normalize(runtime->module_load_opaque, runtime->active_env, base_name,
                                                        module_name, buffer, sizeof(buffer), &out_len);
    if (status != NAPICommonOK || out_len >= sizeof(buffer))
    {
        return NULL;
    }
    buffer[out_len] = '\0';
    return js_strdup(ctx, buffer);
}

static struct WSModuleSource *ws_find_module_source(struct OpaqueNAPIRuntime *runtime, const char *module_name)
{
    struct WSModuleSource *entry;
    LIST_FOREACH(entry, &runtime->module_sources, node)
    {
        if (strcmp(entry->name, module_name) == 0)
        {
            return entry;
        }
    }
    return NULL;
}

// 给模块对象填 import.meta.url（可选能力）。失败不影响模块求值。
static void ws_set_import_meta_url(JSContext *ctx, JSModuleDef *module, const char *url)
{
    JSValue meta = JS_GetImportMeta(ctx, module);
    if (JS_IsException(meta))
    {
        // 清掉异常，避免污染后续求值
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    if (!JS_IsObject(meta))
    {
        JS_FreeValue(ctx, meta);
        return;
    }
    JSValue url_value = JS_NewString(ctx, url ? url : "");
    if (JS_IsException(url_value))
    {
        JS_FreeValue(ctx, meta);
        return;
    }
    JS_DefinePropertyValueStr(ctx, meta, "url", url_value, JS_PROP_C_W_E);
    JS_FreeValue(ctx, meta);
}

// QuickJS 的模块加载器：同步返回 JSModuleDef*。宿主源码取不到时抛 ReferenceError，
// 异常信息带模块名，最终由 JS 调用方拿到带位置信息的堆栈。
static JSModuleDef *ws_module_loader(JSContext *ctx, const char *module_name, void *opaque)
{
    struct OpaqueNAPIRuntime *runtime = (struct OpaqueNAPIRuntime *)opaque;
    const char *source = NULL;
    size_t source_len = 0;

    struct WSModuleSource *entry = ws_find_module_source(runtime, module_name);
    if (entry)
    {
        source = entry->source;
        source_len = entry->source_len;
    }
    else if (runtime->module_load)
    {
        NAPICommonStatus status =
            runtime->module_load(runtime->module_load_opaque, runtime->active_env, module_name, &source, &source_len);
        if (status != NAPICommonOK || !source)
        {
            JS_ThrowReferenceError(ctx, "cannot load module '%s'", module_name);
            return NULL;
        }
    }
    else
    {
        JS_ThrowReferenceError(ctx, "cannot load module '%s'", module_name);
        return NULL;
    }

    // 只编译，不在这里求值；QuickJS 会在解析完成后递归 resolve 依赖，
    // 因此加载器可能嵌套调用。
    // E10：作者模块与内置 SDK 模块都经过这里。JSX 原生解析交给 QuickJS；顶层 await 在
    // 解析阶段拒绝——宿主不等待模块求值 Promise，放行会让“代码没跑”而不报错。
    // 内置 SDK/协议模块里没有顶层 await（只有注释提到），所以统一打开不会误伤。
    //
    // 重要：宿主的 load 回调（Hummer JNI）只保留一份源码缓冲区，递归加载子模块时会覆盖它。
    // 父模块的 JS_Eval 仍在解析父源码，指针会因此失效（E10 设备上表现为 JSX 在
    // “</Text>”处报 regexp 错误）。这里先把源码复制一份，保证父模块整个解析期间指针稳定。
    char *source_copy = malloc(source_len + 1);
    if (!source_copy)
    {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(source_copy, source, source_len);
    source_copy[source_len] = '\0';

    JSValue module_func = JS_Eval(ctx, source_copy, source_len, module_name,
                                  JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_FLAG_JSX |
                                      JS_EVAL_FLAG_REJECT_TLA);
    free(source_copy);
    if (JS_IsException(module_func))
    {
        return NULL;
    }
    JSModuleDef *module = JS_VALUE_GET_PTR(module_func);
    // E10 转正：子模块也用模块名填 import.meta.url。之前这里不能调用，是因为
    // QuickJS 的 JSX 预扫描会在父模块解析期间留下 pending SyntaxError，提前
    // 创建 meta 会让这个残留变成加载失败；根因已在 e10-jsx 分叉修掉。加载器是
    // 唯一能拿到“模块名 → 源码”对应关系的地方，编译成功后立刻设置，入口与
    // 被 import 的模块值一致（都等于传给 JS_Eval 的 module_name/sourceUrl）。
    ws_set_import_meta_url(ctx, module, module_name);
    // 模块已被 runtime 引用，释放这里的 JSValue 不会释放 module。
    JS_FreeValue(ctx, module_func);
    return module;
}

static void ws_free_module_sources(struct OpaqueNAPIRuntime *runtime)
{
    struct WSModuleSource *entry, *temp;
    LIST_FOREACH_SAFE(entry, &runtime->module_sources, node, temp)
    {
        LIST_REMOVE(entry, node);
        free(entry->name);
        free(entry->source);
        free(entry);
    }
}

NAPIErrorStatus NAPICreateRuntime(NAPIRuntime *runtime)
{
    CHECK_ARG(runtime, Error)

    *runtime = malloc(sizeof(struct OpaqueNAPIRuntime));
    RETURN_STATUS_IF_FALSE(*runtime, NAPIErrorMemoryError)
    (*runtime)->memStats.limit_exceeded = 0;
    (*runtime)->interrupt_requested = 0;
    (*runtime)->interrupt_consumed = 0;
    (*runtime)->drain_depth = 0;
    (*runtime)->module_normalize = NULL;
    (*runtime)->module_load = NULL;
    (*runtime)->module_load_opaque = NULL;
    (*runtime)->active_env = NULL;
    LIST_INIT(&(*runtime)->module_sources);
    // 用自己的分配器建 runtime，opaque 指向内嵌的统计信息（JS_NewRuntime2 会复制这个指针）
    (*runtime)->runtime = JS_NewRuntime2(&ws_malloc_funcs, &(*runtime)->memStats);
    // JS_NewClassID only accept 0.
    // So we initialize classId field to 0.
    (*runtime)->constructorClassId = 0;
    (*runtime)->functionClassId = 0;
    (*runtime)->externalClassId = 0;
    if (!(*runtime)->runtime)
    {
        free(*runtime);

        return NAPIErrorMemoryError;
    }
    JS_SetRuntimeOpaque((*runtime)->runtime, *runtime);
    JS_SetMaxStackSize((*runtime)->runtime, 4 * JS_DEFAULT_STACK_SIZE);
    // 装上中断回调，opaque 指回 runtime，以便读取 interrupt_requested
    JS_SetInterruptHandler((*runtime)->runtime, ws_interrupt_handler, *runtime);
    // 装上原生 ES 模块加载器；宿主回调为空时只查 NAPISetModuleSource 预置表。
    JS_SetModuleLoaderFunc((*runtime)->runtime, ws_module_normalize, ws_module_loader, *runtime);
    // 一定成功
    JS_NewClassID(&(*runtime)->constructorClassId);
    JS_NewClassID(&(*runtime)->functionClassId);
    JS_NewClassID(&(*runtime)->externalClassId);
    JSClassDef classDef = {"External", externalFinalizer, NULL, NULL, NULL};
    // JS_NewClass -> JS_NewClass1 返回值只有 -1 和 0
    int status = JS_NewClass((*runtime)->runtime, (*runtime)->externalClassId, &classDef);
    if (__builtin_expect(status == -1, false))
    {
        JS_FreeRuntime((*runtime)->runtime);
        free(*runtime);

        return NAPIErrorGenericFailure;
    }

    classDef.class_name = "FunctionData";
    classDef.finalizer = functionFinalizer;
    status = JS_NewClass((*runtime)->runtime, (*runtime)->functionClassId, &classDef);
    if (__builtin_expect(status == -1, false))
    {
        JS_FreeRuntime((*runtime)->runtime);
        free(*runtime);

        return NAPIErrorGenericFailure;
    }

    classDef.class_name = "ConstructorPrototype";
    classDef.finalizer = constructorFinalizer;
    status = JS_NewClass((*runtime)->runtime, (*runtime)->constructorClassId, &classDef);
    if (__builtin_expect(status == -1, false))
    {
        JS_FreeRuntime((*runtime)->runtime);
        free(*runtime);

        return NAPIErrorGenericFailure;
    }

    return NAPIErrorOK;
}

NAPICommonStatus NAPISetRuntimeMemoryLimit(NAPIRuntime runtime, size_t limit)
{
    CHECK_ARG(runtime, Common)

    // QuickJS 只把 limit 记到 malloc_state.malloc_limit，下一次分配时生效；
    // 分配器在统一入口检查，所以这里不用碰已经在用的对象。
    JS_SetMemoryLimit(runtime->runtime, limit);

    return NAPICommonOK;
}

NAPICommonStatus NAPIRequestInterrupt(NAPIRuntime runtime)
{
    CHECK_ARG(runtime, Common)

    // 写本结构体的原子标志，可以从其他线程调用。
    __atomic_store_n(&runtime->interrupt_requested, 1, __ATOMIC_SEQ_CST);
    // T58 r7：同时置位 JSRuntime 的快路径标志，让检查点立即看到这次请求，
    // 而不是等 interrupt_counter 的 10000 次轮询。只做一次原子存储，
    // 不读写 runtime 的其他字段，仍然可以从其他线程调用。
    JS_RequestInterruptFlag(runtime->runtime);

    return NAPICommonOK;
}

NAPICommonStatus NAPIClearInterrupt(NAPIRuntime runtime)
{
    CHECK_ARG(runtime, Common)

    // 清本结构体的原子标志，可以从其他线程调用。
    // 用 store 而不是 exchange：这里不需要知道之前是否置位，清掉即可。
    __atomic_store_n(&runtime->interrupt_requested, 0, __ATOMIC_SEQ_CST);
    // T58 r7：同步清掉 JSRuntime 的快路径标志，否则清除请求后检查点仍会
    // 每次都进中断回调（回调本身返回 0，不打断执行，但白费开销）。
    JS_ClearInterruptFlag(runtime->runtime);

    return NAPICommonOK;
}

NAPICommonStatus NAPIQueryAndClearMemoryLimitExceeded(NAPIRuntime runtime, bool *exceeded)
{
    CHECK_ARG(runtime, Common)
    CHECK_ARG(exceeded, Common)

    // 读并清零，避免同一次超限影响下一次执行的判断
    *exceeded = __atomic_exchange_n(&runtime->memStats.limit_exceeded, 0, __ATOMIC_SEQ_CST) != 0;

    return NAPICommonOK;
}

NAPICommonStatus NAPICollectGarbage(NAPIRuntime runtime)
{
    CHECK_ARG(runtime, Common)

    // 必须在 JS 线程调用：QuickJS runtime 不做跨线程同步。
    // JS_RunGC 会跑完整一轮标记清除，并把弱引用/终结器一并处理；Hummer 的 Recycler
    // 析构就在这一轮里把 Java 侧 HMBase 从 ObjectPool 移除。
    JS_RunGC(runtime->runtime);

    return NAPICommonOK;
}

NAPICommonStatus NAPIGetMemoryUsage(NAPIRuntime runtime, int64_t *out, size_t count)
{
    CHECK_ARG(runtime, Common)
    CHECK_ARG(out, Common)

    // 必须在 JS 线程调用：遍历整个堆，期间不能有分配。
    JSMemoryUsage u;
    JS_ComputeMemoryUsage(runtime->runtime, &u);
    int64_t values[NAPI_MEMORY_USAGE_COUNT] = {
        u.malloc_size, u.malloc_limit, u.malloc_count,
        u.atom_count, u.atom_size,
        u.str_count, u.str_size,
        u.obj_count, u.obj_size,
        u.prop_count, u.prop_size,
        u.shape_count, u.shape_size,
        u.js_func_count, u.js_func_size,
        u.c_func_count, u.array_count,
        u.fast_array_count, u.fast_array_elements,
        u.binary_object_count, u.binary_object_size,
    };
    size_t n = count < NAPI_MEMORY_USAGE_COUNT ? count : NAPI_MEMORY_USAGE_COUNT;
    for (size_t i = 0; i < n; i++)
    {
        out[i] = values[i];
    }

    return NAPICommonOK;
}

// NAPIGenericFailure/NAPIMemoryError
NAPIErrorStatus NAPICreateEnv(NAPIEnv *env, NAPIRuntime runtime)
{
    CHECK_ARG(env, Error)
    CHECK_ARG(runtime, Error)

    // Resource - NAPIEnv
    *env = malloc(sizeof(struct OpaqueNAPIEnv));
    RETURN_STATUS_IF_FALSE(*env, NAPIErrorMemoryError)
    (*env)->runtime = runtime;

    // Resource - JSContext
    JSContext *context = JS_NewContext(runtime->runtime);
    //    js_std_add_helpers(context, 0, NULL);
    if (__builtin_expect(!context, false))
    {
        free(*env);

        return NAPIErrorMemoryError;
    }
    JSValue prototype = JS_NewObject(context);
    if (__builtin_expect(JS_IsException(prototype), false))
    {
        JS_FreeContext(context);
        free(*env);

        return NAPIErrorGenericFailure;
    }
    JS_SetClassProto(context, runtime->externalClassId, prototype);
    prototype = JS_NewObject(context);
    if (__builtin_expect(JS_IsException(prototype), false))
    {
        JS_FreeContext(context);
        free(*env);

        return NAPIErrorGenericFailure;
    }
    JS_SetClassProto(context, runtime->constructorClassId, prototype);
    const char *string = "(function () { return Symbol(\"reference\") })();";
    (*env)->referenceSymbolValue =
        JS_Eval(context, string, strlen(string), "https://n-api.com/qjs_reference_symbol.js", JS_EVAL_TYPE_GLOBAL);
    if (__builtin_expect(JS_IsException((*env)->referenceSymbolValue), false))
    {
        JS_FreeContext(context);
        free(*env);

        return NAPIErrorGenericFailure;
    }
    (*env)->context = context;
    (*env)->isThrowNull = false;
    LIST_INIT(&(*env)->handleScopeList);
    LIST_INIT(&(*env)->weakReferenceList);
    LIST_INIT(&(*env)->valueList);
    LIST_INIT(&(*env)->strongRefList);

    return NAPIErrorOK;
}

NAPICommonStatus NAPIFreeEnv(NAPIEnv env)
{
    CHECK_ARG(env, Common)

    NAPIHandleScope handleScope, tempHandleScope;
    LIST_FOREACH_SAFE(handleScope, &env->handleScopeList, node, tempHandleScope)
    {
        struct Handle *handle, *tempHandle;
        SLIST_FOREACH_SAFE(handle, &handleScope->handleList, node, tempHandle)
        {
            JS_FreeValue(env->context, handle->value);
            free(handle);
        }
        // 这里和前面的 assert 要求 env->handleScopeList 必须是 LIST 双向链表
        LIST_REMOVE(handleScope, node);
        free(handleScope);
    }
    NAPIRef ref, temp;
    LIST_FOREACH_SAFE(ref, &env->strongRefList, node, temp)
    {
        LIST_REMOVE(ref, node);
        JS_FreeValue(env->context, ref->value);
        free(ref);
    }
    struct WeakReference *referenceInfo, *tempReferenceInfo;
    LIST_FOREACH_SAFE(referenceInfo, &env->weakReferenceList, node, tempReferenceInfo)
    {
        LIST_FOREACH_SAFE(ref, &referenceInfo->weakRefList, node, temp)
        {
            LIST_REMOVE(ref, node);
            free(ref);
        }
        LIST_REMOVE(referenceInfo, node);
        referenceInfo->isEnvFreed = true;
        // referenceInfo 本身不销毁，等到 GC 阶段销毁
    }
    // 到这一步，所有弱引用已经全部释放完成
    LIST_FOREACH_SAFE(ref, &env->valueList, node, temp)
    {
        LIST_REMOVE(ref, node);
        free(ref);
    }
    JS_FreeValue(env->context, env->referenceSymbolValue);
    JS_FreeContext(env->context);
    free(env);

    return NAPICommonOK;
}

NAPICommonStatus NAPIFreeRuntime(NAPIRuntime runtime)
{
    CHECK_ARG(runtime, Common)

    // 释放宿主导入的模块表；runtime 结构体本身沿用既有约定不 free（T58 记的 ABA 风险）。
    ws_free_module_sources(runtime);
    JS_FreeRuntime(runtime->runtime);

    return NAPICommonOK;
}

NAPIErrorStatus NAPIGetValueStringUTF8(NAPIEnv env, NAPIValue value, const char **result)
{

    CHECK_ARG(env, Error)
    CHECK_ARG(value, Error)
    CHECK_ARG(result, Error)

    RETURN_STATUS_IF_FALSE(JS_IsString(*((JSValue *)value)), NAPIErrorStringExpected);

    *result = JS_ToCString(env->context, *((JSValue *)value));

    return NAPIErrorOK;
}

NAPICommonStatus NAPIFreeUTF8String(NAPIEnv env, const char *cString)
{

    CHECK_ARG(env, Common)

    JS_FreeCString(env->context, cString);

    return NAPICommonOK;
}

NAPICommonStatus NAPIEnableDebugger(__attribute__((unused)) NAPIEnv env,
                                    __attribute__((unused)) const char *debuggerTitle,
                                    __attribute__((unused)) bool waitForDebugger)
{
    return NAPICommonOK;
}

NAPICommonStatus NAPIDisableDebugger(__attribute__((unused)) NAPIEnv env)
{
    return NAPICommonOK;
}
NAPICommonStatus NAPISetMessageQueueThread(__attribute__((unused)) NAPIEnv env,
                                           __attribute__((unused)) MessageQueueThreadWrapper jsQueueWrapper)
{
    return NAPICommonOK;
}

NAPI_EXPORT NAPIExceptionStatus NAPICompileToByteBuffer(NAPIEnv env, const char *script, const char *sourceUrl,
                                                        const uint8_t **byteBuffer, size_t *bufferSize)
{
    NAPI_PREAMBLE(env)
    CHECK_ARG(byteBuffer, Exception)

    if (!script)
    {
        script = "";
    }
    if (!sourceUrl)
    {
        sourceUrl = "";
    }
    JSValue returnValue =
        JS_Eval(env->context, script, strlen(script), sourceUrl, JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(returnValue))
    {
        goto exceptionHandler;
    }
    *byteBuffer = JS_WriteObject(env->context, bufferSize, returnValue, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(env->context, returnValue);
    if (!*byteBuffer)
    {
        goto exceptionHandler;
    }

    return NAPIExceptionOK;

exceptionHandler : {
    JSValue exceptionValue = JS_GetException(env->context);
    if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
    {
        env->isThrowNull = true;
    }
    else
    {
        JS_Throw(env->context, exceptionValue);
    }
}

    return NAPIExceptionPendingException;
}

NAPI_EXPORT NAPICommonStatus NAPIFreeByteBuffer(NAPIEnv env, const uint8_t *byteBuffer)
{
    CHECK_ARG(env, Common)

    js_free(env->context, (void *)byteBuffer);

    return NAPICommonOK;
}

NAPI_EXPORT NAPIExceptionStatus NAPIRunByteBuffer(NAPIEnv env, const uint8_t *byteBuffer, size_t bufferSize,
                                                  NAPIValue *result)
{
    NAPI_PREAMBLE(env)

    JSValue functionValue = JS_ReadObject(env->context, byteBuffer, bufferSize, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(functionValue))
    {
        goto exceptionHandler;
    }

    JSValue returnValue = JS_EvalFunction(env->context, functionValue);
    if (JS_IsException(returnValue))
    {
        goto exceptionHandlerWithProcess;
    }
    if (dispatchPendingTask(env) != NAPIExceptionOK)
    {
        JS_FreeValue(env->context, returnValue);
        return NAPIExceptionPendingException;
    }
    if (result)
    {
        struct Handle *returnHandle;
        NAPIErrorStatus status = addValueToHandleScope(env, returnValue, &returnHandle);
        if (__builtin_expect(status != NAPIErrorOK, false))
        {
            JS_FreeValue(env->context, returnValue);

            return (NAPIExceptionStatus)status;
        }
        *result = (NAPIValue)&returnHandle->value;
    }
    else
    {
        JS_FreeValue(env->context, returnValue);
    }

    return NAPIExceptionOK;

exceptionHandler : {
    JSValue exceptionValue = JS_GetException(env->context);
    if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
    {
        env->isThrowNull = true;
    }
    else
    {
        JS_Throw(env->context, exceptionValue);
    }
}
    return NAPIExceptionPendingException;

exceptionHandlerWithProcess : {
    // 异常时不 drain 作业队列：动态 import 等任务可能再抛异常，交给调用方处理即可。
    JSValue exceptionValue = JS_GetException(env->context);
    if ((JS_IsNull(exceptionValue) || JS_IsUninitialized(exceptionValue)))
    {
        env->isThrowNull = true;
    }
    else
    {
        JS_Throw(env->context, exceptionValue);
    }
}

    return NAPIExceptionPendingException;
}