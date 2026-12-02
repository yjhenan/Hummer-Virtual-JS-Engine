// T58 宿主机冒烟测试：libqjs.so 新增的中断与内存上限导出函数。
//
// 覆盖：
// 1. 另一个线程请求中断，死循环在宽限期内返回，清标志后下一次执行正常；
// 2. 两次执行之间请求的中断会留到下一次执行（正向对照），宿主执行前清除后不打断正常执行；
// 3. 内存分配超过上限时，即使作者用 try/catch 接住了 out of memory，宿主仍能查到标志；
// 4. 查询会清除标志，之后的正常执行不再报超限；
// 5. 空参数返回 NAPICommonInvalidArg。
//
// 构建与运行见 tools/test-t58-win.sh（Windows + zig cc）。这里只做最小验证，
// 不替代 Android 设备上的验收。

#include <napi/js_native_api.h>

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_failures = 0;
// 请求中断成功的时刻，用来量“请求到执行返回”的延迟
static volatile ULONGLONG g_interrupt_requested_at = 0;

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

// 看门狗线程：100 毫秒后请求中断，模拟 Hummer 宿主其他线程的调用。
static DWORD WINAPI interrupt_thread(LPVOID arg)
{
    Sleep(100);
    NAPICommonStatus status = NAPIRequestInterrupt((NAPIRuntime)arg);
    if (status == NAPICommonOK)
    {
        g_interrupt_requested_at = GetTickCount64();
    }
    return (DWORD)status;
}

// 在一个新 runtime 上跑死循环，验证中断只停这一次执行。
static void test_interrupt(void)
{
    printf("== test_interrupt\n");
    NAPIRuntime runtime = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");

    NAPIEnv env = NULL;
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    HANDLE thread = CreateThread(NULL, 0, interrupt_thread, runtime, 0, NULL);
    CHECK(thread != NULL, "start interrupt thread");

    ULONGLONG start = GetTickCount64();
    NAPIExceptionStatus status = NAPIRunScript(env, "var n = 0; for (;;) { n++; }", "t58-loop", NULL);
    ULONGLONG elapsed = GetTickCount64() - start;

    WaitForSingleObject(thread, 5000);
    DWORD threadResult = 0;
    GetExitCodeThread(thread, &threadResult);
    CloseHandle(thread);
    CHECK(threadResult == NAPICommonOK, "request interrupt from another thread");

    CHECK(status == NAPIExceptionPendingException, "infinite loop stopped with exception");
    CHECK(elapsed < 2000, "infinite loop stopped within 2s");

    // 请求到返回的延迟（GetTickCount64 分辨率约 15.6 ms，这里只看数量级）。
    // 等线程结束后再算，确保 g_interrupt_requested_at 已写入。
    ULONGLONG stoppedAt = GetTickCount64();
    ULONGLONG latency = stoppedAt > g_interrupt_requested_at ? stoppedAt - g_interrupt_requested_at : 0;
    printf("INFO interrupt request -> return latency ~%llu ms\n", (unsigned long long)latency);
    CHECK(latency < 500, "interrupt latency under 500 ms");
    CHECK(NAPIClearLastException(env) == NAPICommonOK, "clear interrupted exception");

    // 标志已在回调里清掉，下一次执行应当正常完成。
    // 取值要走 handle scope（NAPIRunScript 的 result 必须挂在已打开的 scope 上）。
    NAPIHandleScope scope = NULL;
    CHECK(napi_open_handle_scope(env, &scope) == NAPIErrorOK, "open handle scope after interrupt");
    NAPIValue result = NULL;
    CHECK(NAPIRunScript(env, "1 + 2", "t58-after-interrupt", &result) == NAPIExceptionOK,
          "next execution after interrupt succeeds");
    double value = 0;
    CHECK(result != NULL && napi_get_value_double(env, result, &value) == NAPIErrorOK && value == 3,
          "next execution result is 3");
    CHECK(napi_close_handle_scope(env, scope) == NAPICommonOK, "close handle scope after interrupt");

    CHECK(NAPIFreeEnv(env) == NAPICommonOK, "free env");
    CHECK(NAPIFreeRuntime(runtime) == NAPICommonOK, "free runtime");
}

// 超内存：脚本自己 catch 住 out of memory 并正常返回，宿主仍要能查到标志。
static void test_memory_limit(void)
{
    printf("== test_memory_limit\n");
    NAPIRuntime runtime = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");

    const size_t limit = 16 * 1024 * 1024;
    CHECK(NAPISetRuntimeMemoryLimit(runtime, limit) == NAPICommonOK, "set memory limit");

    NAPIEnv env = NULL;
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    // 先清一次，确认初始状态没有误报
    bool exceeded = true;
    CHECK(NAPIQueryAndClearMemoryLimitExceeded(runtime, &exceeded) == NAPICommonOK && !exceeded,
          "initial memory flag is clear");

    static const char *script =
        "var keep = [];\n"
        "try { for (var i = 0; i < 1000; i++) { keep.push(new Array(200000).fill(1)); } }\n"
        "catch (e) { }\n"
        "42;\n";
    // 作者接住了 out of memory，脚本本身返回成功
    CHECK(NAPIRunScript(env, script, "t58-memory", NULL) == NAPIExceptionOK,
          "script catches out of memory and returns normally");

    CHECK(NAPIQueryAndClearMemoryLimitExceeded(runtime, &exceeded) == NAPICommonOK && exceeded,
          "memory flag is set after limit hit");
    CHECK(NAPIQueryAndClearMemoryLimitExceeded(runtime, &exceeded) == NAPICommonOK && !exceeded,
          "memory flag is cleared after query");

    // runtime 没有损坏，下一次小脚本正常
    NAPIHandleScope scope = NULL;
    CHECK(napi_open_handle_scope(env, &scope) == NAPIErrorOK, "open handle scope after memory");
    NAPIValue result = NULL;
    CHECK(NAPIRunScript(env, "[1, 2, 3].length", "t58-after-memory", &result) == NAPIExceptionOK,
          "runtime still usable after out of memory");
    double value = 0;
    CHECK(result != NULL && napi_get_value_double(env, result, &value) == NAPIErrorOK && value == 3,
          "post-memory result is 3");
    CHECK(napi_close_handle_scope(env, scope) == NAPICommonOK, "close handle scope after memory");
    CHECK(NAPIQueryAndClearMemoryLimitExceeded(runtime, &exceeded) == NAPICommonOK && !exceeded,
          "normal execution does not set memory flag");

    CHECK(NAPIFreeEnv(env) == NAPICommonOK, "free env");
    CHECK(NAPIFreeRuntime(runtime) == NAPICommonOK, "free runtime");
}

// 两次执行之间请求的中断不能打断下一次无关执行：宿主执行前清一次即可。
static void test_clear_interrupt(void)
{
    printf("== test_clear_interrupt\n");
    NAPIRuntime runtime = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "create runtime");

    NAPIEnv env = NULL;
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "create env");

    // 足够长的有限循环，能走到中断检查点（检查点每 10000 次轮询一次）。
    static const char *finite_loop = "var s = 0; for (var i = 0; i < 2000000; i++) { s += i; }\ns;";

    // 正向对照：执行之外请求的中断会留到下一次执行，正常脚本也会被打断。
    CHECK(NAPIRequestInterrupt(runtime) == NAPICommonOK, "request interrupt between executions");
    CHECK(NAPIRunScript(env, finite_loop, "t58-pending-interrupt", NULL) == NAPIExceptionPendingException,
          "pending interrupt stops next execution");
    CHECK(NAPIClearLastException(env) == NAPICommonOK, "clear pending interrupt exception");

    // 宿主模式：执行前清除遗留请求，正常执行不被打断。
    CHECK(NAPIRequestInterrupt(runtime) == NAPICommonOK, "request interrupt again");
    CHECK(NAPIClearInterrupt(runtime) == NAPICommonOK, "clear interrupt before execution");

    NAPIHandleScope scope = NULL;
    CHECK(napi_open_handle_scope(env, &scope) == NAPIErrorOK, "open handle scope");
    NAPIValue result = NULL;
    CHECK(NAPIRunScript(env, finite_loop, "t58-after-clear", &result) == NAPIExceptionOK,
          "execution after clear is not interrupted");
    double value = 0;
    CHECK(result != NULL && napi_get_value_double(env, result, &value) == NAPIErrorOK &&
              value == 1999999000000.0,
          "execution result is complete");
    CHECK(napi_close_handle_scope(env, scope) == NAPICommonOK, "close handle scope");

    // 清除之后标志为空：再跑一次正常脚本仍然成功。
    CHECK(NAPIClearInterrupt(runtime) == NAPICommonOK, "clear when no request pending");
    CHECK(NAPIRunScript(env, "1 + 1", "t58-after-clear-idle", NULL) == NAPIExceptionOK,
          "execution after idle clear succeeds");

    CHECK(NAPIFreeEnv(env) == NAPICommonOK, "free env");
    CHECK(NAPIFreeRuntime(runtime) == NAPICommonOK, "free runtime");
}

static void test_invalid_args(void)
{
    printf("== test_invalid_args\n");
    bool exceeded = false;
    CHECK(NAPISetRuntimeMemoryLimit(NULL, 0) == NAPICommonInvalidArg, "null runtime for set limit");
    CHECK(NAPIRequestInterrupt(NULL) == NAPICommonInvalidArg, "null runtime for request interrupt");
    CHECK(NAPIClearInterrupt(NULL) == NAPICommonInvalidArg, "null runtime for clear interrupt");
    CHECK(NAPIQueryAndClearMemoryLimitExceeded(NULL, &exceeded) == NAPICommonInvalidArg,
          "null runtime for query");
}

int main(void)
{
    test_interrupt();
    test_clear_interrupt();
    test_memory_limit();
    test_invalid_args();

    printf("== %s (%d failure(s))\n", g_failures == 0 ? "ALL PASS" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
