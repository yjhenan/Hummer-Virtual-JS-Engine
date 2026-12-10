// 原生 ES 模块加载宿主机冒烟测试（ADR-0047 C2 / T53 下一轮）。
//
// 覆盖：
// 1. 预置模块表 + 静态 import/export，入口命名空间 default 可读；
// 2. 宿主提供的 normalize + load 回调（相对说明符 './dep.js' → 'dep.js'）；
// 3. 内置模块名（宿主注册的 SDK 模块名）走 load 回调；
// 4. 动态 import()：模块求值作业被 processPendingTask 排空；
// 5. 动态 import() 求值中死循环：中断请求后停止排空，NAPI 调用返回异常、下一次执行正常；
// 6. 静态 import 找不到模块：异常信息带模块名；
// 7. import.meta.url（入口与被 import 的子模块各拿自己的模块名）；
// 8. 现有脚本模式 NAPIRunScript 不受影响；
// 9. 空参数返回 NAPICommonInvalidArg；
// 10. 含括号包裹 JSX + map 箭头函数的模块不留下 pending 异常（E10 转正）。
//
// 构建与运行见 tools/test-native-modules-win.sh（Windows + zig cc）。
// 这里只做最小验证，不替代 Android 设备上的验收。

#include <napi/js_native_api.h>

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_failures = 0;

#define CHECK(cond, message)                                                                                           \
    do                                                                                                                 \
    {                                                                                                                  \
        if (cond)                                                                                                      \
        {                                                                                                              \
            printf("PASS %s\n", message);                                                                              \
        }                                                                                                              \
        else                                                                                                           \
        {                                                                                                              \
            printf("FAIL %s\n", message);                                                                              \
            g_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)

// ---- 测试用宿主模块表与回调 ----

struct TestModule
{
    const char *name;
    const char *source;
};

static const struct TestModule g_modules[] = {
    {"dep.js", "export const value = 41;"},
    {"builtin:sdk", "export const version = 'ws-native-1';"},
    {"dyn.js", "export const x = 7;"},
    {"loop.js", "let n = 0; for (;;) { n++; }"},
    // E10 转正：被 import 的子模块也要拿到 import.meta.url。
    {"meta-dep.js", "export default import.meta.url;"},
    // E10 转正：括号包裹的 JSX + map 箭头函数曾让预扫描留下 pending SyntaxError；
    // 这里靠“随后的普通模块仍能求值”证明残留已经不存在（引擎不再清 pending）。
    {"jsx-arrow.js",
     "function __wsJsx(tag, props, ...children) { return { tag: String(tag), children: children }; }\n"
     "class View {}\nclass Text {}\n"
     "const items = ['a', 'b'];\n"
     "export default __wsJsx(View, null, items.map((item, i) => (<Text key={'t' + i}>{item}</Text>)));"},
};
static const size_t g_module_count = sizeof(g_modules) / sizeof(g_modules[0]);

// 宿主规范化规则（演示用）：'./x' 相对 base 的目录；其它说明符原样返回。
// 真正的主仓会换成 ModulePath 规则，并在这里做越界校验。
static NAPICommonStatus test_normalize(void *opaque, NAPIEnv env, const char *base_name, const char *module_name,
                                       char *out, size_t out_capacity, size_t *out_length)
{
    (void)opaque;
    (void)env;
    int written;
    if (module_name[0] == '.' && module_name[1] == '/')
    {
        const char *slash = base_name ? strrchr(base_name, '/') : NULL;
        size_t dir_len = slash ? (size_t)(slash - base_name + 1) : 0;
        written = snprintf(out, out_capacity, "%.*s%s", (int)dir_len, base_name ? base_name : "", module_name + 2);
    }
    else
    {
        written = snprintf(out, out_capacity, "%s", module_name);
    }
    if (written < 0 || (size_t)written >= out_capacity)
    {
        return NAPICommonInvalidArg;
    }
    *out_length = (size_t)written;
    return NAPICommonOK;
}

static NAPICommonStatus test_load(void *opaque, NAPIEnv env, const char *module_name, const char **source,
                                  size_t *source_len)
{
    (void)opaque;
    (void)env;
    for (size_t i = 0; i < g_module_count; i++)
    {
        if (strcmp(g_modules[i].name, module_name) == 0)
        {
            *source = g_modules[i].source;
            *source_len = strlen(g_modules[i].source);
            return NAPICommonOK;
        }
    }
    return NAPICommonInvalidArg;
}

// ---- 小工具 ----

static void free_runtime_with_env(NAPIRuntime runtime, NAPIEnv env)
{
    if (env)
    {
        NAPIFreeEnv(env);
    }
    if (runtime)
    {
        NAPIFreeRuntime(runtime);
    }
}

static NAPIExceptionStatus run_module(NAPIEnv env, const char *source, const char *url, NAPIValue *result,
                                      NAPIHandleScope *scope)
{
    napi_open_handle_scope(env, scope);
    return NAPIRunModule(env, source, url, result);
}

// 读取命名空间上的字符串属性（例如 default）。返回 0 表示成功，字符串复制到 out。
static int namespace_string(NAPIEnv env, NAPIValue namespace_value, const char *key, char *out, size_t out_size)
{
    NAPIValue value;
    if (napi_get_named_property(env, namespace_value, key, &value) != NAPIExceptionOK)
    {
        return -1;
    }
    const char *text = NULL;
    if (NAPIGetValueStringUTF8(env, value, &text) != NAPIErrorOK || !text)
    {
        return -1;
    }
    snprintf(out, out_size, "%s", text);
    NAPIFreeUTF8String(env, text);
    return 0;
}

static int namespace_double(NAPIEnv env, NAPIValue namespace_value, const char *key, double *out)
{
    NAPIValue value;
    if (napi_get_named_property(env, namespace_value, key, &value) != NAPIExceptionOK)
    {
        return -1;
    }
    return napi_get_value_double(env, value, out) == NAPIErrorOK ? 0 : -1;
}

// 取并清空异常文本，供断言模块名/错误信息。
static void take_exception_text(NAPIEnv env, char *out, size_t out_size)
{
    NAPIValue error;
    out[0] = '\0';
    if (napi_get_and_clear_last_exception(env, &error) != NAPIErrorOK)
    {
        return;
    }
    NAPIValue text_value;
    if (napi_coerce_to_string(env, error, &text_value) != NAPIExceptionOK)
    {
        return;
    }
    const char *text = NULL;
    if (NAPIGetValueStringUTF8(env, text_value, &text) == NAPIErrorOK && text)
    {
        snprintf(out, out_size, "%s", text);
        NAPIFreeUTF8String(env, text);
    }
}

// ---- 测试 ----

static void test_preloaded_static_import(void)
{
    printf("== test_preloaded_static_import\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    const char *a_source = "import { msg } from 'b.js'; export default msg;";
    CHECK(NAPISetModuleSource(runtime, "a.js", a_source, strlen(a_source)) == NAPICommonOK, "preload a.js");
    const char *b_source = "export const msg = 'hello-native';";
    CHECK(NAPISetModuleSource(runtime, "b.js", b_source, strlen(b_source)) == NAPICommonOK, "preload b.js");

    NAPIHandleScope scope;
    NAPIValue result = NULL;
    NAPIExceptionStatus status = run_module(env, "import value from 'a.js'; export default value;", "entry.js",
                                            &result, &scope);
    CHECK(status == NAPIExceptionOK, "run preloaded module graph");
    char text[128];
    CHECK(result && namespace_string(env, result, "default", text, sizeof(text)) == 0, "read namespace default");
    CHECK(strcmp(text, "hello-native") == 0, "default export value");

    napi_close_handle_scope(env, scope);
    free_runtime_with_env(runtime, env);
}

static void test_host_loader_and_normalize(void)
{
    printf("== test_host_loader_and_normalize\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    NAPIHandleScope scope;
    NAPIValue result = NULL;
    NAPIExceptionStatus status =
        run_module(env, "import { value } from './dep.js'; export default value + 1;", "entry.js", &result, &scope);
    CHECK(status == NAPIExceptionOK, "run module through host normalize/load");
    double value = 0;
    CHECK(result && namespace_double(env, result, "default", &value) == 0, "read numeric default");
    CHECK(value == 42, "normalize './dep.js' and load dep.js");

    napi_close_handle_scope(env, scope);

    // 内置模块名（宿主注册的 SDK 模块名）同样走 load 回调
    NAPIHandleScope scope2;
    NAPIValue builtin_result = NULL;
    status = run_module(env, "import { version } from 'builtin:sdk'; export default version;", "builtin-entry.js",
                        &builtin_result, &scope2);
    CHECK(status == NAPIExceptionOK, "run builtin module import");
    char text[128];
    CHECK(builtin_result && namespace_string(env, builtin_result, "default", text, sizeof(text)) == 0,
          "read builtin default");
    CHECK(strcmp(text, "ws-native-1") == 0, "builtin module value");
    napi_close_handle_scope(env, scope2);

    free_runtime_with_env(runtime, env);
}

static void test_dynamic_import(void)
{
    printf("== test_dynamic_import\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    NAPIHandleScope scope;
    NAPIValue result = NULL;
    NAPIExceptionStatus status = run_module(
        env, "import('./dyn.js').then((m) => { globalThis.__dyn = m.x; }); export default 'ok';", "entry.js", &result,
        &scope);
    CHECK(status == NAPIExceptionOK, "dynamic import drains pending jobs");

    // 动态 import 的回调在 dispatchPendingTask 里已经执行，用脚本模式读回全局变量。
    NAPIHandleScope read_scope;
    napi_open_handle_scope(env, &read_scope);
    NAPIValue read_result = NULL;
    CHECK(NAPIRunScript(env, "globalThis.__dyn", "read-dyn", &read_result) == NAPIExceptionOK, "read __dyn");
    double dyn = 0;
    CHECK(read_result == NULL || napi_get_value_double(env, read_result, &dyn) == NAPIErrorOK, "read __dyn number");
    CHECK(dyn == 7, "dynamic import result");
    napi_close_handle_scope(env, read_scope);

    napi_close_handle_scope(env, scope);
    free_runtime_with_env(runtime, env);
}

// 看门狗线程：100 毫秒后请求中断，模拟宿主看门狗。
static DWORD WINAPI interrupt_thread(LPVOID arg)
{
    Sleep(100);
    return (DWORD)NAPIRequestInterrupt((NAPIRuntime)arg);
}

static void test_interrupt_stops_dynamic_import(void)
{
    printf("== test_interrupt_stops_dynamic_import\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    CHECK(NAPIClearInterrupt(runtime) == NAPICommonOK, "clear interrupt before run");
    HANDLE thread = CreateThread(NULL, 0, interrupt_thread, runtime, 0, NULL);
    CHECK(thread != NULL, "start interrupt thread");

    NAPIHandleScope scope;
    napi_open_handle_scope(env, &scope);
    NAPIValue result = NULL;
    double start = (double)GetTickCount64();
    // loop.js 顶层死循环；动态 import 的求值作业在 dispatchPendingTask 里跑。
    NAPIExceptionStatus status = NAPIRunModule(env, "import('./loop.js'); export default 1;", "entry.js", &result);
    double elapsed = (double)GetTickCount64() - start;
    if (thread)
    {
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
    }
    CHECK(status == NAPIExceptionPendingException, "interrupted dynamic import returns exception");
    CHECK(elapsed < 1500, "interrupt stopped drain in time");
    char interrupt_text[64];
    take_exception_text(env, interrupt_text, sizeof(interrupt_text));
    CHECK(NAPIClearInterrupt(runtime) == NAPICommonOK, "clear interrupt after run");
    napi_close_handle_scope(env, scope);

    // 下一次执行正常：中断只影响被中断的那一次。
    NAPIHandleScope next_scope;
    napi_open_handle_scope(env, &next_scope);
    NAPIValue next_result = NULL;
    CHECK(NAPIRunScript(env, "1 + 1", "after-interrupt", &next_result) == NAPIExceptionOK, "next script runs");
    double two = 0;
    CHECK(next_result == NULL || napi_get_value_double(env, next_result, &two) == NAPIErrorOK, "next result number");
    CHECK(two == 2, "next script value");
    napi_close_handle_scope(env, next_scope);

    free_runtime_with_env(runtime, env);
}

static void test_missing_module_error(void)
{
    printf("== test_missing_module_error\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    NAPIHandleScope scope;
    napi_open_handle_scope(env, &scope);
    NAPIValue result = NULL;
    NAPIExceptionStatus status =
        NAPIRunModule(env, "import { x } from './missing.js'; export default x;", "entry.js", &result);
    CHECK(status == NAPIExceptionPendingException, "missing module returns exception");
    char text[512];
    take_exception_text(env, text, sizeof(text));
    CHECK(strstr(text, "missing.js") != NULL, "exception mentions module name");
    CHECK(NAPIClearInterrupt(runtime) == NAPICommonOK, "clear interrupt after missing module");
    napi_close_handle_scope(env, scope);

    free_runtime_with_env(runtime, env);
}

static void test_import_meta(void)
{
    printf("== test_import_meta\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    NAPIHandleScope scope;
    NAPIValue result = NULL;
    NAPIExceptionStatus status = run_module(env, "export default import.meta.url;", "entry-meta.js", &result, &scope);
    CHECK(status == NAPIExceptionOK, "run import.meta module");
    char text[128];
    CHECK(result && namespace_string(env, result, "default", text, sizeof(text)) == 0, "read import.meta.url");
    CHECK(strcmp(text, "entry-meta.js") == 0, "import.meta.url value");
    napi_close_handle_scope(env, scope);

    // E10 转正：被 import 的子模块拿到自己的模块名，而不是入口的 url。
    NAPIHandleScope child_scope;
    NAPIValue child_result = NULL;
    status = run_module(env, "import url from 'meta-dep.js'; export default url;", "entry-import-meta.js",
                        &child_result, &child_scope);
    CHECK(status == NAPIExceptionOK, "run module importing import.meta.url child");
    char child_text[128];
    CHECK(child_result && namespace_string(env, child_result, "default", child_text, sizeof(child_text)) == 0,
          "read child import.meta.url");
    CHECK(strcmp(child_text, "meta-dep.js") == 0, "child import.meta.url value");
    napi_close_handle_scope(env, child_scope);

    free_runtime_with_env(runtime, env);
}

static void test_jsx_arrow_leaves_no_pending(void)
{
    printf("== test_jsx_arrow_leaves_no_pending\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");
    CHECK(NAPISetModuleLoader(runtime, test_normalize, test_load, NULL) == NAPICommonOK, "set module loader");

    NAPIHandleScope scope;
    NAPIValue result = NULL;
    NAPIExceptionStatus status =
        run_module(env, "import tree from 'jsx-arrow.js'; export default Array.isArray(tree.children) ? 'ok' : 'bad';",
                   "entry-jsx-arrow.js", &result, &scope);
    CHECK(status == NAPIExceptionOK, "run JSX map/arrow child module");
    char text[128];
    CHECK(result && namespace_string(env, result, "default", text, sizeof(text)) == 0, "read JSX child default");
    CHECK(strcmp(text, "ok") == 0, "JSX map/arrow child produced a tree");
    napi_close_handle_scope(env, scope);

    // 根因修复后引擎不再清理 pending：这一轮普通模块必须自己能成功。
    NAPIHandleScope next_scope;
    NAPIValue next_result = NULL;
    status = run_module(env, "export default 40 + 2;", "entry-after-jsx.js", &next_result, &next_scope);
    CHECK(status == NAPIExceptionOK, "module after JSX child still evaluates");
    double value = 0;
    CHECK(next_result && namespace_double(env, next_result, "default", &value) == 0, "read module after JSX");
    CHECK(value == 42, "no pending exception leaked from JSX pre-scan");
    napi_close_handle_scope(env, next_scope);

    free_runtime_with_env(runtime, env);
}

static void test_module_top_level_throw(void)
{
    printf("== test_module_top_level_throw\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    NAPIHandleScope scope;
    napi_open_handle_scope(env, &scope);
    NAPIValue result = NULL;
    // 模块顶层 throw 只让求值 Promise 拒绝；NAPIRunModule 要把它还原成异常。
    NAPIExceptionStatus status =
        NAPIRunModule(env, "throw new Error('module boom');", "throw-entry.js", &result);
    CHECK(status == NAPIExceptionPendingException, "top-level throw returns exception");
    char text[256];
    take_exception_text(env, text, sizeof(text));
    CHECK(strstr(text, "module boom") != NULL, "top-level throw message");
    napi_close_handle_scope(env, scope);

    free_runtime_with_env(runtime, env);
}

static void test_script_mode_unaffected(void)
{
    printf("== test_script_mode_unaffected\n");
    NAPIRuntime runtime = NULL;
    NAPIEnv env = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    NAPIHandleScope scope;
    napi_open_handle_scope(env, &scope);
    NAPIValue result = NULL;
    CHECK(NAPIRunScript(env, "1 + 1", "script-mode", &result) == NAPIExceptionOK, "script mode still works");
    double two = 0;
    CHECK(result == NULL || napi_get_value_double(env, result, &two) == NAPIErrorOK, "script result number");
    CHECK(two == 2, "script result value");
    napi_close_handle_scope(env, scope);

    free_runtime_with_env(runtime, env);
}

static void test_invalid_args(void)
{
    printf("== test_invalid_args\n");
    CHECK(NAPISetModuleLoader(NULL, NULL, NULL, NULL) == NAPICommonInvalidArg, "null runtime for set loader");
    CHECK(NAPISetModuleSource(NULL, "a.js", "", 0) == NAPICommonInvalidArg, "null runtime for set source");
    CHECK(NAPIClearModuleSources(NULL) == NAPICommonInvalidArg, "null runtime for clear sources");
}

int main(void)
{
    test_preloaded_static_import();
    test_host_loader_and_normalize();
    test_dynamic_import();
    test_interrupt_stops_dynamic_import();
    test_missing_module_error();
    test_module_top_level_throw();
    test_import_meta();
    test_jsx_arrow_leaves_no_pending();
    test_script_mode_unaffected();
    test_invalid_args();

    printf("== %s (%d failure(s))\n", g_failures == 0 ? "ALL PASS" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
