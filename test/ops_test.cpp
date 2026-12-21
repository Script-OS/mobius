// 单元测试：runtime 通用操作（src/biu_rt/ops.h + ops.c）
//
// 覆盖（oracle：ops.h 头注释契约 = 主文档，docs/type_sys.md §5.3/§9/§16.1、
// docs/runtime/call.md §3.1 moduleCache、layout.md §6 module 布局）：
//   - biu_get：module 子模块优先 / 模块变量（None = NULL 无错）/ 普通对象元表定位 /
//     class 对象双表（元表 + 自身 body[7]）/ biu_iface 穿透 / 非法目标与空名
//   - biu_get_fast：对象 body 槽直读、iface 经 vTable field_index 翻译、越界防御
//   - biu_set：实例成员覆盖 + 类型约束 accept/reject + CONST/REF 拒绝 + 成员缺失；
//     module 变量覆盖（含置 NULL）/ 不可新增 / 子模块只读；内部类型对象只读；
//     iface 穿透写（校验按 impl 表）
//   - biu_set_fast：直写 + 越界/CONST/REF/约束拒绝；module / 内部类型 / hash map 拒绝；
//     iface 翻译写
//   - biu_import：根模块（builtin canonical 锚点优先；锚点为空时首次 init）/ 目录型逐级链
//     a.b.c / 缓存命中恒等 + init 不重跑 / 非法名与降级（moduleCache 缺失 → 每次新建 pin=true）
//   - biu_compare（ops.h §6）：六符 × 三符号真值表（True/False 符号量恒等 + 种类判定）/
//     分派形态（2 个位置实参、left→right 顺序、self 槽不改写）/ 反射命中右表 /
//     op 与操作数校验 / Compare 返回非 builtin.Int 或载荷非法 / 无 __op_table 匹配
//     （含 builtin.Int 暂不可比的显式锁定）/ builtin 未注册 / 入口清 ctx->exception / GC 存活
//   - hash map（type == NULL、extendType == 9）经四函数不开放（0.2 条款）
//   - type_spec 对象本身作为目标：两条读路径（by-name / by-index fast）同走目标替换
//     ——raw 为 class → 视同原始 class 对象（get(spec,n) ≡ get(raw,n)、
//     get_fast(spec,i) ≡ get_fast(raw,i)，读 raw 存储，spec 无独立成员存储）；raw
//     非 class → error；写（set/set_fast）与 iface 穿透写维持只读；spec 自身内部槽
//     （0 = 分层实参、1 = raw）不经 ops fast 开放
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../src/biu_rt/ops.h"       // 被测六函数（经 call.h 引入 runtime_ctx / 布局宏）
#include "../src/biu_rt/bigint.h"    // biu_int_from_i64 / biu_int_impl（Compare 返回值）
#include "../src/biu_rt/hash_map.h"  // BIU_HASH_MAP_EXTEND_TYPE（map 识别断言）
#include "../src/biu_rt/module_cache.h" // builtin canonical 锚点与缓存索引校验

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
// （与 builtin_test.cpp 同机制）——Import.BuiltinRoot 用例经真实 init 装配 builtin。
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    // biu_bytes 与 C 字符串比较
    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_bytes *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    // 新建 biu_bytes（pin=true——夹具内对象全部 pin 保活，与 type_sys_test 惯例一致）
    static biu_bytes *makeBytes(GCState *state, const std::string &text)
    {
        biu_bytes *b = createGCBytes(state, true, text.size());
        if (!text.empty())
            memcpy(b->value, text.data(), text.size());
        return b;
    }

    // builtin 的 biu_import 计数包装：记录 init 被执行的次数（Import.BuiltinRoot 断言
    // 二次 import 恒等且 init 只跑一次）
    static int g_importBuiltinCalls = 0;
    static biu_ptr importBuiltinFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        ++g_importBuiltinCalls;
        return BIU_MODULE_INIT_FN(builtin)(ctx, callee, args);
    }

    // BIU_FN 桩：scope 预分配测试只需要一个函数对象持有 closure（从不调用）
    static biu_ptr scopeNoopFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        (void)args;
        return nullptr;
    }

    struct OpsTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *builtinMod = nullptr; // 装配后的 builtin module（loadBuiltin 后非 NULL）

        explicit OpsTestFixture(bool withBuiltin = true)
            : state(createGCState()),
              frame(biu_frame_create(state, true, 16)),
              ctx()
        {
            biu_runtime_ctx_init(&ctx, state); // 清零 + 分配 vtableCache/moduleCache
            ctx.callerFrame = frame;
            if (withBuiltin)
                loadBuiltin();
        }

        ~OpsTestFixture()
        {
            releaseGCState(state);
        }

        // 直接装配 builtin（builtin_test 模式：makeModuleShell + 直调 init；
        // 不入 moduleCache——biu_import 用例自行 import 走缓存路径）
        void loadBuiltin()
        {
            REQUIRE(builtinMod == nullptr);
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD,
                             (biu_ptr)makeBytes(state, "builtin"), FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }

        // 在 closure 变量环境中按名查找 var_desc（找不到返回 nullptr）。
        // closure 布局：value[0] = 父 closure（不是 var_desc），变量从 BIU_CLOSURE_VAR_BASE 起。
        biu_tuple *findVar(biu_object *mod, const char *name)
        {
            biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr == nullptr || varsPtr->type != GC_TYPE_TUPLE)
                return nullptr;
            biu_tuple *vars = (biu_tuple *)varsPtr;
            for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i)
            {
                biu_ptr vdPtr = vars->value[i];
                if (vdPtr == nullptr || vdPtr->type != GC_TYPE_TUPLE)
                    continue;
                biu_tuple *vd = (biu_tuple *)vdPtr;
                if (vd->size == BIU_VAR_SIZE && bytesEqCStr(vd->value[BIU_VAR_NAME_FIELD], name))
                    return vd;
            }
            return nullptr;
        }

        // 按名取 closure 变量的值（变量须存在；None 的值为 NULL）
        biu_ptr closureVar(biu_object *mod, const char *name)
        {
            biu_tuple *vd = findVar(mod, name);
            REQUIRE(vd != nullptr);
            return vd->value[BIU_VAR_VALUE_FIELD];
        }

        // module 变量数（body[1] closure 的变量槽数，不含父槽）
        size_t moduleVarCount(biu_object *mod)
        {
            biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr == nullptr || varsPtr->type != GC_TYPE_TUPLE)
                return 0;
            biu_tuple *vars = (biu_tuple *)varsPtr;
            return vars->size > (size_t)BIU_CLOSURE_VAR_BASE ? vars->size - (size_t)BIU_CLOSURE_VAR_BASE : 0;
        }

        size_t gcHeapUsed() const
        {
            return state->heap->used.load();
        }

        // 合成 class 对象（type_sys_test makeClass 模式）：extendType = CLASS、
        // type → builtin.Class、body[3] = 实例成员索引表（名 + 约束）、
        // body[7] = 类成员索引表（名 + NULL 约束，值存 body[8+]）；空表不填（槽留零）
        biu_object *mkTestClass(const std::string &name,
                                const std::vector<std::pair<std::string, biu_ptr>> &members = {},
                                const std::vector<std::pair<std::string, biu_ptr>> &classMembers = {})
        {
            biu_object *c = createGCObject(state, true, (biu_ptr)closureVar(builtinMod, "Class"),
                                           nullptr, BIU_CLASS_MEMBERS_BASE + (uint32_t)classMembers.size());
            c->extendType = BIU_CLASS_EXTEND_TYPE;
            object_set_field(c, BIU_CLASS_NAME_FIELD, (biu_ptr)makeBytes(state, name), FIELD_TAG_COMMON);
            if (!members.empty())
            {
                biu_tuple *mi = createGCTuple(state, true, members.size() * BIU_MEMBER_INDEX_STRIDE);
                for (size_t i = 0; i < members.size(); ++i)
                {
                    mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                        (biu_ptr)makeBytes(state, members[i].first);
                    mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = members[i].second;
                }
                object_set_field(c, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)mi, FIELD_TAG_COMMON);
            }
            if (!classMembers.empty())
            {
                biu_tuple *cmi = createGCTuple(state, true, classMembers.size() * BIU_MEMBER_INDEX_STRIDE);
                for (size_t i = 0; i < classMembers.size(); ++i)
                {
                    cmi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                        (biu_ptr)makeBytes(state, classMembers[i].first);
                    cmi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = nullptr;
                }
                object_set_field(c, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)cmi, FIELD_TAG_COMMON);
                for (size_t j = 0; j < classMembers.size(); ++j)
                    object_set_field(c, BIU_CLASS_MEMBERS_BASE + j, classMembers[j].second, FIELD_TAG_COMMON);
            }
            return c;
        }

        // type_spec 对象（type_sys_test makeSpec 模式；type_sys.md §7.2）：type →
        // builtin.TypeSpec、extendType = BIU_TYPE_SPEC_EXTEND_TYPE、body[0] = 分层
        // 实参（biu_tuple of biu_tuple，最外层 → 最内层）、body[1] = 原始类型 raw。
        // 直接构造（不经 biu_type_spec 的实参类型校验）。
        biu_object *mkSpec(biu_object *raw, const std::vector<std::vector<biu_ptr>> &layerArgs)
        {
            biu_tuple *layers = createGCTuple(state, true, layerArgs.size());
            for (size_t i = 0; i < layerArgs.size(); ++i)
            {
                biu_tuple *layer = createGCTuple(state, true, layerArgs[i].size());
                for (size_t j = 0; j < layerArgs[i].size(); ++j)
                    layer->value[j] = layerArgs[i][j];
                layers->value[i] = (biu_ptr)layer;
            }
            biu_object *spec = createGCObject(state, true, (biu_ptr)closureVar(builtinMod, "TypeSpec"),
                                              nullptr, 2);
            spec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
            object_set_field(spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)layers, FIELD_TAG_COMMON);
            object_set_field(spec, BIU_TYPE_SPEC_RAW_FIELD, (biu_ptr)raw, FIELD_TAG_COMMON);
            return spec;
        }

        // 普通实例（type → cls，extendType 0；槽位 = cls body[3] 成员表序数）
        biu_object *mkInstance(biu_object *cls, size_t slots)
        {
            biu_object *inst = createGCObject(state, true, (biu_ptr)cls, nullptr, (uint32_t)slots);
            return inst;
        }

        // 手工 vTable + iface（type_sys.md §9 格式公开）：数据 = 头部（fromType/toType
        // 身份值，非 GC 引用）+ uint32 引用计数 0 + field_index[fieldIndex]。
        // 非 cache-managed（retain no-op），createGCIface 安全。
        biu_iface *mkIface(biu_object *data, const std::vector<uint32_t> &fieldIndex)
        {
            size_t header = 2 * sizeof(uintptr_t) + sizeof(uint32_t);
            biu_bytes *vt = createGCBytes(state, true, header + fieldIndex.size() * sizeof(uint32_t));
            uintptr_t fromV = (uintptr_t)0x1000;
            uintptr_t toV = (uintptr_t)0x2000;
            memcpy(vt->value, &fromV, sizeof(uintptr_t));
            memcpy(vt->value + sizeof(uintptr_t), &toV, sizeof(uintptr_t));
            uint32_t rc = 0;
            memcpy(vt->value + 2 * sizeof(uintptr_t), &rc, sizeof(uint32_t));
            for (size_t i = 0; i < fieldIndex.size(); ++i)
                memcpy(vt->value + header + i * sizeof(uint32_t), &fieldIndex[i], sizeof(uint32_t));
            return createGCIface(state, true, vt, data);
        }

        biu_iface *mkIfaceNoVTable(biu_object *data)
        {
            return createGCIface(state, true, nullptr, data);
        }

        // 可调用对象（0 参数 native 函数；docs/grammar/ref.md §5 的 getter / setter
        // 就用它）：函数描述对象（6 槽，extendType = BIU_FUNC_EXTEND_TYPE、函数指针、
        // 空参数描述）+ 函数对象（type → desc）。布局见 docs/type_sys.md §2。
        // 单参数（类型约束 = Any）的可调用对象：ref 的 setter 按语言约定收 1 个位置
        // 实参（docs/grammar/ref.md §2、assign.md §3.3），参数描述表因此必须非空。
        biu_object *mkCallable1(BIU_FN fn, const std::string &name = "setter")
        {
            biu_tuple *params = createGCTuple(state, /*pin=*/true, BIU_PARAM_STRIDE);
            params->value[BIU_PARAM_NAME_OFF] = nullptr; // 参数无名称
            params->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)closureVar(builtinMod, "Any");
            params->value[BIU_PARAM_DEFAULT_OFF] = nullptr;
            biu_object *desc = createGCObject(state, true, (biu_ptr)closureVar(builtinMod, "Func"),
                                             nullptr, 6);
            desc->extendType = BIU_FUNC_EXTEND_TYPE;
            object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(state, name), FIELD_TAG_COMMON);
            biu_native *nativeFn = createGCNative(state, true, reinterpret_cast<uintptr_t>(fn));
            object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)nativeFn, FIELD_TAG_COMMON);
            // body[4] 返回值约束：调用协议在返回点校验（docs/runtime/call.md §4 第 9 步），
            // NULL 表示严格 builtin.None → 夹具不关心返回类型，显式声明 Any。
            object_set_field(desc, BIU_FUNC_RET_FIELD, (biu_ptr)closureVar(builtinMod, "Any"),
                             FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
            return createGCObject(state, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
        }

        biu_object *mkCallable(BIU_FN fn, const std::string &name = "stub")
        {
            biu_object *desc = createGCObject(state, true, (biu_ptr)closureVar(builtinMod, "Func"),
                                             nullptr, 6);
            desc->extendType = BIU_FUNC_EXTEND_TYPE;
            object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(state, name), FIELD_TAG_COMMON);
            biu_native *nativeFn = createGCNative(state, true, reinterpret_cast<uintptr_t>(fn));
            object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)nativeFn, FIELD_TAG_COMMON);
            // body[4] 返回值约束（docs/runtime/call.md §4 第 9 步）：不关心返回类型 → Any。
            object_set_field(desc, BIU_FUNC_RET_FIELD, (biu_ptr)closureVar(builtinMod, "Any"),
                             FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)createGCTuple(state, true, 0),
                             FIELD_TAG_COMMON);
            return createGCObject(state, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
        }
    };

    // ---------------------------------------------------------------------
    // ref 桩（ops.h §10，docs/grammar/ref.md）——native 函数只能拿到 ctx / callee / args，
    // 返回什么由文件级桩状态决定；桩值一律 pin=true 建出，故 GC 不会回收它们。
    // ---------------------------------------------------------------------
    // 两个独立桩「返回值单元」——需要区分「ref 自己的 getter 返回什么」与「被调函数
    // 返回什么」时（Ref.CallDefaultResolve / Ref.InvokeKeepRef）互不串味。
    static biu_ptr g_refStubValue = nullptr; // refStubGetter 的返回值
    static biu_ptr g_refReturnValue = nullptr; // refReturnStub 的返回值（模拟函数返回值）
    static int g_refSetterCalls = 0;         // 桩 setter 的调用计数

    static biu_ptr refStubGetter(runtime_ctx *, biu_ptr, biu_ptr) { return g_refStubValue; }
    static biu_ptr refReturnStub(runtime_ctx *, biu_ptr, biu_ptr) { return g_refReturnValue; }
    static biu_ptr refStubSetter(runtime_ctx *, biu_ptr, biu_ptr)
    {
        ++g_refSetterCalls;
        return nullptr;
    }
} // namespace

// ---------------------------------------------------------------------------
// Get.ModuleChildProbeAndVars：module 子模块优先于模块变量；变量（None = NULL 无错）；
// 未命中 → error
// ---------------------------------------------------------------------------
TEST_CASE("Get.ModuleChildProbeAndVars", "[ops]")
{
    OpsTestFixture f;

    // 子模块优先：先 import builtin.extra（目录型），get(builtin, "extra") 命中缓存子模块
    biu_object *child = (biu_object *)biu_import(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "extra"), nullptr);
    REQUIRE(child != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(child->body[BIU_MODULE_NAME_FIELD]), "builtin.extra"));

    biu_ptr gotChild = biu_get(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "extra"));
    CHECK(gotChild == (biu_ptr)child); // 子模块（缓存实例）优先
    CHECK(f.ctx.exception == nullptr);

    // 模块变量：Any → class 类对象；None → NULL（无错）；missing → NULL + error
    biu_ptr any = biu_get(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "Any"));
    REQUIRE(any != nullptr);
    CHECK(((biu_object *)any)->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr none = biu_get(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "None"));
    CHECK(none == nullptr);
    CHECK(f.ctx.exception == nullptr); // None = NULL，不置错

    biu_ptr missing = biu_get(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "missing"));
    CHECK(missing == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // GC×2 后子模块经 moduleCache 根表仍存活（import 成功后 child 静止 unpin）
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)f.builtinMod, makeBytes(f.state, "extra")) == (biu_ptr)child);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// Get.MetaMembers：builtin 元类型对象（enum / symbol / class）按名取核心槽成员
// ---------------------------------------------------------------------------
TEST_CASE("Get.MetaMembers", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_object *trueSym = (biu_object *)f.closureVar(f.builtinMod, "True");
    biu_object *funcType = (biu_object *)f.closureVar(f.builtinMod, "Func");
    biu_object *classObj = (biu_object *)f.closureVar(f.builtinMod, "Class");

    // Bool 枚举（meta = builtin.Enum class）的 __name / __symbols
    biu_ptr nm = biu_get(&f.ctx, (biu_ptr)boolObj, makeBytes(f.state, "__name"));
    REQUIRE(nm != nullptr);
    CHECK(bytesEqCStr(nm, "builtin.Bool"));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr syms = biu_get(&f.ctx, (biu_ptr)boolObj, makeBytes(f.state, "__symbols"));
    REQUIRE(syms != nullptr);
    CHECK(syms->type == GC_TYPE_TUPLE);
    CHECK(((biu_tuple *)syms)->size == 2);

    // True 符号量（meta = builtin.Symbol class）的 __enum → Bool
    biu_ptr enumOfTrue = biu_get(&f.ctx, (biu_ptr)trueSym, makeBytes(f.state, "__enum"));
    CHECK(enumOfTrue == (biu_ptr)boolObj);
    CHECK(f.ctx.exception == nullptr);

    // Func class 对象（meta = builtin.Class）的 __name（核心槽 0）
    biu_ptr funcName = biu_get(&f.ctx, (biu_ptr)funcType, makeBytes(f.state, "__name"));
    REQUIRE(funcName != nullptr);
    CHECK(bytesEqCStr(funcName, "builtin.Func"));

    // Class 对象（type → 自身）经自身元表定位 __name
    biu_ptr className = biu_get(&f.ctx, (biu_ptr)classObj, makeBytes(f.state, "__name"));
    REQUIRE(className != nullptr);
    CHECK(bytesEqCStr(className, "builtin.Class"));

    // 未命中成员 → error
    biu_ptr noMember = biu_get(&f.ctx, (biu_ptr)boolObj, makeBytes(f.state, "nope"));
    CHECK(noMember == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.BoolLogicNot", "[ops]")
{
    OpsTestFixture f;

    biu_ptr trueSym = f.closureVar(f.builtinMod, "True");
    biu_ptr falseSym = f.closureVar(f.builtinMod, "False");
    REQUIRE(trueSym != nullptr);
    REQUIRE(falseSym != nullptr);

    // builtin.Bool 的 LogicNot 特判直接互换两个符号量，不需要 __op_table 条目。
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_LOGIC_NOT, trueSym, nullptr) == falseSym);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_LOGIC_NOT, falseSym, nullptr) == trueSym);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Ops.SelfTypeValue", "[ops]")
{
    OpsTestFixture f;

    biu_object *clsC = f.mkTestClass("C");
    biu_object *inst = f.mkInstance(clsC, 0);
    biu_ptr builtinInt = f.closureVar(f.builtinMod, "Int");

    // 类方法上下文：self_type = 所属 class。
    biu_object *classMethod = f.mkCallable(scopeNoopFn, "classMethod");
    object_set_field(classMethod, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)clsC, FIELD_TAG_COMMON);
    CHECK(biu_self_type_value(&f.ctx, (biu_ptr)classMethod) == (biu_ptr)clsC);
    CHECK(f.ctx.exception == nullptr);

    // 实例方法上下文：self = 实例，Self 由实例的 type 推导当前 class。
    biu_object *instanceMethod = f.mkCallable(scopeNoopFn, "instanceMethod");
    object_set_field(instanceMethod, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)inst, FIELD_TAG_COMMON);
    CHECK(biu_self_type_value(&f.ctx, (biu_ptr)instanceMethod) == (biu_ptr)clsC);
    CHECK(f.ctx.exception == nullptr);

    // type_spec 上下文：Self 按既有 biu_self_type_of 规则取原始 class。
    biu_object *spec = f.mkSpec(clsC, {{builtinInt}});
    biu_object *specMethod = f.mkCallable(scopeNoopFn, "specMethod");
    object_set_field(specMethod, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)spec, FIELD_TAG_COMMON);
    CHECK(biu_self_type_value(&f.ctx, (biu_ptr)specMethod) == (biu_ptr)clsC);
    CHECK(f.ctx.exception == nullptr);

    // 普通函数无 Self 上下文 → 无名 type_var 占位符。
    biu_object *plain = f.mkCallable(scopeNoopFn, "plain");
    biu_ptr plainSelf = biu_self_type_value(&f.ctx, (biu_ptr)plain);
    REQUIRE(plainSelf != nullptr);
    CHECK(biu_is_self_type(plainSelf));
    CHECK(f.ctx.exception == nullptr);

    // 非函数 callee（即使普通实例恰好有 body 槽）不读取 Self 槽，也不置错。
    biu_object *lookalike = f.mkInstance(clsC, 3);
    object_set_field(lookalike, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)clsC, FIELD_TAG_COMMON);
    biu_ptr lookalikeSelf = biu_self_type_value(&f.ctx, (biu_ptr)lookalike);
    REQUIRE(lookalikeSelf != nullptr);
    CHECK(biu_is_self_type(lookalikeSelf));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr classSelf = biu_self_type_value(&f.ctx, (biu_ptr)clsC);
    REQUIRE(classSelf != nullptr);
    CHECK(biu_is_self_type(classSelf));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr moduleSelf = biu_self_type_value(&f.ctx, (biu_ptr)f.builtinMod);
    REQUIRE(moduleSelf != nullptr);
    CHECK(biu_is_self_type(moduleSelf));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr noneSelf = biu_self_type_value(&f.ctx, nullptr);
    REQUIRE(noneSelf != nullptr);
    CHECK(biu_is_self_type(noneSelf));
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Ops.EnumItemAccess", "[ops]")
{
    OpsTestFixture f;

    biu_ptr boolEnum = f.closureVar(f.builtinMod, "Bool");
    biu_ptr trueSym = f.closureVar(f.builtinMod, "True");
    biu_ptr operatorEnum = f.closureVar(f.builtinMod, "Operator");

    // 内建枚举项：Bool.True / Operator.Add。
    CHECK(biu_get(&f.ctx, boolEnum, makeBytes(f.state, "True")) == trueSym);
    CHECK(f.ctx.exception == nullptr);
    biu_ptr opAdd = biu_get(&f.ctx, operatorEnum, makeBytes(f.state, "Add"));
    REQUIRE(opAdd != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_ptr opSyms = biu_get(&f.ctx, operatorEnum, makeBytes(f.state, "__symbols"));
    REQUIRE(opSyms != nullptr);
    CHECK(opAdd == biu_slot_ptr(((biu_tuple *)opSyms)->value[7])); // Add 的枚举序

    // 元字段保持可访问。
    biu_ptr boolName = biu_get(&f.ctx, boolEnum, makeBytes(f.state, "__name"));
    CHECK(bytesEqCStr(boolName, "builtin.Bool"));
    biu_ptr boolSyms = biu_get(&f.ctx, boolEnum, makeBytes(f.state, "__symbols"));
    REQUIRE(boolSyms != nullptr);
    CHECK(((biu_tuple *)boolSyms)->size == 2);

    // 用户枚举：枚举项访问、元字段优先、未知项与写入拒绝。
    biu_bytes *colorName = makeBytes(f.state, "Color");
    biu_bytes *redName = makeBytes(f.state, "Color.Red");
    biu_bytes *greenName = makeBytes(f.state, "Color.Green");
    biu_bytes *metaItemName = makeBytes(f.state, "Color.__name");
    biu_tuple *names = createGCTuple(f.state, /*pin=*/true, 3);
    names->value[0] = (biu_ptr)redName;
    names->value[1] = (biu_ptr)greenName;
    names->value[2] = (biu_ptr)metaItemName;
    biu_ptr colorEnum = biu_enum_new(&f.ctx, (biu_ptr)colorName, (biu_ptr)names);
    REQUIRE(colorEnum != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr red = biu_get(&f.ctx, colorEnum, makeBytes(f.state, "Red"));
    REQUIRE(red != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_ptr colorSyms = biu_get(&f.ctx, colorEnum, makeBytes(f.state, "__symbols"));
    REQUIRE(colorSyms != nullptr);
    CHECK(red == biu_slot_ptr(((biu_tuple *)colorSyms)->value[0]));

    // 同名枚举项 __name 不覆盖元字段：读到的是枚举名，不是符号。
    biu_ptr colorMetaName = biu_get(&f.ctx, colorEnum, makeBytes(f.state, "__name"));
    REQUIRE(colorMetaName != nullptr);
    CHECK(bytesEqCStr(colorMetaName, "Color"));
    CHECK(f.ctx.exception == nullptr);

    CHECK(biu_get(&f.ctx, colorEnum, makeBytes(f.state, "Blue")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    biu_set(&f.ctx, colorEnum, makeBytes(f.state, "Red"), trueSym);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.MemberRef", "[ops][ref]")
{
    OpsTestFixture f;
    biu_ptr anyType = f.closureVar(f.builtinMod, "Any");
    biu_object *boxCls = f.mkTestClass("Box", {{"x", anyType}});
    biu_bytes *name = makeBytes(f.state, "x");

    // 普通实例：getter 当前值、成员更新后读新值、setter 写回。
    biu_object *box = f.mkInstance(boxCls, 1);
    biu_ptr v1 = (biu_ptr)makeBytes(f.state, "v1");
    biu_ptr v2 = (biu_ptr)makeBytes(f.state, "v2");
    biu_ptr v3 = (biu_ptr)makeBytes(f.state, "v3");
    object_set_field(box, 0, v1, FIELD_TAG_COMMON);
    biu_ptr ref = biu_member_ref_new(&f.ctx, (biu_ptr)box, (biu_ptr)name);
    REQUIRE(ref != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_ref_resolve(&f.ctx, ref) == v1);
    CHECK(f.ctx.exception == nullptr);

    biu_set(&f.ctx, (biu_ptr)box, name, v2);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_ref_resolve(&f.ctx, ref) == v2);

    CHECK(biu_ref_assign(&f.ctx, ref, v3));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)box, name) == v3);

    // const 成员：setter 拒绝并保持原值。
    biu_object *ro = f.mkInstance(boxCls, 1);
    object_set_field(ro, 0, v1, FIELD_TAG_CONST);
    biu_ptr roRef = biu_member_ref_new(&f.ctx, (biu_ptr)ro, (biu_ptr)name);
    REQUIRE(roRef != nullptr);
    CHECK(biu_ref_resolve(&f.ctx, roRef) == v1);
    CHECK(!biu_ref_assign(&f.ctx, roRef, v3));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)ro, name) == v1);

    // 类型约束：不匹配的写入失败且不写。
    biu_object *typedCls = f.mkTestClass("Typed", {{"x", f.closureVar(f.builtinMod, "Int")}});
    biu_object *typed = f.mkInstance(typedCls, 1);
    biu_ptr one = biu_int_from_i64(&f.ctx, 1);
    REQUIRE(one != nullptr);
    object_set_field(typed, 0, one, FIELD_TAG_COMMON);
    biu_ptr typedRef = biu_member_ref_new(&f.ctx, (biu_ptr)typed, (biu_ptr)name);
    REQUIRE(typedRef != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_ref_resolve(&f.ctx, typedRef) == one);
    CHECK(!biu_ref_assign(&f.ctx, typedRef, v3));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)typed, name) == one);

    // 接口视图目标：引用保存视图本身，读写仍经既有视图穿透/只读规则。
    biu_iface *roIface = f.mkIface(ro, {0});
    biu_ptr ifaceRef = biu_member_ref_new(&f.ctx, (biu_ptr)roIface, (biu_ptr)name);
    REQUIRE(ifaceRef != nullptr);
    CHECK(f.ctx.exception == nullptr);
    // 闭包槽 0 保存的是接口视图本身，而不是穿透后的数据对象。
    biu_object *ifaceGetter = (biu_object *)((biu_ref *)ifaceRef)->getter;
    REQUIRE(ifaceGetter != nullptr);
    biu_ptr ifaceClosure = biu_slot_ptr(((biu_object *)ifaceGetter->type)->body[BIU_FUNC_CLOSURE_FIELD]);
    REQUIRE(ifaceClosure != nullptr);
    CHECK(biu_slot_ptr(((biu_tuple *)ifaceClosure)->value[BIU_CLOSURE_VAR_BASE + 0]) == (biu_ptr)roIface);
    CHECK(biu_ref_resolve(&f.ctx, ifaceRef) == v1);
    CHECK(!biu_ref_assign(&f.ctx, ifaceRef, v3));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)ro, name) == v1);

    // GC：只 pin ref 本身；目标实例和值经 getter/setter 闭包保持可达。
    biu_object *gcCls = f.mkTestClass("Gc", {{"x", anyType}});
    biu_ptr gcValue = biu_int_from_i64(&f.ctx, 777);
    REQUIRE(gcValue != nullptr);
    biu_object *gcInst = createGCObject(f.state, /*pin=*/false, (biu_ptr)gcCls, nullptr, 1);
    REQUIRE(gcInst != nullptr);
    object_set_field(gcInst, 0, gcValue, FIELD_TAG_COMMON);
    biu_ptr gcRef = biu_member_ref_new(&f.ctx, (biu_ptr)gcInst, (biu_ptr)name);
    REQUIRE(gcRef != nullptr);
    CHECK(f.ctx.exception == nullptr);
    pinGCItem(f.state, gcRef);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    biu_ptr gcGot = biu_ref_resolve(&f.ctx, gcRef);
    REQUIRE(gcGot != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(gcGot == gcValue);
    const biu_int_impl *gcImpl = biu_int_impl_of(&f.ctx, gcGot);
    REQUIRE(gcImpl != nullptr);
    CHECK(gcImpl->size == 1);
    CHECK(gcImpl->limbs[0] == 777);
}

// ---------------------------------------------------------------------------
// Get.ClassObjectDualTable：class 对象元表未命中 → 自身 body[7] 类成员表（槽 8+）
// ---------------------------------------------------------------------------
TEST_CASE("Get.ClassObjectDualTable", "[ops]")
{
    OpsTestFixture f;

    // 合成 class（type → builtin.Class，元表 = Class 的 8 名核心槽）+ 类级成员表 body[7]
    biu_bytes *shared = makeBytes(f.state, "shared-value");
    biu_object *cls = f.mkTestClass("Pt", {}, {{"cls_x", (biu_ptr)shared}});
    CHECK(cls->size == BIU_CLASS_MEMBERS_BASE + 1); // 8 核心槽 + 1 类成员

    // 元表命中：__name → 核心槽 0（与 Class 元表第 0 序数同名同序）
    biu_ptr nm = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "__name"));
    REQUIRE(nm != nullptr);
    CHECK(bytesEqCStr(nm, "Pt"));
    CHECK(f.ctx.exception == nullptr);

    // 元表未命中 → body[7] 类成员表：cls_x → 槽 8
    biu_ptr clsMem = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "cls_x"));
    REQUIRE(clsMem != nullptr);
    CHECK(bytesEqCStr(clsMem, "shared-value"));
    CHECK(f.ctx.exception == nullptr);

    // 两表均未命中 → error
    biu_ptr miss = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "nope"));
    CHECK(miss == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Get.ClassOpTable：class 对象按名 "__op_table" 命中元表（builtin.Class）核心槽 6，
// 与 biu_get_fast(cls, BIU_CLASS_OP_TABLE_FIELD) 一致（type_sys.md §5.2.1）
// ---------------------------------------------------------------------------
TEST_CASE("Get.ClassOpTable", "[ops]")
{
    OpsTestFixture f;

    biu_bytes *stampVal = makeBytes(f.state, "class-level");
    biu_object *cls = f.mkTestClass("Pt", {}, {{"stamp", (biu_ptr)stampVal}});

    // 未设置 __op_table（规则 8：完全未重载运算符 → 槽为 NULL）
    biu_ptr none = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "__op_table"));
    CHECK(none == nullptr);
    CHECK(f.ctx.exception == nullptr); // 成员存在、值为 None → 不置错
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)cls, BIU_CLASS_OP_TABLE_FIELD) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 设置 __op_table 后两路一致（核心槽 6，非类级成员槽 8+）
    biu_tuple *table = createGCTuple(f.state, true, BIU_OP_COUNT);
    for (int i = 0; i < BIU_OP_COUNT; ++i)
        table->value[i] = nullptr;
    object_set_field(cls, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);

    biu_ptr byName = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "__op_table"));
    REQUIRE(byName != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(byName == (biu_ptr)table);
    biu_ptr bySlot = biu_get_fast(&f.ctx, (biu_ptr)cls, BIU_CLASS_OP_TABLE_FIELD);
    REQUIRE(bySlot != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(bySlot == (biu_ptr)table);

    // 类级成员仍落 body[8+]（两表互不遮蔽）
    biu_ptr st = biu_get(&f.ctx, (biu_ptr)cls, makeBytes(f.state, "stamp"));
    REQUIRE(st != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(st == (biu_ptr)stampVal);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)cls, BIU_CLASS_MEMBERS_BASE) == (biu_ptr)stampVal);

    // 类型特化对象的 __op_table：目标替换为 raw class → 同一张表
    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_object *spec = f.mkSpec(cls, {{(biu_ptr)boolObj}});
    CHECK(biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "__op_table")) == (biu_ptr)table);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)spec, BIU_CLASS_OP_TABLE_FIELD) == (biu_ptr)table);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// Get.IllegalTargets：NULL / 空名 / 非 bytes 名 / 非 OBJECT-IFACE 目标 → error
// ---------------------------------------------------------------------------
TEST_CASE("Get.IllegalTargets", "[ops]")
{
    OpsTestFixture f;

    biu_bytes *someBytes = makeBytes(f.state, "data");
    biu_tuple *someTuple = createGCTuple(f.state, true, 0);
    biu_native *someNative = createGCNative(f.state, true, 0);

    // NULL obj / NULL name / 空名
    CHECK(biu_get(&f.ctx, nullptr, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)someBytes, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)someBytes, makeBytes(f.state, "")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非 bytes 名（tuple 冒充）
    CHECK(biu_get(&f.ctx, (biu_ptr)someBytes, (biu_bytes *)someTuple) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非 OBJECT/IFACE 目标：bytes / tuple / native
    CHECK(biu_get(&f.ctx, (biu_ptr)someBytes, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)someTuple, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)someNative, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // ctx == NULL → NULL（无法置错）
    CHECK(biu_get(nullptr, (biu_ptr)someBytes, makeBytes(f.state, "x")) == nullptr);
}

// ---------------------------------------------------------------------------
// Get.HashMapRejected：hash map（type == NULL、extendType 9）by-name 不开放 →
// 元表定位失败 error；get_fast 仅指 body 槽序（0.2 条款）
// ---------------------------------------------------------------------------
TEST_CASE("Get.HashMapRejected", "[ops]")
{
    OpsTestFixture f;

    biu_object *map = f.ctx.moduleCache;
    REQUIRE(map != nullptr);
    CHECK(map->head.type == GC_TYPE_OBJECT);
    CHECK(map->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(map->type == nullptr);

    // by-name：type == NULL → 无 class 元表 → 成员定位失败 error
    CHECK(biu_get(&f.ctx, (biu_ptr)map, makeBytes(f.state, "k")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // by-index：仅 body 槽序——槽 0..5 在界内直读（无错、不承诺内部语义）；槽 6 越界 error
    for (size_t i = 0; i < 6; ++i)
    {
        (void)biu_get_fast(&f.ctx, (biu_ptr)map, i); // 仅断言不置错
        CHECK(f.ctx.exception == nullptr);
    }
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)map, 6) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// GetFast.ObjectSlots：实例 / module 槽直读；越界 error
// ---------------------------------------------------------------------------
TEST_CASE("GetFast.ObjectSlots", "[ops]")
{
    OpsTestFixture f;

    biu_bytes *v0 = makeBytes(f.state, "slot0");
    biu_bytes *v1 = makeBytes(f.state, "slot1");
    biu_object *cls = f.mkTestClass("C", {{"x", nullptr}, {"y", nullptr}});
    biu_object *inst = f.mkInstance(cls, 2);
    object_set_field(inst, 0, (biu_ptr)v0, FIELD_TAG_COMMON);
    object_set_field(inst, 1, (biu_ptr)v1, FIELD_TAG_COMMON);

    CHECK(biu_get_fast(&f.ctx, (biu_ptr)inst, 0) == (biu_ptr)v0);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)inst, 1) == (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);

    // 越界
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)inst, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // module：body[0] = 名、body[1] = closure；body[2] 越界 error
    CHECK(bytesEqCStr(biu_get_fast(&f.ctx, (biu_ptr)f.builtinMod, 0), "builtin"));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr closure = biu_get_fast(&f.ctx, (biu_ptr)f.builtinMod, 1);
    REQUIRE(closure != nullptr);
    CHECK(closure->type == GC_TYPE_TUPLE);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)f.builtinMod, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // NULL / 非 OBJECT-IFACE → error
    CHECK(biu_get_fast(&f.ctx, nullptr, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)makeBytes(f.state, "b"), 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// GetFast.IfaceSlots：index = toType 序数 → vTable field_index → data 槽；
// nTo 越界 / vTable NULL / data NULL → error
// ---------------------------------------------------------------------------
TEST_CASE("GetFast.IfaceSlots", "[ops]")
{
    OpsTestFixture f;

    biu_bytes *v0 = makeBytes(f.state, "s0");
    biu_bytes *v1 = makeBytes(f.state, "s1");
    biu_bytes *v2 = makeBytes(f.state, "s2");
    biu_bytes *v3 = makeBytes(f.state, "s3");
    biu_object *cls = f.mkTestClass("C", {{"a", nullptr}, {"b", nullptr}, {"c", nullptr}, {"d", nullptr}});
    biu_object *inst = f.mkInstance(cls, 4);
    object_set_field(inst, 0, (biu_ptr)v0, FIELD_TAG_COMMON);
    object_set_field(inst, 1, (biu_ptr)v1, FIELD_TAG_COMMON);
    object_set_field(inst, 2, (biu_ptr)v2, FIELD_TAG_COMMON);
    object_set_field(inst, 3, (biu_ptr)v3, FIELD_TAG_COMMON);

    // 手工 vTable：接口成员序数 0 → impl 槽 2；序数 1 → impl 槽 0（nTo = 2）
    biu_iface *iv = f.mkIface(inst, {2, 0});
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)iv, 0) == (biu_ptr)v2);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)iv, 1) == (biu_ptr)v0);
    CHECK(f.ctx.exception == nullptr);

    // 序数越界（index >= nTo）→ error
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)iv, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // vTable NULL / data NULL → error
    biu_iface *noVt = f.mkIfaceNoVTable(inst);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)noVt, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_iface *noData = f.mkIfaceNoVTable(nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)noData, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Get.IfacePenetration：biu_get(iface, name) 穿透 data 按名访问（impl 具体成员）
// ---------------------------------------------------------------------------
TEST_CASE("Get.IfacePenetration", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_iface *iv = f.mkIface(boolObj, {0, 1}); // vTable 与 by-name 无关（穿透）

    // 穿透到 Bool 枚举（data）读取 __name / __symbols——与直接对 data 的 get 一致
    biu_ptr nm = biu_get(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "__name"));
    REQUIRE(nm != nullptr);
    CHECK(bytesEqCStr(nm, "builtin.Bool"));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr nmDirect = biu_get(&f.ctx, (biu_ptr)boolObj, makeBytes(f.state, "__name"));
    CHECK(nm == nmDirect);

    // data 成员缺失 → error（穿透不因 iface 改变语义）
    CHECK(biu_get(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "nope")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // data NULL → error
    biu_iface *noData = f.mkIfaceNoVTable(nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)noData, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Set.InstanceMember：覆盖 + 类型约束 accept/reject + CONST/REF 拒绝 + 成员缺失
// ---------------------------------------------------------------------------
TEST_CASE("Set.InstanceMember", "[ops]")
{
    OpsTestFixture f;

    // 约束类：B（accept 目标类型）/ D（reject：非 B 的类，无基类链）
    biu_object *b = f.mkTestClass("B", {});
    biu_object *d = f.mkTestClass("D", {});
    // C：x 无约束、y 约束 = B
    biu_object *c = f.mkTestClass("C", {{"x", nullptr}, {"y", (biu_ptr)b}});
    biu_object *inst = f.mkInstance(c, 2);

    biu_bytes *v1 = makeBytes(f.state, "v1");
    biu_bytes *v2 = makeBytes(f.state, "v2");

    // 无约束成员覆盖成功
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "x"), (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == (biu_ptr)v1);

    // 约束 accept：y 赋 B 实例（biu_obj_is_type 恒等）
    biu_object *instB = f.mkInstance(b, 0);
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "y"), (biu_ptr)instB);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[1]) == (biu_ptr)instB);

    // 约束 reject：y 赋 D 实例 → error 且槽未变
    biu_object *instD = f.mkInstance(d, 0);
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "y"), (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_slot_ptr(inst->body[1]) == (biu_ptr)instB); // 槽保持原值

    // value 可 NULL（= None；无约束成员直接通过）
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "x"), nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == nullptr);

    // CONST 槽拒绝（槽 tag 由夹具置 CONST）
    biu_object *instConst = f.mkInstance(c, 2);
    object_set_field(instConst, 0, (biu_ptr)v1, FIELD_TAG_CONST);
    biu_set(&f.ctx, (biu_ptr)instConst, makeBytes(f.state, "x"), (biu_ptr)v2);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(instConst->body[0]) == (biu_ptr)v1); // CONST 槽不变

    // REF 槽拒绝（ref 语义未实现，保守拒绝）
    biu_object *instRef = f.mkInstance(c, 2);
    object_set_field(instRef, 0, (biu_ptr)v1, FIELD_TAG_REF);
    biu_set(&f.ctx, (biu_ptr)instRef, makeBytes(f.state, "x"), (biu_ptr)v2);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(instRef->body[0]) == (biu_ptr)v1);

    // 成员缺失（表中未声明）/ 对象槽容量不足（声明但槽越界）→ error
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "z"), (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_object *small = f.mkInstance(c, 1); // C 声明 2 成员但容量 1 → y 槽越界
    biu_set(&f.ctx, (biu_ptr)small, makeBytes(f.state, "y"), (biu_ptr)instB);
    CHECK(f.ctx.exception != nullptr);

    // 非法入参（NULL obj / 空名 / 非 bytes 名）
    biu_set(&f.ctx, nullptr, makeBytes(f.state, "x"), (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_set(&f.ctx, (biu_ptr)inst, makeBytes(f.state, ""), (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_tuple *t = createGCTuple(f.state, true, 0);
    biu_set(&f.ctx, (biu_ptr)inst, (biu_bytes *)t, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Set.ModuleVars：已存在变量可覆盖（含置 NULL）/ 不可新增 / 子模块只读
// ---------------------------------------------------------------------------
TEST_CASE("Set.ModuleVars", "[ops]")
{
    OpsTestFixture f;

    biu_object *mod = f.builtinMod;
    biu_tuple *boolVd = f.findVar(mod, "Bool");
    REQUIRE(boolVd != nullptr);
    biu_ptr origBool = boolVd->value[BIU_VAR_VALUE_FIELD];

    // 覆盖已存在变量（新值对象）
    biu_bytes *nv = makeBytes(f.state, "not-an-enum");
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "Bool"), (biu_ptr)nv);
    CHECK(f.ctx.exception == nullptr);
    CHECK(boolVd->value[BIU_VAR_VALUE_FIELD] == (biu_ptr)nv); // 直写 var_desc 值槽
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "Bool")) == (biu_ptr)nv);

    // 覆盖为 NULL（= None）无错
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "Bool"), nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(boolVd->value[BIU_VAR_VALUE_FIELD] == nullptr);

    // 恢复（避免影响后续断言——经 set 再次覆盖）
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "Bool"), origBool);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "Bool")) == origBool);

    // 不可新增模块变量
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "BrandNewVar"), (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.findVar(mod, "BrandNewVar") == nullptr);

    // 子模块只读：import builtin.extra 后 set(builtin, "extra", v) → error
    biu_object *child = (biu_object *)biu_import(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "extra"), nullptr);
    REQUIRE(child != nullptr);
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "extra"), (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr); // 子 module 只读
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "extra")) == (biu_ptr)child); // 子模块未变
}

// ---------------------------------------------------------------------------
// Set.InternalTypesReadonly：内部类型对象（extendType != 0 且非 module）只读——
// class / enum / symbol / func_desc / type_exp / hash map，by-name 与 fast 均拒绝
// ---------------------------------------------------------------------------
TEST_CASE("Set.InternalTypesReadonly", "[ops]")
{
    OpsTestFixture f;

    // 各类内部类型对象：class（builtin.Class）/ enum（Bool）/ symbol（True）/
    // func_desc（合成）/ type_exp（合成）/ hash map（ctx.moduleCache）
    biu_object *classObj = (biu_object *)f.closureVar(f.builtinMod, "Class");
    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_object *trueSym = (biu_object *)f.closureVar(f.builtinMod, "True");

    biu_object *funcDesc = createGCObject(f.state, true, nullptr, nullptr, 6);
    funcDesc->extendType = BIU_FUNC_EXTEND_TYPE;

    biu_object *typeExp = createGCObject(f.state, true, (biu_ptr)f.closureVar(f.builtinMod, "TypeExp"),
                                         nullptr, 2);
    typeExp->extendType = BIU_TYPE_EXP_EXTEND_TYPE;
    object_set_field(typeExp, BIU_TYPE_EXP_KIND_FIELD, (biu_ptr)trueSym, FIELD_TAG_COMMON);
    object_set_field(typeExp, BIU_TYPE_EXP_MEMBERS_BASE, (biu_ptr)classObj, FIELD_TAG_COMMON);

    biu_object *map = f.ctx.moduleCache;

    std::vector<biu_object *> objs = {classObj, boolObj, trueSym, funcDesc, typeExp, map};
    biu_bytes *v = makeBytes(f.state, "v");
    for (biu_object *o : objs)
    {
        biu_set(&f.ctx, (biu_ptr)o, makeBytes(f.state, "x"), (biu_ptr)v);
        CHECK(f.ctx.exception != nullptr); // 内部类型对象只读
        biu_set_fast(&f.ctx, (biu_ptr)o, 0, (biu_ptr)v);
        CHECK(f.ctx.exception != nullptr);
    }
}

// ---------------------------------------------------------------------------
// Set.IfaceWriteThrough：biu_set(iface, name, v) 穿透 data——校验按 data 自身规则
// （impl 表 tag/约束；data 为内部类型对象 → 只读；data 为 module → 变量规则）
// ---------------------------------------------------------------------------
TEST_CASE("Set.IfaceWriteThrough", "[ops]")
{
    OpsTestFixture f;

    biu_object *b = f.mkTestClass("B", {});
    biu_object *d = f.mkTestClass("D", {});
    biu_object *c = f.mkTestClass("C", {{"x", nullptr}, {"y", (biu_ptr)b}});
    biu_object *inst = f.mkInstance(c, 2);

    biu_iface *iv = f.mkIface(inst, {0, 1});

    // 穿透写成功：set(iface, "x", v) 落到 impl（data）槽 0
    biu_bytes *v1 = makeBytes(f.state, "v1");
    biu_set(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "x"), (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == (biu_ptr)v1); // 直读 impl 槽确认穿透

    // 约束校验按 impl 表：y（约束 B）赋 D 实例 → error 且槽未变
    biu_object *instD = f.mkInstance(d, 0);
    biu_set(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "y"), (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst->body[1]) == nullptr);

    // data 为内部类型对象（Bool 枚举）→ 穿透后按内部类型只读拒绝
    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_iface *ivInternal = f.mkIface(boolObj, {0});
    biu_set(&f.ctx, (biu_ptr)ivInternal, makeBytes(f.state, "__name"), (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // data 为 module → 穿透后按模块变量规则：已存在变量可覆盖
    biu_object *mod = f.builtinMod;
    biu_ptr origAny = f.findVar(mod, "Any")->value[BIU_VAR_VALUE_FIELD];
    biu_iface *ivMod = f.mkIface(mod, {0});
    biu_set(&f.ctx, (biu_ptr)ivMod, makeBytes(f.state, "Any"), (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.findVar(mod, "Any")->value[BIU_VAR_VALUE_FIELD] == (biu_ptr)v1);
    biu_set(&f.ctx, (biu_ptr)ivMod, makeBytes(f.state, "Any"), origAny); // 恢复锚点
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Ops.InterfaceViewWriteChecks", "[ops][interface]")
{
    OpsTestFixture f;
    biu_object *intType = (biu_object *)f.closureVar(f.builtinMod, "Int");
    REQUIRE(intType != nullptr);
    biu_bytes *vName = makeBytes(f.state, "v");
    biu_object *c = f.mkTestClass("C", {{"v", (biu_ptr)intType}});
    biu_ptr one = biu_int_from_i64(&f.ctx, 1);
    biu_ptr two = biu_int_from_i64(&f.ctx, 2);
    biu_ptr three = biu_int_from_i64(&f.ctx, 3);

    auto makeInterface = [&](const char *name, int64_t constMask) -> biu_ptr {
        biu_tuple *desc = createGCTuple(f.state, true, 2);
        desc->value[0] = (biu_ptr)makeBytes(f.state, "v");
        desc->value[1] = (biu_ptr)intType;
        biu_tuple *sigs = createGCTuple(f.state, true, 1);
        sigs->value[0] = nullptr;
        return biu_interface_new(&f.ctx, (biu_ptr)makeBytes(f.state, name), (biu_ptr)desc,
                                 (biu_ptr)sigs, constMask);
    };
    biu_ptr ifaceConst = makeInterface("I", 1);
    biu_ptr ifaceLet = makeInterface("J", 0);
    REQUIRE(ifaceConst != nullptr);
    REQUIRE(ifaceLet != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 接口 const 视图：读取与 is 按底层数据；by-name / by-index 写入均在接触数据前拒绝。
    biu_object *inst = f.mkInstance(c, 1);
    REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)vName, one, false));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr viewValue = (biu_ptr)inst;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &viewValue, ifaceConst));
    CHECK(f.ctx.exception == nullptr);
    biu_iface *view = (biu_iface *)viewValue;
    CHECK(view->interfaceType == (biu_object *)ifaceConst);
    CHECK(view->data == inst);
    CHECK(biu_obj_is_type(&f.ctx, viewValue, ifaceConst));
    CHECK(biu_obj_is_type(&f.ctx, viewValue, (biu_ptr)c));
    CHECK(biu_get(&f.ctx, viewValue, vName) == one);
    CHECK(f.ctx.exception == nullptr);

    biu_set(&f.ctx, viewValue, vName, two);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == one);
    f.ctx.exception = nullptr;
    biu_set_fast(&f.ctx, viewValue, 0, two);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == one);
    f.ctx.exception = nullptr;

    // 绑定到具体类约束时移除视图，直写按具体类规则成功。
    biu_ptr concrete = viewValue;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &concrete, (biu_ptr)c));
    CHECK(concrete == (biu_ptr)inst);
    biu_set(&f.ctx, concrete, vName, two);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == two);

    // 接口 let + 具体 let：写入成功（by-name / by-index）。
    biu_object *inst2 = f.mkInstance(c, 1);
    REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst2, (biu_ptr)vName, one, false));
    biu_ptr view2 = (biu_ptr)inst2;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &view2, ifaceLet));
    biu_set(&f.ctx, view2, vName, two);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst2->body[0]) == two);
    biu_set_fast(&f.ctx, view2, 0, three);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst2->body[0]) == three);

    // 接口 let + 具体 const：接口标记放行后，由具体成员只读规则拒绝。
    biu_object *inst3 = f.mkInstance(c, 1);
    REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst3, (biu_ptr)vName, one, true));
    biu_ptr view3 = (biu_ptr)inst3;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &view3, ifaceLet));
    biu_set(&f.ctx, view3, vName, two);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst3->body[0]) == one);
    f.ctx.exception = nullptr;
    biu_set_fast(&f.ctx, view3, 0, two);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst3->body[0]) == one);
    f.ctx.exception = nullptr;

    // 运算符分派透过空接口视图看到底层 Int（1 + 2 → 3）。
    biu_tuple *emptyDesc = createGCTuple(f.state, true, 0);
    biu_tuple *emptySigs = createGCTuple(f.state, true, 0);
    biu_ptr ifaceEmpty = biu_interface_new(&f.ctx, (biu_ptr)makeBytes(f.state, "E"),
                                           (biu_ptr)emptyDesc, (biu_ptr)emptySigs, 0);
    REQUIRE(ifaceEmpty != nullptr);
    biu_ptr intOne = biu_int_from_i64(&f.ctx, 1);
    biu_ptr wrapped = intOne;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &wrapped, ifaceEmpty));
    biu_ptr added = biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, wrapped, two);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(added != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, added);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 3);
}

// ---------------------------------------------------------------------------
// SetFast：实例直写 OK + 越界 / CONST / REF / 约束拒绝；module / 内部类型 / map /
// iface 翻译写（含 CONST 拒绝、内部类型与 module 数据拒绝）
// ---------------------------------------------------------------------------
TEST_CASE("SetFast", "[ops]")
{
    OpsTestFixture f;

    biu_object *b = f.mkTestClass("B", {});
    biu_object *d = f.mkTestClass("D", {});
    biu_object *c = f.mkTestClass("C", {{"x", nullptr}, {"y", (biu_ptr)b}});

    // 实例直写（槽 0 无约束）
    biu_object *inst = f.mkInstance(c, 2);
    biu_bytes *v1 = makeBytes(f.state, "v1");
    biu_set_fast(&f.ctx, (biu_ptr)inst, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst->body[0]) == (biu_ptr)v1);

    // 越界 → error
    biu_set_fast(&f.ctx, (biu_ptr)inst, 2, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);

    // 约束可选校验：槽 1（y 约束 B）赋 D 实例 → error 槽未变
    biu_object *instD = f.mkInstance(d, 0);
    biu_set_fast(&f.ctx, (biu_ptr)inst, 1, (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst->body[1]) == nullptr);

    // CONST / REF 槽拒绝
    biu_object *instConst = f.mkInstance(c, 2);
    object_set_field(instConst, 0, (biu_ptr)v1, FIELD_TAG_CONST);
    biu_set_fast(&f.ctx, (biu_ptr)instConst, 0, (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(instConst->body[0]) == (biu_ptr)v1);
    biu_object *instRef = f.mkInstance(c, 2);
    object_set_field(instRef, 0, (biu_ptr)v1, FIELD_TAG_REF);
    biu_set_fast(&f.ctx, (biu_ptr)instRef, 0, (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);

    // module → error（body 内部布局不经 fast 写）
    biu_set_fast(&f.ctx, (biu_ptr)f.builtinMod, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);

    // 内部类型对象 / map → error
    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_set_fast(&f.ctx, (biu_ptr)boolObj, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_set_fast(&f.ctx, (biu_ptr)f.ctx.moduleCache, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);

    // NULL obj / 非 OBJECT-IFACE → error
    biu_set_fast(&f.ctx, nullptr, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_set_fast(&f.ctx, (biu_ptr)makeBytes(f.state, "b"), 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // iface 翻译写：vTable 非恒等映射 field_index = {1, 0} → 序数 1 译到 impl 槽 0
    // （无约束）成功
    biu_object *inst2 = f.mkInstance(c, 2);
    biu_iface *iv = f.mkIface(inst2, {1, 0});
    biu_set_fast(&f.ctx, (biu_ptr)iv, 1, (biu_ptr)v1);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(inst2->body[0]) == (biu_ptr)v1); // 翻译到 data 槽 0

    // iface 翻译写 + CONST 槽拒绝：序数 0 → impl 槽 0（置 CONST）
    biu_object *inst3 = f.mkInstance(c, 2);
    object_set_field(inst3, 0, (biu_ptr)v1, FIELD_TAG_CONST);
    biu_iface *iv3 = f.mkIface(inst3, {0, 1});
    biu_set_fast(&f.ctx, (biu_ptr)iv3, 0, (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst3->body[0]) == (biu_ptr)v1);

    // iface 翻译 + 约束（序数 1 → impl 槽 1，约束 B）拒绝
    biu_object *inst4 = f.mkInstance(c, 2);
    biu_iface *iv4 = f.mkIface(inst4, {0, 1});
    biu_set_fast(&f.ctx, (biu_ptr)iv4, 1, (biu_ptr)instD);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(inst4->body[1]) == nullptr);

    // iface data 为 module / 内部类型对象 → 翻译后按对应规则拒绝
    biu_iface *ivMod = f.mkIface(f.builtinMod, {0});
    biu_set_fast(&f.ctx, (biu_ptr)ivMod, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_iface *ivInternal = f.mkIface(boolObj, {0});
    biu_set_fast(&f.ctx, (biu_ptr)ivInternal, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);

    // 翻译越界（index >= nTo / vTable 缺失）→ error
    biu_iface *ivSmall = f.mkIface(f.mkInstance(c, 2), {0});
    biu_set_fast(&f.ctx, (biu_ptr)ivSmall, 1, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
    biu_iface *ivNoVt = f.mkIfaceNoVTable(f.mkInstance(c, 2));
    biu_set_fast(&f.ctx, (biu_ptr)ivNoVt, 0, (biu_ptr)v1);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Import.BuiltinRoot：biu_import(NULL, "builtin", init) 构造真实 builtin module；
// 二次 import 恒等（缓存优先）+ init 不重跑；GC×2 后仍命中
// ---------------------------------------------------------------------------
TEST_CASE("Import.BuiltinRoot", "[ops]")
{
    OpsTestFixture f(false); // 不预装 builtin——本用例经 biu_import 装配

    g_importBuiltinCalls = 0;

    biu_object *m1 = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "builtin"), importBuiltinFn);
    REQUIRE(m1 != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(g_importBuiltinCalls == 1);
    CHECK(f.ctx.builtins == (biu_ptr)m1); // init 装配后锚点 = 被 import 的 module

    // module 布局：body[0] = 名、16 个变量、type = builtin.Module
    CHECK(bytesEqCStr(biu_slot_ptr(m1->body[BIU_MODULE_NAME_FIELD]), "builtin"));
    CHECK(f.moduleVarCount(m1) == 27); // 27 个 builtin 导出变量（builtin_var_enum.h）
    biu_ptr moduleType = f.closureVar(m1, "Module");
    CHECK(m1->type == moduleType);
    CHECK(((biu_ptr)m1)->gcInfo.unpin == true); // 缓存可用 → 静止 unpin（经根表可达）

    // canonical 锚点优先：二次 import 恒等且 init 不重跑
    biu_object *m2 = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "builtin"), importBuiltinFn);
    REQUIRE(m2 == m1);
    CHECK(g_importBuiltinCalls == 1);
    CHECK(f.ctx.builtins == (biu_ptr)m1);

    // GC×2 后 module 经 moduleCache 根表保活 → 三次 import 仍命中恒等
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    biu_object *m3 = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "builtin"), importBuiltinFn);
    REQUIRE(m3 == m1);
    CHECK(g_importBuiltinCalls == 1);
    CHECK(f.ctx.builtins == (biu_ptr)m1);
}

// ---------------------------------------------------------------------------
// Import.BuiltinAnchorCanonical：已有合法 ctx->builtins 时，根 builtin import 必须
// 直接复用 canonical 锚点；不执行 init、不改锚点/类型对象，并同步 moduleCache。
// ---------------------------------------------------------------------------
TEST_CASE("Import.BuiltinAnchorCanonical", "[ops]")
{
    OpsTestFixture f;
    biu_bytes *name = makeBytes(f.state, "builtin");
    biu_ptr anyBefore = f.closureVar(f.builtinMod, "Any");
    biu_ptr intBefore = f.closureVar(f.builtinMod, "Int");
    biu_ptr symbolsBefore = f.ctx.operatorSymbols;
    bool unpinBefore = ((biu_ptr)f.builtinMod)->gcInfo.unpin;
    g_importBuiltinCalls = 0;

    biu_ptr m1 = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    REQUIRE(m1 != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(m1 == (biu_ptr)f.builtinMod);
    CHECK(f.ctx.builtins == (biu_ptr)f.builtinMod);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(f.closureVar(f.builtinMod, "Any") == anyBefore);
    CHECK(f.closureVar(f.builtinMod, "Int") == intBefore);
    CHECK(f.ctx.operatorSymbols == symbolsBefore);
    CHECK(((biu_ptr)f.builtinMod)->gcInfo.unpin == unpinBefore);
    CHECK(biu_module_cache_get(&f.ctx, name) == f.builtinMod);

    // 再次 import 仍返回同一锚点；模块缓存仅作为索引保持同一对象。
    biu_ptr m2 = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    REQUIRE(m2 == m1);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(f.ctx.builtins == (biu_ptr)f.builtinMod);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_module_cache_get(&f.ctx, name) == f.builtinMod);
    REQUIRE(f.ctx.builtins == (biu_ptr)f.builtinMod);
    CHECK(g_importBuiltinCalls == 0);
}

// ---------------------------------------------------------------------------
// Import.BuiltinAnchorOverridesStaleCache：moduleCache 中已有旧 builtin 条目时，
// import 仍以 ctx->builtins 为准，并把缓存索引校正到 canonical 实例。
// ---------------------------------------------------------------------------
TEST_CASE("Import.BuiltinAnchorOverridesStaleCache", "[ops]")
{
    OpsTestFixture f;
    biu_bytes *name = makeBytes(f.state, "builtin");
    biu_object *stale = createGCObject(f.state, true, nullptr, nullptr, 2);
    stale->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(stale, BIU_MODULE_NAME_FIELD, (biu_ptr)name, FIELD_TAG_COMMON);
    REQUIRE(biu_module_cache_put(&f.ctx, stale));
    REQUIRE(biu_module_cache_get(&f.ctx, name) == stale);

    g_importBuiltinCalls = 0;
    biu_ptr got = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    REQUIRE(got != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(got == (biu_ptr)f.builtinMod);
    CHECK(f.ctx.builtins == (biu_ptr)f.builtinMod);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(biu_module_cache_get(&f.ctx, name) == f.builtinMod);
}

// ---------------------------------------------------------------------------
// Import.BuiltinAnchorCacheUnavailable：moduleCache 缺失（降级路径）时，已有
// canonical builtin 仍直接返回；不新建 module、不重新初始化、不分配堆对象。
// ---------------------------------------------------------------------------
TEST_CASE("Import.BuiltinAnchorCacheUnavailable", "[ops]")
{
    OpsTestFixture f;
    biu_bytes *name = makeBytes(f.state, "builtin");
    biu_object *anchor = (biu_object *)f.ctx.builtins;
    REQUIRE(anchor == f.builtinMod);
    f.ctx.moduleCache = nullptr;
    g_importBuiltinCalls = 0;
    size_t heapBefore = f.gcHeapUsed();

    biu_ptr got = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    REQUIRE(got != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(got == (biu_ptr)anchor);
    CHECK(f.ctx.builtins == (biu_ptr)anchor);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(f.gcHeapUsed() == heapBefore);
}

// ---------------------------------------------------------------------------
// Import.BuiltinAnchorMalformed：ctx->builtins 非空但不是合法 builtin module 时
// 必须失败；不得创建/初始化第二个 builtin。
// ---------------------------------------------------------------------------
TEST_CASE("Import.BuiltinAnchorMalformed", "[ops]")
{
    OpsTestFixture f;
    biu_bytes *name = makeBytes(f.state, "builtin");
    biu_ptr realAnchor = (biu_ptr)f.builtinMod;
    g_importBuiltinCalls = 0;

    // 非 module 对象
    biu_bytes *bad = makeBytes(f.state, "not-a-module");
    f.ctx.builtins = (biu_ptr)bad;
    f.ctx.exception = nullptr;
    biu_ptr got = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    CHECK(got == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(f.ctx.builtins == (biu_ptr)bad);

    // 合法 module 但名字不是 builtin
    biu_object *wrong = createGCObject(f.state, true, nullptr, nullptr, 2);
    wrong->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(wrong, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "other"),
                     FIELD_TAG_COMMON);
    f.ctx.builtins = (biu_ptr)wrong;
    f.ctx.exception = nullptr;
    got = biu_import(&f.ctx, nullptr, name, importBuiltinFn);
    CHECK(got == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_importBuiltinCalls == 0);
    CHECK(f.ctx.builtins == (biu_ptr)wrong);

    f.ctx.builtins = realAnchor;
    f.ctx.exception = nullptr;
}

// ---------------------------------------------------------------------------
// Import.DirModuleAndChain：mod_init == NULL → 目录型空白 module（空 closure +
// builtin.Module 锚点）；逐级 a.b.c 全名拼接；缓存命中恒等；GC 后仍可探测
// ---------------------------------------------------------------------------
TEST_CASE("Import.DirModuleAndChain", "[ops]")
{
    OpsTestFixture f;

    // 根模块 import（base NULL）：完整名 = name
    biu_object *a = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "a"), nullptr);
    REQUIRE(a != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(a->body[BIU_MODULE_NAME_FIELD]), "a"));
    CHECK(a->type == f.closureVar(f.builtinMod, "Module")); // builtin.Module 锚点
    CHECK(f.moduleVarCount(a) == 0);                        // 空 closure

    // 逐级子模块：b = import(a, "b") → 全名 "a.b"；c = import(b, "c") → "a.b.c"
    biu_object *b = (biu_object *)biu_import(&f.ctx, (biu_ptr)a, makeBytes(f.state, "b"), nullptr);
    REQUIRE(b != nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(b->body[BIU_MODULE_NAME_FIELD]), "a.b"));
    biu_object *c = (biu_object *)biu_import(&f.ctx, (biu_ptr)b, makeBytes(f.state, "c"), nullptr);
    REQUIRE(c != nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(c->body[BIU_MODULE_NAME_FIELD]), "a.b.c"));

    // 缓存命中恒等（同 base 同 name 重复 import → 同一实例）
    CHECK(biu_import(&f.ctx, (biu_ptr)a, makeBytes(f.state, "b"), nullptr) == (biu_ptr)b);
    CHECK(biu_import(&f.ctx, nullptr, makeBytes(f.state, "a"), nullptr) == (biu_ptr)a);

    // 子模块探测：get(a, "b") 命中缓存子模块（优先于变量——空 closure 无同名变量）
    CHECK(biu_get(&f.ctx, (biu_ptr)a, makeBytes(f.state, "b")) == (biu_ptr)b);
    CHECK(f.ctx.exception == nullptr);

    // GC×2：整链经 moduleCache 保活，探测与 import 仍恒等
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)a, makeBytes(f.state, "b")) == (biu_ptr)b);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_import(&f.ctx, (biu_ptr)a, makeBytes(f.state, "b"), nullptr) == (biu_ptr)b);
    // 探测只覆盖直接子模块层：get(a, "c") 以全名 "a.c" 探测（缓存树仅 a→b→c 路径）
    // → 子模块 miss → 回落到模块变量（空 closure）→ NULL + error；改由 b 层探测命中
    CHECK(biu_get(&f.ctx, (biu_ptr)a, makeBytes(f.state, "c")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)b, makeBytes(f.state, "c")) == (biu_ptr)c);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// Import.PackageLevelChain：package 层作为链根 → 跨包同名 module 互不共享
//（docs/runtime/call.md §3.1、docs/grammar/import.md §5；修复「运行期模块名不含包名」）
// ---------------------------------------------------------------------------
TEST_CASE("Import.PackageLevelChain", "[ops]")
{
    OpsTestFixture f;

    // 两个 package（目录型空白 module），各自下挂同名叶段 "mod"
    biu_object *pkgA = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "pkgA"), nullptr);
    REQUIRE(pkgA != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(pkgA->body[BIU_MODULE_NAME_FIELD]), "pkgA"));
    biu_object *pkgB = (biu_object *)biu_import(&f.ctx, nullptr, makeBytes(f.state, "pkgB"), nullptr);
    REQUIRE(pkgB != nullptr);
    CHECK(pkgA != pkgB);

    // 叶段同名 → 完整名不同（规范名含 package 首段）→ 两个独立实例
    biu_object *modA = (biu_object *)biu_import(&f.ctx, (biu_ptr)pkgA, makeBytes(f.state, "mod"), nullptr);
    REQUIRE(modA != nullptr);
    biu_object *modB = (biu_object *)biu_import(&f.ctx, (biu_ptr)pkgB, makeBytes(f.state, "mod"), nullptr);
    REQUIRE(modB != nullptr);
    CHECK(modA != modB);
    CHECK(bytesEqCStr(biu_slot_ptr(modA->body[BIU_MODULE_NAME_FIELD]), "pkgA.mod"));
    CHECK(bytesEqCStr(biu_slot_ptr(modB->body[BIU_MODULE_NAME_FIELD]), "pkgB.mod"));

    // 缓存命中各自独立：同 base 同 name 恒等，且不串味
    CHECK(biu_import(&f.ctx, (biu_ptr)pkgA, makeBytes(f.state, "mod"), nullptr) == (biu_ptr)modA);
    CHECK(biu_import(&f.ctx, (biu_ptr)pkgB, makeBytes(f.state, "mod"), nullptr) == (biu_ptr)modB);

    // 子模块探测不串味：get(pkgA, "mod") = modA（不是 modB），get(pkgB, "mod") = modB
    CHECK(biu_get(&f.ctx, (biu_ptr)pkgA, makeBytes(f.state, "mod")) == (biu_ptr)modA);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)pkgB, makeBytes(f.state, "mod")) == (biu_ptr)modB);
    CHECK(f.ctx.exception == nullptr);

    // GC×2：两条路径均经 moduleCache 保活
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)pkgA, makeBytes(f.state, "mod")) == (biu_ptr)modA);
    CHECK(biu_get(&f.ctx, (biu_ptr)pkgB, makeBytes(f.state, "mod")) == (biu_ptr)modB);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// Import.InvalidAndDegrade：非法名 / 非法 base_mod → error；moduleCache 缺失（降级）
// → 每次新建、返回对象保持 pin=true（防悬垂）
// ---------------------------------------------------------------------------
TEST_CASE("Import.InvalidAndDegrade", "[ops]")
{
    OpsTestFixture f;

    // 非法名：NULL / 空 / 含 '.' / 非 bytes
    CHECK(biu_import(&f.ctx, nullptr, nullptr, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_import(&f.ctx, nullptr, makeBytes(f.state, ""), nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_import(&f.ctx, nullptr, makeBytes(f.state, "a.b"), nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_tuple *t = createGCTuple(f.state, true, 0);
    CHECK(biu_import(&f.ctx, nullptr, (biu_bytes *)t, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非法 base_mod：非 module（bytes / 普通实例）
    CHECK(biu_import(&f.ctx, (biu_ptr)makeBytes(f.state, "b"), makeBytes(f.state, "x"), nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_object *cls = f.mkTestClass("C", {});
    biu_object *inst = f.mkInstance(cls, 0);
    CHECK(biu_import(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "x"), nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // module 对象但缺名（body[0] 空）→ error
    biu_object *noName = createGCObject(f.state, true, nullptr, nullptr, 2);
    noName->extendType = BIU_MODULE_EXTEND_TYPE;
    CHECK(biu_import(&f.ctx, (biu_ptr)noName, makeBytes(f.state, "x"), nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // ctx == NULL → NULL
    CHECK(biu_import(nullptr, nullptr, makeBytes(f.state, "x"), nullptr) == nullptr);

    // 降级：moduleCache 缺失（此处置 NULL）→ put 失败 → 每次新建、pin=true 返回
    runtime_ctx degraded = f.ctx;
    degraded.moduleCache = nullptr;
    degraded.callerFrame = nullptr;
    degraded.exception = nullptr;
    biu_object *d1 = (biu_object *)biu_import(&degraded, nullptr, makeBytes(f.state, "x"), nullptr);
    REQUIRE(d1 != nullptr);
    REQUIRE(degraded.exception == nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(d1->body[BIU_MODULE_NAME_FIELD]), "x"));
    CHECK(d1->type == f.closureVar(f.builtinMod, "Module")); // 目录型锚点仍装配
    CHECK(((biu_ptr)d1)->gcInfo.unpin == false);             // 降级保活：保持 pin=true

    // 无去重：二次 import 新建不同实例（均 pin）
    biu_object *d2 = (biu_object *)biu_import(&degraded, nullptr, makeBytes(f.state, "x"), nullptr);
    REQUIRE(d2 != nullptr);
    CHECK(d2 != d1);
    CHECK(((biu_ptr)d2)->gcInfo.unpin == false);

    // GC×2（pin 对象存活）：d1 仍可达、body[0] 完好
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(((biu_ptr)d1)->gcInfo.unpin == false);
    CHECK(bytesEqCStr(biu_slot_ptr(d1->body[BIU_MODULE_NAME_FIELD]), "x"));
}

// ---------------------------------------------------------------------------
// Get.TypeSpecClassRawByName：type_spec 对象本身作为 by-name 读目标——raw 为 class
// → 目标替换视同原始 class 对象解析（核心槽 / 类级成员 / 实例成员不可见 / miss
// error 与 get(raw, name) 逐项等价，读 raw 存储）；spec 无独立成员存储
// ---------------------------------------------------------------------------
TEST_CASE("Get.TypeSpecClassRawByName", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_bytes *stampVal = makeBytes(f.state, "class-level");
    biu_object *r = f.mkTestClass("Test.Gen", {{"x", (biu_ptr)boolObj}},
                                  {{"stamp", (biu_ptr)stampVal}});
    biu_object *spec = f.mkSpec(r, {{(biu_ptr)boolObj}}); // List<Int>-式特化对象

    // 元表核心槽 __name：目标替换读 raw 存储（与 get(r, __name) 同一指针）
    biu_ptr nm = biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "__name"));
    REQUIRE(nm != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(bytesEqCStr(nm, "Test.Gen"));
    biu_ptr nmRaw = biu_get(&f.ctx, (biu_ptr)r, makeBytes(f.state, "__name"));
    REQUIRE(nmRaw != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(nm == nmRaw);

    // 类级成员 stamp：同样落 raw body[8+]
    biu_ptr st = biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "stamp"));
    REQUIRE(st != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(st == (biu_ptr)stampVal);
    biu_ptr stRaw = biu_get(&f.ctx, (biu_ptr)r, makeBytes(f.state, "stamp"));
    REQUIRE(stRaw != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(st == stRaw);

    // 实例成员 x：spec 是类型对象非实例——class 目标定位不查实例表 → 两路均 error
    CHECK(biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)r, makeBytes(f.state, "x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // miss：两路 error 一致
    CHECK(biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "nope")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)r, makeBytes(f.state, "nope")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Get.TypeSpecNonClassRaw：type_spec 的 raw 非 class（枚举 / 普通实例）→ by-name
// 与 fast 两条读路径均 error（无可穿透的实际类，biu_class_of 返回 NULL）
// ---------------------------------------------------------------------------
TEST_CASE("Get.TypeSpecNonClassRaw", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");

    // raw = Bool 枚举
    biu_object *specE = f.mkSpec(boolObj, {{(biu_ptr)boolObj}});
    CHECK(biu_get(&f.ctx, (biu_ptr)specE, makeBytes(f.state, "__name")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)specE, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)specE, 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // raw = 普通实例
    biu_object *plain = f.mkTestClass("Test.Plain", {});
    biu_object *inst = f.mkInstance(plain, 1);
    biu_object *specI = f.mkSpec(inst, {{(biu_ptr)boolObj}});
    CHECK(biu_get(&f.ctx, (biu_ptr)specI, makeBytes(f.state, "anything")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)specI, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// GetFast.TypeSpecClassRawPenetration：get_fast 对 type_spec 目标与 by-name 同走
// 目标替换——raw 为 class → 后续槽直读按 raw 执行（fast(spec, i) ≡ fast(raw, i)：
// i 为 raw body 槽序 0..7 核心 + 8+ 类成员，越界按 raw->size）；spec 自身内部槽
// （args/raw）不经 fast 开放；iface data = spec 的 fast 读 vTable 坐标落 raw 布局
// ---------------------------------------------------------------------------
TEST_CASE("GetFast.TypeSpecClassRawPenetration", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_bytes *stampVal = makeBytes(f.state, "class-level");
    biu_object *r = f.mkTestClass("Test.Gen", {}, {{"stamp", (biu_ptr)stampVal}});
    biu_object *spec = f.mkSpec(r, {{(biu_ptr)boolObj}}); // List<Int>-式特化对象
    REQUIRE(r->size == BIU_CLASS_MEMBERS_BASE + 1); // 7 核心 + 1 类级成员
    REQUIRE(spec->size == 2); // spec 自身仅 args/raw 两槽

    // fast(spec, i) 与 fast(raw, i) 逐槽等价（内容指针相等、错误状态一致，含空槽）
    for (size_t i = 0; i < r->size; ++i)
    {
        biu_ptr sv = biu_get_fast(&f.ctx, (biu_ptr)spec, i);
        bool sErr = f.ctx.exception != nullptr;
        biu_ptr rv = biu_get_fast(&f.ctx, (biu_ptr)r, i);
        bool rErr = f.ctx.exception != nullptr;
        CHECK(sv == rv);
        CHECK(sErr == rErr);
    }

    // 槽 0（核心 __name）：读 raw body[0] 存储（类名）
    biu_ptr nm = biu_get_fast(&f.ctx, (biu_ptr)spec, BIU_CLASS_NAME_FIELD);
    REQUIRE(nm != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(bytesEqCStr(nm, "Test.Gen"));

    // 槽 8（类级成员 stamp）：读 raw body[8] 值
    biu_ptr st = biu_get_fast(&f.ctx, (biu_ptr)spec, BIU_CLASS_MEMBERS_BASE);
    REQUIRE(st != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(st == (biu_ptr)stampVal);

    // 槽位映射与 by-name 一致：fast(spec, 8) == get(spec, "stamp")
    biu_ptr stByName = biu_get(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "stamp"));
    REQUIRE(stByName != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(st == stByName);

    // 越界按 raw->size（非 spec size 2）：两路同 error
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)spec, r->size) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get_fast(&f.ctx, (biu_ptr)r, r->size) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // iface data = spec：vTable 坐标 = raw class 布局——field_index[0] = 8 → 读 raw
    // body[8]（不经 spec 自身 2 槽）；平行 by-name 穿透递归到 get(spec, "stamp")
    biu_iface *iv = f.mkIface(spec, {BIU_CLASS_MEMBERS_BASE});
    biu_ptr ivVal = biu_get_fast(&f.ctx, (biu_ptr)iv, 0);
    REQUIRE(ivVal != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(ivVal == (biu_ptr)stampVal);
    biu_ptr ivByName = biu_get(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "stamp"));
    REQUIRE(ivByName != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(ivByName == (biu_ptr)stampVal);
}

// ---------------------------------------------------------------------------
// Set.TypeSpecReadonly：type_spec 对象本身写只读——biu_set（任意名）与 biu_set_fast
// （槽 0/1）均拒绝且槽未变；iface 穿透（data = spec）写同样按 data 只读拒绝
// ---------------------------------------------------------------------------
TEST_CASE("Set.TypeSpecReadonly", "[ops]")
{
    OpsTestFixture f;

    biu_object *boolObj = (biu_object *)f.closureVar(f.builtinMod, "Bool");
    biu_bytes *v0 = makeBytes(f.state, "v0");
    biu_object *r = f.mkTestClass("Test.Gen", {}, {{"stamp", (biu_ptr)v0}});
    biu_object *spec = f.mkSpec(r, {{(biu_ptr)boolObj}});
    biu_bytes *nv = makeBytes(f.state, "v1");

    // by-name：内部类型对象只读（extendType != 0 且非 module）——名不必存在
    biu_set(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "__name"), (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);
    biu_set(&f.ctx, (biu_ptr)spec, makeBytes(f.state, "stamp"), (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);

    // fast：槽 0 / 1 拒绝
    biu_set_fast(&f.ctx, (biu_ptr)spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);
    biu_set_fast(&f.ctx, (biu_ptr)spec, BIU_TYPE_SPEC_RAW_FIELD, (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);

    // 槽未变：raw 指针与分层实参完好（直读 spec 内部槽——fast 已穿透到 raw class，
    // 不复核 spec 内部布局）
    CHECK(biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)r);
    CHECK(biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]) != nullptr);
    CHECK(biu_slot_ptr(r->body[BIU_CLASS_MEMBERS_BASE]) == (biu_ptr)v0);

    // iface 穿透（data = spec）：穿透写按 data 只读拒绝
    biu_iface *iv = f.mkIface(spec, {0});
    biu_set(&f.ctx, (biu_ptr)iv, makeBytes(f.state, "stamp"), (biu_ptr)nv);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(r->body[BIU_CLASS_MEMBERS_BASE]) == (biu_ptr)v0); // 槽仍未变
}

// ---------------------------------------------------------------------------
// 比较协议求值（ops.h §6 / biu_compare）：六个比较运算符 → Compare 分派 →
// builtin.Int 结果符号 → builtin.Bool.True / False 符号量
// ---------------------------------------------------------------------------
namespace
{
    // Compare 实现的调用记录（按类方法调用：2 个位置实参 = 左、右操作数）
    struct CmpRecord
    {
        int calls = 0;
        biu_ptr callee = nullptr;
        biu_ptr selfSlot = nullptr;
        size_t argCount = 0;
        biu_ptr arg0 = nullptr;
        biu_ptr arg1 = nullptr;
    };
    CmpRecord g_cmp;
    int g_cmpSign = 0;          // Compare 返回值的符号（-1 / 0 / +1）
    int g_cmpMode = 0;          // 0 = 正常 Int；1 = native；2 = True 符号；3 = 载荷非法 Int

    biu_ptr mockCompare(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        biu_object *fn = (biu_object *)callee;
        biu_tuple *a = (biu_tuple *)args;
        g_cmp.calls++;
        g_cmp.callee = callee;
        g_cmp.selfSlot = fn != nullptr ? biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_FIELD]) : nullptr;
        g_cmp.argCount = a != nullptr ? a->size : 0;
        g_cmp.arg0 = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        g_cmp.arg1 = (a != nullptr && a->size > 1) ? a->value[1] : nullptr;

        if (g_cmpMode == 1)
            return (biu_ptr)createGCNative(ctx->state, true, 0);
        if (g_cmpMode == 2)
            return biu_builtin_var(ctx, "True");
        if (g_cmpMode == 3)
        {
            // builtin.Int 实例 + 非法载荷（size 超出容量）→ biu_int_impl_of 应拒绝
            biu_bytes *payload = createGCBytes(ctx->state, true, sizeof(biu_int_impl));
            ((biu_int_impl *)payload->value)->size = 5;
            biu_object *inst = createGCObject(ctx->state, true, biu_int_class(ctx), nullptr, 1);
            object_set_field(inst, BIU_INT_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
            unpinGCItem(payload);
            unpinGCItem(inst);
            return (biu_ptr)inst;
        }
        return biu_int_from_i64(ctx, g_cmpSign);
    }

    // 比较用例的装配辅助（真实 builtin module：Operator / Bool / True / False / Int 均可用）
    struct CmpSetup
    {
        OpsTestFixture &f;
        biu_object *selfVar; // 不带名字的 type_var = Self
        biu_object *implFn;  // Compare 实现（函数对象，类级共享条目）

        explicit CmpSetup(OpsTestFixture &fixture) : f(fixture), selfVar(nullptr), implFn(nullptr)
        {
            biu_object *typeVarType = (biu_object *)f.closureVar(f.builtinMod, "TypeVar");
            selfVar = createGCObject(f.state, true, (biu_ptr)typeVarType, nullptr, 1);
            selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

            // 参数描述对象：2 个无约束（Any）参数——与 Compare 的操作数表一致
            biu_ptr anyT = f.closureVar(f.builtinMod, "Any");
            biu_tuple *params = createGCTuple(f.state, true, 2 * BIU_PARAM_STRIDE);
            params->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)makeBytes(f.state, "left");
            params->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;
            params->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)makeBytes(f.state, "right");
            params->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;

            // 函数描述对象（type_sys.md §2）：type → builtin.Func、extendType = FUNC
            biu_object *desc = createGCObject(f.state, true, f.closureVar(f.builtinMod, "Func"), nullptr, 6);
            desc->extendType = BIU_FUNC_EXTEND_TYPE;
            object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(f.state, "Compare"), FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_PTR_FIELD,
                             (biu_ptr)createGCNative(f.state, true, (uintptr_t)mockCompare), FIELD_TAG_COMMON);
            // body[4] 返回值约束（docs/runtime/call.md §4 第 9 步）：夹具不关心返回类型 → Any
            // （NULL 会表示严格 builtin.None，与本实现不符）。
            object_set_field(desc, BIU_FUNC_RET_FIELD, anyT, FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
            // 函数对象（layout.md §5.1）：self 槽留空（类方法条目由代码生成写 self；
            // 本用例锁定「分派不改写 self 槽」）
            implFn = createGCObject(f.state, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
        }

        // builtin.Operator 枚举成员符号（真实对象，名字为完整类型名）
        biu_ptr opSym(const char *shortName)
        {
            biu_ptr enumPtr = f.closureVar(f.builtinMod, "Operator");
            biu_tuple *syms = (biu_tuple *)biu_slot_ptr(((biu_object *)enumPtr)->body[BIU_ENUM_SYMBOLS_FIELD]);
            for (size_t i = 0; i < syms->size; ++i)
            {
                biu_ptr sym = syms->value[i];
                biu_ptr name = biu_slot_ptr(((biu_object *)sym)->body[BIU_SYMBOL_NAME_FIELD]);
                if (bytesEqCStr(name, (std::string("builtin.Operator.") + shortName).c_str()))
                    return sym;
            }
            FAIL("builtin.Operator 缺成员 " << shortName);
            return nullptr;
        }

        // class + __op_table（16 槽）：仅给的槽位填 op_impl_list 组 (Self, Self, implFn)；
        // otherAny = true 时把「另一侧」约束改为 Any（供反射用例：另一操作数是别的类）
        biu_object *mkClassWithCmp(int slot, bool otherAny = false)
        {
            biu_object *cls = createGCObject(f.state, true, f.closureVar(f.builtinMod, "Class"), nullptr,
                                             BIU_CLASS_MEMBERS_BASE);
            cls->extendType = BIU_CLASS_EXTEND_TYPE;
            object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)makeBytes(f.state, "Cmp"), FIELD_TAG_COMMON);
            if (slot >= 0)
            {
                biu_tuple *table = createGCTuple(f.state, true, BIU_OP_COUNT);
                biu_tuple *group = createGCTuple(f.state, true, BIU_OP_IMPL_STRIDE);
                group->value[BIU_OP_IMPL_LEFT_OFF] =
                    otherAny ? f.closureVar(f.builtinMod, "Any") : (biu_ptr)selfVar;
                group->value[BIU_OP_IMPL_RIGHT_OFF] = (biu_ptr)selfVar;
                group->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)implFn;
                table->value[slot] = (biu_ptr)group;
                object_set_field(cls, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
            }
            return cls;
        }

        biu_object *mkInst(biu_object *cls)
        {
            return createGCObject(f.state, true, (biu_ptr)cls, nullptr, 0);
        }

        biu_ptr trueSym() { return f.closureVar(f.builtinMod, "True"); }
        biu_ptr falseSym() { return f.closureVar(f.builtinMod, "False"); }
        biu_ptr boolType() { return f.closureVar(f.builtinMod, "Bool"); }
    };

    // 独立运算符符号量（不依赖 builtin.Operator；用于非法 op 用例）
    static biu_object *mkStandaloneOpSymbol(GCState *state, const char *fullName)
    {
        biu_object *sym = createGCObject(state, true, nullptr, nullptr, 2);
        sym->extendType = BIU_SYMBOL_EXTEND_TYPE;
        object_set_field(sym, BIU_SYMBOL_NAME_FIELD, (biu_ptr)makeBytes(state, fullName), FIELD_TAG_COMMON);
        return sym;
    }
} // namespace

TEST_CASE("Compare.TruthTable", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14); // __op_table[14] = Compare
    biu_object *x = s.mkInst(cls);
    biu_object *y = s.mkInst(cls);

    // 六符 × 三符号 → True/False（Compare 返回 builtin.Int，符号即载荷 size 的符号）
    const char *names[6] = {"LT", "LE", "GT", "GE", "EQ", "NEQ"};
    for (int k = 0; k < 6; ++k)
    {
        biu_ptr op = s.opSym(names[k]);
        for (int signIndex = 0; signIndex < 3; ++signIndex)
        {
            static const int signs[3] = {-1, 0, 1};
            g_cmp = CmpRecord{};
            g_cmpMode = 0;
            g_cmpSign = signs[signIndex];
            biu_ptr r = biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y);
            INFO(names[k] << " sign=" << g_cmpSign);
            REQUIRE(r != nullptr);
            CHECK(f.ctx.exception == nullptr);
            bool expectTrue = false;
            switch (k)
            {
            case 0:
                expectTrue = g_cmpSign < 0;
                break;
            case 1:
                expectTrue = g_cmpSign <= 0;
                break;
            case 2:
                expectTrue = g_cmpSign > 0;
                break;
            case 3:
                expectTrue = g_cmpSign >= 0;
                break;
            case 4:
                expectTrue = g_cmpSign == 0;
                break;
            default:
                expectTrue = g_cmpSign != 0;
                break;
            }
            CHECK(r == (expectTrue ? s.trueSym() : s.falseSym()));
            // 结果就是 builtin.Bool 的符号量（bool 枚举成员 / Symbol 元类型实例）
            CHECK(biu_obj_is_type(&f.ctx, r, s.boolType()));
        }
    }
}

TEST_CASE("Compare.DispatchShape", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14);
    biu_object *x = s.mkInst(cls);
    biu_object *y = s.mkInst(cls);
    biu_ptr op = s.opSym("EQ");

    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    g_cmpSign = 0;
    biu_ptr r = biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y);
    REQUIRE(r != nullptr);
    CHECK(r == s.trueSym());

    // 分派形态：恰好一次调用、2 个位置实参、顺序 =（左, 右）、self 槽未被改写
    CHECK(g_cmp.calls == 1);
    CHECK(g_cmp.argCount == 2);
    CHECK(g_cmp.arg0 == (biu_ptr)x);
    CHECK(g_cmp.arg1 == (biu_ptr)y);
    CHECK(g_cmp.selfSlot == nullptr); // 类级共享条目：分派不改写 self 槽
    CHECK(biu_slot_ptr(((biu_object *)s.implFn)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);

    // 两侧同类型：左表命中即可，reflection 不参与（仍只调用一次）
    g_cmp = CmpRecord{};
    REQUIRE(biu_compare(&f.ctx, op, (biu_ptr)y, (biu_ptr)x) != nullptr);
    CHECK(g_cmp.calls == 1);
    CHECK(g_cmp.arg0 == (biu_ptr)y);
    CHECK(g_cmp.arg1 == (biu_ptr)x);
}

TEST_CASE("Compare.ReflectRightTable", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    // 反射用例：右操作数的表命中（组内右槽 = Self），另一侧约束写 Any（左操作数是别的类）
    biu_object *withTable = s.mkClassWithCmp(14, /*otherAny=*/true);
    biu_object *plain = s.mkClassWithCmp(-1); // 无 __op_table
    biu_object *x = s.mkInst(plain);          // 左操作数无表 → 反射到右操作数
    biu_object *y = s.mkInst(withTable);

    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    g_cmpSign = 1;
    biu_ptr r = biu_compare(&f.ctx, s.opSym("GT"), (biu_ptr)x, (biu_ptr)y);
    REQUIRE(r != nullptr);
    CHECK(r == s.trueSym());
    CHECK(g_cmp.calls == 1);
    CHECK(g_cmp.argCount == 2);
    CHECK(g_cmp.arg0 == (biu_ptr)x); // 实参顺序仍是（左, 右），反射只影响检索的表
    CHECK(g_cmp.arg1 == (biu_ptr)y);
}

TEST_CASE("Compare.OpValidation", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14);
    biu_object *x = s.mkInst(cls);
    biu_object *y = s.mkInst(cls);

    auto expectFail = [&](biu_ptr op) {
        g_cmp = CmpRecord{};
        g_cmpMode = 0;
        f.ctx.exception = nullptr;
        CHECK(biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_cmp.calls == 0); // 未进入分派
    };

    expectFail(nullptr);                                        // 缺 op
    expectFail((biu_ptr)makeBytes(f.state, "LT"));              // 非运算符对象
    expectFail((biu_ptr)mkStandaloneOpSymbol(f.state, "LT"));    // 短名不认
    expectFail(s.opSym("Add"));                                 // 非比较运算符
    expectFail(s.opSym("Compare"));                             // 协议本身不受理
}

TEST_CASE("Compare.OperandValidation", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14);
    biu_object *x = s.mkInst(cls);
    biu_ptr eq = s.opSym("EQ");
    biu_ptr neq = s.opSym("NEQ");
    biu_ptr lt = s.opSym("LT");

    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    CHECK(biu_compare(&f.ctx, eq, nullptr, (biu_ptr)x) == s.falseSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)x, nullptr) == s.falseSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_compare(&f.ctx, eq, nullptr, nullptr) == s.trueSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_compare(&f.ctx, neq, nullptr, (biu_ptr)x) == s.trueSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 0); // None 的判等直接按身份，不进入 Compare

    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, lt, nullptr, (biu_ptr)x) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, lt, (biu_ptr)x, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_cmp.calls == 0);
}

TEST_CASE("Compare.ResultMustBeInt", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14);
    biu_object *x = s.mkInst(cls);
    biu_object *y = s.mkInst(cls);
    biu_ptr op = s.opSym("EQ");

    // Compare 返回 non-Int（native）→ 置错
    g_cmp = CmpRecord{};
    g_cmpMode = 1;
    CHECK(biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // Compare 返回 Bool 符号量（非 Int）→ 置错
    g_cmpMode = 2;
    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // Compare 返回 builtin.Int 但载荷非法（size 超容量）→ 置错
    g_cmpMode = 3;
    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Compare.NoImplAndBuiltinInt", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *plain = s.mkClassWithCmp(-1);
    biu_object *x = s.mkInst(plain);
    biu_object *y = s.mkInst(plain);
    biu_ptr op = s.opSym("LT");

    // 两侧都无 __op_table → 分派失败
    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    CHECK(biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // builtin.Int 已装配 Compare（14 个原生实现之一）→ 两个 Int 可直接比较，
    // 1 < 2 返回 builtin.Bool.True
    biu_ptr i1 = biu_int_from_i64(&f.ctx, 1);
    REQUIRE(i1 != nullptr);
    pinGCItem(f.state, i1);
    biu_ptr i2 = biu_int_from_i64(&f.ctx, 2);
    REQUIRE(i2 != nullptr);
    pinGCItem(f.state, i2);
    f.ctx.exception = nullptr;
    biu_ptr lt = biu_compare(&f.ctx, op, i1, i2);
    REQUIRE(lt != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(lt == biu_builtin_var(&f.ctx, "True"));
    unpinGCItem(i1);
    unpinGCItem(i2);
}

TEST_CASE("Compare.IdentityFallback", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *plainCls = s.mkClassWithCmp(-1);
    biu_object *x = s.mkInst(plainCls);
    biu_object *y = s.mkInst(plainCls);
    biu_ptr eq = s.opSym("EQ");
    biu_ptr neq = s.opSym("NEQ");
    biu_ptr lt = s.opSym("LT");

    g_cmp = CmpRecord{};
    g_cmpMode = 0;

    // 无 Compare：同一对象相等、不同对象不相等（不按内容比较）。
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)x, (biu_ptr)x) == s.trueSym());
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)x, (biu_ptr)y) == s.falseSym());
    CHECK(biu_compare(&f.ctx, neq, (biu_ptr)x, (biu_ptr)x) == s.falseSym());
    CHECK(biu_compare(&f.ctx, neq, (biu_ptr)x, (biu_ptr)y) == s.trueSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 0);

    // Bool 无 Compare，但相等的 Bool 仍按身份可判。
    biu_ptr trueSym = s.trueSym();
    biu_ptr falseSym = s.falseSym();
    CHECK(biu_compare(&f.ctx, eq, trueSym, trueSym) == trueSym);
    CHECK(biu_compare(&f.ctx, eq, trueSym, falseSym) == falseSym);
    CHECK(biu_compare(&f.ctx, neq, trueSym, falseSym) == trueSym);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 0);

    // None 直接按身份：即使另一侧有 Compare 实现，也不进入分派。
    biu_object *cmpCls = s.mkClassWithCmp(14);
    biu_object *cx = s.mkInst(cmpCls);
    biu_object *cy = s.mkInst(cmpCls);
    CHECK(biu_compare(&f.ctx, eq, nullptr, nullptr) == s.trueSym());
    CHECK(biu_compare(&f.ctx, eq, nullptr, (biu_ptr)cx) == s.falseSym());
    CHECK(biu_compare(&f.ctx, neq, nullptr, (biu_ptr)cx) == s.trueSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 0);

    // 透明接口视图先解包，再比较底层对象身份。
    biu_iface *viewX1 = f.mkIface(x, {});
    biu_iface *viewX2 = f.mkIface(x, {});
    biu_iface *viewY = f.mkIface(y, {});
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)viewX1, (biu_ptr)viewX2) == s.trueSym());
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)viewX1, (biu_ptr)viewY) == s.falseSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 0);

    // 有匹配 Compare 时仍优先使用 Compare（不同对象也可判等），失败不回退。
    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    g_cmpSign = 0;
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)cx, (biu_ptr)cy) == s.trueSym());
    CHECK(biu_compare(&f.ctx, neq, (biu_ptr)cx, (biu_ptr)cy) == s.falseSym());
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_cmp.calls == 2);

    g_cmp = CmpRecord{};
    g_cmpMode = 1; // Compare 返回 native（非 builtin.Int）→ 错误必须传播
    CHECK(biu_compare(&f.ctx, eq, (biu_ptr)cx, (biu_ptr)cy) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_cmp.calls == 1);
    f.ctx.exception = nullptr;
    g_cmpMode = 0;

    // 排序比较不参与身份回退。
    g_cmp = CmpRecord{};
    CHECK(biu_compare(&f.ctx, lt, (biu_ptr)x, (biu_ptr)y) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_cmp.calls == 0);
    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, lt, nullptr, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_cmp.calls == 0);
}

TEST_CASE("Compare.RequiresBuiltin", "[ops]")
{
    // 未注册 builtin：op 可识别（按全名）但 Compare 符号 / True / False 无法解析
    OpsTestFixture f(false);
    biu_object *op = mkStandaloneOpSymbol(f.state, "builtin.Operator.LT");
    biu_object *lhs = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_object *rhs = createGCObject(f.state, true, nullptr, nullptr, 0);

    CHECK(biu_compare(&f.ctx, (biu_ptr)op, (biu_ptr)lhs, (biu_ptr)rhs) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // ctx 为 NULL → NULL（无法置错，不崩溃）
    CHECK(biu_compare(nullptr, (biu_ptr)op, (biu_ptr)lhs, (biu_ptr)rhs) == nullptr);
}

TEST_CASE("Compare.ErrorResetAndGCSurvive", "[ops]")
{
    OpsTestFixture f;
    CmpSetup s(f);
    biu_object *cls = s.mkClassWithCmp(14);
    biu_object *x = s.mkInst(cls);
    biu_object *y = s.mkInst(cls);
    biu_ptr op = s.opSym("LE");

    g_cmp = CmpRecord{};
    g_cmpMode = 0;
    g_cmpSign = 0;
    biu_ptr r1 = biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y);
    REQUIRE(r1 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(r1 == s.trueSym()); // LE 且 sign == 0 → True

    // 两周期 GC 后：builtin module（pin）与结果符号仍可解析，比较仍一致
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    g_cmp = CmpRecord{};
    g_cmpSign = -1;
    biu_ptr r2 = biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y);
    REQUIRE(r2 != nullptr);
    CHECK(r2 == s.trueSym()); // LE 且 sign == -1 → True
    g_cmpSign = 1;
    biu_ptr r3 = biu_compare(&f.ctx, op, (biu_ptr)x, (biu_ptr)y);
    REQUIRE(r3 != nullptr);
    CHECK(r3 == s.falseSym()); // LE 且 sign == 1 → False
}

// ---------------------------------------------------------------------------
// 6.2 运算符实现装饰器 `op(operator: Operator)` 的运行期躯干（ops.h §6、class.md §6.3）
// ---------------------------------------------------------------------------
TEST_CASE("Op.Marker", "[ops]")
{
    OpsTestFixture f;
    biu_ptr addSym = biu_op_symbol_at(&f.ctx, BIU_OP_POS_ADD);
    REQUIRE(addSym != nullptr);

    // 恒等：op(Operator.Add) → 该符号量
    biu_tuple *args = biu_tuple_new(&f.ctx, 1);
    REQUIRE(args != nullptr);
    biu_tuple_set(&f.ctx, (biu_ptr)args, 0, addSym);
    CHECK(biu_op_marker(&f.ctx, nullptr, (biu_ptr)args) == addSym);
    CHECK(f.ctx.exception == nullptr);

    // 实参个数 != 1 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_op_marker(&f.ctx, nullptr, (biu_ptr)f.state->emptyTuple) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 六比较符不占 __op_table 槽位 → 置错
    biu_ptr ltSym = biu_op_symbol_at(&f.ctx, BIU_OP_POS_LT);
    REQUIRE(ltSym != nullptr);
    biu_tuple_set(&f.ctx, (biu_ptr)args, 0, ltSym);
    f.ctx.exception = nullptr;
    CHECK(biu_op_marker(&f.ctx, nullptr, (biu_ptr)args) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非运算符（NULL）→ 置错
    biu_tuple_set(&f.ctx, (biu_ptr)args, 0, nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_op_marker(&f.ctx, nullptr, (biu_ptr)args) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // args 非元组 / ctx 缺失 → 置错 / NULL
    f.ctx.exception = nullptr;
    CHECK(biu_op_marker(&f.ctx, nullptr, addSym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_op_marker(nullptr, nullptr, (biu_ptr)args) == nullptr);

    // 粘性：成功的 ops 调用保留既有异常
    biu_tuple_set(&f.ctx, (biu_ptr)args, 0, addSym);
    f.ctx.exception = (biu_ptr)&f.ctx;
    CHECK(biu_op_marker(&f.ctx, nullptr, (biu_ptr)args) == addSym);
    CHECK(f.ctx.exception == (biu_ptr)&f.ctx);
    f.ctx.exception = nullptr;
}

// ---------------------------------------------------------------------------
// 7. scope 定义与字符串字面量（ops.h §7：biu_bytes_new / biu_scope_define）
//    oracle：docs/grammar/import.md §4、docs/runtime/layout.md §4
// ---------------------------------------------------------------------------
TEST_CASE("Ops.BytesNew", "[ops]")
{
    OpsTestFixture f;

    // 正常：内容复制、pin 状态由参数决定、GC 两周期后 pin=false 的可回收（值仍可读）
    biu_bytes *b = biu_bytes_new(&f.ctx, "hello", 5, true);
    REQUIRE(b != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)b)->head.type == GC_TYPE_BYTES);
    CHECK(b->size == 5);
    CHECK(memcmp(b->value, "hello", 5) == 0);

    // 空内容（data = NULL, len = 0）合法
    biu_bytes *empty = biu_bytes_new(&f.ctx, nullptr, 0, false);
    REQUIRE(empty != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(empty->size == 0);

    // 粘性：成功的 ops 调用不清除既有异常
    f.ctx.exception = (biu_ptr)&f.ctx;
    biu_bytes *again = biu_bytes_new(&f.ctx, "x", 1, false);
    REQUIRE(again != nullptr);
    CHECK(f.ctx.exception == (biu_ptr)&f.ctx);
    f.ctx.exception = nullptr;

    // 非法入参：ctx / state 缺失、data == NULL 但 len != 0
    f.ctx.exception = nullptr;
    CHECK(biu_bytes_new(nullptr, "x", 1, false) == nullptr);
    CHECK(biu_bytes_new(&f.ctx, nullptr, 3, false) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.ScopeDefine", "[ops]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"),
                     FIELD_TAG_COMMON);

    // 空变量环境（body[1] = NULL）→ 第一个变量：追加 var_desc，const 值带 FIELD_TAG_CONST
    biu_bytes *nameA = makeBytes(f.state, "A");
    REQUIRE(biu_bytes_new(&f.ctx, "A", 1, true) != nullptr); // 与 §7 一致的创建路径
    biu_object *valueA = createGCObject(f.state, true, nullptr, nullptr, 1);
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, (biu_ptr)valueA, true));
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *vd = f.findVar(mod, "A");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK((biu_ptr)biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)valueA);

    // 非 const：tag 为 COMMON（裸指针）
    biu_bytes *nameB = makeBytes(f.state, "B");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameB, nullptr, false));
    biu_tuple *vdB = f.findVar(mod, "B");
    REQUIRE(vdB != nullptr);
    CHECK(biu_field_get_tag(vdB->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_COMMON);
    CHECK(f.closureVar(mod, "B") == nullptr); // NULL = builtin.None

    // 同名重复定义 → 失败
    CHECK_FALSE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, (biu_ptr)valueA, true));
    CHECK(f.ctx.exception != nullptr);

    // 变量环境随定义增长（旧变量原样保留）
    CHECK(f.moduleVarCount(mod) == 2);
    CHECK(f.findVar(mod, "A") != nullptr);

    // 非法入参：非 module / 空名 / 非 bytes 名
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 2);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_define(&f.ctx, (biu_ptr)plain, (biu_ptr)nameA, nullptr, true));
    CHECK(f.ctx.exception != nullptr);
    biu_bytes *emptyName = makeBytes(f.state, "");
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)emptyName, nullptr, true));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)plain, nullptr, true));
    CHECK(f.ctx.exception != nullptr);

    // 读路径 tag 归一化 + 写路径拒绝覆盖 const（ops.h §7）
    f.ctx.exception = nullptr;
    biu_ptr gotA = biu_get(&f.ctx, (biu_ptr)mod, nameA);
    CHECK(gotA == (biu_ptr)valueA);
    CHECK(f.ctx.exception == nullptr);
    biu_set(&f.ctx, (biu_ptr)mod, nameA, nullptr);
    CHECK(f.ctx.exception != nullptr); // const 只读
    f.ctx.exception = nullptr;
    CHECK((biu_ptr)biu_slot_ptr(f.findVar(mod, "A")->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)valueA);

    // 非 const 变量仍可覆盖（既有行为不变）
    biu_set(&f.ctx, (biu_ptr)mod, nameB, (biu_ptr)valueA);
    CHECK(f.ctx.exception == nullptr);
    CHECK((biu_ptr)biu_slot_ptr(f.findVar(mod, "B")->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)valueA);

    // GC 两周期：变量环境与 var_desc 均由 module（pin）可达，读回仍一致
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, nameA) == (biu_ptr)valueA);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.moduleVarCount(mod) == 2);
}

// ---------------------------------------------------------------------------
// 变量按编译期位置直取（ops.h §7.1，docs/grammar/exp.md §9.8 词法作用域）
//
// closure 布局：value[0] = 父 closure（作用域链；NULL = 链根）、
// value[BIU_CLOSURE_VAR_BASE + i] = 第 i 个 var_desc。名字只在编译期用于解析，
// 运行期只认槽号。
// ---------------------------------------------------------------------------
TEST_CASE("Ops.ClosureParentLayout", "[ops]")
{
    OpsTestFixture f;

    // biu_closure_create：slots = 变量槽数 → 尺寸 slots + 父槽；父槽 = NULL = 链根
    biu_tuple *root = biu_closure_create(f.state, true, 2);
    REQUIRE(root != nullptr);
    CHECK(root->size == (size_t)BIU_CLOSURE_VAR_BASE + 2);
    CHECK(root->value[BIU_CLOSURE_PARENT_FIELD] == nullptr);
    CHECK(biu_closure_parent(&f.ctx, (biu_ptr)root) == nullptr); // 链根合法，不置错
    CHECK(f.ctx.exception == nullptr);

    // with_parent：value[0] 指向父 closure
    biu_tuple *child = biu_closure_create_with_parent(f.state, true, 1, (biu_ptr)root);
    REQUIRE(child != nullptr);
    CHECK(child->size == (size_t)BIU_CLOSURE_VAR_BASE + 1);
    CHECK(biu_closure_parent(&f.ctx, (biu_ptr)child) == (biu_ptr)root);

    // 槽内容 = var_desc [名字, 类型约束, 值] → biu_closure_var_at 取 index 槽的值
    biu_object *val0 = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_tuple *vd = biu_var_create(f.state, true);
    vd->value[BIU_VAR_NAME_FIELD] = (biu_ptr)makeBytes(f.state, "x");
    vd->value[BIU_VAR_VALUE_FIELD] = (biu_ptr)biu_field_create((biu_ptr)val0, FIELD_TAG_COMMON); // 带 tag → 归一化
    root->value[BIU_CLOSURE_VAR_BASE] = (biu_ptr)vd;
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)root, 0) == (biu_ptr)val0);
    CHECK(f.ctx.exception == nullptr);

    // 越界（1 未填充 / 大下标）与非 closure → NULL + error
    f.ctx.exception = nullptr;
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)root, 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)root, SIZE_MAX) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)val0, 0) == nullptr); // 非 tuple
    CHECK(f.ctx.exception != nullptr);

    // 元素不是 var_desc（size != BIU_VAR_SIZE）→ error
    biu_tuple *bad = biu_closure_create(f.state, true, 1);
    bad->value[BIU_CLOSURE_VAR_BASE] = (biu_ptr)createGCTuple(f.state, true, 2);
    f.ctx.exception = nullptr;
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)bad, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // biu_closure_parent 对非 closure → NULL + error
    f.ctx.exception = nullptr;
    CHECK(biu_closure_parent(&f.ctx, (biu_ptr)val0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.ScopeDefineFromNull", "[ops]")
{
    // body[1] == NULL 起步（模块刚建、尚未定义任何变量）→ 变量必须落在
    // BIU_CLOSURE_VAR_BASE（1）而不是踩掉父槽 0（layout.md §4）
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"), FIELD_TAG_COMMON);
    REQUIRE(biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]) == nullptr);

    biu_bytes *nameA = makeBytes(f.state, "A");
    biu_bytes *nameB = makeBytes(f.state, "B");
    biu_object *valueA = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_object *valueB = createGCObject(f.state, true, nullptr, nullptr, 1);
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, (biu_ptr)valueA, false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameB, (biu_ptr)valueB, false));
    CHECK(f.ctx.exception == nullptr);

    biu_tuple *vars = (biu_tuple *)biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(vars != nullptr);
    CHECK(vars->size == (size_t)BIU_CLOSURE_VAR_BASE + 2);
    CHECK(vars->value[BIU_CLOSURE_PARENT_FIELD] == nullptr); // 父槽未被占用（= 链根）
    CHECK(f.findVar(mod, "A") != nullptr);
    CHECK(f.findVar(mod, "B") != nullptr);
    // 槽号即编译期分配的 closure 下标
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)vars, 0) == (biu_ptr)valueA);
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)vars, 1) == (biu_ptr)valueB);

    // 已有父 closure 的环境：追加变量时父槽原样保留（作用域链不被破坏）
    biu_tuple *parent = biu_closure_create(f.state, true, 0);
    biu_object *mod2 = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod2->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod2, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo2"), FIELD_TAG_COMMON);
    biu_tuple *withParent = biu_closure_create_with_parent(f.state, true, 0, (biu_ptr)parent);
    object_set_field(mod2, BIU_MODULE_VARS_FIELD, (biu_ptr)withParent, FIELD_TAG_COMMON);
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod2, (biu_ptr)nameA, (biu_ptr)valueA, false));
    biu_tuple *vars2 = (biu_tuple *)biu_slot_ptr(mod2->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(vars2 != nullptr);
    CHECK(vars2->value[BIU_CLOSURE_PARENT_FIELD] == (biu_ptr)parent);
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)vars2, 0) == (biu_ptr)valueA);
}

TEST_CASE("Ops.CalleeClosure", "[ops]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"), FIELD_TAG_COMMON);

    // 尚未定义变量 → 模块作用域 closure 为 NULL（合法，调用方按未命中处理）
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)mod) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 定义变量后 → callee.__closure == body[1]，且每次重新读取（import 会替换该槽）
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "A"),
                             (biu_ptr)createGCObject(f.state, true, nullptr, nullptr, 1), false));
    biu_ptr first = biu_callee_closure(&f.ctx, (biu_ptr)mod);
    REQUIRE(first != nullptr);
    CHECK(first == biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "B"),
                             (biu_ptr)createGCObject(f.state, true, nullptr, nullptr, 1), false));
    biu_ptr second = biu_callee_closure(&f.ctx, (biu_ptr)mod);
    CHECK(second != first); // 新元组（biu_scope_define 整体替换 body[1]，旧元组作废）
    CHECK(second == biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]));

    // 非 module 目标（函数对象 / 实例尚无 __closure 布局）→ NULL + error
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 2);
    f.ctx.exception = nullptr;
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)plain) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_callee_closure(&f.ctx, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.FrameOpenClosure", "[ops]")
{
    OpsTestFixture f;

    // 帧的 closure 槽初值为 NULL（本函数没有自己的 closure）
    CHECK(biu_frame_closure(&f.ctx, (biu_ptr)f.frame) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 按需创建：slots = 2、父 = 给定上层 closure（模拟 callee.__closure）
    biu_tuple *parent = biu_closure_create(f.state, true, 0);
    biu_ptr opened = biu_frame_open_closure(&f.ctx, (biu_ptr)f.frame, (biu_ptr)parent, 2);
    REQUIRE(opened != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *closure = (biu_tuple *)opened;
    CHECK(closure->size == (size_t)BIU_CLOSURE_VAR_BASE + 2);
    CHECK(closure->value[BIU_CLOSURE_PARENT_FIELD] == (biu_ptr)parent); // 作用域链
    CHECK(biu_frame_closure(&f.ctx, (biu_ptr)f.frame) == (biu_ptr)closure); // 已挂到帧

    // GC 两周期：closure 经帧（pin 的底部帧）可达，不被回收
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_frame_closure(&f.ctx, (biu_ptr)f.frame) == (biu_ptr)closure);
    CHECK(closure->value[BIU_CLOSURE_PARENT_FIELD] == (biu_ptr)parent);

    // 非法帧 → NULL + error
    f.ctx.exception = nullptr;
    CHECK(biu_frame_open_closure(&f.ctx, nullptr, nullptr, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 1);
    f.ctx.exception = nullptr;
    CHECK(biu_frame_closure(&f.ctx, (biu_ptr)plain) == nullptr); // 非 tuple
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// biu_scope_var_def（ops.h §7，docs/grammar/var.md §2）：模块级 let / const 的定义原语。
// 与 biu_scope_define 的差别只有两点——类型约束槽由调用方给出、**执行**约束检查。
// ---------------------------------------------------------------------------
TEST_CASE("Ops.ScopeVarDef", "[ops]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"),
                     FIELD_TAG_COMMON);

    biu_ptr anyT = f.closureVar(f.builtinMod, "Any");
    biu_ptr intT = f.closureVar(f.builtinMod, "Int");
    biu_ptr trueV = f.closureVar(f.builtinMod, "True");
    REQUIRE(anyT != nullptr);
    REQUIRE(intT != nullptr);
    REQUIRE(trueV != nullptr);

    // let a: Any = True → 三槽全部就位（名 / 约束 / 值），值槽 COMMON
    biu_bytes *nameA = makeBytes(f.state, "a");
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, anyT, trueV, /*isConst=*/false));
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *vdA = f.findVar(mod, "a");
    REQUIRE(vdA != nullptr);
    REQUIRE(vdA->size == (size_t)BIU_VAR_SIZE);
    CHECK(vdA->value[BIU_VAR_NAME_FIELD] == (biu_ptr)nameA);
    CHECK(vdA->value[BIU_VAR_TYPE_FIELD] == anyT); // 类型槽 = 调用方给的约束，不是 NULL
    CHECK(biu_field_get_tag(vdA->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_COMMON);
    CHECK((biu_ptr)biu_slot_ptr(vdA->value[BIU_VAR_VALUE_FIELD]) == trueV);

    // const k: Int 无初始化 → 值 = NULL（builtin.None），值槽带 FIELD_TAG_CONST
    biu_bytes *nameK = makeBytes(f.state, "k");
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameK, intT, nullptr, /*isConst=*/true));
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *vdK = f.findVar(mod, "k");
    REQUIRE(vdK != nullptr);
    CHECK(vdK->value[BIU_VAR_TYPE_FIELD] == intT);
    CHECK(biu_field_get_tag(vdK->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK(biu_slot_ptr(vdK->value[BIU_VAR_VALUE_FIELD]) == nullptr);

    // **约束真的执行**：let bad: Int = True → 失败 + 置错，且不写 closure
    biu_bytes *nameBad = makeBytes(f.state, "bad");
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameBad, intT, trueV,
                                  /*isConst=*/false));
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.findVar(mod, "bad") == nullptr); // 未落地

    // NULL 类型槽保持本义 = builtin.None（「只允许 None」）——**不是** Any：
    // 值为 True 时被拒绝，值为 NULL 时通过。这就是「不把 NULL 当 Any」的直接证据。
    biu_bytes *nameN = makeBytes(f.state, "n");
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameN, nullptr, trueV,
                                  /*isConst=*/false));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameN, nullptr, nullptr,
                              /*isConst=*/false));
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(f.findVar(mod, "n") != nullptr);
    CHECK(f.findVar(mod, "n")->value[BIU_VAR_TYPE_FIELD] == nullptr);

    // 同名重复 → 失败（模块 closure 内一个名字只能有一条 var_desc）
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, anyT, intT, false));
    CHECK(f.ctx.exception != nullptr);

    // 非法入参：非 module / 空名 / 非 bytes 名
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 2);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)plain, (biu_ptr)nameA, anyT, nullptr, false));
    CHECK(f.ctx.exception != nullptr);
    biu_bytes *emptyName = makeBytes(f.state, "");
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)emptyName, anyT, nullptr, false));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)plain, anyT, nullptr, false));
    CHECK(f.ctx.exception != nullptr);

    // 读路径 tag 归一化；const 拒绝覆盖、let 可写（与 biu_scope_define 同机制）
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, nameK) == nullptr); // const 且值为 None
    CHECK(f.ctx.exception == nullptr);
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, nameK, intT);
    CHECK(f.ctx.exception != nullptr); // const 只读
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, nameA, intT);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, nameA) == intT); // 已改写成 intT

    // GC 两周期后变量仍可达（模块 closure 由 module 保活）
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(f.findVar(mod, "a") != nullptr);
    CHECK(f.findVar(mod, "k") != nullptr);
}

TEST_CASE("Ops.ScopeVarDefVsScopeDefine", "[ops]")
{
    // 两条原语的关键差别：biu_scope_define 忽略类型约束（填 Any、不检查），
    // biu_scope_var_def 使用调用方给的约束并检查。此处把该不对称钉死。
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"),
                     FIELD_TAG_COMMON);

    biu_ptr anyT = f.closureVar(f.builtinMod, "Any");
    biu_ptr intT = f.closureVar(f.builtinMod, "Int");
    biu_ptr trueV = f.closureVar(f.builtinMod, "True");
    REQUIRE(anyT != nullptr);
    REQUIRE(intT != nullptr);
    REQUIRE(trueV != nullptr);

    // import 绑定路径：值 True 挂 Int 约束也不报错，类型槽固定 Any
    biu_bytes *importName = makeBytes(f.state, "imported");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)importName, trueV, false));
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.findVar(mod, "imported")->value[BIU_VAR_TYPE_FIELD] == anyT);

    // 变量定义路径：同一组实参 → 约束检查失败
    biu_bytes *varName = makeBytes(f.state, "declared");
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)varName, intT, trueV, false));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Ops.ScopeReserve", "[ops]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo"),
                     FIELD_TAG_COMMON);

    // 空环境预分配：parent 槽为空、全部变量槽为空；closure 已挂接并解除 pin。
    REQUIRE(biu_scope_reserve(&f.ctx, (biu_ptr)mod, 3));
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr closurePtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(closurePtr != nullptr);
    biu_tuple *closure = (biu_tuple *)closurePtr;
    CHECK(closure->size == (size_t)BIU_CLOSURE_VAR_BASE + 3);
    CHECK(closure->value[BIU_CLOSURE_PARENT_FIELD] == nullptr);
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < closure->size; ++i)
        CHECK(closure->value[i] == nullptr);
    CHECK(((biu_ptr)closure)->gcInfo.unpin == true);

    // 未初始化槽不是 None/占位 var_desc：读取报错。
    CHECK(biu_closure_var_at(&f.ctx, closurePtr, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // 容量足够：no-op、不分配、body[1] 不变。
    const size_t usedBefore = f.gcHeapUsed();
    REQUIRE(biu_scope_reserve(&f.ctx, (biu_ptr)mod, 2));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]) == closurePtr);
    CHECK(f.gcHeapUsed() == usedBefore);

    // 定义前创建的函数对象保存当前模块 closure；后续原位填充后仍看到同一个 closure。
    biu_object *fn = f.mkCallable(scopeNoopFn, "f");
    biu_object *desc = (biu_object *)fn->type;
    REQUIRE(desc != nullptr);
    object_set_field(desc, BIU_FUNC_CLOSURE_FIELD, closurePtr, FIELD_TAG_COMMON);
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)fn) == closurePtr);

    biu_ptr anyT = f.closureVar(f.builtinMod, "Any");
    REQUIRE(anyT != nullptr);
    biu_object *vA = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_object *vB = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_object *vC = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_bytes *nameA = makeBytes(f.state, "A");
    biu_bytes *nameB = makeBytes(f.state, "B");
    biu_bytes *nameC = makeBytes(f.state, "C");
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, anyT, (biu_ptr)vA, false));
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameB, anyT, (biu_ptr)vB, false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)nameC, (biu_ptr)vC, false));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]) == closurePtr); // 三次原位填入不换 tuple
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)fn) == closurePtr);
    CHECK(biu_closure_var_at(&f.ctx, closurePtr, 0) == (biu_ptr)vA);
    CHECK(biu_closure_var_at(&f.ctx, closurePtr, 1) == (biu_ptr)vB);
    CHECK(biu_closure_var_at(&f.ctx, closurePtr, 2) == (biu_ptr)vC);
    CHECK(f.findVar(mod, "A") != nullptr);

    // 同名重复仍拒绝（预分配空槽不会绕过名字查重）。
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameA, anyT, (biu_ptr)vA, false));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // 槽满后保持旧追加行为：新 tuple（原 3 个 var_desc 原样保留）。
    biu_tuple *vdA = f.findVar(mod, "A");
    biu_tuple *vdB = f.findVar(mod, "B");
    biu_tuple *vdC = f.findVar(mod, "C");
    biu_object *vD = createGCObject(f.state, true, nullptr, nullptr, 1);
    biu_bytes *nameD = makeBytes(f.state, "D");
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)nameD, anyT, (biu_ptr)vD, false));
    biu_tuple *grown = (biu_tuple *)biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(grown != nullptr);
    CHECK(grown != closure);
    CHECK(grown->size == (size_t)BIU_CLOSURE_VAR_BASE + 4);
    CHECK(grown->value[0] == nullptr);
    CHECK(grown->value[1] == (biu_ptr)vdA);
    CHECK(grown->value[2] == (biu_ptr)vdB);
    CHECK(grown->value[3] == (biu_ptr)vdC);
    CHECK(grown->value[4] != nullptr);
    // 旧函数仍引用旧 closure，原 3 个槽可读（真实编译路径在满槽前不会扩容）。
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)fn) == closurePtr);
    CHECK(biu_closure_var_at(&f.ctx, closurePtr, 0) == (biu_ptr)vA);

    // 扩容保留父 closure 与已有变量槽。
    biu_object *mod2 = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod2->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod2, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "demo2"),
                     FIELD_TAG_COMMON);
    biu_tuple *parent = biu_closure_create(f.state, true, 0);
    biu_tuple *small = biu_closure_create_with_parent(f.state, true, 1, (biu_ptr)parent);
    object_set_field(mod2, BIU_MODULE_VARS_FIELD, (biu_ptr)small, FIELD_TAG_COMMON);
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod2, (biu_ptr)nameA, anyT, (biu_ptr)vA, false));
    biu_tuple *smallVd = f.findVar(mod2, "A");
    REQUIRE(smallVd != nullptr);
    CHECK(biu_slot_ptr(mod2->body[BIU_MODULE_VARS_FIELD]) == (biu_ptr)small);
    REQUIRE(biu_scope_reserve(&f.ctx, (biu_ptr)mod2, 3));
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *resized = (biu_tuple *)biu_slot_ptr(mod2->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(resized != nullptr);
    CHECK(resized != small);
    CHECK(resized->size == (size_t)BIU_CLOSURE_VAR_BASE + 3);
    CHECK(resized->value[BIU_CLOSURE_PARENT_FIELD] == (biu_ptr)parent);
    CHECK(resized->value[BIU_CLOSURE_VAR_BASE] == (biu_ptr)smallVd);
    CHECK(resized->value[BIU_CLOSURE_VAR_BASE + 1] == nullptr);
    CHECK(resized->value[BIU_CLOSURE_VAR_BASE + 2] == nullptr);

    // GC 后模块变量与稳定 closure 仍可读（closure 已挂接、旧函数对象可达）。
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]) == (biu_ptr)grown);
    CHECK(biu_closure_var_at(&f.ctx, (biu_ptr)grown, 0) == (biu_ptr)vA);

    // 非法目标 / 畸形环境 / 空 ctx 失败并置错。
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 2);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_reserve(&f.ctx, (biu_ptr)plain, 1));
    CHECK(f.ctx.exception != nullptr);
    biu_object *badMod = createGCObject(f.state, true, nullptr, nullptr, 2);
    badMod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(badMod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "bad"),
                     FIELD_TAG_COMMON);
    object_set_field(badMod, BIU_MODULE_VARS_FIELD,
                     (biu_ptr)createGCObject(f.state, true, nullptr, nullptr, 1), FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_scope_reserve(&f.ctx, (biu_ptr)badMod, 1));
    CHECK(f.ctx.exception != nullptr);
    CHECK_FALSE(biu_scope_reserve(nullptr, (biu_ptr)mod, 1));

    // 没有模块变量槽且没有既有环境：保持 body[1] 为空，不分配空 closure。
    biu_object *emptyMod = createGCObject(f.state, true, nullptr, nullptr, 2);
    emptyMod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(emptyMod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "empty"),
                     FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    const size_t emptyUsedBefore = f.gcHeapUsed();
    REQUIRE(biu_scope_reserve(&f.ctx, (biu_ptr)emptyMod, 0));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(emptyMod->body[BIU_MODULE_VARS_FIELD]) == nullptr);
    CHECK(f.gcHeapUsed() == emptyUsedBefore);
}

// ---------------------------------------------------------------------------
// Ref.New：biu_ref_new 建立 GC_TYPE_REF 对象，getter / setter 原样入槽；
// pin=false 的保活责任在调用方（这里放进已 pin 的帧槽，GC 两轮后仍存活）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.New", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter, "getter");
    biu_object *setter = f.mkCallable(refStubSetter, "setter");

    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, (biu_ptr)setter);
    REQUIRE(ref != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(((biu_object *)ref)->head.type == GC_TYPE_REF);
    CHECK(((biu_ref *)ref)->getter == (biu_ptr)getter);
    CHECK(((biu_ref *)ref)->setter == (biu_ptr)setter);

    // pin=false：调用方负责保活——放进已 pin 的帧槽后 GC 两轮仍存活
    f.frame->value[0] = ref;
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    REQUIRE(((biu_object *)f.frame->value[0])->head.type == GC_TYPE_REF);
    CHECK(((biu_ref *)f.frame->value[0])->getter == (biu_ptr)getter);

    // setter 可省略（NULL = 暂不可写）
    biu_ptr roRef = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(roRef != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_ref *)roRef)->setter == nullptr);
}

// ---------------------------------------------------------------------------
// Ref.Resolve：非 ref 原样返回（幂等）；ref → 调 getter 取其结果；
// getter 缺失 / 失败 → 置错；结果为 NULL（builtin.None）合法
// ---------------------------------------------------------------------------
TEST_CASE("Ref.Resolve", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_bytes *fortyTwo = makeBytes(f.state, "42");

    // 非 ref：原样返回（含 NULL），不置错
    CHECK(biu_ref_resolve(&f.ctx, (biu_ptr)fortyTwo) == (biu_ptr)fortyTwo);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_ref_resolve(&f.ctx, nullptr) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // ref → getter 的结果
    g_refStubValue = (biu_ptr)fortyTwo;
    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(ref != nullptr);
    CHECK(biu_ref_resolve(&f.ctx, ref) == (biu_ptr)fortyTwo);
    CHECK(f.ctx.exception == nullptr);

    // getter 返回 NULL（builtin.None）合法
    g_refStubValue = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, ref) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // getter 缺失 → 置错 + NULL
    biu_ptr noGetter = biu_ref_new(&f.ctx, nullptr, nullptr);
    REQUIRE(noGetter != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, noGetter) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Ref.GetterMustNotReturnRef：不变量——getter 的结果不得为 biu_ref，
// 是则运行期置错（ref.md §6）。这是「解 ref 只解一层」的显式规则化。
// ---------------------------------------------------------------------------
TEST_CASE("Ref.GetterMustNotReturnRef", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_bytes *inner = makeBytes(f.state, "v");

    // 内层 ref：getter 返回 42
    g_refStubValue = (biu_ptr)inner;
    biu_ptr innerRef = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(innerRef != nullptr);

    // 外层 ref：getter 返回**内层 ref** → 解外层时置错，且不做第二次解
    g_refStubValue = innerRef;
    biu_ptr outerRef = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(outerRef != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, outerRef) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 对照：单独解内层 ref 是合法的（同一个桩换成返回普通值即可）
    g_refStubValue = (biu_ptr)inner;
    f.ctx.exception = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, innerRef) == (biu_ptr)inner);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// Ref.Check：refExp 单参数形式——要求结果确实是 biu_ref，否则置错
// ---------------------------------------------------------------------------
TEST_CASE("Ref.Check", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_bytes *v = makeBytes(f.state, "v");

    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(ref != nullptr);
    CHECK(biu_ref_check(&f.ctx, ref) == ref); // 命中：原样返回
    CHECK(f.ctx.exception == nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_ref_check(&f.ctx, (biu_ptr)v) == nullptr); // 非 ref
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_ref_check(&f.ctx, nullptr) == nullptr); // NULL（None）也不是 ref
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Ref.CallDefaultResolve：biu_call 的返回值是 ref → **默认解 ref**；
// biu_call_keep_ref 保留裸 ref（ref.md §6）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.CallDefaultResolve", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_object *setter = f.mkCallable(refStubSetter);
    biu_bytes *fortyTwo = makeBytes(f.state, "42");

    // 被调函数（0 参数）返回一个 ref；该 ref 的 getter 返回 42
    g_refStubValue = (biu_ptr)fortyTwo;
    biu_ptr resultRef = biu_ref_new(&f.ctx, (biu_ptr)getter, (biu_ptr)setter);
    REQUIRE(resultRef != nullptr);
    g_refReturnValue = resultRef; // 函数「返回」的就是这个 ref
    biu_object *callee = f.mkCallable(refReturnStub, "returnsRef");
    REQUIRE(callee != nullptr);

    // 常规入口：解 ref → 42
    f.ctx.exception = nullptr;
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == (biu_ptr)fortyTwo);
    CHECK(f.ctx.exception == nullptr);

    // keep_ref 变体：裸 ref（不回落到 42，也不解第二层）
    CHECK(biu_call_keep_ref(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == resultRef);
    CHECK(f.ctx.exception == nullptr);

    // 不变量经调用链传播：被调函数返回「getter 又返回 ref」的 ref → 置错
    g_refStubValue = (biu_ptr)fortyTwo;
    biu_ptr innerRef = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(innerRef != nullptr);
    g_refStubValue = innerRef; // 外层 ref 的 getter 返回 innerRef
    biu_ptr outerRef = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(outerRef != nullptr);
    g_refReturnValue = outerRef; // 被调函数返回 outerRef
    f.ctx.exception = nullptr;
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Ref.GetDefaultResolve：biu_get 的返回值是 ref → **默认解 ref**（ref.md §6）。
// 载体用**真实路径**：ref 只能来自 ref(...)，而 ref(...) 只出现在 let / const 的初始化槽
// → ref 只落进变量槽（var_desc 第 3 槽）。没有 `biu_get_keep_ref`：成员读没有「保持 ref」
// 的说法（`biu_get` 的解 ref 不可撤销，且成员槽里不可能存在 ref，见 ops.h §10）。
// ---------------------------------------------------------------------------
TEST_CASE("Ref.GetDefaultResolve", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    g_refStubValue = (biu_ptr)fortyTwo;

    // 模块变量里存一个 ref（与 `let r: Any = ref(getter)` 同一存放位置：var_desc 第 3 槽）
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "refmod"), FIELD_TAG_COMMON);
    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(ref != nullptr);
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "r"), ref, /*isConst=*/false));
    CHECK(f.ctx.exception == nullptr);

    // 槽里存的确实是 ref 对象本身（裸读 var_desc 第 3 槽）
    CHECK(f.findVar(mod, "r")->value[BIU_VAR_VALUE_FIELD] == ref);

    // biu_get 读模块变量 → 解 ref → getter 的结果（不是 ref 本身）
    biu_ptr got = biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "r"));
    CHECK(got == (biu_ptr)fortyTwo);
    CHECK(got != ref); // 绝不会把 ref 原样交出
    CHECK(f.ctx.exception == nullptr);

    // 非 ref 的成员值：原样返回（解 ref 幂等）
    biu_object *cls = f.mkTestClass("Holder", {{"x", nullptr}});
    biu_object *inst = f.mkInstance(cls, 1);
    object_set_field(inst, 0, (biu_ptr)fortyTwo, FIELD_TAG_COMMON);
    CHECK(biu_get(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "x")) == (biu_ptr)fortyTwo);
    CHECK(f.ctx.exception == nullptr);

    // 缺失成员：错误不被解 ref 覆盖（返回 NULL + error）
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, (biu_ptr)inst, makeBytes(f.state, "nope")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// Ref.InvokeKeepRef：biu_invoke_keep_ref 与 biu_invoke 只在「解 ref」上不同；
// class 分支（实例化）两条路径一致（ref.md §5）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.InvokeKeepRef", "[ops][ref]")
{
    OpsTestFixture f;
    biu_object *getter = f.mkCallable(refStubGetter);
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    g_refStubValue = (biu_ptr)fortyTwo;
    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(ref != nullptr);
    g_refReturnValue = ref;
    biu_object *callee = f.mkCallable(refReturnStub, "returnsRef");

    CHECK(biu_invoke(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == (biu_ptr)fortyTwo);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_invoke_keep_ref(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == ref);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// 11. 赋值落地原语（ops.h §11，docs/grammar/assign.md §5）
//
// 三条原语：biu_frame_var_set / biu_closure_var_set / biu_ref_assign。
// 前两条按槽写 var_desc：const 拒绝 → 类型约束校验 → 写值槽（裸指针 = COMMON tag）。
// 第三条经 ref 的 setter 赋值；目标不是 ref / setter 为 NULL → 置错。
// ---------------------------------------------------------------------------

// 记录 setter 收到的唯一位置实参（biu_ref_assign 的实参装配检查）
static biu_ptr g_refSetterArg = nullptr;

TEST_CASE("Assign.FrameVarSet", "[ops][assign]")
{
    OpsTestFixture f;
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    biu_bytes *name = makeBytes(f.state, "x");

    // 定义一个可写变量到帧槽 0（帧 = OpsTestFixture 的 16 槽帧）
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)name,
                        (biu_ptr)(biu_ptr)f.closureVar(f.builtinMod, "Any"), nullptr, /*isConst=*/false));
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == nullptr); // 初值 None

    // 写入 → 读回
    CHECK(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == (biu_ptr)fortyTwo);

    // 写 NULL（builtin.None）合法
    CHECK(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 0, nullptr));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == nullptr);

    // 槽越界 / 非帧 / 槽内不是 var_desc → 置错 + false
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 99, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_frame_var_set(&f.ctx, (biu_ptr)fortyTwo, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 5, (biu_ptr)fortyTwo)); // 空槽
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Assign.FrameVarSetConstRejected", "[ops][assign]")
{
    OpsTestFixture f;
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    biu_bytes *name = makeBytes(f.state, "k");

    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)name,
                        (biu_ptr)(biu_ptr)f.closureVar(f.builtinMod, "Any"), nullptr, /*isConst=*/true));
    REQUIRE(f.ctx.exception == nullptr);

    // const：拒绝写，值保持 None（检查先于写入）
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == nullptr);
}

TEST_CASE("Assign.FrameVarSetTypeConstraint", "[ops][assign]")
{
    OpsTestFixture f;
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    biu_bytes *name = makeBytes(f.state, "n");

    // 约束 = builtin.Int（用 Int 类自身作为约束对象：bios_obj_is_type 判定实例归属）
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)name,
                        (biu_ptr)f.closureVar(f.builtinMod, "Int"), nullptr, /*isConst=*/false));
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == nullptr);

    // bytes 不满足 Int 约束 → 拒绝且不写
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == nullptr);

    // builtin.Int 实例满足约束 → 写入
    biu_ptr instance = biu_invoke(&f.ctx, (biu_ptr)f.closureVar(f.builtinMod, "Int"), (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(instance != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_frame_var_set(&f.ctx, (biu_ptr)f.frame, 0, instance));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 0) == instance);
}

TEST_CASE("Assign.ClosureVarSet", "[ops][assign]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "assign.demo"), FIELD_TAG_COMMON);
    object_set_field(mod, BIU_MODULE_VARS_FIELD,
                     (biu_ptr)createGCTuple(f.state, true, BIU_CLOSURE_VAR_BASE), FIELD_TAG_COMMON);
    biu_ptr closure = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    biu_bytes *fortyTwo = makeBytes(f.state, "42");

    // 模块 closure 里定义两个变量：let a（可写）、const k（只读）
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "a"),
                              (biu_ptr)f.closureVar(f.builtinMod, "Any"), nullptr, /*isConst=*/false));
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "k"),
                              (biu_ptr)f.closureVar(f.builtinMod, "Any"), nullptr, /*isConst=*/true));
    REQUIRE(f.ctx.exception == nullptr);
    closure = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(((biu_object *)closure)->head.type == GC_TYPE_TUPLE);

    // 槽 0（a）可写
    CHECK(biu_closure_var_set(&f.ctx, closure, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_closure_var_at(&f.ctx, closure, 0) == (biu_ptr)fortyTwo);

    // 槽 1（k，const）拒绝，值保持 None
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_set(&f.ctx, closure, 1, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_closure_var_at(&f.ctx, closure, 1) == nullptr);

    // 越界 / 非 closure → 置错
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_set(&f.ctx, closure, 99, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_set(&f.ctx, (biu_ptr)fortyTwo, 0, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Assign.RefAssign", "[ops][assign]")
{
    OpsTestFixture f;
    // setter 桩：记录收到的实参（本用例独立于其它 ref 桩的计数）
    struct Local
    {
        static biu_ptr setter(runtime_ctx *, biu_ptr, biu_ptr args)
        {
            ++g_refSetterCalls;
            g_refSetterArg = (args != nullptr && ((biu_object *)args)->head.type == GC_TYPE_TUPLE &&
                              ((biu_tuple *)args)->size == 1)
                                 ? (biu_ptr)((biu_tuple *)args)->value[0]
                                 : nullptr;
            return nullptr;
        }
    };
    biu_bytes *fortyTwo = makeBytes(f.state, "42");
    biu_object *getter = f.mkCallable(refStubGetter, "getter");
    biu_object *setter = f.mkCallable1(Local::setter);
    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, (biu_ptr)setter);
    REQUIRE(ref != nullptr);

    // 正常路径：setter 被调用一次，收到「值」作为唯一位置实参
    g_refSetterCalls = 0;
    g_refSetterArg = nullptr;
    CHECK(biu_ref_assign(&f.ctx, ref, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_refSetterCalls == 1);
    CHECK(g_refSetterArg == (biu_ptr)fortyTwo);

    // 目标不是 ref → 置错 + false；setter 不被调用
    g_refSetterCalls = 0;
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_ref_assign(&f.ctx, (biu_ptr)fortyTwo, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_refSetterCalls == 0);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_ref_assign(&f.ctx, nullptr, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);

    // setter 为 NULL（只读代理）→ 置错 + false
    biu_ptr readOnly = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(readOnly != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_ref_assign(&f.ctx, readOnly, (biu_ptr)fortyTwo));
    CHECK(f.ctx.exception != nullptr);

    // 写入 NULL（None）合法：setter 同样被调用
    g_refSetterCalls = 0;
    f.ctx.exception = nullptr;
    CHECK(biu_ref_assign(&f.ctx, ref, nullptr));
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_refSetterCalls == 1);
    CHECK(g_refSetterArg == nullptr);
}

TEST_CASE("Assign.RefAssignKeepsRefResult", "[ops][assign]")
{
    OpsTestFixture f;
    // setter 返回一个 ref：biu_ref_assign 用 keep-ref 调用 setter，故不会顺手解它
    biu_object *getter = f.mkCallable(refStubGetter, "getter");
    biu_ptr inner = biu_ref_new(&f.ctx, (biu_ptr)getter, nullptr);
    REQUIRE(inner != nullptr);
    struct Local
    {
        static biu_ptr setter(runtime_ctx *, biu_ptr, biu_ptr) { return g_refReturnValue; }
    };
    g_refReturnValue = inner;
    biu_object *setter = f.mkCallable1(Local::setter);
    biu_ptr ref = biu_ref_new(&f.ctx, (biu_ptr)getter, (biu_ptr)setter);
    REQUIRE(ref != nullptr);

    // 若 setter 的返回值被解 ref，getter（返回 NULL）会被调用一次——这里只断言不置错
    f.ctx.exception = nullptr;
    CHECK(biu_ref_assign(&f.ctx, ref, (biu_ptr)inner));
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Assign.SetModuleVarConstraint", "[ops][assign]")
{
    OpsTestFixture f;
    biu_object *mod = createGCObject(f.state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(f.state, "assign.mvar"), FIELD_TAG_COMMON);
    object_set_field(mod, BIU_MODULE_VARS_FIELD,
                     (biu_ptr)createGCTuple(f.state, true, BIU_CLOSURE_VAR_BASE), FIELD_TAG_COMMON);

    // 带约束的模块变量：let n: Int（biu_set 的 module 分支与 §11 同规则）
    REQUIRE(biu_scope_var_def(&f.ctx, (biu_ptr)mod, (biu_ptr)makeBytes(f.state, "n"),
                              (biu_ptr)f.closureVar(f.builtinMod, "Int"), nullptr, /*isConst=*/false));
    REQUIRE(f.ctx.exception == nullptr);

    // 值不符 → 拒绝（值保持 None）
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "n"), (biu_ptr)makeBytes(f.state, "notInt"));
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "n")) == nullptr);

    // 值相符 → 覆盖
    biu_ptr instance = biu_invoke(&f.ctx, (biu_ptr)f.closureVar(f.builtinMod, "Int"), (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(instance != nullptr);
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "n"), instance);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, makeBytes(f.state, "n")) == instance);
}

namespace
{
    biu_object *g_opsConvertTarget = nullptr;
    int g_opsConvertCalls = 0;
    biu_ptr opsConvertMock(runtime_ctx *ctx, biu_ptr, biu_ptr)
    {
        ++g_opsConvertCalls;
        return (biu_ptr)createGCObject(ctx->state, true, (biu_ptr)g_opsConvertTarget, nullptr, 0);
    }
} // namespace

TEST_CASE("Ops.BuiltinConvert", "[ops]")
{
    OpsTestFixture f;
    biu_object *classA = f.mkTestClass("A");
    biu_object *classB = f.mkTestClass("B");
    biu_object *a = f.mkInstance(classA, 0);

    // Convert 实现：参数 (x: Self) -> B，函数对象 Self 上下文 = 源类 A
    biu_object *selfVar = createGCObject(f.state, true,
                                         (biu_ptr)f.closureVar(f.builtinMod, "TypeVar"), nullptr, 1);
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    biu_tuple *params = createGCTuple(f.state, true, BIU_PARAM_STRIDE);
    params->value[BIU_PARAM_NAME_OFF] = (biu_ptr)makeBytes(f.state, "x");
    params->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)selfVar;
    params->value[BIU_PARAM_DEFAULT_OFF] = nullptr;
    biu_object *desc = createGCObject(f.state, true,
                                      (biu_ptr)f.closureVar(f.builtinMod, "Func"), nullptr, 6);
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(f.state, "to_b"), FIELD_TAG_COMMON);
    biu_native *native = createGCNative(f.state, true, (uintptr_t)opsConvertMock);
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)native, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, (biu_ptr)classB, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
    biu_object *impl = createGCObject(f.state, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
    object_set_field(impl, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)classA, FIELD_TAG_COMMON);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)impl);
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr convertFn = f.closureVar(f.builtinMod, "convert");
    REQUIRE(convertFn != nullptr);
    auto makeArgs = [&](biu_ptr obj, biu_ptr target) {
        biu_tuple *args = createGCTuple(f.state, true, 2);
        args->value[0] = obj;
        args->value[1] = target;
        return (biu_ptr)args;
    };

    // 成功：convert(a, B) → B 实例
    g_opsConvertTarget = classB;
    g_opsConvertCalls = 0;
    f.ctx.exception = nullptr;
    biu_ptr r = biu_call(&f.ctx, convertFn, makeArgs((biu_ptr)a, (biu_ptr)classB), nullptr);
    REQUIRE(r != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)r)->type == (biu_ptr)classB);
    CHECK(g_opsConvertCalls == 1);

    // 目标非法：NULL（None）/ 普通实例 / type_var
    auto expectConvertError = [&](biu_ptr target) {
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, convertFn, makeArgs((biu_ptr)a, target), nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    };
    expectConvertError(nullptr);
    expectConvertError((biu_ptr)f.mkInstance(classB, 0));
    expectConvertError((biu_ptr)selfVar);

    // 参数个数不符：convert 只有 1 个实参
    f.ctx.exception = nullptr;
    biu_tuple *oneArg = createGCTuple(f.state, true, 1);
    oneArg->value[0] = (biu_ptr)a;
    CHECK(biu_call(&f.ctx, convertFn, (biu_ptr)oneArg, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}
