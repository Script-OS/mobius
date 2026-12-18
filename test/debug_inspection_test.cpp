// 单元测试：运行期调试检查只读 ABI（src/biu_rt/debug.h / debug.c）
//
// 覆盖（oracle：docs/runtime/debug.md，阶段 2 设计）：
//   - 当前 runtime_ctx / 当前帧 / 父帧登记与清除；
//   - 帧 debug 槽（保存 callee）、自身 closure、closure 父链与变量槽；
//   - 帧变量 var_desc 读取；
//   - var_desc 名称 / 类型 / 值格式化（None、大整数、Unicode 字符串、const 标签、
//     未填哨兵、类型对象、fallback）；
//   - 读取不改变 ctx->exception、不分配 GC 对象。
//
// 测试框架：Catch2 v3；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/debug.h"
#include "../src/biu_rt/dict.h"
#include "../src/biu_rt/gc/gc.h"
#include "../src/biu_rt/list.h"
#include "../src/biu_rt/ops.h"
#include "../src/biu_rt/set.h"
#include "../src/biu_rt/str.h"
#include "../src/biu_rt/type_sys.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    biu_ptr g_startupFrame = nullptr;
    bool g_startupFrameMatches = false;

    biu_ptr startupCapture(runtime_ctx *ctx, biu_ptr callee, biu_ptr /*args*/)
    {
        g_startupFrame = biu_debug_current_frame();
        g_startupFrameMatches = g_startupFrame != nullptr &&
                                g_startupFrame == (biu_ptr)ctx->callerFrame;
        return callee;
    }

    // 仅为构造函数对象/函数值字段的 BIU_FN 桩（测试中从不调用这些函数）
    biu_ptr debugNoopFn(runtime_ctx * /*ctx*/, biu_ptr /*callee*/, biu_ptr /*args*/)
    {
        return nullptr;
    }

    struct DebugInspectionFixture
    {
        GCState *state;
        biu_tuple *rootFrame;
        runtime_ctx ctx;
        biu_object *builtinModule = nullptr;

        DebugInspectionFixture()
            : state(createGCState()),
              rootFrame(biu_frame_create(state, true, BIU_FRAME_VAR_BASE)),
              ctx()
        {
            REQUIRE(state != nullptr);
            REQUIRE(rootFrame != nullptr);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = rootFrame;
            biu_debug_set_current_ctx(&ctx);
            loadBuiltin();
        }

        ~DebugInspectionFixture()
        {
            biu_debug_set_current_ctx(nullptr);
            releaseGCState(state);
        }

        void loadBuiltin()
        {
            biu_object *module = createGCObject(state, true, nullptr, nullptr, 2);
            REQUIRE(module != nullptr);
            module->extendType = BIU_MODULE_EXTEND_TYPE;
            biu_bytes *name = createGCBytes(state, false, 7);
            REQUIRE(name != nullptr);
            std::memcpy(name->value, "builtin", 7);
            object_set_field(module, BIU_MODULE_NAME_FIELD, (biu_ptr)name, FIELD_TAG_COMMON);
            const biu_ptr result = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)module,
                                                               (biu_ptr)state->emptyTuple);
            REQUIRE(result == (biu_ptr)module);
            REQUIRE(ctx.exception == nullptr);
            builtinModule = module;
        }

        biu_bytes *makeBytes(const std::string &text)
        {
            biu_bytes *bytes = createGCBytes(state, true, text.size());
            REQUIRE(bytes != nullptr);
            if (!text.empty())
                std::memcpy(bytes->value, text.data(), text.size());
            return bytes;
        }

        biu_ptr makeClosureWithVar(biu_ptr parent, const char *name)
        {
            biu_tuple *closure = biu_closure_create_with_parent(state, true, 1, parent);
            REQUIRE(closure != nullptr);
            biu_tuple *var = biu_var_create(state, true);
            REQUIRE(var != nullptr);
            var->value[BIU_VAR_NAME_FIELD] = (biu_ptr)makeBytes(name);
            closure->value[BIU_CLOSURE_VAR_BASE] = (biu_ptr)var;
            return (biu_ptr)closure;
        }

        biu_ptr makeClosureWithBinding(biu_ptr parent, const char *name, biu_ptr type, biu_ptr value)
        {
            biu_tuple *closure = biu_closure_create_with_parent(state, true, 1, parent);
            REQUIRE(closure != nullptr);
            biu_tuple *var = biu_var_create(state, true);
            REQUIRE(var != nullptr);
            var->value[BIU_VAR_NAME_FIELD] = (biu_ptr)makeBytes(name);
            var->value[BIU_VAR_TYPE_FIELD] = type;
            var->value[BIU_VAR_VALUE_FIELD] = value;
            closure->value[BIU_CLOSURE_VAR_BASE] = (biu_ptr)var;
            return (biu_ptr)closure;
        }

        biu_object *makeModuleWithClosure(biu_ptr closure)
        {
            biu_object *module = createGCObject(state, true, nullptr, nullptr, 2);
            REQUIRE(module != nullptr);
            module->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(module, BIU_MODULE_NAME_FIELD,
                             (biu_ptr)makeBytes("debug.module"), FIELD_TAG_COMMON);
            object_set_field(module, BIU_MODULE_VARS_FIELD, closure, FIELD_TAG_COMMON);
            return module;
        }

        biu_ptr makeInt(int64_t value)
        {
            biu_ptr result = biu_int_from_i64(&ctx, value);
            REQUIRE(result != nullptr);
            pinGCItem(state, result);
            return result;
        }

        biu_ptr makeStr(const std::string &text)
        {
            biu_ptr result = biu_str_from_utf8(&ctx, text.data(), text.size());
            REQUIRE(result != nullptr);
            pinGCItem(state, result);
            return result;
        }

        biu_tuple *makeMemberIndex(
            const std::vector<std::pair<const char *, biu_ptr>> &members)
        {
            biu_tuple *index = createGCTuple(state, true,
                                              members.size() * BIU_MEMBER_INDEX_STRIDE);
            REQUIRE(index != nullptr);
            for (size_t i = 0; i < members.size(); ++i)
            {
                index->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                    (biu_ptr)makeBytes(members[i].first);
                index->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] =
                    members[i].second;
            }
            return index;
        }

        biu_object *makeClass(const char *name,
                              const std::vector<std::pair<const char *, biu_ptr>> &members,
                              biu_ptr mixins = nullptr)
        {
            biu_ptr index = (biu_ptr)makeMemberIndex(members);
            biu_ptr cls = biu_class_new(&ctx, (biu_ptr)makeBytes(name), nullptr, nullptr,
                                        index, mixins, nullptr, nullptr, nullptr);
            REQUIRE(cls != nullptr);
            REQUIRE(ctx.exception == nullptr);
            pinGCItem(state, cls);
            return (biu_object *)cls;
        }

        biu_ptr makeFunction(const char *name)
        {
            biu_ptr native = biu_native_new(&ctx, (biu_ptr)&debugNoopFn);
            REQUIRE(native != nullptr);
            pinGCItem(state, native);
            biu_ptr fn = biu_func_new(&ctx, (biu_ptr)makeBytes(name), nullptr, nullptr,
                                      native, nullptr, nullptr);
            REQUIRE(fn != nullptr);
            REQUIRE(ctx.exception == nullptr);
            pinGCItem(state, fn);
            unpinGCItem(native);
            return fn;
        }

        biu_ptr makeFunctionWithClosure(const char *name, biu_ptr closure)
        {
            biu_ptr native = biu_native_new(&ctx, (biu_ptr)&debugNoopFn);
            REQUIRE(native != nullptr);
            pinGCItem(state, native);
            biu_ptr fn = biu_func_new(&ctx, (biu_ptr)makeBytes(name), nullptr, nullptr,
                                      native, nullptr, closure);
            REQUIRE(fn != nullptr);
            REQUIRE(ctx.exception == nullptr);
            pinGCItem(state, fn);
            unpinGCItem(native);
            return fn;
        }

        biu_object *instantiate(biu_object *cls)
        {
            biu_ptr inst = biu_new(&ctx, (biu_ptr)cls, (biu_ptr)state->emptyTuple, nullptr);
            REQUIRE(inst != nullptr);
            REQUIRE(ctx.exception == nullptr);
            pinGCItem(state, inst);
            return (biu_object *)inst;
        }

        size_t gcHeapUsed() const
        {
            return state->heap->used.load();
        }

        biu_tuple *varAt(biu_ptr frame, size_t slot)
        {
            biu_ptr desc = biu_debug_frame_var_desc(frame, slot);
            REQUIRE(desc != nullptr);
            return (biu_tuple *)desc;
        }
    };
} // namespace

TEST_CASE("DebugInspection.StartupRegistersCurrentContext", "[debug-inspection]")
{
    g_startupFrame = nullptr;
    g_startupFrameMatches = false;
    const int rc = biu_runtime_run_module(startupCapture, "debug.startup");
    CHECK(rc == 0);
    CHECK(g_startupFrameMatches);
    CHECK(biu_debug_current_frame() == nullptr); // 启动器退出后清除，避免悬垂上下文
}

TEST_CASE("DebugInspection.FrameClosureAndVarReads", "[debug-inspection]")
{
    DebugInspectionFixture fixture;

    // 无上下文路径
    biu_debug_set_current_ctx(nullptr);
    CHECK(biu_debug_current_frame() == nullptr);
    biu_debug_set_current_ctx(&fixture.ctx);

    // 帧变量槽 + 帧 debug 槽（保存 callee；debug 槽位于帧变量区偏移 1）
    biu_ptr frame = biu_frame_enter(&fixture.ctx, 2);
    REQUIRE(frame != nullptr);
    CHECK(biu_debug_current_frame() == frame);
    // 底部帧不是带帧生成函数，不进入调试帧栈；首个用户帧没有 Mobius 父帧。
    CHECK(biu_debug_parent_frame(frame) == nullptr);

    biu_bytes *name = fixture.makeBytes("local");
    REQUIRE(biu_var_def(&fixture.ctx, frame, 0, (biu_ptr)name, nullptr, nullptr, false));
    biu_ptr localDesc = biu_debug_frame_var_desc(frame, 0);
    REQUIRE(localDesc != nullptr);
    CHECK(std::string(biu_debug_var_name(localDesc)) == "local");
    CHECK(biu_debug_var_value(localDesc) == std::string("None"));

    // 定义点 closure：由 callee/module 取得，登记进 debug 槽
    biu_ptr definitionClosure = fixture.makeClosureWithVar(nullptr, "module_var");
    biu_object *module = fixture.makeModuleWithClosure(definitionClosure);
    const biu_ptr marker = (biu_ptr)fixture.state->emptyTuple;
    biu_ptr savedException = fixture.ctx.exception;
    fixture.ctx.exception = marker;
    biu_debug_frame_enter(&fixture.ctx, frame, (biu_ptr)module, 1);
    CHECK(fixture.ctx.exception == marker);
    fixture.ctx.exception = savedException;
    CHECK(biu_debug_frame_definition_closure(frame, 1) == definitionClosure);

    CHECK(biu_debug_closure_var_count(definitionClosure) == 1);
    biu_ptr moduleVarDesc = biu_debug_closure_var_desc(definitionClosure, 0);
    REQUIRE(moduleVarDesc != nullptr);
    CHECK(std::string(biu_debug_var_name(moduleVarDesc)) == "module_var");

    // 自身 closure（frame[1]）与父链；debug 槽保存 callee，读取时解析定义点 closure
    biu_ptr ownClosure = biu_frame_open_closure(&fixture.ctx, frame, definitionClosure, 0);
    REQUIRE(ownClosure != nullptr);
    CHECK(biu_debug_frame_closure(frame) == ownClosure);
    CHECK(biu_debug_closure_parent(ownClosure) == definitionClosure);
    CHECK(biu_debug_frame_definition_closure(frame, 1) == definitionClosure);

    // 第二层调试帧：父帧来自调试帧栈，帧出口自动弹出
    biu_ptr child = biu_frame_enter(&fixture.ctx, 1);
    REQUIRE(child != nullptr);
    biu_debug_frame_enter(&fixture.ctx, child, (biu_ptr)module, 0);
    CHECK(biu_debug_current_frame() == child);
    CHECK(biu_debug_parent_frame(child) == frame);
    biu_frame_leave(&fixture.ctx, frame);
    CHECK(biu_debug_current_frame() == frame);
    CHECK(biu_debug_parent_frame(frame) == nullptr);

    // 非法 callee 触发错误必须被调试读取吞掉，不能改变既有 exception
    fixture.ctx.exception = marker;
    biu_debug_frame_enter(&fixture.ctx, frame, (biu_ptr)fixture.state->emptyTuple, 1);
    CHECK(fixture.ctx.exception == marker);
    CHECK(biu_debug_frame_definition_closure(frame, 1) == nullptr);
    CHECK(fixture.ctx.exception == marker);
    fixture.ctx.exception = savedException;

    // 非法/空读取安全返回 NULL，不置错
    savedException = fixture.ctx.exception;
    CHECK(biu_debug_parent_frame(nullptr) == nullptr);
    CHECK(biu_debug_frame_closure(nullptr) == nullptr);
    CHECK(biu_debug_frame_var_desc(frame, 100) == nullptr);
    CHECK(biu_debug_closure_var_desc(definitionClosure, 100) == nullptr);
    CHECK(biu_debug_closure_parent(nullptr) == nullptr);
    CHECK(fixture.ctx.exception == savedException);

    // 读路径不分配 GC 对象；上下文保持活动
    const size_t usedBefore = fixture.gcHeapUsed();
    (void)biu_debug_frame_definition_closure(frame, 1);
    (void)biu_debug_frame_closure(frame);
    (void)biu_debug_parent_frame(frame);
    (void)biu_debug_closure_var_count(ownClosure);
    (void)biu_debug_closure_parent(ownClosure);
    CHECK(fixture.gcHeapUsed() == usedBefore);
}

TEST_CASE("DebugInspection.ModuleClosureIsLive", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr frame = biu_frame_enter(&fixture.ctx, 1);
    REQUIRE(frame != nullptr);

    biu_ptr initialClosure = (biu_ptr)biu_closure_create_with_parent(fixture.state, true, 0, nullptr);
    REQUIRE(initialClosure != nullptr);
    biu_object *module = fixture.makeModuleWithClosure(initialClosure);
    biu_debug_frame_enter(&fixture.ctx, frame, (biu_ptr)module, 0);
    CHECK(biu_debug_frame_definition_closure(frame, 0) == initialClosure);

    biu_ptr anyType = biu_builtin_var(&fixture.ctx, "Any");
    REQUIRE(anyType != nullptr);
    REQUIRE(biu_scope_var_def(&fixture.ctx, (biu_ptr)module,
                              (biu_ptr)fixture.makeBytes("later"), anyType, nullptr, false));

    // module.body[1] 被替换为包含 later 的新 closure；debug 槽保存 callee，
    // 因此应解析出新 closure，而不是入口时缓存的 initialClosure。
    biu_ptr laterClosure = biu_debug_frame_definition_closure(frame, 0);
    REQUIRE(laterClosure != nullptr);
    CHECK(laterClosure != initialClosure);
    CHECK(biu_debug_closure_var_count(laterClosure) == 1);
    biu_ptr varDesc = biu_debug_closure_var_desc(laterClosure, 0);
    REQUIRE(varDesc != nullptr);
    CHECK(std::string(biu_debug_var_name(varDesc)) == "later");

    const biu_ptr exceptionMarker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = exceptionMarker;
    (void)biu_debug_frame_definition_closure(frame, 0);
    CHECK(fixture.ctx.exception == exceptionMarker);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.PreallocatedModuleClosure", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr frame = biu_frame_enter(&fixture.ctx, 1);
    REQUIRE(frame != nullptr);

    biu_tuple *initialClosure = biu_closure_create(fixture.state, true, 0);
    REQUIRE(initialClosure != nullptr);
    biu_object *module = fixture.makeModuleWithClosure((biu_ptr)initialClosure);
    biu_debug_frame_enter(&fixture.ctx, frame, (biu_ptr)module, 0);

    // 预分配替换空 closure；空槽不伪造 var_desc，debug 计数是容量（插件按空槽跳过）。
    REQUIRE(biu_scope_reserve(&fixture.ctx, (biu_ptr)module, 3));
    biu_ptr stable = biu_debug_frame_definition_closure(frame, 0);
    REQUIRE(stable != nullptr);
    CHECK(stable != (biu_ptr)initialClosure);
    CHECK(biu_debug_closure_var_count(stable) == 3);
    for (size_t index = 0; index < 3; ++index)
        CHECK(biu_debug_closure_var_desc(stable, index) == nullptr);

    // 后续定义原位填槽，定义点 closure 指针保持稳定，首个槽出现后其余仍为空。
    biu_ptr anyType = biu_builtin_var(&fixture.ctx, "Any");
    REQUIRE(anyType != nullptr);
    REQUIRE(biu_scope_var_def(&fixture.ctx, (biu_ptr)module,
                              (biu_ptr)fixture.makeBytes("later"), anyType, nullptr, false));
    CHECK(biu_debug_frame_definition_closure(frame, 0) == stable);
    CHECK(biu_debug_closure_var_count(stable) == 3);
    biu_ptr varDesc = biu_debug_closure_var_desc(stable, 0);
    REQUIRE(varDesc != nullptr);
    CHECK(std::string(biu_debug_var_name(varDesc)) == "later");
    CHECK(biu_debug_closure_var_desc(stable, 1) == nullptr);
    CHECK(biu_debug_closure_var_desc(stable, 2) == nullptr);

    const biu_ptr exceptionMarker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = exceptionMarker;
    (void)biu_debug_frame_definition_closure(frame, 0);
    CHECK(fixture.ctx.exception == exceptionMarker);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.InstanceMemberReads", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr anyType = biu_builtin_var(&fixture.ctx, "Any");
    biu_ptr intType = biu_builtin_var(&fixture.ctx, "Int");
    biu_ptr strType = biu_builtin_var(&fixture.ctx, "Str");
    REQUIRE(anyType != nullptr);
    REQUIRE(intType != nullptr);
    REQUIRE(strType != nullptr);

    // Base 定义 Int 字段 base；Derived 通过 mixin 合并并在自身索引中把同名 base 的
    // 约束覆盖为 Any，同时追加 own / empty(None) / callback / run。
    std::vector<std::pair<const char *, biu_ptr>> baseMembers = {
        {"__init__", nullptr},
        {"base", intType},
    };
    biu_object *baseClass = fixture.makeClass("Base", baseMembers);

    biu_tuple *mixins = createGCTuple(fixture.state, true, 1);
    REQUIRE(mixins != nullptr);
    mixins->value[0] = (biu_ptr)baseClass;

    std::vector<std::pair<const char *, biu_ptr>> derivedMembers = {
        {"__init__", nullptr},
        {"base", anyType},
        {"own", strType},
        {"empty", nullptr},
        {"callback", anyType},
        {"run", nullptr},
    };
    biu_object *derivedClass = fixture.makeClass("Derived", derivedMembers, (biu_ptr)mixins);

    biu_ptr callbackFn = fixture.makeFunction("callback");
    biu_ptr methodFn = fixture.makeFunction("run");
    biu_ptr five = fixture.makeInt(5);
    biu_ptr hi = fixture.makeStr("hi");
    biu_object *instance = fixture.instantiate(derivedClass);

    auto setMember = [&](const char *name, biu_ptr value)
    {
        REQUIRE(biu_member_def(&fixture.ctx, (biu_ptr)instance,
                               (biu_ptr)fixture.makeBytes(name), value, /*isConst=*/false));
    };
    setMember("base", five);
    setMember("own", hi);
    setMember("empty", nullptr);
    setMember("callback", callbackFn);
    setMember("run", methodFn);
    REQUIRE(fixture.ctx.exception == nullptr);

    // 空用户 class：支持成员视图，但没有任何数据成员（隐式 __init__ 不计入）。
    std::vector<std::pair<const char *, biu_ptr>> emptyMembers = {{"__init__", nullptr}};
    biu_object *emptyClass = fixture.makeClass("Empty", emptyMembers);
    biu_object *emptyInstance = fixture.instantiate(emptyClass);

    // var_desc 原始值指针（值槽带 field tag 时也应归一化）
    biu_tuple *valueDesc = biu_var_create(fixture.state, true);
    REQUIRE(valueDesc != nullptr);
    valueDesc->value[BIU_VAR_VALUE_FIELD] =
        (biu_ptr)biu_field_create((biu_ptr)instance, FIELD_TAG_COMMON);

    const biu_ptr marker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = marker;
    const size_t usedBefore = fixture.gcHeapUsed();

    CHECK(biu_debug_member_supported((biu_ptr)instance) == 1);
    CHECK(biu_debug_member_count((biu_ptr)instance) == 4);
    CHECK(biu_debug_member_supported((biu_ptr)emptyInstance) == 1);
    CHECK(biu_debug_member_count((biu_ptr)emptyInstance) == 0);

    // 合并顺序 = Base 字段在前、Derived 新增字段在后；同名 base 约束由派生覆盖。
    CHECK(std::string(biu_debug_member_name((biu_ptr)instance, 0)) == "base");
    CHECK(std::string(biu_debug_member_type((biu_ptr)instance, 0)) == "builtin.Any");
    CHECK(std::string(biu_debug_member_value((biu_ptr)instance, 0)) == "5");
    CHECK(std::string(biu_debug_member_name((biu_ptr)instance, 1)) == "own");
    CHECK(std::string(biu_debug_member_type((biu_ptr)instance, 1)) == "builtin.Str");
    CHECK(std::string(biu_debug_member_value((biu_ptr)instance, 1)) == "\"hi\"");
    CHECK(std::string(biu_debug_member_name((biu_ptr)instance, 2)) == "empty");
    CHECK(std::string(biu_debug_member_type((biu_ptr)instance, 2)) == "None");
    CHECK(std::string(biu_debug_member_value((biu_ptr)instance, 2)) == "None");
    CHECK(std::string(biu_debug_member_name((biu_ptr)instance, 3)) == "callback");
    CHECK(std::string(biu_debug_member_type((biu_ptr)instance, 3)) == "builtin.Any");
    CHECK(std::string(biu_debug_member_value((biu_ptr)instance, 3)).rfind("<callback @ 0x", 0) == 0);

    // 方法和隐式 __init__ 不出现在数据成员列表；函数值字段 callback 保留。
    for (size_t i = 0; i < 4; ++i)
    {
        const std::string name = biu_debug_member_name((biu_ptr)instance, i);
        CHECK(name != "run");
        CHECK(name != "__init__");
    }
    CHECK(biu_debug_member_name((biu_ptr)instance, 4) == std::string());

    CHECK(biu_debug_member_supported((biu_ptr)derivedClass) == 0);
    CHECK(biu_debug_member_supported((biu_ptr)fixture.builtinModule) == 0);
    CHECK(biu_debug_member_supported(nullptr) == 0);
    CHECK(biu_debug_member_supported(five) == 0); // builtin.Int 实例不开放
    CHECK(biu_debug_member_supported(hi) == 0);   // builtin.Str 实例不开放
    CHECK(biu_debug_member_supported(callbackFn) == 0);
    CHECK(biu_debug_member_supported((biu_ptr)fixture.state->emptyTuple) == 0);
    CHECK(biu_debug_member_count(five) == 0);
    CHECK(biu_debug_member_count(nullptr) == 0);

    // 非法/越界索引安全返回占位，不置错
    CHECK(biu_debug_member_name((biu_ptr)instance, 4) == std::string());
    CHECK(std::string(biu_debug_member_type((biu_ptr)instance, 4)) == "?");
    CHECK(std::string(biu_debug_member_value((biu_ptr)instance, 4)) == "<invalid member>");
    CHECK(biu_debug_member_supported((biu_ptr)instance) == 1);

    // 原始值指针
    CHECK(biu_debug_var_value_ptr((biu_ptr)valueDesc) == (biu_ptr)instance);
    valueDesc->value[BIU_VAR_VALUE_FIELD] = nullptr;
    CHECK(biu_debug_var_value_ptr((biu_ptr)valueDesc) == nullptr);
    CHECK(biu_debug_var_value_ptr(nullptr) == nullptr);
    CHECK(biu_debug_var_value_ptr((biu_ptr)fixture.state->emptyTuple) == nullptr);

    CHECK(fixture.ctx.exception == marker);
    CHECK(fixture.gcHeapUsed() == usedBefore);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.MemberValuePtr", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr intType = biu_builtin_var(&fixture.ctx, "Int");
    REQUIRE(intType != nullptr);

    // Outer.inner 是另一个用户 class 实例；none 是显式 None 字段。
    std::vector<std::pair<const char *, biu_ptr>> innerMembers = {
        {"__init__", nullptr},
        {"x", intType},
        {"none", nullptr},
    };
    biu_object *innerClass = fixture.makeClass("Inner", innerMembers);
    std::vector<std::pair<const char *, biu_ptr>> outerMembers = {
        {"__init__", nullptr},
        {"inner", (biu_ptr)innerClass},
        {"none", nullptr},
        {"count", intType},
    };
    biu_object *outerClass = fixture.makeClass("Outer", outerMembers);
    biu_object *innerInstance = fixture.instantiate(innerClass);
    biu_object *outerInstance = fixture.instantiate(outerClass);

    biu_ptr five = fixture.makeInt(5);
    biu_ptr seven = fixture.makeInt(7);
    auto setMember = [&](biu_object *instance, const char *name, biu_ptr value)
    {
        REQUIRE(biu_member_def(&fixture.ctx, (biu_ptr)instance,
                               (biu_ptr)fixture.makeBytes(name), value, false));
    };
    setMember(innerInstance, "x", five);
    setMember(innerInstance, "none", nullptr);
    setMember(outerInstance, "inner", (biu_ptr)innerInstance);
    setMember(outerInstance, "none", nullptr);
    setMember(outerInstance, "count", seven);
    // 值槽带 tag 时 value_ptr 仍返回归一化后的原始指针。
    object_set_field(outerInstance, 3, (biu_ptr)seven, FIELD_TAG_CONST);
    REQUIRE(fixture.ctx.exception == nullptr);

    const biu_ptr marker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = marker;
    const size_t usedBefore = fixture.gcHeapUsed();

    CHECK(biu_debug_member_count((biu_ptr)outerInstance) == 3);
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerInstance, 0) == (biu_ptr)innerInstance);
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerInstance, 1) == nullptr);
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerInstance, 2) == seven);
    CHECK(biu_debug_member_value_ptr((biu_ptr)innerInstance, 0) == five);
    CHECK(biu_debug_member_value_ptr((biu_ptr)innerInstance, 1) == nullptr);

    // 越界 / 非用户 class / 非法值
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerInstance, 3) == nullptr);
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerInstance, 999) == nullptr);
    CHECK(biu_debug_member_value_ptr((biu_ptr)outerClass, 0) == nullptr);
    CHECK(biu_debug_member_value_ptr((biu_ptr)fixture.builtinModule, 0) == nullptr);
    CHECK(biu_debug_member_value_ptr(five, 0) == nullptr);
    CHECK(biu_debug_member_value_ptr(nullptr, 0) == nullptr);

    CHECK(fixture.ctx.exception == marker);
    CHECK(fixture.gcHeapUsed() == usedBefore);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.VarDescFormatting", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr frame = biu_frame_enter(&fixture.ctx, 8);
    REQUIRE(frame != nullptr);

    const char *largeDigits = "1234567890123456789012345678901234567890";
    biu_ptr largeInt = biu_int_from_decimal(&fixture.ctx, largeDigits,
                                             std::strlen(largeDigits));
    REQUIRE(largeInt != nullptr);
    const char *smallDigits = "42";
    biu_ptr smallInt = biu_int_from_decimal(&fixture.ctx, smallDigits,
                                            std::strlen(smallDigits));
    REQUIRE(smallInt != nullptr);

    const char textBytes[] = "a\"b\\c\n\t\xE4\xBD\xA0\xE5\xA5\xBD";
    // C++ 字面量分段避免 \x 吃掉后续十六进制字符；上面已用 UTF-8 字节。
    biu_ptr text = biu_str_from_utf8(&fixture.ctx, textBytes,
                                     std::strlen(textBytes));
    REQUIRE(text != nullptr);

    biu_ptr anyType = biu_builtin_var(&fixture.ctx, "Any");
    biu_ptr intType = biu_builtin_var(&fixture.ctx, "Int");
    biu_ptr strType = biu_builtin_var(&fixture.ctx, "Str");
    REQUIRE(anyType != nullptr);
    REQUIRE(intType != nullptr);
    REQUIRE(strType != nullptr);

    auto define = [&](size_t slot, const char *name, biu_ptr type, biu_ptr value, bool isConst)
    {
        REQUIRE(biu_var_def(&fixture.ctx, frame, slot, (biu_ptr)fixture.makeBytes(name),
                            type, value, isConst));
        return (biu_ptr)fixture.varAt(frame, slot);
    };

    // 大整数、字符串、None、const 标签（值槽带 FIELD_TAG_CONST）
    biu_ptr largeDesc = define(0, "large", intType, largeInt, false);
    biu_ptr textDesc = define(1, "text", strType, text, false);
    biu_ptr noneDesc = define(2, "nothing", anyType, nullptr, false);
    biu_ptr constDesc = define(3, "constant", intType, smallInt, true);
    // 值槽为 BIU_PTR_UNFILLED 时仍归一为 None
    biu_ptr sentinelDesc = define(4, "sentinel", anyType, nullptr, false);
    ((biu_tuple *)sentinelDesc)->value[BIU_VAR_VALUE_FIELD] = (biu_ptr)BIU_PTR_UNFILLED;
    // 未专门支持的 GC 值：bytes
    biu_ptr bytesValue = (biu_ptr)fixture.makeBytes("payload");
    biu_ptr fallbackDesc = define(5, "blob", anyType, bytesValue, false);

    const biu_ptr exceptionMarker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = exceptionMarker;
    const size_t usedBefore = fixture.gcHeapUsed();

    CHECK(std::string(biu_debug_var_name(largeDesc)) == "large");
    CHECK(std::string(biu_debug_var_type(largeDesc)) == "builtin.Int");
    CHECK(std::string(biu_debug_var_value(largeDesc)) == largeDigits);
    CHECK(std::string(biu_debug_var_type(textDesc)) == "builtin.Str");
    CHECK(std::string(biu_debug_var_value(textDesc)) ==
          "\"a\\\"b\\\\c\\n\\t\xE4\xBD\xA0\xE5\xA5\xBD\"");
    CHECK(std::string(biu_debug_var_value(noneDesc)) == "None");
    CHECK(std::string(biu_debug_var_value(constDesc)) == "42");
    CHECK(std::string(biu_debug_var_value(sentinelDesc)) == "None");
    CHECK(std::string(biu_debug_var_type(fallbackDesc)) == "builtin.Any");
    const std::string fallback = biu_debug_var_value(fallbackDesc);
    CHECK(fallback.find("<bytes @ 0x") == 0);
    CHECK(fallback.back() == '>');

    CHECK(fixture.ctx.exception == exceptionMarker);
    CHECK(fixture.gcHeapUsed() == usedBefore);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.ValueTreeContainersAndStrings", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr intType = biu_builtin_var(&fixture.ctx, "Int");
    biu_ptr strType = biu_builtin_var(&fixture.ctx, "Str");
    REQUIRE(intType != nullptr);
    REQUIRE(strType != nullptr);

    biu_ptr one = fixture.makeInt(1);
    biu_ptr two = fixture.makeInt(2);
    biu_ptr three = fixture.makeInt(3);

    biu_ptr list = biu_list_new(&fixture.ctx, intType);
    REQUIRE(list != nullptr);
    pinGCItem(fixture.state, list);
    biu_list_push(&fixture.ctx, list, one);
    biu_list_push(&fixture.ctx, list, two);
    biu_list_push(&fixture.ctx, list, three);
    REQUIRE(fixture.ctx.exception == nullptr);

    CHECK(biu_debug_value_has_children(list) == 1);
    CHECK(biu_debug_value_child_count(list) == 3);
    CHECK(std::string(biu_debug_value_child_name(list, 0)) == "[0]");
    CHECK(std::string(biu_debug_value_child_name(list, 2)) == "[2]");
    CHECK(std::string(biu_debug_value_child_type(list, 0)) == "builtin.Int");
    CHECK(std::string(biu_debug_value_child_value(list, 0)) == "1");
    CHECK(std::string(biu_debug_value_child_value(list, 2)) == "3");
    CHECK(biu_debug_value_child_value_ptr(list, 0) == one);
    CHECK(biu_debug_value_child_value_ptr(list, 2) == three);
    CHECK(std::string(biu_debug_value_child_name(list, 3)).empty());
    CHECK(std::string(biu_debug_value_child_type(list, 3)) == "?");
    CHECK(std::string(biu_debug_value_child_value(list, 3)) == "<invalid child>");
    CHECK(biu_debug_value_child_value_ptr(list, 3) == nullptr);

    // 嵌套 List：元素类型自身保留泛型实参，子值可继续展开。
    biu_ptr inner = biu_list_new(&fixture.ctx, intType);
    REQUIRE(inner != nullptr);
    pinGCItem(fixture.state, inner);
    biu_list_push(&fixture.ctx, inner, fixture.makeInt(10));
    biu_list_push(&fixture.ctx, inner, fixture.makeInt(20));
    REQUIRE(fixture.ctx.exception == nullptr);
    biu_ptr innerType = ((biu_object *)inner)->type;
    biu_ptr outer = biu_list_new(&fixture.ctx, innerType);
    REQUIRE(outer != nullptr);
    pinGCItem(fixture.state, outer);
    biu_list_push(&fixture.ctx, outer, inner);
    REQUIRE(fixture.ctx.exception == nullptr);
    CHECK(biu_debug_value_child_count(outer) == 1);
    CHECK(std::string(biu_debug_value_child_type(outer, 0)) ==
          "builtin.List<builtin.Int>");
    CHECK(biu_debug_value_child_value_ptr(outer, 0) == inner);
    CHECK(biu_debug_value_has_children(biu_debug_value_child_value_ptr(outer, 0)) == 1);
    CHECK(std::string(biu_debug_value_child_value(
              biu_debug_value_child_value_ptr(outer, 0), 1)) == "20");

    // Dict 按插入顺序暴露 key/value 条目。
    biu_ptr dict = biu_dict_new(&fixture.ctx, intType, strType);
    REQUIRE(dict != nullptr);
    pinGCItem(fixture.state, dict);
    biu_ptr dictKeyTwo = fixture.makeInt(2);
    biu_ptr dictKeyOne = fixture.makeInt(1);
    biu_ptr dictKeyThree = fixture.makeInt(3);
    biu_ptr dictValueTwo = fixture.makeStr("two");
    biu_ptr dictValueOne = fixture.makeStr("one");
    biu_ptr dictValueThree = fixture.makeStr("three");
    biu_dict_insert(&fixture.ctx, dict, dictKeyTwo, dictValueTwo);
    biu_dict_insert(&fixture.ctx, dict, dictKeyOne, dictValueOne);
    biu_dict_insert(&fixture.ctx, dict, dictKeyThree, dictValueThree);
    REQUIRE(fixture.ctx.exception == nullptr);
    CHECK(biu_debug_value_has_children(dict) == 1);
    CHECK(biu_debug_value_child_count(dict) == 6);
    CHECK(std::string(biu_debug_value_child_name(dict, 0)) == "[0].key");
    CHECK(std::string(biu_debug_value_child_name(dict, 1)) == "[0].value");
    CHECK(std::string(biu_debug_value_child_name(dict, 4)) == "[2].key");
    CHECK(std::string(biu_debug_value_child_name(dict, 5)) == "[2].value");
    CHECK(std::string(biu_debug_value_child_value(dict, 0)) == "2");
    CHECK(std::string(biu_debug_value_child_value(dict, 1)) == "\"two\"");
    CHECK(std::string(biu_debug_value_child_value(dict, 2)) == "1");
    CHECK(std::string(biu_debug_value_child_value(dict, 3)) == "\"one\"");
    CHECK(std::string(biu_debug_value_child_value(dict, 4)) == "3");
    CHECK(std::string(biu_debug_value_child_value(dict, 5)) == "\"three\"");
    CHECK(std::string(biu_debug_value_child_type(dict, 0)) == "builtin.Int");
    CHECK(std::string(biu_debug_value_child_type(dict, 1)) == "builtin.Str");
    CHECK(biu_debug_value_child_value_ptr(dict, 0) == dictKeyTwo);
    CHECK(biu_debug_value_child_value_ptr(dict, 1) == dictValueTwo);
    CHECK(std::string(biu_debug_value_child_name(dict, 6)).empty());
    CHECK(biu_debug_value_child_value_ptr(dict, 6) == nullptr);

    // Set 按插入顺序返回元素。
    biu_ptr set = biu_set_new(&fixture.ctx, intType);
    REQUIRE(set != nullptr);
    pinGCItem(fixture.state, set);
    biu_ptr setNine = fixture.makeInt(9);
    biu_ptr setFour = fixture.makeInt(4);
    biu_ptr setSeven = fixture.makeInt(7);
    biu_set_insert(&fixture.ctx, set, setNine);
    biu_set_insert(&fixture.ctx, set, setFour);
    biu_set_insert(&fixture.ctx, set, setSeven);
    REQUIRE(fixture.ctx.exception == nullptr);
    CHECK(biu_debug_value_has_children(set) == 1);
    CHECK(biu_debug_value_child_count(set) == 3);
    CHECK(std::string(biu_debug_value_child_name(set, 1)) == "[1]");
    CHECK(std::string(biu_debug_value_child_value(set, 0)) == "9");
    CHECK(std::string(biu_debug_value_child_value(set, 1)) == "4");
    CHECK(std::string(biu_debug_value_child_value(set, 2)) == "7");
    CHECK(biu_debug_value_child_value_ptr(set, 1) == setFour);

    // Str 按 Unicode scalar 暴露字符；空串和畸形载荷安全降级。
    biu_ptr str = fixture.makeStr("A\xC3\xA9\xF0\x9F\x98\x80");
    CHECK(biu_debug_value_has_children(str) == 1);
    CHECK(biu_debug_value_child_count(str) == 3);
    CHECK(std::string(biu_debug_value_child_name(str, 1)) == "[1]");
    CHECK(std::string(biu_debug_value_child_type(str, 1)) == "builtin.Str");
    CHECK(std::string(biu_debug_value_child_value(str, 0)) == "\"A\"");
    CHECK(std::string(biu_debug_value_child_value(str, 1)) == "\"\xC3\xA9\"");
    CHECK(std::string(biu_debug_value_child_value(str, 2)) ==
          "\"\xF0\x9F\x98\x80\"");
    CHECK(biu_debug_value_child_value_ptr(str, 0) == nullptr);
    CHECK(std::string(biu_debug_value_child_name(str, 3)).empty());
    CHECK(std::string(biu_debug_value_child_type(str, 3)) == "?");
    CHECK(std::string(biu_debug_value_child_value(str, 3)) == "<invalid child>");

    biu_ptr emptyStr = fixture.makeStr("");
    CHECK(biu_debug_value_has_children(emptyStr) == 0);
    CHECK(biu_debug_value_child_count(emptyStr) == 0);
    CHECK(std::string(biu_debug_value_child_name(emptyStr, 0)).empty());
    CHECK(biu_debug_value_child_value_ptr(emptyStr, 0) == nullptr);

    biu_ptr invalidStr = fixture.makeStr("");
    biu_bytes *invalidPayload = createGCBytes(fixture.state, true, 1);
    REQUIRE(invalidPayload != nullptr);
    invalidPayload->value[0] = 0xFF;
    object_set_field((biu_object *)invalidStr, BIU_STR_IMPL_SLOT,
                     (biu_ptr)invalidPayload, FIELD_TAG_COMMON);
    CHECK(biu_debug_value_has_children(invalidStr) == 1);
    CHECK(biu_debug_value_child_count(invalidStr) == 0);
    CHECK(std::string(biu_debug_value_child_name(invalidStr, 0)).empty());
    CHECK(std::string(biu_debug_value_child_type(invalidStr, 0)) == "?");
    CHECK(std::string(biu_debug_value_child_value(invalidStr, 0)) ==
          "<invalid child>");

    // 空容器没有子值。
    biu_ptr emptyList = biu_list_new(&fixture.ctx, intType);
    biu_ptr emptyDict = biu_dict_new(&fixture.ctx, intType, strType);
    biu_ptr emptySet = biu_set_new(&fixture.ctx, intType);
    REQUIRE(emptyList != nullptr);
    REQUIRE(emptyDict != nullptr);
    REQUIRE(emptySet != nullptr);
    pinGCItem(fixture.state, emptyList);
    pinGCItem(fixture.state, emptyDict);
    pinGCItem(fixture.state, emptySet);
    CHECK(biu_debug_value_has_children(emptyList) == 0);
    CHECK(biu_debug_value_has_children(emptyDict) == 0);
    CHECK(biu_debug_value_has_children(emptySet) == 0);
    CHECK(biu_debug_value_child_count(emptyList) == 0);
    CHECK(biu_debug_value_child_count(emptyDict) == 0);
    CHECK(biu_debug_value_child_count(emptySet) == 0);

    // 畸形 List：$size 不是整数时安全降级，不置错。
    biu_ptr malformedList = biu_list_new(&fixture.ctx, intType);
    REQUIRE(malformedList != nullptr);
    pinGCItem(fixture.state, malformedList);
    object_set_field((biu_object *)malformedList, BIU_LIST_SIZE_SLOT,
                     (biu_ptr)fixture.makeStr("not-an-int"), FIELD_TAG_COMMON);
    CHECK(biu_debug_value_has_children(malformedList) == 0);
    CHECK(biu_debug_value_child_count(malformedList) == 0);
    CHECK(std::string(biu_debug_value_child_name(malformedList, 0)).empty());
    CHECK(std::string(biu_debug_value_child_type(malformedList, 0)) == "?");
    CHECK(std::string(biu_debug_value_child_value(malformedList, 0)) ==
          "<invalid child>");
    CHECK(fixture.ctx.exception == nullptr);

    // 迭代器暴露容器/位置；读取不推进状态。
    biu_ptr listIter = biu_list_iter(&fixture.ctx, list);
    biu_ptr dictIter = biu_dict_iter(&fixture.ctx, dict);
    biu_ptr setIter = biu_set_iter(&fixture.ctx, set);
    biu_ptr strIter = biu_str_iter(&fixture.ctx, str);
    REQUIRE(listIter != nullptr);
    REQUIRE(dictIter != nullptr);
    REQUIRE(setIter != nullptr);
    REQUIRE(strIter != nullptr);
    pinGCItem(fixture.state, listIter);
    pinGCItem(fixture.state, dictIter);
    pinGCItem(fixture.state, setIter);
    pinGCItem(fixture.state, strIter);
    REQUIRE(fixture.ctx.exception == nullptr);
    auto checkIterator = [&](biu_ptr iterator, biu_ptr container,
                             const char *containerType)
    {
        CHECK(biu_debug_value_has_children(iterator) == 1);
        CHECK(biu_debug_value_child_count(iterator) == 2);
        CHECK(std::string(biu_debug_value_child_name(iterator, 0)) == "container");
        CHECK(std::string(biu_debug_value_child_name(iterator, 1)) == "position");
        CHECK(std::string(biu_debug_value_child_type(iterator, 0)) == containerType);
        CHECK(biu_debug_value_child_value_ptr(iterator, 0) == container);
        CHECK(std::string(biu_debug_value_child_type(iterator, 1)) == "builtin.Int");
        CHECK(std::string(biu_debug_value_child_value(iterator, 1)) == "0");
        // 反复读取后位置仍为 0，迭代器未被推进。
        CHECK(std::string(biu_debug_value_child_value(iterator, 1)) == "0");
    };
    checkIterator(listIter, list, "builtin.List<builtin.Int>");
    checkIterator(dictIter, dict, "builtin.Dict<builtin.Int, builtin.Str>");
    checkIterator(setIter, set, "builtin.Set<builtin.Int>");
    checkIterator(strIter, str, "builtin.Str");

    // 标量和 None 没有通用子值。
    CHECK(biu_debug_value_has_children(nullptr) == 0);
    CHECK(biu_debug_value_has_children(one) == 0);
    CHECK(biu_debug_value_child_count(one) == 0);

    // 查询保持 ctx->exception 且不分配 GC 对象。
    const biu_ptr exceptionMarker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = exceptionMarker;
    const size_t usedBefore = fixture.gcHeapUsed();
    (void)biu_debug_value_has_children(list);
    (void)biu_debug_value_child_count(dict);
    (void)biu_debug_value_child_name(outer, 0);
    (void)biu_debug_value_child_type(outer, 0);
    (void)biu_debug_value_child_value(outer, 0);
    (void)biu_debug_value_child_value_ptr(outer, 0);
    (void)biu_debug_value_child_name(list, 999);
    (void)biu_debug_value_child_type(malformedList, 0);
    (void)biu_debug_value_child_value(invalidStr, 0);
    (void)biu_debug_value_child_count(malformedList);
    CHECK(fixture.ctx.exception == exceptionMarker);
    CHECK(fixture.gcHeapUsed() == usedBefore);
    fixture.ctx.exception = nullptr;
}

TEST_CASE("DebugInspection.ValueTreeFunctionsTypes", "[debug-inspection]")
{
    DebugInspectionFixture fixture;
    biu_ptr anyType = biu_builtin_var(&fixture.ctx, "Any");
    biu_ptr intType = biu_builtin_var(&fixture.ctx, "Int");
    biu_ptr strType = biu_builtin_var(&fixture.ctx, "Str");
    biu_ptr listClass = biu_builtin_var(&fixture.ctx, "List");
    biu_ptr typeSpecMeta = biu_builtin_var(&fixture.ctx, "TypeSpec");
    REQUIRE(anyType != nullptr);
    REQUIRE(intType != nullptr);
    REQUIRE(strType != nullptr);
    REQUIRE(listClass != nullptr);
    REQUIRE(typeSpecMeta != nullptr);

    auto typeVar = [&](biu_ptr type) -> biu_ptr
    {
        biu_tuple *var = biu_var_create(fixture.state, true);
        REQUIRE(var != nullptr);
        var->value[BIU_VAR_TYPE_FIELD] = type;
        return (biu_ptr)var;
    };
    auto makeManualSpec = [&](biu_ptr raw,
                              const std::vector<std::vector<biu_ptr>> &layersArgs) -> biu_object *
    {
        biu_tuple *layers = createGCTuple(fixture.state, true, layersArgs.size());
        REQUIRE(layers != nullptr);
        for (size_t i = 0; i < layersArgs.size(); ++i)
        {
            biu_tuple *layer = createGCTuple(fixture.state, true, layersArgs[i].size());
            REQUIRE(layer != nullptr);
            for (size_t j = 0; j < layersArgs[i].size(); ++j)
                layer->value[j] = layersArgs[i][j];
            layers->value[i] = (biu_ptr)layer;
        }
        biu_object *spec = createGCObject(fixture.state, true, typeSpecMeta, nullptr, 2);
        REQUIRE(spec != nullptr);
        spec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
        object_set_field(spec, BIU_TYPE_SPEC_RAW_FIELD, raw, FIELD_TAG_COMMON);
        object_set_field(spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)layers, FIELD_TAG_COMMON);
        return spec;
    };

    // 泛型类型显示与 type_spec 子值：List{Int}、Dict{Str, Int}、List{Dict{Str, Int}}。
    biu_ptr listInstance = biu_list_new(&fixture.ctx, intType);
    REQUIRE(listInstance != nullptr);
    pinGCItem(fixture.state, listInstance);
    biu_ptr listSpec = ((biu_object *)listInstance)->type;
    REQUIRE(listSpec != nullptr);
    REQUIRE(((biu_object *)listSpec)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE);
    CHECK(biu_debug_value_has_children(listSpec) == 1);
    CHECK(biu_debug_value_child_count(listSpec) == 2);
    CHECK(std::string(biu_debug_value_child_name(listSpec, 0)) == "raw");
    CHECK(std::string(biu_debug_value_child_type(listSpec, 0)) == "type");
    CHECK(std::string(biu_debug_value_child_value(listSpec, 0)) == "builtin.List");
    CHECK(biu_debug_value_child_value_ptr(listSpec, 0) == nullptr);
    CHECK(std::string(biu_debug_value_child_name(listSpec, 1)) == "typeArg[0][0]");
    CHECK(std::string(biu_debug_value_child_type(listSpec, 1)) == "type");
    CHECK(std::string(biu_debug_value_child_value(listSpec, 1)) == "builtin.Int");
    CHECK(biu_debug_value_child_value_ptr(listSpec, 1) == nullptr);
    CHECK(std::string(biu_debug_value_child_name(listSpec, 2)).empty());
    CHECK(std::string(biu_debug_value_child_value(listSpec, 2)) == "<invalid child>");

    biu_ptr dictInstance = biu_dict_new(&fixture.ctx, strType, intType);
    REQUIRE(dictInstance != nullptr);
    pinGCItem(fixture.state, dictInstance);
    biu_ptr dictSpec = ((biu_object *)dictInstance)->type;
    CHECK(biu_debug_value_child_count(dictSpec) == 3);
    CHECK(std::string(biu_debug_value_child_name(dictSpec, 0)) == "raw");
    CHECK(std::string(biu_debug_value_child_name(dictSpec, 1)) == "typeArg[0][0]");
    CHECK(std::string(biu_debug_value_child_name(dictSpec, 2)) == "typeArg[0][1]");
    CHECK(std::string(biu_debug_value_child_value(dictSpec, 0)) == "builtin.Dict");
    CHECK(std::string(biu_debug_value_child_value(dictSpec, 1)) == "builtin.Str");
    CHECK(std::string(biu_debug_value_child_value(dictSpec, 2)) == "builtin.Int");

    biu_ptr nestedList = biu_list_new(&fixture.ctx, dictSpec);
    REQUIRE(nestedList != nullptr);
    pinGCItem(fixture.state, nestedList);
    biu_ptr nestedSpec = ((biu_object *)nestedList)->type;
    biu_ptr nestedTypeVar = typeVar(nestedSpec);
    CHECK(std::string(biu_debug_var_type(nestedTypeVar)) ==
          "builtin.List<builtin.Dict<builtin.Str, builtin.Int>>");
    CHECK(biu_debug_value_child_count(nestedSpec) == 2);
    CHECK(std::string(biu_debug_value_child_value(nestedSpec, 1)) ==
          "builtin.Dict<builtin.Str, builtin.Int>");

    // 多层类型特化按 raw<layer0><layer1>... 展示。
    biu_object *multiSpec = makeManualSpec(listClass, {{intType}, {strType}});
    biu_ptr multiTypeVar = typeVar((biu_ptr)multiSpec);
    CHECK(std::string(biu_debug_var_type(multiTypeVar)) ==
          "builtin.List<builtin.Int><builtin.Str>");
    CHECK(biu_debug_value_child_count((biu_ptr)multiSpec) == 3);
    CHECK(std::string(biu_debug_value_child_name((biu_ptr)multiSpec, 2)) ==
          "typeArg[1][0]");
    CHECK(std::string(biu_debug_value_child_value((biu_ptr)multiSpec, 2)) ==
          "builtin.Str");

    // class 对象只暴露 mixin 结构（不把成员索引表当作值子值）。
    biu_object *baseClass = fixture.makeClass("Base", {
        {"__init__", nullptr},
        {"baseField", intType},
    });
    biu_tuple *mixins = createGCTuple(fixture.state, true, 1);
    REQUIRE(mixins != nullptr);
    mixins->value[0] = (biu_ptr)baseClass;
    biu_object *derivedClass = fixture.makeClass("Derived", {
        {"__init__", nullptr},
        {"own", intType},
    }, (biu_ptr)mixins);
    CHECK(biu_debug_value_has_children((biu_ptr)baseClass) == 0);
    CHECK(biu_debug_value_child_count((biu_ptr)baseClass) == 0);
    CHECK(biu_debug_value_has_children((biu_ptr)derivedClass) == 1);
    CHECK(biu_debug_value_child_count((biu_ptr)derivedClass) == 1);
    CHECK(std::string(biu_debug_value_child_name((biu_ptr)derivedClass, 0)) ==
          "mixin[0]");
    CHECK(std::string(biu_debug_value_child_type((biu_ptr)derivedClass, 0)) ==
          "type");
    CHECK(std::string(biu_debug_value_child_value((biu_ptr)derivedClass, 0)) ==
          "Base");
    CHECK(biu_debug_value_child_value_ptr((biu_ptr)derivedClass, 0) == nullptr);

    // closure 暴露捕获绑定与父 closure，父链可继续展开。
    biu_ptr parentClosure = fixture.makeClosureWithBinding(
        nullptr, "outer", intType, fixture.makeInt(7));
    biu_ptr closure = fixture.makeClosureWithBinding(
        parentClosure, "captured", intType, fixture.makeInt(42));
    CHECK(biu_debug_value_has_children(closure) == 1);
    CHECK(biu_debug_value_child_count(closure) == 2);
    CHECK(std::string(biu_debug_value_child_name(closure, 0)) == "captured");
    CHECK(std::string(biu_debug_value_child_type(closure, 0)) == "builtin.Int");
    CHECK(std::string(biu_debug_value_child_value(closure, 0)) == "42");
    CHECK(biu_debug_value_child_value_ptr(closure, 0) != nullptr);
    CHECK(std::string(biu_debug_value_child_name(closure, 1)) == "<parent>");
    CHECK(std::string(biu_debug_value_child_type(closure, 1)) == "closure");
    CHECK(std::string(biu_debug_value_child_value(closure, 1)).rfind("<closure @ ", 0) == 0);
    CHECK(biu_debug_value_child_value_ptr(closure, 1) == parentClosure);
    CHECK(biu_debug_value_child_count(parentClosure) == 1);
    CHECK(std::string(biu_debug_value_child_name(parentClosure, 0)) == "outer");
    CHECK(std::string(biu_debug_value_child_value(parentClosure, 0)) == "7");

    // 函数对象暴露 closure/self；self 上的用户 class 字段可继续展开。
    biu_ptr fn = fixture.makeFunctionWithClosure("with_closure", closure);
    CHECK(biu_debug_value_has_children(fn) == 1);
    CHECK(biu_debug_value_child_count(fn) == 1);
    CHECK(std::string(biu_debug_value_child_name(fn, 0)) == "closure");
    CHECK(std::string(biu_debug_value_child_type(fn, 0)) == "closure");
    CHECK(std::string(biu_debug_value_child_value(fn, 0)).rfind("<closure @ ", 0) == 0);
    CHECK(biu_debug_value_child_value_ptr(fn, 0) == closure);

    biu_object *boundInstance = fixture.instantiate(derivedClass);
    REQUIRE(biu_member_def(&fixture.ctx, (biu_ptr)boundInstance,
                           (biu_ptr)fixture.makeBytes("own"),
                           fixture.makeInt(99), false));
    REQUIRE(fixture.ctx.exception == nullptr);
    biu_func_obj_bind_self(&fixture.ctx, fn, (biu_ptr)boundInstance);
    REQUIRE(fixture.ctx.exception == nullptr);
    CHECK(biu_debug_value_child_count(fn) == 2);
    CHECK(std::string(biu_debug_value_child_name(fn, 0)) == "closure");
    CHECK(std::string(biu_debug_value_child_name(fn, 1)) == "self");
    CHECK(std::string(biu_debug_value_child_type(fn, 1)) == "Derived");
    CHECK(biu_debug_value_child_value_ptr(fn, 1) == (biu_ptr)boundInstance);
    CHECK(biu_debug_value_has_children((biu_ptr)boundInstance) == 1);

    // 函数类型特化：保留 closure/self 值子值，类型显示包含实参。
    biu_tuple *specDesc = createGCTuple(fixture.state, true, BIU_PARAM_STRIDE);
    REQUIRE(specDesc != nullptr);
    specDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)fixture.makeBytes("T");
    specDesc->value[BIU_PARAM_TYPE_OFF] = anyType;
    biu_object *fnDesc = (biu_object *)((biu_object *)fn)->type;
    REQUIRE(fnDesc != nullptr);
    object_set_field(fnDesc, BIU_FUNC_SPEC_DESC_FIELD, (biu_ptr)specDesc, FIELD_TAG_COMMON);
    biu_tuple *specArgs = createGCTuple(fixture.state, true, 1);
    REQUIRE(specArgs != nullptr);
    specArgs->value[0] = intType;
    biu_ptr specializedFn = biu_type_spec(&fixture.ctx, fn, (biu_ptr)specArgs);
    REQUIRE(specializedFn != nullptr);
    REQUIRE(fixture.ctx.exception == nullptr);
    pinGCItem(fixture.state, specializedFn);
    CHECK(((biu_object *)specializedFn)->type != (biu_ptr)fnDesc);
    CHECK(biu_debug_value_child_count(specializedFn) == 2);
    CHECK(std::string(biu_debug_value_child_name(specializedFn, 0)) == "closure");
    CHECK(std::string(biu_debug_value_child_name(specializedFn, 1)) == "self");
    CHECK(biu_debug_value_child_value_ptr(specializedFn, 0) == closure);
    CHECK(biu_debug_value_child_value_ptr(specializedFn, 1) == (biu_ptr)boundInstance);
    biu_ptr specializedTypeVar = typeVar(((biu_object *)specializedFn)->type);
    CHECK(std::string(biu_debug_var_type(specializedTypeVar)) ==
          "with_closure<builtin.Int>");

    // 循环类型：类型文本有界回退，不无限递归。
    biu_object *cycleSpec = createGCObject(fixture.state, true, typeSpecMeta, nullptr, 2);
    REQUIRE(cycleSpec != nullptr);
    cycleSpec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    object_set_field(cycleSpec, BIU_TYPE_SPEC_RAW_FIELD, listClass, FIELD_TAG_COMMON);
    biu_tuple *cycleLayer = createGCTuple(fixture.state, true, 1);
    biu_tuple *cycleLayers = createGCTuple(fixture.state, true, 1);
    REQUIRE(cycleLayer != nullptr);
    REQUIRE(cycleLayers != nullptr);
    cycleLayer->value[0] = (biu_ptr)cycleSpec;
    cycleLayers->value[0] = (biu_ptr)cycleLayer;
    object_set_field(cycleSpec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)cycleLayers,
                     FIELD_TAG_COMMON);
    biu_ptr cycleTypeVar = typeVar((biu_ptr)cycleSpec);
    CHECK(std::string(biu_debug_var_type(cycleTypeVar)) == "builtin.List<...>");
    CHECK(biu_debug_value_child_count((biu_ptr)cycleSpec) == 2);
    CHECK(biu_debug_value_child_value((biu_ptr)cycleSpec, 1) ==
          std::string("builtin.List<...>"));

    // 过深类型：达到深度上限后安全截断。
    biu_ptr depthType = (biu_ptr)intType;
    for (size_t i = 0; i < 20; ++i)
        depthType = (biu_ptr)makeManualSpec(listClass, {{depthType}});
    biu_ptr depthTypeVar = typeVar(depthType);
    const std::string depthText = biu_debug_var_type(depthTypeVar);
    CHECK(depthText.find("...") != std::string::npos);
    CHECK(depthText.size() < 600);

    // 畸形 type_spec：args 非元组时不崩溃；缺失 raw 槽时安全回退为 TypeSpec。
    biu_object *badArgsSpec = createGCObject(fixture.state, true, typeSpecMeta, nullptr, 2);
    REQUIRE(badArgsSpec != nullptr);
    badArgsSpec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    object_set_field(badArgsSpec, BIU_TYPE_SPEC_RAW_FIELD, listClass, FIELD_TAG_COMMON);
    object_set_field(badArgsSpec, BIU_TYPE_SPEC_ARGS_FIELD,
                     (biu_ptr)fixture.makeStr("not-layers"), FIELD_TAG_COMMON);
    biu_ptr badArgsTypeVar = typeVar((biu_ptr)badArgsSpec);
    CHECK(biu_debug_value_has_children((biu_ptr)badArgsSpec) == 1);
    CHECK(biu_debug_value_child_count((biu_ptr)badArgsSpec) == 1);
    CHECK(std::string(biu_debug_value_child_name((biu_ptr)badArgsSpec, 0)) == "raw");
    CHECK(std::string(biu_debug_var_type(badArgsTypeVar)) == "builtin.List");
    CHECK(std::string(biu_debug_value_child_name((biu_ptr)badArgsSpec, 1)).empty());

    biu_object *shortSpec = createGCObject(fixture.state, true, typeSpecMeta, nullptr, 1);
    REQUIRE(shortSpec != nullptr);
    shortSpec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    biu_ptr shortTypeVar = typeVar((biu_ptr)shortSpec);
    CHECK(biu_debug_value_has_children((biu_ptr)shortSpec) == 0);
    CHECK(biu_debug_value_child_count((biu_ptr)shortSpec) == 0);
    CHECK(std::string(biu_debug_var_type(shortTypeVar)) == "TypeSpec");

    // 查询保持 ctx->exception 且不分配 GC 对象（含循环/过深类型与函数/类/closure）。
    const biu_ptr exceptionMarker = (biu_ptr)fixture.state->emptyTuple;
    fixture.ctx.exception = exceptionMarker;
    const size_t usedBefore = fixture.gcHeapUsed();
    (void)biu_debug_value_has_children(listSpec);
    (void)biu_debug_value_has_children(fn);
    (void)biu_debug_value_has_children(closure);
    (void)biu_debug_value_has_children((biu_ptr)derivedClass);
    (void)biu_debug_value_child_count(dictSpec);
    (void)biu_debug_value_child_count(fn);
    (void)biu_debug_value_child_name(closure, 1);
    (void)biu_debug_value_child_type(fn, 1);
    (void)biu_debug_value_child_value(closure, 0);
    (void)biu_debug_value_child_value_ptr(fn, 1);
    (void)biu_debug_value_child_name(dictSpec, 999);
    (void)biu_debug_value_child_type((biu_ptr)cycleSpec, 0);
    (void)biu_debug_value_child_value((biu_ptr)cycleSpec, 1);
    (void)biu_debug_var_type(nestedTypeVar);
    (void)biu_debug_var_type(specializedTypeVar);
    (void)biu_debug_var_type(cycleTypeVar);
    (void)biu_debug_var_type(depthTypeVar);
    (void)biu_debug_var_type(shortTypeVar);
    CHECK(fixture.ctx.exception == exceptionMarker);
    CHECK(fixture.gcHeapUsed() == usedBefore);
    fixture.ctx.exception = nullptr;
}
