// T58 宿主机冒烟测试：libqjs.so 新增的中断与内存上限导出函数。
//
// 覆盖：
// 1. 另一个线程请求中断，死循环在宽限期内返回，清标志后下一次执行正常；
// 2. 两次执行之间请求的中断会留到下一次执行（正向对照），宿主执行前清除后不打断正常执行；
// 3. 每轮只有少量检查点、轮内长时间停在慢原生内建（大数组 fill）的循环，
//    请求后应在下一个检查点就停（T58 r7 快路径回归）；
// 4. 内存分配超过上限时，即使作者用 try/catch 接住了 out of memory，宿主仍能查到标志；
// 5. 查询会清除标志，之后的正常执行不再报超限；
// 6. 空参数返回 NAPICommonInvalidArg。
//
// 参数 bench：只跑纯 JS 热循环基准（修改前后各 3 次取中位数），用于量快路径开销。
//
// 构建与运行见 tools/test-t58-win.sh（Windows + zig cc）。这里只做最小验证，
// 不替代 Android 设备上的验收。

#include <napi/js_native_api.h>

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_failures = 0;
// 请求中断成功的时刻（毫秒，QueryPerformanceCounter 口径），
// 用来量“请求到执行返回”的延迟。跨线程写入，线程 join 之后再读。
static volatile double g_interrupt_requested_at = 0;

// 高精度毫秒计时。GetTickCount64 只有约 15.6 ms 分辨率，量不了本测试的延迟。
static double now_ms(void)
{
    LARGE_INTEGER freq, counter;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart * 1000.0 / (double)freq.QuadPart;
}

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
        g_interrupt_requested_at = now_ms();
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

    g_interrupt_requested_at = 0;
    HANDLE thread = CreateThread(NULL, 0, interrupt_thread, runtime, 0, NULL);
    CHECK(thread != NULL, "start interrupt thread");

    double start = now_ms();
    NAPIExceptionStatus status = NAPIRunScript(env, "var n = 0; for (;;) { n++; }", "t58-loop", NULL);
    double stopped_at = now_ms();
    double elapsed = stopped_at - start;

    WaitForSingleObject(thread, 5000);
    DWORD threadResult = 0;
    GetExitCodeThread(thread, &threadResult);
    CloseHandle(thread);
    CHECK(threadResult == NAPICommonOK, "request interrupt from another thread");

    CHECK(status == NAPIExceptionPendingException, "infinite loop stopped with exception");
    CHECK(elapsed < 2000, "infinite loop stopped within 2s");

    // 请求到返回的延迟。等线程结束后再算，确保 g_interrupt_requested_at 已写入。
    double latency = stopped_at - g_interrupt_requested_at;
    printf("INFO interrupt request -> return latency %.1f ms\n", latency);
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

// T58 r7 回归：每轮调用一个“慢原生内建”（大数组 fill，函数内部没有检查点），
// 每轮只有少量字节码检查点。只靠 interrupt_counter 要几千轮才轮到一次回调；
// 置位 runtime 快路径标志后，请求应当在当前这次内建返回后的下一个检查点就生效。
static void test_slow_native_interrupt(void)
{
    printf("== test_slow_native_interrupt\n");
    NAPIRuntime runtime = NULL;
    CHECK(NAPICreateRuntime(&runtime) == NAPIErrorOK, "slow-native create runtime");

    NAPIEnv env = NULL;
    CHECK(NAPICreateEnv(&env, runtime) == NAPIErrorOK, "slow-native create env");

    // 与设备上“吃内存”脚本同构：轮内是原生 fill，轮与轮之间才回到字节码。
    // 每轮丢掉上一轮的大数组，内存峰值保持在几十 MB，避免把宿主机打爆。
    static const char *script =
        "var keep = [];\n"
        "for (var i = 0; i < 5000; i++) {\n"
        "  keep.length = 0;\n"
        "  keep.push(new Array(1000000).fill(i));\n"
        "}\n"
        "0;\n";

    g_interrupt_requested_at = 0;
    HANDLE thread = CreateThread(NULL, 0, interrupt_thread, runtime, 0, NULL);
    CHECK(thread != NULL, "slow-native start interrupt thread");

    double start = now_ms();
    NAPIExceptionStatus status = NAPIRunScript(env, script, "t58-slow-native", NULL);
    double stopped_at = now_ms();

    WaitForSingleObject(thread, 5000);
    DWORD threadResult = 0;
    GetExitCodeThread(thread, &threadResult);
    CloseHandle(thread);
    CHECK(threadResult == NAPICommonOK, "slow-native request interrupt from another thread");

    CHECK(status == NAPIExceptionPendingException, "slow-native loop stopped with exception");
    // 请求之后最多再跑完当前这次 fill，然后下一个检查点就停。
    double latency = stopped_at - g_interrupt_requested_at;
    printf("INFO slow-native stopped %.1f ms after request (script ran %.1f ms)\n", latency,
           stopped_at - start);
    CHECK(latency < 500, "slow-native stopped within 500 ms of request");

    CHECK(NAPIClearLastException(env) == NAPICommonOK, "slow-native clear interrupted exception");
    CHECK(NAPIFreeEnv(env) == NAPICommonOK, "slow-native free env");
    CHECK(NAPIFreeRuntime(runtime) == NAPICommonOK, "slow-native free runtime");
}

// T58 r7 性能对照：纯 JS 热循环（1e8 次整数加法与分支），每轮都会走
// js_poll_interrupts 的快路径。修改前没有那一次 relaxed 原子读，修改后有；
// 用同一个可执行文件在修改前后各跑 3 次、取中位数比较，开销目标 < 5%。
static void run_benchmark(void)
{
    printf("== benchmark\n");
    NAPIRuntime runtime = NULL;
    if (NAPICreateRuntime(&runtime) != NAPIErrorOK)
    {
        printf("BENCH ERROR create runtime\n");
        return;
    }
    NAPIEnv env = NULL;
    if (NAPICreateEnv(&env, runtime) != NAPIErrorOK)
    {
        printf("BENCH ERROR create env\n");
        return;
    }

    static const char *script =
        "var s = 0;\n"
        "for (var i = 0; i < 100000000; i++) {\n"
        "  if (i & 1) { s += i; } else { s -= 1; }\n"
        "}\n"
        "s;\n";

    // 预热一次（含编译），不计时
    NAPIRunScript(env, script, "t58-bench", NULL);

    double samples[3];
    for (int i = 0; i < 3; i++)
    {
        double start = now_ms();
        NAPIExceptionStatus status = NAPIRunScript(env, script, "t58-bench", NULL);
        samples[i] = now_ms() - start;
        printf("BENCH run %d: %.1f ms (status=%d)\n", i + 1, samples[i], (int)status);
    }

    // 3 个样本的中位数：排序后取中间
    double a = samples[0], b = samples[1], c = samples[2];
    double median = a < b ? (b < c ? b : (a < c ? c : a)) : (a < c ? a : (b < c ? c : b));
    printf("BENCH median: %.1f ms\n", median);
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

int main(int argc, char **argv)
{
    // 性能对照模式：只跑基准，不跑功能测试
    if (argc > 1 && strcmp(argv[1], "bench") == 0)
    {
        run_benchmark();
        return 0;
    }

    test_interrupt();
    test_clear_interrupt();
    test_slow_native_interrupt();
    test_memory_limit();
    test_invalid_args();

    printf("== %s (%d failure(s))\n", g_failures == 0 ? "ALL PASS" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
