/* E10 第二阶段前半：用原生 JSX 编译模块（不执行、不链接真实依赖）。
 *
 * 用途：
 *   1. 对拍脚本给 build/works/examples 下的 73 个构建产物做编译检查；
 *   2. 单独确认原生 JSX 的解析错误行号。
 *
 * import 一律交给空的 C 模块 stub，因此只走解析与编译，不需要作品依赖。
 * 打开 JS_EVAL_FLAG_JSX 与 JS_EVAL_FLAG_REJECT_TLA，和宿主切换后的
 * 模块求值配置一致。
 *
 * 用法：compile-module <file.js>
 *   成功打印 OK 并返回 0；失败打印 SyntaxError 与位置并返回 1。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"
#include "quickjs-libc.h"

static JSModuleDef *mod_loader(JSContext *ctx, const char *module_name, void *opaque)
{
    (void)opaque;
    return JS_NewCModule(ctx, module_name, NULL);
}

static char *read_file(const char *path, size_t *plen)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;

    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "cannot read %s\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[n] = '\0';
    *plen = (size_t)n;
    return buf;
}

int main(int argc, char **argv)
{
    JSRuntime *rt;
    JSContext *ctx;
    char *src;
    size_t len;
    JSValue val;
    int ret = 0;
    int flags;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <file.js>\n", argv[0]);
        return 2;
    }
    src = read_file(argv[1], &len);
    if (!src)
        return 2;

    rt = JS_NewRuntime();
    if (!rt) {
        fprintf(stderr, "cannot create runtime\n");
        free(src);
        return 2;
    }
    ctx = JS_NewContext(rt);
    if (!ctx) {
        fprintf(stderr, "cannot create context\n");
        JS_FreeRuntime(rt);
        free(src);
        return 2;
    }
    js_std_add_helpers(ctx, 0, NULL);
    JS_SetModuleLoaderFunc(rt, NULL, mod_loader, NULL);

    flags = JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY |
        JS_EVAL_FLAG_JSX | JS_EVAL_FLAG_REJECT_TLA;
    val = JS_Eval(ctx, src, len, argv[1], flags);
    if (JS_IsException(val)) {
        js_std_dump_error(ctx);
        ret = 1;
    } else {
        /* E10 转正回归：成功的编译不允许残留 pending 异常。JSX 预扫描
           曾在括号包裹的 JSX、map 箭头函数上留下 SyntaxError，直到下一次
           eval 才爆出来。这里直接把它变成失败的编译。 */
        JSValue pending = JS_GetException(ctx);
        if (!(JS_IsNull(pending) || JS_IsUninitialized(pending))) {
            const char *pending_text = JS_ToCString(ctx, pending);
            fprintf(stderr, "PENDING %s\n", pending_text ? pending_text : "?");
            if (pending_text)
                JS_FreeCString(ctx, pending_text);
            ret = 1;
        } else {
            printf("OK\n");
        }
        JS_FreeValue(ctx, pending);
    }
    JS_FreeValue(ctx, val);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    free(src);
    return ret;
}
