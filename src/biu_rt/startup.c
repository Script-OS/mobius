#include "startup.h"

#include "call.h"
#include "debug.h"
#include "exception.h"
#include "gc/gc.h"
#include "layout.h"

#include <stdio.h>
#include <string.h>

// builtin init 入口（符号由 builtin.c 以 asm 标签导出）。
biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

static biu_object *startup_module_shell(GCState *state, const char *name)
{
    if (state == NULL || name == NULL)
        return NULL;
    const size_t len = strlen(name);
    biu_object *mod = createGCObject(state, true, NULL, NULL, 2);
    if (mod == NULL)
        return NULL;
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    biu_bytes *nameBytes = createGCBytes(state, false, len);
    if (nameBytes == NULL)
    {
        unpinGCItem(mod);
        return NULL;
    }
    memcpy(nameBytes->value, name, len);
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)nameBytes, FIELD_TAG_COMMON);
    return mod;
}

static int run_module_impl(BIU_FN entry, const char *module_name,
                           int argc, const char *const *argv)
{
    if (entry == NULL || module_name == NULL)
    {
        fprintf(stderr, "biu: 无效的入口 module\n");
        return 1;
    }
    if (argc < 0 || (argc > 0 && argv == NULL))
    {
        fprintf(stderr, "biu: 无效的程序参数\n");
        return 1;
    }

    GCState *state = createGCState();
    if (state == NULL)
    {
        fprintf(stderr, "biu: 运行时初始化失败：无法创建 GCState\n");
        return 1;
    }
    biu_tuple *frame = biu_frame_create(state, true, BIU_FRAME_VAR_BASE);
    if (frame == NULL)
    {
        fprintf(stderr, "biu: 运行时初始化失败：无法创建底部栈帧\n");
        releaseGCState(state);
        return 1;
    }

    runtime_ctx ctx;
    biu_runtime_ctx_init(&ctx, state);
    ctx.callerFrame = frame;
    ctx.entryDepth = 0;
    ctx.programArgc = (size_t)(argc > 0 ? argc : 0);
    ctx.programArgv = argv;

    biu_object *builtin = startup_module_shell(state, "builtin");
    if (builtin == NULL)
    {
        fprintf(stderr, "biu: 运行时初始化失败：无法创建 builtin module\n");
        releaseGCState(state);
        return 1;
    }
    (void)BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)builtin, (biu_ptr)state->emptyTuple);
    if (ctx.exception != NULL)
    {
        ctx.entryDepth = 0;
        biu_exception_entry_boundary(&ctx);
        releaseGCState(state);
        return 1;
    }

    biu_object *module = startup_module_shell(state, module_name);
    if (module == NULL)
    {
        fprintf(stderr, "biu: 运行时初始化失败：无法创建入口 module\n");
        releaseGCState(state);
        return 1;
    }

    // 入口 module 以 depth=1 调用：生成 init 自己的入口边界（depth=0 才报告）
    // 不会提前清理异常，由启动器统一检查并输出 stderr / 决定退出码。
    // 调试读取口只在用户 module init/调用期间看到活动 runtime_ctx。
    ctx.entryDepth = 1;
    biu_debug_set_current_ctx(&ctx);
    (void)entry(&ctx, (biu_ptr)module, (biu_ptr)state->emptyTuple);
    biu_debug_set_current_ctx(NULL);
    const bool failed = ctx.exception != NULL;
    ctx.entryDepth = 0;
    if (failed)
        biu_exception_entry_boundary(&ctx);

    releaseGCState(state);
    return failed ? 1 : 0;
}

int biu_runtime_run_module_with_args(BIU_FN entry, const char *module_name,
                                     int argc, const char *const *argv)
{
    return run_module_impl(entry, module_name, argc, argv);
}

int biu_runtime_run_module(BIU_FN entry, const char *module_name)
{
    return run_module_impl(entry, module_name, 0, NULL);
}
