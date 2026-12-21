// 单元测试：类型系统（docs/type_sys.md + src/biu_rt/type_sys.h + type_sys.c）
//
// 覆盖：
//   1. 布局常量（函数描述 / 参数描述 / 成员索引 / class / type_spec / type_var /
//      enum / symbol / interface / type_exp 槽位与 extendType）
//   2. biu_type_spec（§7.3）：分层、约束校验、错误路径
//   3. biu_fill_type_var（§8.2）：位置替换、嵌套、复合递归、错误路径
//   4. biu_vtable_create / biu_vtable_get / 引用计数（§9.3/§9.4）：字段映射 [0,2]、
//      头部、缺失成员、全局缓存命中恒等、无效对不缓存、GC 存活、iface 引用计数回收
//   5. biu_new（§5.4-§5.6）：基类/当前类预填充顺序、__init__ 透传、spec'd 消占位
//   6. biu_type_is_type（§16.1）：恒等 / NULL / Any / 基类链 / metatype /
//      枚举 / 符号量 / 函数描述逆变协变 / 接口 duck-type / type_exp 两侧规则
//   7. biu_obj_is_type（§16.1）：实例 / 符号量 / duck-type / union·intersection
//   8. ctx->builtins 为 NULL（未注册）时的保守降级
//   9. biu_resolve_param_constraint（§16.1 / call.md §4.2）：特化调用参数约束惰性消解
//      （type_var 按名 / 复合递归 / 无占位原样 / None 约束 / env==NULL 原样）
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "../src/biu_rt/call.h"    // 完整 runtime_ctx 定义（type_sys.h 经 call.h 引入）
#include "../src/biu_rt/hash_map.h" // biu_hash_map_*（vTable 缓存用例断言用）
#include "../src/biu_rt/ops.h"      // biu_callee_closure / biu_native_new
#include "../src/biuc/op.hpp"       // 前端运算符名表（与运行时 biu_op_index_table 交叉校验）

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

    biu_bytes *makeBytes(GCState *state, const char *text)
    {
        size_t len = strlen(text);
        biu_bytes *b = createGCBytes(state, true, len);
        memcpy(b->value, text, len);
        return b;
    }

    biu_native *makeNative(GCState *state, BIU_FN fn)
    {
        return createGCNative(state, true, reinterpret_cast<uintptr_t>(fn));
    }

    biu_ptr g_defaultType = nullptr; // TypeSpecDefaults 的默认工厂返回对象
    int g_defaultCalls = 0;
    biu_ptr defaultTypeFactory(runtime_ctx *, biu_ptr, biu_ptr)
    {
        ++g_defaultCalls;
        return g_defaultType;
    }
    biu_ptr nullTypeFactory(runtime_ctx *, biu_ptr, biu_ptr)
    {
        return nullptr;
    }
    biu_ptr errorTypeFactory(runtime_ctx *ctx, biu_ptr, biu_ptr)
    {
        ctx->exception = reinterpret_cast<biu_ptr>(uintptr_t{1});
        return nullptr;
    }

    // 参数描述对象（§4）：value 长度 3 的倍数；(名, 类型约束, 默认值工厂)
    biu_tuple *makeParamDesc(GCState *state, const std::vector<const char *> &names,
                             const std::vector<biu_ptr> &types,
                             const std::vector<biu_ptr> &factories)
    {
        size_t n = names.size();
        biu_tuple *pd = createGCTuple(state, true, n * BIU_PARAM_STRIDE);
        for (size_t i = 0; i < n; ++i)
        {
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)makeBytes(state, names[i]);
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = types[i];
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = factories[i];
        }
        return pd;
    }

    // 无名参数描述（函数类型字面量风格：参数名槽 NULL）
    biu_tuple *makeUnnamedParamDesc(GCState *state, const std::vector<biu_ptr> &types)
    {
        size_t n = types.size();
        biu_tuple *pd = createGCTuple(state, true, n * BIU_PARAM_STRIDE);
        for (size_t i = 0; i < n; ++i)
        {
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = nullptr;
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = types[i];
            pd->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = nullptr;
        }
        return pd;
    }

    // 成员索引表（§5.3）：value 长度 2 的倍数；(成员名, 成员类型约束)
    biu_tuple *makeMemberIndex(GCState *state, const std::vector<std::pair<const char *, biu_ptr>> &members)
    {
        biu_tuple *mi = createGCTuple(state, true, members.size() * BIU_MEMBER_INDEX_STRIDE);
        for (size_t i = 0; i < members.size(); ++i)
        {
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                (biu_ptr)makeBytes(state, members[i].first);
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = members[i].second;
        }
        return mi;
    }

    // biu_new 预填充 / __init__ 调用记录
    struct NewRecord
    {
        std::vector<biu_ptr> prefillOrder; // 预填充函数收到的 callee（= class body[5] 的 AST 对象）
        std::vector<biu_ptr> prefillInst;  // args[0] = 待填充实例
        std::vector<biu_ptr> prefillIndex; // args[1] = 实例化用成员索引表
        int initCalls = 0;
        biu_ptr initCallee = nullptr;
        biu_ptr initArgs = nullptr;
    };
    NewRecord *g_newRecord = nullptr;
    biu_object *g_initFn = nullptr; // mock 预填充写入实例 __init__ 槽位的函数对象

    // mock 预填充：记录 (callee, inst, fillIndex)；将 g_initFn 写入实例 __init__ 槽位
    static biu_ptr mockPrefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        biu_tuple *a = (biu_tuple *)args;
        if (g_newRecord != nullptr)
        {
            g_newRecord->prefillOrder.push_back(callee);
            g_newRecord->prefillInst.push_back(a->value[0]);
            g_newRecord->prefillIndex.push_back(a->value[1]);
        }
        if (g_initFn != nullptr && a->value[0] != nullptr && a->value[1] != nullptr)
        {
            biu_object *inst = (biu_object *)a->value[0];
            biu_tuple *index = (biu_tuple *)a->value[1];
            if (index->head.type == GC_TYPE_TUPLE)
            {
                for (size_t j = 0; j + 1 < index->size; j += BIU_MEMBER_INDEX_STRIDE)
                {
                    biu_ptr namePtr = index->value[j];
                    if (bytesEqCStr(namePtr, "__init__"))
                    {
                        object_set_field(inst, j / BIU_MEMBER_INDEX_STRIDE, (biu_ptr)g_initFn, FIELD_TAG_COMMON);
                        break;
                    }
                }
            }
        }
        return nullptr;
    }

    // mock __init__：记录调用与透传参数（args / kwargs 装配后的 final）
    static biu_ptr mockInit(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        if (g_newRecord != nullptr)
        {
            g_newRecord->initCalls++;
            g_newRecord->initCallee = callee;
            g_newRecord->initArgs = args;
        }
        return nullptr;
    }

    // 夹具：独立 GCState + pin 固定底部帧 + runtime_ctx
    // （builtin 锚点经 ctx->builtins = 合成 builtin module 对象按名解析，builtin.md §4；
    //   builtin.Class 自身也是 class：type → 自身；其余 metatype 对象均为 class 的实例——
    //   元类型对象自身也是 class，extendType = BIU_CLASS_EXTEND_TYPE；类型种类识别
    //   依赖的是各类型对象自身的 extendType，而非其 metatype 锚点）
    struct TypeSysTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;

        biu_object *any;         // builtin.Any（顶类型；仅按指针识别）
        biu_object *classType;   // builtin.Class（自身也是 class）
        biu_object *funcType;    // builtin.Func
        biu_object *typeSpecType; // builtin.TypeSpec
        biu_object *typeVarType;  // builtin.TypeVar
        biu_object *enumType;     // builtin.Enum
        biu_object *symbolType;   // builtin.Symbol
        biu_object *interfaceType; // builtin.Interface
        biu_object *typeExpType;  // builtin.TypeExp
        biu_object *unionSym;     // type_exp union 标记（独立符号量）
        biu_object *interSym;     // type_exp intersection 标记（独立符号量）

        // var_desc（layout.md §4）：恒 3 槽 [变量名 bytes, 类型约束, 值]——builtin 锚点
        // 按名解析载体。测试夹具注入的锚点无约束 → 类型槽留 NULL（= builtin.None，
        // 本夹具不消费该槽）。
        biu_tuple *mkVarDesc(const char *name, biu_ptr value)
        {
            biu_tuple *vd = biu_var_create(state, true);
            vd->value[BIU_VAR_NAME_FIELD] = (biu_ptr)makeBytes(state, name);
            vd->value[BIU_VAR_VALUE_FIELD] = value;
            return vd;
        }

        TypeSysTestFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, 16)),
              ctx()
        {
            biu_runtime_ctx_init(&ctx, state); // 清零 + 分配 vtableCache（§9.4 缓存测试用）
            ctx.callerFrame = frame;

            // builtin.Class：自身也是 class（type → 自身）
            classType = createGCObject(state, true, nullptr, nullptr, 0);
            classType->extendType = BIU_CLASS_EXTEND_TYPE;
            classType->type = (biu_ptr)classType;

            // 其余 metatype 对象（builtin.Any/Func/TypeSpec/...）：均为 class 的实例
            // （type → builtin.Class，extendType = BIU_CLASS_EXTEND_TYPE）
            auto makeMeta = [this]() {
                biu_object *o = createGCObject(state, true, (biu_ptr)classType, nullptr, 0);
                o->extendType = BIU_CLASS_EXTEND_TYPE;
                return o;
            };
            any = makeMeta();
            funcType = makeMeta();
            typeSpecType = makeMeta();
            typeVarType = makeMeta();
            enumType = makeMeta();
            symbolType = makeMeta();
            interfaceType = makeMeta();
            typeExpType = makeMeta();

            // type_exp 的 union / intersection 标记：独立符号量（body[1] = NULL；
            // 名称与锚点规范变量名一致，仅文档用途——kind 比较靠指针同一性）
            unionSym = makeSymbol(state, "Union", nullptr);
            interSym = makeSymbol(state, "Intersection", nullptr);

            // builtin 锚点经合成 module 对象（builtin.md §4）：ctx->builtins = module 对象，
            // 判定函数经其 closure 变量环境按名解析锚点（Any / TypeVar / TypeSpec / TypeExp /
            // Interface / Union / Intersection）；ctx->builtins 为 NULL = 未注册 → 保守降级。
            // （ctx->builtins 是普通指针字段，GC 不追踪——module 对象 pin=true 保持存活）
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(state, "builtin"), FIELD_TAG_COMMON);
            // closure 布局（layout.md §4）：[0] = 父 closure，变量从 BIU_CLOSURE_VAR_BASE 起
            biu_tuple *vars = createGCTuple(state, true, 7 + BIU_CLOSURE_VAR_BASE);
            vars->value[BIU_CLOSURE_VAR_BASE + 0] = (biu_ptr)mkVarDesc("Any", (biu_ptr)any);
            vars->value[BIU_CLOSURE_VAR_BASE + 1] = (biu_ptr)mkVarDesc("TypeSpec", (biu_ptr)typeSpecType);
            vars->value[BIU_CLOSURE_VAR_BASE + 2] = (biu_ptr)mkVarDesc("TypeExp", (biu_ptr)typeExpType);
            vars->value[BIU_CLOSURE_VAR_BASE + 3] = (biu_ptr)mkVarDesc("Interface", (biu_ptr)interfaceType);
            vars->value[BIU_CLOSURE_VAR_BASE + 4] = (biu_ptr)mkVarDesc("Union", (biu_ptr)unionSym);
            vars->value[BIU_CLOSURE_VAR_BASE + 5] = (biu_ptr)mkVarDesc("Intersection", (biu_ptr)interSym);
            vars->value[BIU_CLOSURE_VAR_BASE + 6] = (biu_ptr)mkVarDesc("TypeVar", (biu_ptr)typeVarType);
            object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)vars, FIELD_TAG_COMMON);
            ctx.builtins = (biu_ptr)mod;

            g_newRecord = &record;
        }

        ~TypeSysTestFixture()
        {
            g_newRecord = nullptr;
            g_initFn = nullptr;
            releaseGCState(state);
        }

        NewRecord record;

        // 函数描述对象（§2）：6 槽；native 可为 NULL（类型测试不调用）
        biu_object *makeFuncDesc(GCState *s, biu_ptr native, biu_ptr ret, biu_tuple *argDesc,
                                 biu_ptr specDesc = nullptr)
        {
            biu_object *desc = createGCObject(s, true, (biu_ptr)funcType, nullptr, 6);
            desc->extendType = BIU_FUNC_EXTEND_TYPE;
            object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(s, "f"), FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_SPEC_DESC_FIELD, specDesc, FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_PTR_FIELD, native, FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_RET_FIELD, ret, FIELD_TAG_COMMON);
            object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)argDesc, FIELD_TAG_COMMON);
            return desc;
        }

        // 函数对象（layout.md §5.1）：body[0] = self
        biu_object *makeFunction(GCState *s, biu_object *desc, biu_ptr self)
        {
            biu_object *fn = createGCObject(s, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
            if (self != nullptr)
                object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, self, FIELD_TAG_COMMON);
            return fn;
        }

        // class（§5.2）：body 容量 = BIU_CLASS_MEMBERS_BASE + 成员数
        biu_object *makeClass(GCState *s, const char *name, biu_tuple *memberIndex, biu_tuple *mixins,
                              biu_ptr ast = nullptr, biu_ptr specDesc = nullptr)
        {
            uint32_t n = memberIndex != nullptr ? (uint32_t)(memberIndex->size / BIU_MEMBER_INDEX_STRIDE) : 0;
            biu_object *cls = createGCObject(s, true, (biu_ptr)classType, nullptr, BIU_CLASS_MEMBERS_BASE + n);
            cls->extendType = BIU_CLASS_EXTEND_TYPE;
            object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)makeBytes(s, name), FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_SPEC_DESC_FIELD, specDesc, FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)memberIndex, FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_MIXINS_FIELD, (biu_ptr)mixins, FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_AST_FIELD, ast, FIELD_TAG_COMMON);
            return cls;
        }

        // type_spec（§7.2）：直接构造（layer 实参可为占位符——biu_type_spec 会拒绝非类型约束实参）
        biu_object *makeSpec(GCState *s, biu_object *raw, const std::vector<std::vector<biu_ptr>> &layersArgs)
        {
            biu_tuple *layers = createGCTuple(s, true, layersArgs.size());
            for (size_t i = 0; i < layersArgs.size(); ++i)
            {
                biu_tuple *layer = createGCTuple(s, true, layersArgs[i].size());
                for (size_t j = 0; j < layersArgs[i].size(); ++j)
                    layer->value[j] = layersArgs[i][j];
                layers->value[i] = (biu_ptr)layer;
            }
            biu_object *spec = createGCObject(s, true, (biu_ptr)typeSpecType, nullptr, 2);
            spec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
            object_set_field(spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)layers, FIELD_TAG_COMMON);
            object_set_field(spec, BIU_TYPE_SPEC_RAW_FIELD, (biu_ptr)raw, FIELD_TAG_COMMON);
            return spec;
        }

        // type_var（§8）：body[0] = 参数名；name == nullptr → 不带名字 = Self
        biu_object *makeTypeVar(GCState *s, const char *name)
        {
            biu_object *tv = createGCObject(s, true, (biu_ptr)typeVarType, nullptr, 1);
            tv->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
            if (name != nullptr)
                object_set_field(tv, BIU_TYPE_VAR_NAME_FIELD, (biu_ptr)makeBytes(s, name), FIELD_TAG_COMMON);
            return tv;
        }

        // enum（§10）：body[1] = 符号量 tuple
        biu_object *makeEnum(GCState *s, const char *name, const std::vector<biu_ptr> &symbols)
        {
            biu_object *e = createGCObject(s, true, (biu_ptr)enumType, nullptr, 2);
            e->extendType = BIU_ENUM_EXTEND_TYPE;
            object_set_field(e, BIU_ENUM_NAME_FIELD, (biu_ptr)makeBytes(s, name), FIELD_TAG_COMMON);
            biu_tuple *syms = createGCTuple(s, true, symbols.size());
            for (size_t i = 0; i < symbols.size(); ++i)
                syms->value[i] = symbols[i];
            object_set_field(e, BIU_ENUM_SYMBOLS_FIELD, (biu_ptr)syms, FIELD_TAG_COMMON);
            return e;
        }

        // symbol（§11）：body[1] = 所属枚举（可 NULL = 独立符号量）
        biu_object *makeSymbol(GCState *s, const char *name, biu_ptr enumObj)
        {
            biu_object *sym = createGCObject(s, true, (biu_ptr)symbolType, nullptr, 2);
            sym->extendType = BIU_SYMBOL_EXTEND_TYPE;
            object_set_field(sym, BIU_SYMBOL_NAME_FIELD, (biu_ptr)makeBytes(s, name), FIELD_TAG_COMMON);
            object_set_field(sym, BIU_SYMBOL_ENUM_FIELD, enumObj, FIELD_TAG_COMMON);
            return sym;
        }

        // interface（§12）：body[1] = 接口描述表（2 倍数；(名, biu_field 约束)）、
        // body[2] = 方法参数签名表（与成员索引对齐；此夹具默认全是属性，槽全 NULL）。
        biu_object *makeInterfaceWithSigs(GCState *s, const char *name, biu_tuple *desc,
                                          biu_tuple *sigs)
        {
            biu_object *i = createGCObject(s, true, (biu_ptr)interfaceType, nullptr, 3);
            i->extendType = BIU_INTERFACE_EXTEND_TYPE;
            object_set_field(i, BIU_INTERFACE_NAME_FIELD, (biu_ptr)makeBytes(s, name), FIELD_TAG_COMMON);
            object_set_field(i, BIU_INTERFACE_DESC_FIELD, (biu_ptr)desc, FIELD_TAG_COMMON);
            object_set_field(i, BIU_INTERFACE_METHOD_SIGS_FIELD, (biu_ptr)sigs, FIELD_TAG_COMMON);
            return i;
        }

        biu_object *makeInterface(GCState *s, const char *name, biu_tuple *desc)
        {
            const size_t memberCount = desc != nullptr ? desc->size / 2 : 0;
            biu_tuple *sigs = createGCTuple(s, true, memberCount);
            for (size_t i = 0; i < memberCount; i++)
                sigs->value[i] = nullptr;
            return makeInterfaceWithSigs(s, name, desc, sigs);
        }

        // 接口描述表：value[n*2] = 名、value[n*2+1] = biu_field_create(约束, tag)
        biu_tuple *makeIfaceDesc(GCState *s, const std::vector<std::pair<const char *, biu_ptr>> &members)
        {
            biu_tuple *d = createGCTuple(s, true, members.size() * 2);
            for (size_t i = 0; i < members.size(); ++i)
            {
                d->value[i * 2] = (biu_ptr)makeBytes(s, members[i].first);
                d->value[i * 2 + 1] = (biu_ptr)biu_field_create(members[i].second, FIELD_TAG_CONST);
            }
            return d;
        }

        // type_exp（§13）：body[0] = kind（union/inter 符号量）、body[1+]=组成类型
        biu_object *makeTypeExp(GCState *s, biu_ptr kind, const std::vector<biu_ptr> &members)
        {
            biu_object *e = createGCObject(s, true, (biu_ptr)typeExpType, nullptr, 1 + (uint32_t)members.size());
            e->extendType = BIU_TYPE_EXP_EXTEND_TYPE;
            object_set_field(e, BIU_TYPE_EXP_KIND_FIELD, kind, FIELD_TAG_COMMON);
            for (size_t m = 0; m < members.size(); ++m)
                object_set_field(e, BIU_TYPE_EXP_MEMBERS_BASE + m, members[m], FIELD_TAG_COMMON);
            return e;
        }

        // 读 type_spec 分层（body[0]）
        static biu_tuple *specLayers(biu_object *spec)
        {
            return (biu_tuple *)biu_field_get_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
        }
    };
} // namespace

// ---------------------------------------------------------------------------
// 1. 布局常量
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.LayoutConstants", "[type_sys]")
{
    // 函数描述对象（§2）
    CHECK(BIU_FUNC_NAME_FIELD == 0);
    CHECK(BIU_FUNC_CLOSURE_FIELD == 1);
    CHECK(BIU_FUNC_SPEC_DESC_FIELD == 2);
    CHECK(BIU_FUNC_PTR_FIELD == 3);
    CHECK(BIU_FUNC_RET_FIELD == 4);
    CHECK(BIU_FUNC_ARG_DESC_FIELD == 5);
    CHECK(BIU_FUNC_EXTEND_TYPE == 1);
    // 参数描述对象（§4）
    CHECK(BIU_PARAM_NAME_OFF == 0);
    CHECK(BIU_PARAM_TYPE_OFF == 1);
    CHECK(BIU_PARAM_DEFAULT_OFF == 2);
    CHECK(BIU_PARAM_STRIDE == 3);
    // 成员索引表（§5.3）
    CHECK(BIU_MEMBER_INDEX_NAME_OFF == 0);
    CHECK(BIU_MEMBER_INDEX_TYPE_OFF == 1);
    CHECK(BIU_MEMBER_INDEX_STRIDE == 2);
    // Class（§5.2）
    CHECK(BIU_CLASS_NAME_FIELD == 0);
    CHECK(BIU_CLASS_CLOSURE_FIELD == 1);
    CHECK(BIU_CLASS_SPEC_DESC_FIELD == 2);
    CHECK(BIU_CLASS_MEMBER_INDEX_FIELD == 3);
    CHECK(BIU_CLASS_MIXINS_FIELD == 4);
    CHECK(BIU_CLASS_AST_FIELD == 5);
    CHECK(BIU_CLASS_OP_TABLE_FIELD == 6);
    CHECK(BIU_CLASS_CLASS_MEMBER_INDEX_FIELD == 7);
    CHECK(BIU_CLASS_MEMBERS_BASE == 8);
    CHECK(BIU_CLASS_EXTEND_TYPE == 2);
    // 运算符重载表（§5.2.1）
    CHECK((int)BIU_OP_COUNT == 17); // 契约值（op_enum.h 的 static_assert 冻结）
    CHECK(BIU_OP_IMPL_STRIDE == 3);
    CHECK(BIU_OP_IMPL_LEFT_OFF == 0);
    CHECK(BIU_OP_IMPL_RIGHT_OFF == 1);
    CHECK(BIU_OP_IMPL_FUNC_OFF == 2);
    // type_spec（§7.2）
    CHECK(BIU_TYPE_SPEC_ARGS_FIELD == 0);
    CHECK(BIU_TYPE_SPEC_RAW_FIELD == 1);
    CHECK(BIU_TYPE_SPEC_EXTEND_TYPE == 3);
    // type_var（§8）
    CHECK(BIU_TYPE_VAR_NAME_FIELD == 0);
    CHECK(BIU_TYPE_VAR_EXTEND_TYPE == 4);
    // enum（§10）
    CHECK(BIU_ENUM_NAME_FIELD == 0);
    CHECK(BIU_ENUM_SYMBOLS_FIELD == 1);
    CHECK(BIU_ENUM_EXTEND_TYPE == 5);
    // symbol（§11）
    CHECK(BIU_SYMBOL_NAME_FIELD == 0);
    CHECK(BIU_SYMBOL_ENUM_FIELD == 1);
    CHECK(BIU_SYMBOL_EXTEND_TYPE == 6);
    // interface（§12）
    CHECK(BIU_INTERFACE_NAME_FIELD == 0);
    CHECK(BIU_INTERFACE_DESC_FIELD == 1);
    CHECK(BIU_INTERFACE_METHOD_SIGS_FIELD == 2);
    CHECK(BIU_INTERFACE_EXTEND_TYPE == 7);
    // type_exp（§13）
    CHECK(BIU_TYPE_EXP_KIND_FIELD == 0);
    CHECK(BIU_TYPE_EXP_MEMBERS_BASE == 1);
    CHECK(BIU_TYPE_EXP_EXTEND_TYPE == 8);
    // 8 个 extendType 常量互异（种类识别依赖该值，见 type_sys.h）
    CHECK(BIU_FUNC_EXTEND_TYPE != BIU_CLASS_EXTEND_TYPE);
    CHECK(BIU_CLASS_EXTEND_TYPE != BIU_TYPE_SPEC_EXTEND_TYPE);
    CHECK(BIU_TYPE_SPEC_EXTEND_TYPE != BIU_TYPE_VAR_EXTEND_TYPE);
    CHECK(BIU_TYPE_VAR_EXTEND_TYPE != BIU_ENUM_EXTEND_TYPE);
    CHECK(BIU_ENUM_EXTEND_TYPE != BIU_SYMBOL_EXTEND_TYPE);
    CHECK(BIU_SYMBOL_EXTEND_TYPE != BIU_INTERFACE_EXTEND_TYPE);
    CHECK(BIU_INTERFACE_EXTEND_TYPE != BIU_TYPE_EXP_EXTEND_TYPE);
}

TEST_CASE("TypeSys.ObjectSlotLayout", "[type_sys]")
{
    TypeSysTestFixture f;

    // class：type → builtin.Class；body[0] 名 / body[2] spec_desc / body[3] 成员索引 / body[4] 基类
    biu_tuple *mi = makeMemberIndex(f.state, {{"__init__", nullptr}, {"x", nullptr}});
    biu_object *cls = f.makeClass(f.state, "Foo", mi, nullptr);
    CHECK(cls->head.type == GC_TYPE_OBJECT);
    CHECK(cls->type == (biu_ptr)f.classType);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(cls->size == BIU_CLASS_MEMBERS_BASE + 2);
    CHECK(bytesEqCStr((biu_ptr)biu_field_get_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "Foo"));
    CHECK((biu_ptr)biu_field_get_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]) == (biu_ptr)mi);

    // 函数描述对象：type → builtin.Func；body[5] 参数描述
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *desc = f.makeFuncDesc(f.state, nullptr, nullptr, pd);
    CHECK(desc->type == (biu_ptr)f.funcType);
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK((biu_ptr)biu_field_get_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]) == (biu_ptr)pd);

    // type_var：body[0] 名
    biu_object *tv = f.makeTypeVar(f.state, "T");
    CHECK(tv->type == (biu_ptr)f.typeVarType);
    CHECK(bytesEqCStr((biu_ptr)biu_field_get_ptr(tv->body[BIU_TYPE_VAR_NAME_FIELD]), "T"));

    // symbol：body[1] 所属枚举
    biu_object *e = f.makeEnum(f.state, "E", {});
    biu_object *sym = f.makeSymbol(f.state, "S", (biu_ptr)e);
    CHECK(sym->type == (biu_ptr)f.symbolType);
    CHECK((biu_ptr)biu_field_get_ptr(sym->body[BIU_SYMBOL_ENUM_FIELD]) == (biu_ptr)e);

    // type_exp：body[0] kind
    biu_object *exp = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {});
    CHECK(exp->type == (biu_ptr)f.typeExpType);
    CHECK((biu_ptr)biu_field_get_ptr(exp->body[BIU_TYPE_EXP_KIND_FIELD]) == (biu_ptr)f.unionSym);

    // biu_is_type_object：NULL / 类型对象为真；实例 / native 为假
    CHECK(biu_is_type_object(nullptr) == true);
    CHECK(biu_is_type_object((biu_ptr)cls) == true);
    biu_object *inst = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 2); // extendType 0
    CHECK(biu_is_type_object((biu_ptr)inst) == false);
    biu_native *n = createGCNative(f.state, true, 1);
    CHECK(biu_is_type_object((biu_ptr)n) == false);
}

// ---------------------------------------------------------------------------
// 2. biu_type_spec（§7.3）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.TypeSpecBasic", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_object *typeVarT = f.makeTypeVar(f.state, "T");

    // 无特化参数的类：空实参 → 1 层（空）；带实参 → 报错
    biu_object *plain = f.makeClass(f.state, "Plain", nullptr, nullptr);
    biu_tuple *empty = createGCTuple(f.state, true, 0);
    biu_ptr spec0 = biu_type_spec(&f.ctx, (biu_ptr)plain, (biu_ptr)empty);
    REQUIRE(spec0 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)spec0)->head.type == GC_TYPE_OBJECT);
    CHECK(((biu_object *)spec0)->type == (biu_ptr)f.typeSpecType);
    CHECK(((biu_object *)spec0)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)spec0)->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)plain);
    biu_tuple *layers0 = TypeSysTestFixture::specLayers((biu_object *)spec0);
    REQUIRE(layers0 != nullptr);
    CHECK(layers0->size == 1);
    CHECK(((biu_tuple *)layers0->value[0])->size == 0);

    f.ctx.exception = nullptr;
    biu_tuple *oneArg = createGCTuple(f.state, true, 1);
    oneArg->value[0] = (biu_ptr)classC;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)plain, (biu_ptr)oneArg) == nullptr); // 无 spec_desc 带实参 → 报错
    CHECK(f.ctx.exception != nullptr);

    // 可特化类（spec_desc 约束槽 = NULL = builtin.None）：约束 NULL → 仅 NULL 类型实参满足
    f.ctx.exception = nullptr;
    biu_object *gen = f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {nullptr}, {nullptr}));
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)oneArg) == nullptr); // classC 非 NULL 约束扩展 → 报错
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    biu_tuple *nullArg = createGCTuple(f.state, true, 1);
    nullArg->value[0] = nullptr; // NULL 类型实参（恒等：biu_type_is_type(&f.ctx, NULL, NULL)）
    biu_ptr specNull = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)nullArg);
    REQUIRE(specNull != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *layersN = TypeSysTestFixture::specLayers((biu_object *)specNull);
    CHECK(layersN->size == 1);
    CHECK(((biu_tuple *)layersN->value[0])->value[0] == nullptr);

    // 约束为具体类：实参须为其扩展（NULL 为任意类型的扩展）
    f.ctx.exception = nullptr;
    biu_object *cons = f.makeClass(f.state, "Cons", nullptr, nullptr, nullptr,
                                   (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)classC}, {nullptr}));
    biu_tuple *argC = createGCTuple(f.state, true, 1);
    argC->value[0] = (biu_ptr)classC;
    biu_ptr specC = biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)argC);
    REQUIRE(specC != nullptr); // classC 是 classC 的扩展（恒等）
    CHECK(f.ctx.exception == nullptr);

    f.ctx.exception = nullptr;
    biu_tuple *argD = createGCTuple(f.state, true, 1);
    argD->value[0] = (biu_ptr)classD;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)argD) == nullptr); // classD 非 classC 扩展 → 报错
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    biu_tuple *argNull2 = createGCTuple(f.state, true, 1);
    argNull2->value[0] = nullptr;
    biu_ptr specN2 = biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)argNull2);
    REQUIRE(specN2 != nullptr); // NULL 是所有类型的扩展
    CHECK(f.ctx.exception == nullptr);

    // 非类型实参（native）→ 报错
    f.ctx.exception = nullptr;
    biu_native *nat = createGCNative(f.state, true, 7);
    biu_tuple *argNat = createGCTuple(f.state, true, 1);
    argNat->value[0] = (biu_ptr)nat;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)argNat) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 占位符 type_var 也是类型对象 → biu_is_type_object 通过，但非约束扩展 → 报错
    f.ctx.exception = nullptr;
    biu_tuple *argTV = createGCTuple(f.state, true, 1);
    argTV->value[0] = (biu_ptr)typeVarT;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)argTV) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // callee 不可特化 / args 非 tuple / 实参数不符
    f.ctx.exception = nullptr;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)nat, (biu_ptr)argC) == nullptr); // native callee
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)nat) == nullptr); // args 非 tuple
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_tuple *twoArgs = createGCTuple(f.state, true, 2);
    twoArgs->value[0] = (biu_ptr)classC;
    twoArgs->value[1] = (biu_ptr)classC;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)cons, (biu_ptr)twoArgs) == nullptr); // 实参数 ≠ 特化参数数
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("TypeSys.TypeSpecLayering", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);

    // 函数描述对象特化 → 1 层；spec'd 缺末层 → 追加层
    biu_object *fd = f.makeFuncDesc(f.state, nullptr, nullptr, nullptr,
                                    (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)classC}, {nullptr}));
    biu_tuple *argC = createGCTuple(f.state, true, 1);
    argC->value[0] = (biu_ptr)classC;

    biu_ptr spec1 = biu_type_spec(&f.ctx, (biu_ptr)fd, (biu_ptr)argC);
    REQUIRE(spec1 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)spec1)->type == (biu_ptr)f.typeSpecType);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)spec1)->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)fd);
    biu_tuple *l1 = TypeSysTestFixture::specLayers((biu_object *)spec1);
    REQUIRE(l1 != nullptr);
    CHECK(l1->size == 1);
    CHECK(((biu_tuple *)l1->value[0])->size == 1);
    CHECK(((biu_tuple *)l1->value[0])->value[0] == (biu_ptr)classC);

    // spec'd → 追加第二层（层顺序：最外层 → 最内层）
    biu_ptr spec2 = biu_type_spec(&f.ctx, (biu_ptr)spec1, (biu_ptr)argC);
    REQUIRE(spec2 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)spec2)->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)fd);
    biu_tuple *l2 = TypeSysTestFixture::specLayers((biu_object *)spec2);
    REQUIRE(l2 != nullptr);
    CHECK(l2->size == 2);
    CHECK(((biu_tuple *)l2->value[0])->value[0] == (biu_ptr)classC); // 第一层原样
    CHECK(((biu_tuple *)l2->value[1])->value[0] == (biu_ptr)classC); // 追加层

    // 类特化同样分层
    biu_object *gen = f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)classC}, {nullptr}));
    biu_ptr sG1 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argC);
    REQUIRE(sG1 != nullptr);
    biu_ptr sG2 = biu_type_spec(&f.ctx, (biu_ptr)sG1, (biu_ptr)argC);
    REQUIRE(sG2 != nullptr);
    CHECK(TypeSysTestFixture::specLayers((biu_object *)sG2)->size == 2);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)sG2)->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)gen);
}

TEST_CASE("TypeSys.TypeSpecStructuralEquivalence", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_tuple *sameMembers = makeMemberIndex(f.state, {{"x", (biu_ptr)f.any}});
    biu_object *classC = f.makeClass(f.state, "C", sameMembers, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", sameMembers, nullptr);
    biu_object *gen = f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *otherGen = f.makeClass(f.state, "OtherGen", nullptr, nullptr, nullptr,
                                       (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));

    auto oneArg = [&](biu_ptr v) {
        biu_tuple *t = createGCTuple(f.state, true, 1);
        t->value[0] = v;
        return t;
    };

    biu_tuple *argC = oneArg((biu_ptr)classC);
    biu_tuple *argD = oneArg((biu_ptr)classD);
    biu_ptr spec1 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argC);
    biu_ptr spec2 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argC);
    biu_ptr specD = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argD);
    biu_ptr specOther = biu_type_spec(&f.ctx, (biu_ptr)otherGen, (biu_ptr)argC);
    REQUIRE(spec1 != nullptr);
    REQUIRE(spec2 != nullptr);
    REQUIRE(specD != nullptr);
    REQUIRE(specOther != nullptr);
    REQUIRE(spec1 != spec2); // 不做驻留 / 规范化：运行期仍是两个对象

    // 独立求值的相同特化双向等价；不同实参 / 不同原始类型不相等。
    CHECK(biu_type_is_type(&f.ctx, spec1, spec2) == true);
    CHECK(biu_type_is_type(&f.ctx, spec2, spec1) == true);
    CHECK(biu_type_is_type(&f.ctx, spec1, specD) == false);
    CHECK(biu_type_is_type(&f.ctx, specD, spec1) == false);
    CHECK(biu_type_is_type(&f.ctx, spec1, specOther) == false);
    CHECK(biu_type_is_type(&f.ctx, specOther, spec1) == false);

    // 原始类型扩展保持不变；反向不成立。
    CHECK(biu_type_is_type(&f.ctx, spec1, (biu_ptr)gen) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)gen, spec1) == false);

    // 实例的类型是其中一个特化时，满足结构等价的另一个特化约束。
    biu_ptr specInst = (biu_ptr)createGCObject(f.state, true, spec1, nullptr, 0);
    CHECK(biu_obj_is_type(&f.ctx, specInst, spec2) == true);
    CHECK(biu_obj_is_type(&f.ctx, specInst, specD) == false);
    CHECK(biu_obj_is_type(&f.ctx, specInst, (biu_ptr)gen) == true);

    // 嵌套特化递归比较：List{Box{Int}} 与另一次求值的同构类型等价；
    // 内层实参不同的嵌套特化不等价。
    biu_object *listClass = f.makeClass(f.state, "ListLike", nullptr, nullptr, nullptr,
                                        (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *boxClass = f.makeClass(f.state, "BoxLike", nullptr, nullptr, nullptr,
                                       (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_ptr boxC1 = biu_type_spec(&f.ctx, (biu_ptr)boxClass, (biu_ptr)argC);
    biu_ptr boxC2 = biu_type_spec(&f.ctx, (biu_ptr)boxClass, (biu_ptr)argC);
    biu_ptr boxD = biu_type_spec(&f.ctx, (biu_ptr)boxClass, (biu_ptr)argD);
    REQUIRE(boxC1 != nullptr);
    REQUIRE(boxC2 != nullptr);
    REQUIRE(boxD != nullptr);
    biu_ptr outer1 = biu_type_spec(&f.ctx, (biu_ptr)listClass, (biu_ptr)oneArg(boxC1));
    biu_ptr outer2 = biu_type_spec(&f.ctx, (biu_ptr)listClass, (biu_ptr)oneArg(boxC2));
    biu_ptr outerD = biu_type_spec(&f.ctx, (biu_ptr)listClass, (biu_ptr)oneArg(boxD));
    REQUIRE(outer1 != nullptr);
    REQUIRE(outer2 != nullptr);
    REQUIRE(outerD != nullptr);
    CHECK(biu_type_is_type(&f.ctx, outer1, outer2) == true);
    CHECK(biu_type_is_type(&f.ctx, outer2, outer1) == true);
    CHECK(biu_type_is_type(&f.ctx, outer1, outerD) == false);
    CHECK(biu_type_is_type(&f.ctx, outerD, outer1) == false);

    // 层数不同或每层实参数不同均不等价。
    biu_ptr layered = biu_type_spec(&f.ctx, spec1, (biu_ptr)argC);
    REQUIRE(layered != nullptr);
    CHECK(biu_type_is_type(&f.ctx, spec1, layered) == false);
    biu_object *emptyLayerSpec = f.makeSpec(f.state, gen, {{}});
    CHECK(biu_type_is_type(&f.ctx, spec1, (biu_ptr)emptyLayerSpec) == false);
    biu_object *twoLayerSpec = f.makeSpec(f.state, gen, {{(biu_ptr)classC}, {(biu_ptr)classC}});
    CHECK(biu_type_is_type(&f.ctx, spec1, (biu_ptr)twoLayerSpec) == false);

    // 类对象仍按身份：成员结构相同不代表同一类。
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classD) == false);
}

// ---------------------------------------------------------------------------
// 3. biu_fill_type_var（§8.2）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.FillTypeVar", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *classZ = f.makeClass(f.state, "Z", nullptr, nullptr);
    biu_object *gen = f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *tvT = f.makeTypeVar(f.state, "T");
    biu_object *tvS = f.makeTypeVar(f.state, "S");

    // 1 层位置替换：target 占位符 T → env 实参 classX
    biu_object *env = f.makeSpec(f.state, gen, {{(biu_ptr)classX}});
    biu_object *target = f.makeSpec(f.state, gen, {{(biu_ptr)tvT}});
    biu_ptr result = biu_fill_type_var(&f.ctx, (biu_ptr)env, (biu_ptr)target);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)result)->type == (biu_ptr)f.typeSpecType);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)result)->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)gen);
    biu_tuple *rl = TypeSysTestFixture::specLayers((biu_object *)result);
    REQUIRE(rl != nullptr);
    CHECK(rl->size == 1);
    CHECK(((biu_tuple *)rl->value[0])->value[0] == (biu_ptr)classX);

    // 2 层嵌套：从内层向外层替换（最内层做名字校验）
    biu_object *env2 = f.makeSpec(f.state, gen, {{(biu_ptr)classX}, {(biu_ptr)classY}});
    biu_object *target2 = f.makeSpec(f.state, gen, {{(biu_ptr)tvT}, {(biu_ptr)tvT}});
    biu_ptr result2 = biu_fill_type_var(&f.ctx, (biu_ptr)env2, (biu_ptr)target2);
    REQUIRE(result2 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *rl2 = TypeSysTestFixture::specLayers((biu_object *)result2);
    REQUIRE(rl2 != nullptr);
    CHECK(rl2->size == 2);
    CHECK(((biu_tuple *)rl2->value[0])->value[0] == (biu_ptr)classX); // 外层
    CHECK(((biu_tuple *)rl2->value[1])->value[0] == (biu_ptr)classY); // 内层

    // 复合实参递归：type_exp（union T|Z）→ 占位符成员按名消去
    biu_object *expU = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)tvT, (biu_ptr)classZ});
    biu_object *target3 = f.makeSpec(f.state, gen, {{(biu_ptr)expU}});
    biu_ptr result3 = biu_fill_type_var(&f.ctx, (biu_ptr)env, (biu_ptr)target3);
    REQUIRE(result3 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *rl3 = TypeSysTestFixture::specLayers((biu_object *)result3);
    biu_object *filledExp = (biu_object *)((biu_tuple *)rl3->value[0])->value[0];
    REQUIRE(filledExp != nullptr);
    CHECK(filledExp->head.type == GC_TYPE_OBJECT);
    CHECK((biu_ptr)biu_field_get_ptr(filledExp->body[BIU_TYPE_EXP_KIND_FIELD]) == (biu_ptr)f.unionSym);
    CHECK((biu_ptr)biu_field_get_ptr(filledExp->body[BIU_TYPE_EXP_MEMBERS_BASE + 0]) == (biu_ptr)classX);
    CHECK((biu_ptr)biu_field_get_ptr(filledExp->body[BIU_TYPE_EXP_MEMBERS_BASE + 1]) == (biu_ptr)classZ);

    // 错误：层数不一致
    f.ctx.exception = nullptr;
    biu_object *target1L = f.makeSpec(f.state, gen, {{(biu_ptr)tvT}});
    CHECK(biu_fill_type_var(&f.ctx, (biu_ptr)env2, (biu_ptr)target1L) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 错误：env 对应实参仍为占位符
    f.ctx.exception = nullptr;
    biu_object *envPlaceholder = f.makeSpec(f.state, gen, {{(biu_ptr)tvT}});
    CHECK(biu_fill_type_var(&f.ctx, (biu_ptr)envPlaceholder, (biu_ptr)target1L) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 错误：占位符名字与最内层 scope 参数名表不符（"S" ≠ "T"）
    f.ctx.exception = nullptr;
    biu_object *targetBadName = f.makeSpec(f.state, gen, {{(biu_ptr)tvS}});
    CHECK(biu_fill_type_var(&f.ctx, (biu_ptr)env, (biu_ptr)targetBadName) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 错误：env / target 非类型特化对象
    f.ctx.exception = nullptr;
    CHECK(biu_fill_type_var(&f.ctx, (biu_ptr)gen, (biu_ptr)target1L) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 3b. 命名 type_var / 函数→类两层环境消解（任务 10.1）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.NamedTypeVarAndEnvResolution", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr named = biu_named_type_var(&f.ctx, (biu_ptr)makeBytes(f.state, "T"), false);
    REQUIRE(named != nullptr);
    CHECK(((biu_object *)named)->type == (biu_ptr)f.typeVarType);
    CHECK(((biu_object *)named)->extendType == BIU_TYPE_VAR_EXTEND_TYPE);
    CHECK(bytesEqCStr((biu_ptr)biu_field_get_ptr(((biu_object *)named)->body[BIU_TYPE_VAR_NAME_FIELD]), "T"));
    CHECK_FALSE(biu_is_self_type(named));
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    CHECK(biu_is_self_type((biu_ptr)selfVar));

    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_tuple *funcSpec = makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *rawDesc = f.makeFuncDesc(f.state, nullptr, nullptr, nullptr, (biu_ptr)funcSpec);
    biu_object *funcEnv = f.makeSpec(f.state, rawDesc, {{(biu_ptr)classX}});

    // 函数自身环境：T → X。
    CHECK(biu_resolve_param_constraint_envs(&f.ctx, funcEnv, rawDesc, NULL, NULL, named, NULL) ==
          (biu_ptr)classX);
    CHECK(f.ctx.exception == nullptr);

    // Self 仍按 selfSource 的当前类型解析（类对象 → 自身）。
    CHECK(biu_resolve_param_constraint_envs(&f.ctx, NULL, NULL, NULL, NULL, (biu_ptr)selfVar,
                                            (biu_ptr)classY) == (biu_ptr)classY);

    // 类环境：Box{E} 的 E → Y；嵌套的 ListLike{E} 即使 ListLike 的参数名是 T，也按
    // 外层类环境的 E 递归消去（不要求占位符名等于被嵌套类型的参数名）。
    biu_object *listClass = f.makeClass(
        f.state, "ListLike", nullptr, nullptr, nullptr,
        (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *genClass = f.makeClass(
        f.state, "Gen", nullptr, nullptr, nullptr,
        (biu_ptr)makeParamDesc(f.state, {"E"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *tvE = f.makeTypeVar(f.state, "E");
    biu_object *nested = f.makeSpec(f.state, listClass, {{(biu_ptr)tvE}});
    biu_object *classEnv = f.makeSpec(f.state, genClass, {{(biu_ptr)classY}});
    CHECK(biu_resolve_param_constraint_envs(&f.ctx, NULL, NULL, classEnv, genClass,
                                            (biu_ptr)tvE, (biu_ptr)classEnv) ==
          (biu_ptr)classY);
    biu_ptr resolvedNested = biu_resolve_param_constraint_envs(
        &f.ctx, NULL, NULL, classEnv, genClass, (biu_ptr)nested, (biu_ptr)classEnv);
    REQUIRE(resolvedNested != nullptr);
    biu_tuple *layers = TypeSysTestFixture::specLayers((biu_object *)resolvedNested);
    REQUIRE(layers != nullptr);
    REQUIRE(layers->size == 1);
    CHECK(((biu_tuple *)layers->value[0])->value[0] == (biu_ptr)classY);

    // 名字不在任何环境 → 置错。
    biu_object *tvZ = f.makeTypeVar(f.state, "Z");
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_envs(&f.ctx, funcEnv, rawDesc, NULL, NULL,
                                            (biu_ptr)tvZ, NULL) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 4. biu_vtable_create（§9.3）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.VTableCreate", "[type_sys]")
{
    TypeSysTestFixture f;
    // B(a,c,b) → A(a,b)：field_index = [0, 2]
    biu_object *classA = f.makeClass(f.state, "A", makeMemberIndex(f.state, {{"a", nullptr}, {"b", nullptr}}), nullptr);
    biu_object *classB = f.makeClass(f.state, "B",
                                     makeMemberIndex(f.state, {{"a", nullptr}, {"c", nullptr}, {"b", nullptr}}), nullptr);
    biu_bytes *vt = biu_vtable_create(&f.ctx, classB, classA);
    REQUIRE(vt != nullptr);
    CHECK(vt->head.type == GC_TYPE_BYTES);
    CHECK(vt->size == 2 * sizeof(uintptr_t) + 2 * sizeof(uint32_t) + sizeof(uint32_t));

    uintptr_t fromV = 0, toV = 0;
    uint32_t refcount = 0, idx0 = 0, idx1 = 0;
    memcpy(&fromV, vt->value, sizeof(uintptr_t));
    memcpy(&toV, vt->value + sizeof(uintptr_t), sizeof(uintptr_t));
    memcpy(&refcount, vt->value + 2 * sizeof(uintptr_t), sizeof(uint32_t));
    memcpy(&idx0, vt->value + 2 * sizeof(uintptr_t) + sizeof(uint32_t), sizeof(uint32_t));
    memcpy(&idx1, vt->value + 2 * sizeof(uintptr_t) + 2 * sizeof(uint32_t), sizeof(uint32_t));
    CHECK(fromV == reinterpret_cast<uintptr_t>(classB));
    CHECK(toV == reinterpret_cast<uintptr_t>(classA));
    CHECK(refcount == 0); // 计数槽（头部后固定偏移、field_index 之前）：直接 create 未标记 cache-managed → 低 31 位计数恒 0
    CHECK(idx0 == 0); // a → a
    CHECK(idx1 == 2); // b → b（B 中位于槽 2）

    // 缺失成员 → NULL
    biu_object *classM = f.makeClass(f.state, "M", makeMemberIndex(f.state, {{"zzz", nullptr}}), nullptr);
    CHECK(biu_vtable_create(&f.ctx, classB, classM) == nullptr);

    // 非类对象 → NULL
    biu_native *nat = createGCNative(f.state, true, 1);
    CHECK(biu_vtable_create(&f.ctx, (biu_object *)nat, classA) == nullptr);
}

// ---------------------------------------------------------------------------
// 4b. biu_vtable_get（§9.4 全局缓存）：命中恒等 / 不同键 / 内容一致 / 无效对不缓存 /
//     降级不缓存 / GC 存活 / iface 引用计数与条目回收
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.VTableGetCaches", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classA = f.makeClass(f.state, "A", makeMemberIndex(f.state, {{"a", nullptr}, {"b", nullptr}}), nullptr);
    biu_object *classB = f.makeClass(f.state, "B",
                                     makeMemberIndex(f.state, {{"a", nullptr}, {"c", nullptr}, {"b", nullptr}}), nullptr);

    // init 已分配缓存：pin=true 空 hash_map（extendType = BIU_HASH_MAP_EXTEND_TYPE）
    REQUIRE(f.ctx.vtableCache != nullptr);
    CHECK(((biu_object *)f.ctx.vtableCache)->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 0);

    // 相同 (from, to) 指针对 → 连续 get 指针恒等（缓存命中，不重复生成）
    biu_bytes *vt1 = biu_vtable_get(&f.ctx, classB, classA);
    REQUIRE(vt1 != nullptr);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 1);
    biu_bytes *vt2 = biu_vtable_get(&f.ctx, classB, classA);
    CHECK(vt2 == vt1); // 同一指针

    // 不同指针对 → 新条目、新指针（B→C 与 B→A 键不同；C={a} 是 B 成员的子集，方向合法）
    biu_object *classC = f.makeClass(f.state, "C", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_bytes *vt3 = biu_vtable_get(&f.ctx, classB, classC);
    REQUIRE(vt3 != nullptr);
    CHECK(vt3 != vt1);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 2);

    // 缓存 vt 与直接 create 输出一致（size / 头部指针 / field_index；计数槽经
    // biu_vtable_refcount 断言——缓存条目已置 cache-managed 位，原始计数槽字节 ≠ 0）
    biu_bytes *raw = biu_vtable_create(&f.ctx, classB, classA);
    REQUIRE(raw != nullptr);
    CHECK(vt1->size == raw->size);
    CHECK(memcmp(vt1->value, raw->value, 2 * sizeof(uintptr_t)) == 0); // 头部 from/to
    CHECK(memcmp(vt1->value + 2 * sizeof(uintptr_t) + sizeof(uint32_t),
                 raw->value + 2 * sizeof(uintptr_t) + sizeof(uint32_t),
                 raw->size - 2 * sizeof(uintptr_t) - sizeof(uint32_t)) == 0); // field_index[]（跳过前置计数槽）
    CHECK(biu_vtable_refcount(vt1) == 0); // 尚无 iface 引用
}

TEST_CASE("TypeSys.VTableGetFallback", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classA = f.makeClass(f.state, "A", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_object *classB = f.makeClass(f.state, "B", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);

    // 未调用 init 的 ctx（vtableCache 为 NULL）→ 降级为不缓存直接创建
    runtime_ctx rawCtx;
    memset(&rawCtx, 0, sizeof(rawCtx));
    rawCtx.state = f.state;
    rawCtx.vtableCache = nullptr; // 模拟未初始化 / init OOM
    biu_bytes *vt = biu_vtable_get(&rawCtx, classB, classA);
    REQUIRE(vt != nullptr);
    CHECK(rawCtx.vtableCache == nullptr); // 不创建缓存
    CHECK(vt->size == 2 * sizeof(uintptr_t) + 1 * sizeof(uint32_t) + sizeof(uint32_t));
    CHECK(biu_vtable_refcount(vt) == 0); // 未标记 cache-managed
    uintptr_t fromV = 0, toV = 0;
    memcpy(&fromV, vt->value, sizeof(uintptr_t));
    memcpy(&toV, vt->value + sizeof(uintptr_t), sizeof(uintptr_t));
    CHECK(fromV == reinterpret_cast<uintptr_t>(classB));
    CHECK(toV == reinterpret_cast<uintptr_t>(classA));
}

TEST_CASE("TypeSys.VTableGetInvalid", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classB = f.makeClass(f.state, "B",
                                     makeMemberIndex(f.state, {{"a", nullptr}, {"c", nullptr}, {"b", nullptr}}), nullptr);
    biu_object *classM = f.makeClass(f.state, "M", makeMemberIndex(f.state, {{"zzz", nullptr}}), nullptr);

    // NULL 入参 → NULL，且不触发创建（vtableCache 保持 init 后的空缓存）
    CHECK(biu_vtable_get(nullptr, classB, classM) == nullptr);
    CHECK(biu_vtable_get(&f.ctx, nullptr, classM) == nullptr);
    CHECK(biu_vtable_get(&f.ctx, classB, nullptr) == nullptr);
    REQUIRE(f.ctx.vtableCache != nullptr);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 0);

    // 缺成员对 → NULL 且不缓存失败（避免无效键无限膨胀）
    CHECK(biu_vtable_get(&f.ctx, classB, classM) == nullptr);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 0);
}

TEST_CASE("TypeSys.VTableRefcount", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classA = f.makeClass(f.state, "A", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_object *classB = f.makeClass(f.state, "B", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_bytes *vt = biu_vtable_get(&f.ctx, classB, classA);
    REQUIRE(vt != nullptr);
    CHECK(biu_vtable_refcount(vt) == 0); // 尚无 iface 引用

    // iface 引用 → retain（rc 1）；第二个 iface → rc 2
    biu_object *data1 = createGCObject(f.state, false, (biu_ptr)classA, nullptr, 0);
    biu_iface *ifc1 = createGCIface(f.state, false, vt, data1);
    CHECK(biu_vtable_refcount(vt) == 1);
    biu_object *data2 = createGCObject(f.state, false, (biu_ptr)classA, nullptr, 0);
    biu_iface *ifc2 = createGCIface(f.state, false, vt, data2);
    CHECK(biu_vtable_refcount(vt) == 2);

    // iface 全部不可达 → GCCollect×2（context = runtime_ctx*）→ 回收并 release → rc 归 0、
    // 缓存条目同步移除。
    // 一周期宽限：新创建未 pin 对象入灰队列时 mark = cw ^ GC_MARKING，第一轮 collect
    // 只将其标记为黑（存活），第二轮才真正回收（见 gc.c PREPARE / sweep 注释）。
    (void)ifc1;
    (void)ifc2;
    GCCollect(f.state, &f.ctx);
    GCCollect(f.state, &f.ctx);
    CHECK(biu_vtable_refcount(vt) == 0);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 0);

    // 条目已移除 → 再 get 返回新指针（重生成）
    biu_bytes *vt2 = biu_vtable_get(&f.ctx, classB, classA);
    REQUIRE(vt2 != nullptr);
    CHECK(vt2 != vt);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 1);

    // 收尾：旧 vt 无引用，下一轮收集回收；新条目（rc==0 新鲜）跨周期存活
    GCCollect(f.state, &f.ctx);
    CHECK(biu_hash_map_size(f.ctx.vtableCache) == 1);
    CHECK(biu_vtable_refcount(vt2) == 0);
}

TEST_CASE("TypeSys.VTableGetGCSurvive", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classA = f.makeClass(f.state, "A", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_object *classB = f.makeClass(f.state, "B", makeMemberIndex(f.state, {{"a", nullptr}}), nullptr);
    biu_bytes *vt = biu_vtable_get(&f.ctx, classB, classA);
    REQUIRE(vt != nullptr);

    // 无 iface 引用（rc==0 的新鲜条目）；两轮收集后缓存与缓存值仍存活（pin=true）
    GCCollect(f.state, &f.ctx);
    GCCollect(f.state, &f.ctx);
    CHECK(biu_vtable_refcount(vt) == 0);
    biu_bytes *vt2 = biu_vtable_get(&f.ctx, classB, classA);
    CHECK(vt2 == vt); // 同一指针，内容仍有效
    uintptr_t fromV = 0, toV = 0;
    memcpy(&fromV, vt->value, sizeof(uintptr_t));
    memcpy(&toV, vt->value + sizeof(uintptr_t), sizeof(uintptr_t));
    CHECK(fromV == reinterpret_cast<uintptr_t>(classB));
    CHECK(toV == reinterpret_cast<uintptr_t>(classA));
}

// ---------------------------------------------------------------------------
// 5. biu_new（§5.4-§5.6）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.NewInstance", "[type_sys]")
{
    TypeSysTestFixture f;

    // 预填充函数对象（AST = class body[5] 的函数对象；native = mockPrefill）
    biu_object *astDesc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockPrefill), nullptr, nullptr);
    biu_object *astA = f.makeFunction(f.state, astDesc, nullptr);
    biu_object *astB = f.makeFunction(f.state, astDesc, nullptr);

    // 基类 A 与派生类 B（B 的基类列表 = (A,)）
    biu_object *classA = f.makeClass(f.state, "A",
                                     makeMemberIndex(f.state, {{"__init__", nullptr}, {"x", nullptr}}), nullptr,
                                     (biu_ptr)astA);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)classA;
    biu_object *classB = f.makeClass(f.state, "B",
                                     makeMemberIndex(f.state, {{"__init__", nullptr}, {"y", nullptr}}), mixins,
                                     (biu_ptr)astB);

    // __init__：描述对象参数表 1 参（装配后透传给 mockInit）
    biu_object *initDesc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockInit), nullptr,
                                          makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr}));
    g_initFn = f.makeFunction(f.state, initDesc, nullptr);

    biu_native *v0 = createGCNative(f.state, true, 10);
    biu_tuple *args = createGCTuple(f.state, true, 1);
    args->value[0] = (biu_ptr)v0;

    biu_ptr instPtr = biu_new(&f.ctx, (biu_ptr)classB, (biu_ptr)args, nullptr);
    REQUIRE(instPtr != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_object *inst = (biu_object *)instPtr;
    CHECK(inst->head.type == GC_TYPE_OBJECT);
    CHECK(inst->extendType == 0); // 实例本身不是类型对象
    CHECK(inst->type == (biu_ptr)classB);
    CHECK(inst->size == 2); // 成员索引表长度 N

    // 预填充顺序：基类 A 先 → 当前类 B 后；args = (实例, 实例化用索引表 = B 的索引表)
    REQUIRE(f.record.prefillOrder.size() == 2);
    CHECK(f.record.prefillOrder[0] == (biu_ptr)astA);
    CHECK(f.record.prefillOrder[1] == (biu_ptr)astB);
    CHECK(f.record.prefillInst[0] == instPtr);
    CHECK(f.record.prefillInst[1] == instPtr);
    // 基类预填充也用派生类索引表（B 的成员索引表）
    biu_tuple *bIndex = (biu_tuple *)biu_field_get_ptr(classB->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    CHECK(f.record.prefillIndex[0] == (biu_ptr)bIndex);
    CHECK(f.record.prefillIndex[1] == (biu_ptr)bIndex);

    // __init__ 经 biu_call 调用：收到透传 args（size 恰合 → 复用），实例已挂 closure
    CHECK(f.record.initCalls == 1);
    CHECK(f.record.initCallee == (biu_ptr)g_initFn);
    CHECK(f.record.initArgs == (biu_ptr)args);
    CHECK((biu_ptr)biu_field_get_ptr(g_initFn->body[BIU_FUNC_OBJ_SELF_FIELD]) == instPtr); // 先挂实例（self 槽）

    // 实例体：__init__ 槽位（0）已被预填充写入
    CHECK((biu_ptr)biu_field_get_ptr(inst->body[0]) == (biu_ptr)g_initFn);

    // 错误：callee 非类（native）
    f.ctx.exception = nullptr;
    biu_native *nat = createGCNative(f.state, true, 1);
    CHECK(biu_new(&f.ctx, (biu_ptr)nat, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("TypeSys.NewInstanceSpecialized", "[type_sys]")
{
    TypeSysTestFixture f;

    biu_object *astDesc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockPrefill), nullptr, nullptr);
    biu_object *astG = f.makeFunction(f.state, astDesc, nullptr);
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);

    // 泛型类 G<T>：成员索引表第 2 项约束为占位符 T
    // 约束用 Any（NULL 约束按冻结语义「仅 NULL 实参满足」，见 type_sys.md §7/§16.1）
    biu_object *tvT = f.makeTypeVar(f.state, "T");
    biu_object *gen = f.makeClass(f.state, "G",
                                  makeMemberIndex(f.state, {{"__init__", nullptr}, {"x", (biu_ptr)tvT}}), nullptr,
                                  (biu_ptr)astG,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));

    biu_object *initDesc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockInit), nullptr,
                                          makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr}));
    g_initFn = f.makeFunction(f.state, initDesc, nullptr);

    // spec'd callee：G<T=X>（经 biu_type_spec 构造）
    biu_tuple *argX = createGCTuple(f.state, true, 1);
    argX->value[0] = (biu_ptr)classX;
    biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argX);
    REQUIRE(spec != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // kwargs 透传：__init__ 装配后收到命名参数
    biu_native *v1 = createGCNative(f.state, true, 20);
    biu_tuple *kw = createGCTuple(f.state, true, 2);
    kw->value[0] = (biu_ptr)makeBytes(f.state, "a");
    kw->value[1] = (biu_ptr)v1;

    biu_ptr instPtr = biu_new(&f.ctx, (biu_ptr)spec, nullptr, (biu_ptr)kw);
    REQUIRE(instPtr != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_object *inst = (biu_object *)instPtr;
    CHECK(inst->type == (biu_ptr)spec); // 实例 type = callee（类型特化的类）

    // 预填充收到的是【消占位后】的新索引表：x 约束 T → X
    REQUIRE(f.record.prefillOrder.size() == 1);
    CHECK(f.record.prefillOrder[0] == (biu_ptr)astG);
    CHECK(f.record.prefillInst[0] == instPtr);
    biu_tuple *filledIndex = (biu_tuple *)f.record.prefillIndex[0];
    REQUIRE(filledIndex != nullptr);
    CHECK(filledIndex->head.type == GC_TYPE_TUPLE);
    CHECK((biu_ptr)biu_field_get_ptr(((biu_object *)gen)->body[BIU_CLASS_MEMBER_INDEX_FIELD]) != (biu_ptr)filledIndex);
    CHECK(filledIndex->value[BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] == (biu_ptr)classX); // 消占位

    // __init__ 透传 kwargs：装配成 final（size 1，值 = kw 值）
    CHECK(f.record.initCalls == 1);
    REQUIRE(f.record.initArgs != nullptr);
    CHECK(((biu_tuple *)f.record.initArgs)->size == 1);
    CHECK(((biu_tuple *)f.record.initArgs)->value[0] == (biu_ptr)v1);
}

// ---------------------------------------------------------------------------
// 6. biu_type_is_type（§16.1）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.TypeIsTypeBasics", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);

    // 恒等
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classC) == true);
    // NULL 底：NULL 是所有类型的扩展
    CHECK(biu_type_is_type(&f.ctx, nullptr, (biu_ptr)classC) == true);
    // base == NULL → 仅 NULL（恒等已覆盖）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, nullptr) == false);
    // Any 顶：所有类型是 Any 的扩展；仅 Any 是 Any 的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.any) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.any, (biu_ptr)classC) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.any, (biu_ptr)f.any) == true); // 恒等
    // 无关类互不扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classD) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classD, (biu_ptr)classC) == false);

    // metatype 规则：类型对象是其 metatype 的实例
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.funcType, (biu_ptr)f.classType) == true);    // builtin.Func 是 class
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.symbolType, (biu_ptr)f.classType) == true);  // builtin.Symbol 是 class
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.classType) == true);        // 类是其 metatype 的实例
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.funcType) == false);        // 非其 metatype
}

TEST_CASE("TypeSys.TypeIsTypeClassChain", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)base;
    biu_object *derived = f.makeClass(f.state, "Derived", nullptr, mixins);

    // 类是其任意基类的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)derived, (biu_ptr)base) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)base, (biu_ptr)derived) == false);

    // 类型特化的类是其原始类的扩展（类型侧 spec → 按原始类型递归）
    biu_tuple *arg = createGCTuple(f.state, true, 1);
    arg->value[0] = (biu_ptr)base;
    biu_object *gen = f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)base}, {nullptr}));
    biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)arg);
    REQUIRE(spec != nullptr);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)spec, (biu_ptr)gen) == true); // spec'd → raw 恒等
    // 基类侧为类型特化对象 → 除恒等外为假
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)gen, (biu_ptr)spec) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)spec, (biu_ptr)spec) == true);
}

TEST_CASE("TypeSys.TypeIsTypeEnumSymbol", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *enumE1 = f.makeEnum(f.state, "E1", {});
    biu_object *enumE2 = f.makeEnum(f.state, "E2", {});
    biu_object *sym1 = f.makeSymbol(f.state, "S1", (biu_ptr)enumE1);
    biu_object *sym2 = f.makeSymbol(f.state, "S2", (biu_ptr)enumE2);

    // 枚举对象互不为扩展（非恒等即假）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)enumE1, (biu_ptr)enumE2) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)enumE1, (biu_ptr)enumE1) == true);
    // 符号量 → 所属枚举为真；其它枚举为假
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)sym1, (biu_ptr)enumE1) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)sym1, (biu_ptr)enumE2) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)sym2, (biu_ptr)enumE1) == false);
    // 符号量是 builtin.Symbol 的实例（metatype 规则）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)sym1, (biu_ptr)f.symbolType) == true);
    // 独立符号量（body[1] = NULL）：非任何枚举的符号量
    biu_object *freeSym = f.makeSymbol(f.state, "Free", nullptr);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)freeSym, (biu_ptr)enumE1) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)freeSym, (biu_ptr)f.symbolType) == true);
}

TEST_CASE("TypeSys.TypeIsTypeFuncDesc", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)base;
    biu_object *derived = f.makeClass(f.state, "Derived", nullptr, mixins);

    // f1 是 f2 的扩展：参数逆变（f2 约束 ⊆ f1 约束）+ 返回协变（f1 返回 ⊆ f2 返回）
    biu_object *f1 = f.makeFuncDesc(f.state, nullptr, (biu_ptr)derived,
                                    makeParamDesc(f.state, {"a"}, {(biu_ptr)base}, {nullptr}));
    biu_object *f2 = f.makeFuncDesc(f.state, nullptr, (biu_ptr)base,
                                    makeParamDesc(f.state, {"a"}, {(biu_ptr)derived}, {nullptr}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f1, (biu_ptr)f2) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f2, (biu_ptr)f1) == false);

    // (a) 任一参数有默认值 → 非扩展
    biu_native *fac = makeNative(f.state, mockInit);
    biu_object *fWithDefault = f.makeFuncDesc(f.state, nullptr, (biu_ptr)derived,
                                              makeParamDesc(f.state, {"a"}, {(biu_ptr)base}, {(biu_ptr)fac}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)fWithDefault, (biu_ptr)f2) == false);

    // (d) 参数名按序不一致 → 非扩展
    biu_object *fMisorder = f.makeFuncDesc(f.state, nullptr, (biu_ptr)derived,
                                           makeParamDesc(f.state, {"b", "a"},
                                                         {(biu_ptr)base, (biu_ptr)base},
                                                         {nullptr, nullptr}));
    biu_object *fOrdered = f.makeFuncDesc(f.state, nullptr, (biu_ptr)base,
                                          makeParamDesc(f.state, {"a", "b"},
                                                        {(biu_ptr)derived, (biu_ptr)derived},
                                                        {nullptr, nullptr}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)fMisorder, (biu_ptr)fOrdered) == false);

    // 参数数量不一致 → 非扩展
    biu_object *f1Param = f.makeFuncDesc(f.state, nullptr, (biu_ptr)derived,
                                         makeParamDesc(f.state, {"a"}, {(biu_ptr)base}, {nullptr}));
    biu_object *f2Param = f.makeFuncDesc(f.state, nullptr, (biu_ptr)base,
                                         makeParamDesc(f.state, {"a", "b"},
                                                       {(biu_ptr)derived, (biu_ptr)derived},
                                                       {nullptr, nullptr}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f1Param, (biu_ptr)f2Param) == false);

    // base 为函数描述对象但 type 不是 → 假
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)base, (biu_ptr)f2) == false);
}

TEST_CASE("TypeSys.FuncDescUnnamedParamNames", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)base;
    biu_object *derived = f.makeClass(f.state, "Derived", nullptr, mixins);

    // 具名实际函数对无名目标函数类型：名称不参与，参数逆变 / 返回协变仍检查。
    biu_object *namedActual = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)derived,
        makeParamDesc(f.state, {"x"}, {(biu_ptr)base}, {nullptr}));
    biu_object *unnamedTarget = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeUnnamedParamDesc(f.state, {(biu_ptr)derived}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)namedActual, (biu_ptr)unnamedTarget) == true);

    // 目标侧具名时仍比较名称：实际无名 → 假；不同名 → 假。
    biu_object *unnamedActual = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)derived,
        makeUnnamedParamDesc(f.state, {(biu_ptr)base}));
    biu_object *namedTarget = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeParamDesc(f.state, {"x"}, {(biu_ptr)derived}, {nullptr}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)unnamedActual, (biu_ptr)namedTarget) == false);

    biu_object *namedTargetOther = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeParamDesc(f.state, {"y"}, {(biu_ptr)derived}, {nullptr}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)namedActual, (biu_ptr)namedTargetOther) == false);

    // 参数逆变 / 返回协变不兼容仍为假。
    biu_object *narrowParam = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)derived,
        makeUnnamedParamDesc(f.state, {(biu_ptr)derived}));
    biu_object *baseParamTarget = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeUnnamedParamDesc(f.state, {(biu_ptr)base}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)narrowParam, (biu_ptr)baseParamTarget) == false);

    biu_object *baseReturn = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeUnnamedParamDesc(f.state, {(biu_ptr)base}));
    biu_object *derivedReturnTarget = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)derived,
        makeUnnamedParamDesc(f.state, {(biu_ptr)derived}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)baseReturn, (biu_ptr)derivedReturnTarget) == false);
}

TEST_CASE("TypeSys.FuncDescZeroArg", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)base;
    biu_object *derived = f.makeClass(f.state, "Derived", nullptr, mixins);
    biu_tuple *empty = createGCTuple(f.state, true, 0);

    // 缺失参数表（零参数 def）与空参数表（{ -> T}）等价，仍比较返回协变。
    biu_object *missing = f.makeFuncDesc(f.state, nullptr, (biu_ptr)base, nullptr);
    biu_object *emptyParams = f.makeFuncDesc(f.state, nullptr, (biu_ptr)base, empty);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)missing, (biu_ptr)emptyParams) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)emptyParams, (biu_ptr)missing) == true);

    biu_object *missingDerivedRet = f.makeFuncDesc(f.state, nullptr, (biu_ptr)derived, nullptr);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)missing, (biu_ptr)missingDerivedRet) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)missingDerivedRet, (biu_ptr)missing) == true);

    // 零参数与非零参数不兼容；非空但畸形的参数表仍为 false。
    biu_object *oneParam = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base,
        makeUnnamedParamDesc(f.state, {(biu_ptr)base}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)missing, (biu_ptr)oneParam) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)emptyParams, (biu_ptr)oneParam) == false);

    biu_object *malformed = f.makeFuncDesc(
        f.state, nullptr, (biu_ptr)base, (biu_tuple *)makeBytes(f.state, "bad-arg-desc"));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)malformed, (biu_ptr)missing) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)malformed, (biu_ptr)emptyParams) == false);
}

TEST_CASE("TypeSys.TypeIsTypeInterface", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);

    // 接口 I：成员 x 约束 Base
    biu_object *ifaceI = f.makeInterface(f.state, "I", f.makeIfaceDesc(f.state, {{"x", (biu_ptr)base}}));

    // 类 W 成员索引含 x（约束 Base）→ 实现接口
    biu_object *classW = f.makeClass(f.state, "W",
                                     makeMemberIndex(f.state, {{"__init__", nullptr}, {"x", (biu_ptr)base}}), nullptr);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classW, (biu_ptr)ifaceI) == true);
    // 无关类 Q（无 x）→ 不实现
    biu_object *classQ = f.makeClass(f.state, "Q",
                                     makeMemberIndex(f.state, {{"__init__", nullptr}, {"y", nullptr}}), nullptr);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classQ, (biu_ptr)ifaceI) == false);

    // 接口间扩展：I2（同名成员）是 I 的实现
    biu_object *ifaceI2 = f.makeInterface(f.state, "I2", f.makeIfaceDesc(f.state, {{"x", (biu_ptr)base}}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)ifaceI2, (biu_ptr)ifaceI) == true);

    // 空接口 → 恒真
    biu_object *ifaceEmpty = f.makeInterface(f.state, "Empty", f.makeIfaceDesc(f.state, {}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classQ, (biu_ptr)ifaceEmpty) == true);

    // 接口约束为 NULL（builtin.None 严格）→ 类侧成员约束亦须为 NULL（恒等）才满足
    biu_object *ifaceLoose = f.makeInterface(f.state, "Loose", f.makeIfaceDesc(f.state, {{"y", nullptr}}));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classQ, (biu_ptr)ifaceLoose) == true);
}

TEST_CASE("TypeSys.TypeIsTypeTypeExp", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);
    biu_tuple *mixins = createGCTuple(f.state, true, 1);
    mixins->value[0] = (biu_ptr)base;
    biu_object *derived = f.makeClass(f.state, "Derived", nullptr, mixins);
    biu_object *other = f.makeClass(f.state, "Other", nullptr, nullptr);

    biu_object *unionCD = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)derived, (biu_ptr)other});
    biu_object *interCD = f.makeTypeExp(f.state, (biu_ptr)f.interSym, {(biu_ptr)derived, (biu_ptr)other});

    // 类型侧 union（与）：全部成员均为 base 的扩展
    // （unionCD 中 derived 扩展 base、other 不扩展 → false）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)unionCD, (biu_ptr)base) == false);
    biu_object *unionD = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)derived});
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)unionD, (biu_ptr)base) == true); // 唯一成员 derived 扩展 base

    // 基类侧 union（或）：任一成员被扩展即可
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)derived, (biu_ptr)unionCD) == true); // derived 是 derived 的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)base, (biu_ptr)unionCD) == false);   // base 扩展不了 derived/other

    // 类型侧 intersection（或）：任一成员为 base 的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)interCD, (biu_ptr)base) == true);   // derived 扩展 base
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)interCD, (biu_ptr)other) == true);  // other 恒等

    // 基类侧 intersection（与）：全部成员须被扩展
    biu_object *interBase = f.makeTypeExp(f.state, (biu_ptr)f.interSym, {(biu_ptr)base, (biu_ptr)derived});
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)derived, (biu_ptr)interBase) == true);  // derived ⊆ base 且 ⊆ derived
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)base, (biu_ptr)interBase) == false);    // base ⊄ derived
}

// ---------------------------------------------------------------------------
// 7. biu_obj_is_type（§16.1）
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.ObjIsType", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_object *enumE = f.makeEnum(f.state, "E", {});
    biu_object *symE = f.makeSymbol(f.state, "S", (biu_ptr)enumE);
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);

    // NULL 是所有类型的扩展
    CHECK(biu_obj_is_type(&f.ctx, nullptr, (biu_ptr)classC) == true);
    // type == NULL → 仅 NULL
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)classC, nullptr) == false);
    // Any → 恒真
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.any) == true);

    // 实例 → 其类；非其类
    biu_object *instC = createGCObject(f.state, true, (biu_ptr)classC, nullptr, 0);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instC, (biu_ptr)classC) == true);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instC, (biu_ptr)classD) == false);

    // 类型对象 → 类型对象间关系（class 是 builtin.Class 的实例）
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.classType) == true);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.funcType) == false);

    // 符号量 → 所属枚举；是 builtin.Symbol 的实例
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)symE, (biu_ptr)enumE) == true);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)symE, (biu_ptr)f.symbolType) == true);
    // instanceof 不传递：符号量的类型是 builtin.Symbol，Symbol 不是 builtin.Class 的扩展 → 假
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)symE, (biu_ptr)f.classType) == false);

    // union / intersection（obj 侧）
    biu_object *unionCD = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)classC, (biu_ptr)classD});
    biu_object *interCD = f.makeTypeExp(f.state, (biu_ptr)f.interSym, {(biu_ptr)classC, (biu_ptr)classD});
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instC, (biu_ptr)unionCD) == true);
    // intersection 须满足全部成员：instC 是 C 的实例但非 D 的实例 → 假
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instC, (biu_ptr)interCD) == false);
    biu_object *instD = createGCObject(f.state, true, (biu_ptr)classD, nullptr, 0);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instD, (biu_ptr)unionCD) == true);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instD, (biu_ptr)interCD) == false); // D 不满足 C

    // 非对象（native）→ 假
    biu_native *nat = createGCNative(f.state, true, 1);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)nat, (biu_ptr)classC) == false);
}

TEST_CASE("TypeSys.ObjIsTypeDuckTyping", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *base = f.makeClass(f.state, "Base", nullptr, nullptr);

    // 接口 I：成员 x 约束 Base
    biu_object *ifaceI = f.makeInterface(f.state, "I", f.makeIfaceDesc(f.state, {{"x", (biu_ptr)base}}));
    // 类 W：成员索引 x → 槽位 1；实例体 body[1] 放 Base 实例
    biu_object *classW = f.makeClass(f.state, "W",
                                     makeMemberIndex(f.state, {{"__init__", nullptr}, {"x", (biu_ptr)base}}), nullptr);
    biu_object *instBase = createGCObject(f.state, true, (biu_ptr)base, nullptr, 0);
    biu_object *instW = createGCObject(f.state, true, (biu_ptr)classW, nullptr, 2);
    object_set_field(instW, 1, (biu_ptr)instBase, FIELD_TAG_COMMON);

    // duck-type 满足
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instW, (biu_ptr)ifaceI) == true);

    // 不满足：body[1] 放无关类实例
    biu_object *other = f.makeClass(f.state, "Other", nullptr, nullptr);
    biu_object *instOther = createGCObject(f.state, true, (biu_ptr)other, nullptr, 0);
    biu_object *instW2 = createGCObject(f.state, true, (biu_ptr)classW, nullptr, 2);
    object_set_field(instW2, 1, (biu_ptr)instOther, FIELD_TAG_COMMON);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instW2, (biu_ptr)ifaceI) == false);

    // 实例 type == NULL：NULL 是所有类型的扩展 → 恒真
    biu_object *instNoType = createGCObject(f.state, true, nullptr, nullptr, 0);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)instNoType, (biu_ptr)ifaceI) == true);
}

// ---------------------------------------------------------------------------
// 8. ctx->builtins 为 NULL（未注册）时的保守降级
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.ConservativeWithoutRegistry", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_tuple *argC = createGCTuple(f.state, true, 1);
    argC->value[0] = (biu_ptr)classC;

    f.ctx.builtins = nullptr; // 置 NULL（等价于未注册；种类识别仍经 extendType 分派）

    // 仅恒等 + NULL（builtin.None）规则生效；Any/typeSpec 等锚点未注册 → 相关分支跳过
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classC) == true);
    CHECK(biu_type_is_type(&f.ctx, nullptr, (biu_ptr)classC) == true);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, nullptr) == false);
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classD) == false);  // 基类链无 classD → 保守 false
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)f.any) == false);   // Any 未注册 → 不识别
    CHECK(biu_obj_is_type(&f.ctx, nullptr, (biu_ptr)classC) == true);
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)classC, (biu_ptr)classC) == true);    // 恒等

    // biu_type_spec：typeSpec 锚点未注册 → 无法构造可识别 type_spec → 报错
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)classC, (biu_ptr)argC) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 9. biu_resolve_param_constraint（§16.1 / call.md §4.2）：特化调用参数约束惰性消解
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.ResolveParamConstraint", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *classZ = f.makeClass(f.state, "Z", nullptr, nullptr);

    // 泛型函数描述对象 G{T}：spec_desc = [("T", Any, 无默认值)]；参数约束 = 占位符 T
    biu_object *gen = f.makeFuncDesc(f.state, nullptr, nullptr, nullptr,
                                     (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *tvT = f.makeTypeVar(f.state, "T");
    biu_object *tvS = f.makeTypeVar(f.state, "S");

    // env = 特化后的函数描述对象（raw = gen，实参层最内层 = [classX]）
    biu_object *env = f.makeSpec(f.state, gen, {{(biu_ptr)classX}});

    // 1. type_var → 按名 → env 最内层实参
    f.ctx.exception = nullptr;
    biu_ptr r1 = biu_resolve_param_constraint(&f.ctx, env, gen, (biu_ptr)tvT);
    REQUIRE(r1 == (biu_ptr)classX);
    CHECK(f.ctx.exception == nullptr);

    // 2. 名字不在参数名表（"S" ∉ {"T"}）→ 报错
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint(&f.ctx, env, gen, (biu_ptr)tvS) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 3. env 对应实参仍为占位符 → 报错（无法完全消去）
    f.ctx.exception = nullptr;
    biu_object *envPH = f.makeSpec(f.state, gen, {{(biu_ptr)tvT}});
    CHECK(biu_resolve_param_constraint(&f.ctx, envPH, gen, (biu_ptr)tvT) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 4. 复合 type_exp union(T|Z) → 递归消去为 union(X|Z)
    f.ctx.exception = nullptr;
    biu_object *expU = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)tvT, (biu_ptr)classZ});
    biu_ptr r4 = biu_resolve_param_constraint(&f.ctx, env, gen, (biu_ptr)expU);
    REQUIRE(r4 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *filled = (biu_object *)r4;
    CHECK(filled->head.type == GC_TYPE_OBJECT);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_KIND_FIELD]) == (biu_ptr)f.unionSym);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 0]) == (biu_ptr)classX);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 1]) == (biu_ptr)classZ);

    // 5. 无占位符 → 原样返回
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint(&f.ctx, env, gen, (biu_ptr)classY) == (biu_ptr)classY);
    CHECK(f.ctx.exception == nullptr);

    // 6. 约束 NULL（builtin.None）→ 返回 NULL，不置错
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint(&f.ctx, env, gen, nullptr) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 7. env == NULL（非特化调用）→ 约束即最终形态，原样返回
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint(&f.ctx, nullptr, gen, (biu_ptr)tvT) == (biu_ptr)tvT);
    CHECK(f.ctx.exception == nullptr);

    // 8. ctx == NULL → 原样返回（保守，无法消解）
    CHECK(biu_resolve_param_constraint(nullptr, env, gen, (biu_ptr)tvT) == (biu_ptr)tvT);
}

// ---------------------------------------------------------------------------
// 10. 可重载运算符索引表（§5.2.1 / docs/grammar/exp.md §5.1）：
//     builtin.Operator 枚举 → 连续 0..BIU_OP_COUNT-1 的索引
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.OperatorIndexTable", "[type_sys]")
{
    // 17 项顺序即索引：14 个直接可重载运算符 + Compare + Hash + Convert（enumPos 为 Operator 符号表位置）
    struct Row
    {
        biu_op_pos enumPos;
        const char *name;
        int arity;
    };
    // 表序即 biu_op_index（BIU_OP_IDX_*）；enumPos 用 biu_op_pos（op_enum.h）
    static const Row expected[BIU_OP_COUNT] = {
        {BIU_OP_POS_INDEX, "Index", 2},
        {BIU_OP_POS_NEG, "Neg", 1},
        {BIU_OP_POS_LOGIC_NOT, "LogicNot", 1},
        {BIU_OP_POS_BIT_NOT, "BitNot", 1},
        {BIU_OP_POS_MUL, "Mul", 2},
        {BIU_OP_POS_DIV, "Div", 2},
        {BIU_OP_POS_MOD, "Mod", 2},
        {BIU_OP_POS_ADD, "Add", 2},
        {BIU_OP_POS_SUB, "Sub", 2},
        {BIU_OP_POS_SHIFT_LEFT, "ShiftLeft", 2},
        {BIU_OP_POS_SHIFT_RIGHT, "ShiftRight", 2},
        {BIU_OP_POS_BIT_AND, "BitAnd", 2},
        {BIU_OP_POS_BIT_XOR, "BitXor", 2},
        {BIU_OP_POS_BIT_OR, "BitOr", 2},
        {BIU_OP_POS_COMPARE, "Compare", 2},
        {BIU_OP_POS_HASH, "Hash", 1},
        {BIU_OP_POS_CONVERT, "Convert", 1},
    };
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        CHECK(biu_op_index_table[i].enumPos == expected[i].enumPos);
        CHECK(std::string(biu_op_index_table[i].name) == expected[i].name);
        CHECK(biu_op_index_table[i].arity == expected[i].arity);
        // 双向查询一致
        CHECK(biu_op_index_of_enum_pos(expected[i].enumPos) == i);
        CHECK(biu_op_index_of_name(expected[i].name) == i);
        CHECK(std::string(biu_op_index_name(i)) == expected[i].name);
        CHECK(biu_op_arity_of_index(i) == expected[i].arity);
        // 完整名同样接受
        CHECK(biu_op_index_of_name((std::string("builtin.Operator.") + expected[i].name).c_str()) == i);
    }
    // 六个比较运算符经 Compare 协议统一实现 → 不占索引（BIU_OP_POS_LT..BIU_OP_POS_NEQ）
    for (int pos = (int)BIU_OP_POS_LT; pos <= (int)BIU_OP_POS_NEQ; ++pos)
        CHECK(biu_op_index_of_enum_pos((biu_op_pos)pos) == -1);
    CHECK(biu_op_index_of_enum_pos(BIU_OP_POS_COMPARE) == BIU_OP_IDX_COMPARE);
    CHECK(biu_op_index_of_enum_pos(BIU_OP_POS_HASH) == BIU_OP_IDX_HASH); // 仅重载：有槽位、无 commonExp 语法
    CHECK(biu_op_index_of_enum_pos(BIU_OP_POS_CONVERT) == BIU_OP_IDX_CONVERT); // 仅重载：按目标类型分派
    CHECK(biu_op_index_of_enum_pos(BIU_OP_POS_COUNT) == -1);
    CHECK(biu_op_index_of_enum_pos((biu_op_pos)-1) == -1);
    // 比较运算符名无索引
    CHECK(biu_op_index_of_name("LT") == -1);
    CHECK(biu_op_index_of_name("builtin.Operator.NEQ") == -1);
    // 未知名 / 空名 / 越界
    CHECK(biu_op_index_of_name("Nope") == -1);
    CHECK(biu_op_index_of_name(nullptr) == -1);
    CHECK(biu_op_index_name(-1) == nullptr);
    CHECK(biu_op_index_name(BIU_OP_COUNT) == nullptr);
    CHECK(biu_op_arity_of_index(-1) == 0);
    CHECK(biu_op_arity_of_index(BIU_OP_COUNT) == 0);
}

TEST_CASE("TypeSys.OperatorIndexSymbol", "[type_sys]")
{
    TypeSysTestFixture f;
    // 运算符符号量（builtin.Operator.<名> 的实例）：body[0] = 完整名
    biu_object *symAdd = f.makeSymbol(f.state, "builtin.Operator.Add", nullptr);
    biu_object *symNeg = f.makeSymbol(f.state, "builtin.Operator.Neg", nullptr);
    biu_object *symCmp = f.makeSymbol(f.state, "builtin.Operator.Compare", nullptr);
    biu_object *symHash = f.makeSymbol(f.state, "builtin.Operator.Hash", nullptr);
    biu_object *symConvert = f.makeSymbol(f.state, "builtin.Operator.Convert", nullptr);
    CHECK(biu_op_index_of_symbol((biu_ptr)symAdd) == 7);
    CHECK(biu_op_index_of_symbol((biu_ptr)symNeg) == 1);
    CHECK(biu_op_index_of_symbol((biu_ptr)symCmp) == 14);
    // Hash 有索引（15）：仅重载用，但不需要语法层支持
    CHECK(biu_op_index_of_symbol((biu_ptr)symHash) == 15);
    CHECK(biu_op_index_of_name("Hash") == 15);
    CHECK(biu_op_index_of_name("builtin.Operator.Hash") == 15);
    CHECK(biu_op_arity_of_index(BIU_OP_IDX_HASH) == 1);
    // Convert：索引 16、arity 1（仅重载用，按目标类型分派）
    CHECK(biu_op_index_of_symbol((biu_ptr)symConvert) == BIU_OP_IDX_CONVERT);
    CHECK(biu_op_index_of_name("Convert") == BIU_OP_IDX_CONVERT);
    CHECK(biu_op_index_of_name("builtin.Operator.Convert") == BIU_OP_IDX_CONVERT);
    CHECK(biu_op_arity_of_index(BIU_OP_IDX_CONVERT) == 1);

    // 比较运算符符号量无索引
    biu_object *symLT = f.makeSymbol(f.state, "builtin.Operator.LT", nullptr);
    biu_object *symEQ = f.makeSymbol(f.state, "builtin.Operator.EQ", nullptr);
    CHECK(biu_op_index_of_symbol((biu_ptr)symLT) == -1);
    CHECK(biu_op_index_of_symbol((biu_ptr)symEQ) == -1);

    // 非符号量 / 前缀不符 / 非运算符枚举成员 / NULL
    biu_object *cls = f.makeClass(f.state, "builtin.Operator.Add", nullptr, nullptr);
    biu_object *shortSym = f.makeSymbol(f.state, "Add", nullptr);
    biu_object *otherSym = f.makeSymbol(f.state, "builtin.Bool.True", nullptr);
    CHECK(biu_op_index_of_symbol((biu_ptr)cls) == -1);
    CHECK(biu_op_index_of_symbol((biu_ptr)shortSym) == -1);
    CHECK(biu_op_index_of_symbol((biu_ptr)otherSym) == -1);
    CHECK(biu_op_index_of_symbol(nullptr) == -1);
}

// ---------------------------------------------------------------------------
// 11. Self（当前类型，§8）：不带名字的 type_var
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.SelfType", "[type_sys]")
{
    TypeSysTestFixture f;
    // biu_is_self_type：不带名字的 type_var（名字槽 NULL 或空 bytes）
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    biu_object *emptyName = f.makeTypeVar(f.state, "");
    biu_object *namedVar = f.makeTypeVar(f.state, "T");
    CHECK(biu_is_self_type((biu_ptr)selfVar));
    CHECK(biu_is_self_type((biu_ptr)emptyName));
    CHECK(!biu_is_self_type((biu_ptr)namedVar));
    // 非 type_var / NULL
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    CHECK(!biu_is_self_type((biu_ptr)classX));
    CHECK(!biu_is_self_type((biu_ptr)f.any));
    CHECK(!biu_is_self_type(nullptr));

    // biu_self_type_of：class → 自身
    CHECK(biu_self_type_of((biu_ptr)classX) == (biu_ptr)classX);
    // type_spec → 原始 class（穿透到 raw）
    biu_object *spec = f.makeSpec(f.state, classX, {{(biu_ptr)f.any}});
    CHECK(biu_self_type_of((biu_ptr)spec) == (biu_ptr)classX);
    // 普通实例 → 其 type 递归 → class
    biu_object *inst = createGCObject(f.state, true, (biu_ptr)classX, nullptr, 0);
    CHECK(biu_self_type_of((biu_ptr)inst) == (biu_ptr)classX);
    // 实例 type 为类型特化 → raw class
    biu_object *specInst = createGCObject(f.state, true, (biu_ptr)spec, nullptr, 0);
    CHECK(biu_self_type_of((biu_ptr)specInst) == (biu_ptr)classX);
    // 其余类型对象 / NULL → NULL
    CHECK(biu_self_type_of((biu_ptr)selfVar) == nullptr);
    CHECK(biu_self_type_of((biu_ptr)f.makeEnum(f.state, "E", {})) == nullptr);
    CHECK(biu_self_type_of((biu_ptr)f.makeSymbol(f.state, "S", nullptr)) == nullptr);
    CHECK(biu_self_type_of(nullptr) == nullptr);
}

TEST_CASE("TypeSys.SelfResolveParamConstraint", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);        // Self
    biu_object *tvT = f.makeTypeVar(f.state, "T");                // 命名占位符
    biu_object *gen = f.makeFuncDesc(f.state, nullptr, nullptr, nullptr,
                                     (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *env = f.makeSpec(f.state, gen, {{(biu_ptr)classY}});

    // 1. Self + 当前类型 → 当前类型对应的 class
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)selfVar, (biu_ptr)classX) == (biu_ptr)classX);
    CHECK(f.ctx.exception == nullptr);
    // 当前类型为类型特化 → 原始 class
    biu_object *specX = f.makeSpec(f.state, classX, {{(biu_ptr)f.any}});
    CHECK(biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)selfVar, (biu_ptr)specX) == (biu_ptr)classX);
    // 当前类型为实例 → 其 class
    biu_object *instX = createGCObject(f.state, true, (biu_ptr)classX, nullptr, 0);
    CHECK(biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)selfVar, (biu_ptr)instX) == (biu_ptr)classX);

    // 2. 命名占位符不受 Self 影响 → 仍按名解析 env 最内层实参
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)tvT, (biu_ptr)classX) == (biu_ptr)classY);
    CHECK(f.ctx.exception == nullptr);

    // 3. env == NULL（非特化调用）+ 裸 Self → 当前类型
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, nullptr, gen, (biu_ptr)selfVar, (biu_ptr)classX) == (biu_ptr)classX);
    CHECK(f.ctx.exception == nullptr);

    // 4. 无当前类型上下文（selfSource 为 NULL）：裸 Self 原样返回（不置错，保守）
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, nullptr, gen, (biu_ptr)selfVar, nullptr) == (biu_ptr)selfVar);
    CHECK(f.ctx.exception == nullptr);

    // 5. 无当前类型上下文 + 特化调用 → 无法消解，置错
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)selfVar, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 6. 复合含 Self（type_exp union(Self|T)）→ 递归消去为 union(X|Y)
    biu_object *expU = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)selfVar, (biu_ptr)tvT});
    f.ctx.exception = nullptr;
    biu_ptr r6 = biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)expU, (biu_ptr)classX);
    REQUIRE(r6 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *filled = (biu_object *)r6;
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 0]) == (biu_ptr)classX);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 1]) == (biu_ptr)classY);

    // 7. env == NULL + 复合含 Self → 原样（§8.2 已知限制）
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint_self(&f.ctx, nullptr, gen, (biu_ptr)expU, (biu_ptr)classX) == (biu_ptr)expU);
    CHECK(f.ctx.exception == nullptr);

    // 8. biu_resolve_param_constraint（无 Self 上下文包装）→ Self 原样
    f.ctx.exception = nullptr;
    CHECK(biu_resolve_param_constraint(&f.ctx, nullptr, gen, (biu_ptr)selfVar) == (biu_ptr)selfVar);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("TypeSys.SelfInMemberFill", "[type_sys]")
{
    TypeSysTestFixture f;

    biu_object *astDesc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockPrefill), nullptr, nullptr);
    biu_object *astG = f.makeFunction(f.state, astDesc, nullptr);
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr); // Self

    // 泛型类 G<T>：成员 v 的约束为 Self（不带名字的 type_var）
    biu_object *gen = f.makeClass(f.state, "G",
                                  makeMemberIndex(f.state, {{"v", (biu_ptr)selfVar}}), nullptr,
                                  (biu_ptr)astG,
                                  (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));

    // spec'd callee：G<T=X>
    biu_tuple *argX = createGCTuple(f.state, true, 1);
    argX->value[0] = (biu_ptr)classX;
    biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argX);
    REQUIRE(spec != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr instPtr = biu_new(&f.ctx, spec, nullptr, nullptr);
    REQUIRE(instPtr != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 预填充收到消占位后的索引表：v 约束 Self → 当前类型对应的 class（G 的原始 class）
    REQUIRE(f.record.prefillOrder.size() == 1);
    CHECK(f.record.prefillOrder[0] == (biu_ptr)astG);
    biu_tuple *filledIndex = (biu_tuple *)f.record.prefillIndex[0];
    REQUIRE(filledIndex != nullptr);
    CHECK(filledIndex->value[BIU_MEMBER_INDEX_TYPE_OFF] == (biu_ptr)gen);
}

TEST_CASE("TypeSys.SelfInFillTypeVar", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *classZ = f.makeClass(f.state, "Z", nullptr, nullptr);
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);

    // 当前类型上下文（env 原始类型为 class）：G<T> 的特化对象
    biu_object *genCls = f.makeClass(f.state, "G", nullptr, nullptr, nullptr,
                                     (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *env = f.makeSpec(f.state, genCls, {{(biu_ptr)classY}});

    // target 最内层实参为复合类型表达式 union(Self|Z) → 递归消去：Self → 当前类型（G）
    biu_object *expU = f.makeTypeExp(f.state, (biu_ptr)f.unionSym, {(biu_ptr)selfVar, (biu_ptr)classZ});
    biu_object *target = f.makeSpec(f.state, genCls, {{(biu_ptr)expU}});
    f.ctx.exception = nullptr;
    biu_ptr result = biu_fill_type_var(&f.ctx, (biu_ptr)env, (biu_ptr)target);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *layers = TypeSysTestFixture::specLayers((biu_object *)result);
    REQUIRE(layers != nullptr);
    REQUIRE(layers->size == 1);
    biu_object *inner = (biu_object *)layers->value[0];
    REQUIRE(inner != nullptr);
    REQUIRE(inner->head.type == GC_TYPE_TUPLE);
    biu_tuple *layer = (biu_tuple *)inner;
    REQUIRE(layer->size == 1);
    biu_object *filled = (biu_object *)biu_slot_ptr(layer->value[0]);
    REQUIRE(filled != nullptr);
    CHECK(filled->extendType == BIU_TYPE_EXP_EXTEND_TYPE);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 0]) == (biu_ptr)genCls);
    CHECK((biu_ptr)biu_field_get_ptr(filled->body[BIU_TYPE_EXP_MEMBERS_BASE + 1]) == (biu_ptr)classZ);

    // 无处取当前类型（env 原始类型是函数描述对象，非 class）→ Self 无法解析，消去失败并置错
    biu_object *gen = f.makeFuncDesc(f.state, nullptr, nullptr, nullptr,
                                     (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *genSpec = f.makeSpec(f.state, gen, {{(biu_ptr)classY}});
    biu_object *targetFn = f.makeSpec(f.state, gen, {{(biu_ptr)expU}});
    f.ctx.exception = nullptr;
    CHECK(biu_fill_type_var(&f.ctx, (biu_ptr)genSpec, (biu_ptr)targetFn) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 12. __op_table / op_impl_list（§5.2.1）：格式不变量与访问器
// ---------------------------------------------------------------------------
TEST_CASE("TypeSys.OpTableCheck", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    biu_object *namedVar = f.makeTypeVar(f.state, "T");
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *desc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockInit), nullptr, nullptr);
    biu_object *fnObj = f.makeFunction(f.state, desc, nullptr);

    auto implList = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };
    auto fullTable = [&]() {
        biu_tuple *t = createGCTuple(f.state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    };

    // 1. NULL 表合法（该类完全未重载任何运算符，规则 8）
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, nullptr));
    CHECK(f.ctx.exception == nullptr);

    // 2. 全 None 表合法（每项可为 NULL，规则 7）
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)fullTable()));
    CHECK(f.ctx.exception == nullptr);

    // 3. 合法：Add（双操作数，左 Self + 右 class）；Neg（单操作数，右 None）
    biu_tuple *ok = fullTable();
    ok->value[7] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnObj}); // Add
    ok->value[1] = (biu_ptr)implList({(biu_ptr)selfVar, nullptr, (biu_ptr)fnObj});        // Neg
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)ok));
    CHECK(f.ctx.exception == nullptr);

    // 4. 合法：Self 在右操作数；实现槽为函数描述对象（直接引用）
    biu_tuple *okRight = fullTable();
    okRight->value[4] = (biu_ptr)implList({(biu_ptr)classY, (biu_ptr)selfVar, (biu_ptr)desc}); // Mul
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)okRight));
    CHECK(f.ctx.exception == nullptr);

    // 5. 合法：多组实现（3 的倍数长度）
    biu_tuple *okMulti = fullTable();
    okMulti->value[7] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnObj,
                                           (biu_ptr)classX, (biu_ptr)selfVar, (biu_ptr)fnObj});
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)okMulti));
    CHECK(f.ctx.exception == nullptr);

    // 6. 表非 biu_tuple → 失败
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)makeBytes(f.state, "x")));
    CHECK(f.ctx.exception != nullptr);

    // 7. 长度 ≠ BIU_OP_COUNT → 失败
    biu_tuple *shortTable = createGCTuple(f.state, true, BIU_OP_COUNT - 1);
    for (int i = 0; i < BIU_OP_COUNT - 1; ++i)
        shortTable->value[i] = nullptr;
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)shortTable));
    CHECK(f.ctx.exception != nullptr);

    // 8. 单项非 biu_tuple → 失败
    biu_tuple *badItem = fullTable();
    badItem->value[7] = (biu_ptr)classX;
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)badItem));
    CHECK(f.ctx.exception != nullptr);

    // 9. op_impl_list 长度非 3 的倍数 → 失败
    biu_tuple *badLen = fullTable();
    badLen->value[7] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)badLen));
    CHECK(f.ctx.exception != nullptr);

    // 10. 双操作数两组均无 Self → 失败（规则 5）
    biu_tuple *noSelf = fullTable();
    noSelf->value[7] = (biu_ptr)implList({(biu_ptr)classX, (biu_ptr)classY, (biu_ptr)fnObj});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)noSelf));
    CHECK(f.ctx.exception != nullptr);
    // 命名 type_var 不是 Self → 同样失败
    biu_tuple *namedNotSelf = fullTable();
    namedNotSelf->value[7] = (biu_ptr)implList({(biu_ptr)namedVar, (biu_ptr)classY, (biu_ptr)fnObj});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)namedNotSelf));
    CHECK(f.ctx.exception != nullptr);

    // 11. 单操作数运算符右操作数非 None → 失败（规则 6）
    biu_tuple *unaryRight = fullTable();
    unaryRight->value[2] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnObj}); // LogicNot
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)unaryRight));
    CHECK(f.ctx.exception != nullptr);

    // 12. 单操作数运算符左操作数非 Self → 失败（规则 5，右已为 None）
    biu_tuple *unaryLeft = fullTable();
    unaryLeft->value[3] = (biu_ptr)implList({(biu_ptr)classX, nullptr, (biu_ptr)fnObj}); // BitNot
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)unaryLeft));
    CHECK(f.ctx.exception != nullptr);

    // 13. 实现槽非函数对象 / 缺失 → 失败
    biu_tuple *badFn = fullTable();
    badFn->value[7] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)classX});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)badFn));
    CHECK(f.ctx.exception != nullptr);
    biu_tuple *missingFn = fullTable();
    missingFn->value[7] = (biu_ptr)implList({(biu_ptr)selfVar, (biu_ptr)classY, nullptr});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)missingFn));
    CHECK(f.ctx.exception != nullptr);

    // 14. ctx == NULL 且表非 NULL → 无法置错，返回 false
    CHECK(!biu_op_table_check(nullptr, (biu_ptr)ok));
}

TEST_CASE("TypeSys.OpImplList", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *desc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockInit), nullptr, nullptr);
    biu_object *fnObj = f.makeFunction(f.state, desc, nullptr);
    biu_tuple *impl = createGCTuple(f.state, true, BIU_OP_IMPL_STRIDE);
    impl->value[BIU_OP_IMPL_LEFT_OFF] = (biu_ptr)selfVar;
    impl->value[BIU_OP_IMPL_RIGHT_OFF] = nullptr;
    impl->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)fnObj;

    // 未设置 __op_table → NULL
    biu_object *cls = f.makeClass(f.state, "C", nullptr, nullptr);
    CHECK(biu_op_impl_list((biu_ptr)cls, 0) == nullptr);

    // 设置 __op_table：仅 Neg（索引 1）有实现
    biu_tuple *table = createGCTuple(f.state, true, BIU_OP_COUNT);
    for (int i = 0; i < BIU_OP_COUNT; ++i)
        table->value[i] = nullptr;
    table->value[1] = (biu_ptr)impl;
    object_set_field(cls, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
    CHECK(biu_op_impl_list((biu_ptr)cls, 1) == (biu_ptr)impl);
    CHECK(biu_op_impl_list((biu_ptr)cls, 0) == nullptr); // 未重载
    CHECK(biu_op_impl_list((biu_ptr)cls, -1) == nullptr);
    CHECK(biu_op_impl_list((biu_ptr)cls, BIU_OP_COUNT) == nullptr);

    // 非 class / 类型特化对象 → NULL
    biu_object *spec = f.makeSpec(f.state, cls, {{(biu_ptr)f.any}});
    CHECK(biu_op_impl_list((biu_ptr)spec, 1) == nullptr);
    CHECK(biu_op_impl_list((biu_ptr)classX, 1) == nullptr);
    CHECK(biu_op_impl_list(nullptr, 1) == nullptr);
}

// ---------------------------------------------------------------------------
// 13. biu_call_op（§5.2.2）：运算符重载分派与求值
// ---------------------------------------------------------------------------
namespace
{
    // 运算符重载实现 mock 的调用记录：实现按类方法调用（self = 条目自身 / 所属 class，
    // 不由分派改写），位置实参 = 全部操作数（二元 2 个：左、右；一元 1 个：左）
    struct OpCallRecord
    {
        int calls = 0;
        biu_ptr callee = nullptr;   // 收到的 callee（函数对象形态时即 op_impl_list 内的共享条目）
        biu_ptr selfSlot = nullptr; // 其 body[BIU_FUNC_OBJ_SELF_FIELD]
        size_t argCount = 0;        // 位置实参个数
        biu_ptr arg0 = nullptr;     // 首个位置实参
        biu_ptr arg1 = nullptr;     // 第二个位置实参（二元时 = 右操作数）
    };
    OpCallRecord g_opA; // mockOpImplA（返回 native 11）
    OpCallRecord g_opB; // mockOpImplB（返回 native 22）

    void opRecord(OpCallRecord &rec, biu_ptr callee, biu_ptr args)
    {
        biu_object *fn = (biu_object *)callee;
        biu_tuple *a = (biu_tuple *)args;
        rec.calls++;
        rec.callee = callee;
        rec.selfSlot = fn != nullptr ? biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_FIELD]) : nullptr;
        rec.argCount = a != nullptr ? a->size : 0;
        rec.arg0 = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        rec.arg1 = (a != nullptr && a->size > 1) ? a->value[1] : nullptr;
    }

    biu_ptr mockOpImplA(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_opA, callee, args);
        return (biu_ptr)createGCNative(ctx->state, true, 11);
    }

    biu_ptr mockOpImplB(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_opB, callee, args);
        return (biu_ptr)createGCNative(ctx->state, true, 22);
    }

    // 运算符符号量：body[0] = 全名 builtin.Operator.<短名>（§5.1，
    // biu_op_index_of_symbol 的匹配形式；symbol 类型仅由 extendType 识别）
    biu_object *makeOpSymbol(GCState *state, const char *fullName)
    {
        biu_object *sym = createGCObject(state, true, nullptr, nullptr, 2);
        sym->extendType = BIU_SYMBOL_EXTEND_TYPE;
        object_set_field(sym, BIU_SYMBOL_NAME_FIELD, (biu_ptr)makeBytes(state, fullName), FIELD_TAG_COMMON);
        return sym;
    }

    // 返回值的 native 数值
    uintptr_t nativeValue(biu_ptr p)
    {
        if (p == nullptr || p->type != GC_TYPE_NATIVE)
            return 0;
        return ((biu_native *)p)->value;
    }
} // namespace

TEST_CASE("TypeSys.CallOpMatch", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr); // 不带名字 = Self

    // 实例（成员方法接收者 / 操作数）：type → class，extendType = 0
    auto inst = [&](biu_object *cls) {
        return createGCObject(f.state, true, (biu_ptr)cls, nullptr, 0);
    };
    // __op_table：长度 BIU_OP_COUNT，默认全 None
    auto newTable = [&]() {
        biu_tuple *t = createGCTuple(f.state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    };
    // op_impl_list：3 的倍数长度，(左类型, 右类型, 实现) 逐组
    auto group = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };
    // 参数描述对象：二元实现收 2 个位置参数（left, right）、一元实现收 1 个（left）
    biu_tuple *paramsAny =
        makeParamDesc(f.state, {"left", "right"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_tuple *paramsOneAny = makeParamDesc(f.state, {"left"}, {(biu_ptr)f.any}, {nullptr});
    // 二元实现的参数约束字面写 Self（§8.2）：由 biu_call 步骤 3.1 从条目 self 槽消解
    biu_tuple *paramsSelf =
        makeParamDesc(f.state, {"left", "right"}, {(biu_ptr)selfVar, (biu_ptr)selfVar}, {nullptr, nullptr});
    // 实现（函数对象形态）：二元 A/B、一元 A
    biu_object *fnBinA = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                                                (biu_ptr)f.any, paramsAny), nullptr);
    biu_object *fnBinB = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplB),
                                                                (biu_ptr)f.any, paramsAny), nullptr);
    biu_object *fnUnA = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                                               (biu_ptr)f.any, paramsOneAny), nullptr);
    biu_ptr opAdd = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Add");
    biu_ptr opNeg = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Neg");
    biu_ptr opIndex = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Index");

    auto reset = [&]() {
        g_opA = OpCallRecord{};
        g_opB = OpCallRecord{};
        f.ctx.exception = nullptr;
    };

    // 1. 二元命中左操作数的表 (Self, Y)：位置实参 = (左, 右)，self 槽不改写
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnBinA}); // Add
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(nativeValue(r) == 11);
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.callee == (biu_ptr)fnBinA);   // 直接调用共享条目（无副本）
        CHECK(g_opA.selfSlot == nullptr);         // self 槽 = 条目自身（未设置，未被改写）
        CHECK(g_opA.argCount == 2);               // 全部操作数作位置实参
        CHECK(g_opA.arg0 == (biu_ptr)x);
        CHECK(g_opA.arg1 == (biu_ptr)y);
        CHECK(g_opB.calls == 0);
    }

    // 2. 逆序匹配（规则 2）：同一 list 内后写入的组优先
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnBinA,  // 先前
                                      (biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)fnBinB}); // 后写入 → 优先
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(nativeValue(r) == 22);
        CHECK(g_opA.calls == 0); // 前一组的实现未命中
        CHECK(g_opB.calls == 1);
    }

    // 3. 承载侧约束须为 Self（规则 3）：(X, Y) 写在 X 的表里 → 跳过该组 → 无匹配
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)classX, (biu_ptr)classY, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 4. 规则 1 反射：左表无匹配 → 检索右操作数的表；实参顺序仍为 (左, 右)
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)classX, (biu_ptr)selfVar, (biu_ptr)fnBinA}); // (X, Self)
        object_set_field(classY, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.selfSlot == nullptr);    // self 槽保持条目自身（未改写）
        CHECK(g_opA.argCount == 2);
        CHECK(g_opA.arg0 == (biu_ptr)x);     // 位置实参仍是 (左, 右)，与承载侧无关
        CHECK(g_opA.arg1 == (biu_ptr)y);
    }

    // 5. 一元运算符（arity 1）：1 个位置实参 = 被操作对象（右操作数须为 None）
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_tuple *t = newTable();
        t->value[1] = (biu_ptr)group({(biu_ptr)selfVar, nullptr, (biu_ptr)fnUnA}); // Neg
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opNeg, (biu_ptr)x, nullptr);
        REQUIRE(r != nullptr);
        CHECK(nativeValue(r) == 11);
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.selfSlot == nullptr);
        CHECK(g_opA.argCount == 1);
        CHECK(g_opA.arg0 == (biu_ptr)x);
    }

    // 6. Index（arity 2）：位置实参 = (被访问对象, 下标)
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *idx = inst(classY);
        biu_tuple *t = newTable();
        t->value[0] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnBinA}); // Index
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opIndex, (biu_ptr)x, (biu_ptr)idx);
        REQUIRE(r != nullptr);
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.arg0 == (biu_ptr)x);
        CHECK(g_opA.arg1 == (biu_ptr)idx);
    }

    // 7. 组内 (Self, Self)（规则 5）+ 实现参数表字面写 Self：条目按类方法存放（self 槽 =
    //    所属 class），经 biu_call 步骤 3.1 从该 self 槽消解为 X → 两个 X 实例均通过
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *x1 = inst(classX);
        biu_object *x2 = inst(classX);
        // 类方法：self 槽 = 所属 class（由代码生成写入，运行时只读）
        biu_object *fnSelfA = f.makeFunction(
            f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA), (biu_ptr)f.any, paramsSelf),
            (biu_ptr)classX);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnSelfA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x1, (biu_ptr)x2);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr); // 参数约束 Self → X，同 class 实例通过
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.callee == (biu_ptr)fnSelfA);
        CHECK(g_opA.selfSlot == (biu_ptr)classX); // 条目自身 self（类方法），未被改写
        CHECK(g_opA.argCount == 2);
        CHECK(g_opA.arg0 == (biu_ptr)x1);
        CHECK(g_opA.arg1 == (biu_ptr)x2);
    }

    // 8. 别名约束（Any）命中；两侧都提供实现时左表优先（规则 1 的先后）
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *tx = newTable();
        tx->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)tx, FIELD_TAG_COMMON);
        biu_tuple *ty = newTable();
        ty->value[7] = (biu_ptr)group({(biu_ptr)f.any, (biu_ptr)selfVar, (biu_ptr)fnBinB});
        object_set_field(classY, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)ty, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(nativeValue(r) == 11); // 左表实现胜出
        CHECK(g_opA.calls == 1);
        CHECK(g_opB.calls == 0);
    }
}

TEST_CASE("TypeSys.OpAvailability", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr); // 不带名字 = Self
    auto inst = [&](biu_object *cls) {
        return createGCObject(f.state, true, (biu_ptr)cls, nullptr, 0);
    };
    auto newTable = [&]() {
        biu_tuple *t = createGCTuple(f.state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    };
    auto group = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };
    biu_tuple *paramsAny =
        makeParamDesc(f.state, {"left", "right"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_object *fnBinA = f.makeFunction(
        f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA), (biu_ptr)f.any, paramsAny),
        nullptr);

    auto reset = [&]() {
        g_opA = OpCallRecord{};
        g_opB = OpCallRecord{};
        f.ctx.exception = nullptr;
    };
    auto availability = [&](biu_op_index op, biu_ptr left, biu_ptr right, bool *matchedOut,
                            bool *errorOut) {
        bool error = false;
        bool matched = biu_op_has_impl(&f.ctx, op, left, right, &error);
        *matchedOut = matched;
        *errorOut = error;
    };

    // 1. 左表命中：仅查询，不调用实现。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[BIU_OP_IDX_ADD] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        bool matched = false;
        bool error = false;
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(matched);
        CHECK(!error);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 0); // 查询不执行实现
    }

    // 2. 左表无匹配 → 反射右表命中；实参顺序不影响查询结果。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[BIU_OP_IDX_ADD] = (biu_ptr)group({(biu_ptr)classX, (biu_ptr)selfVar, (biu_ptr)fnBinA});
        object_set_field(classY, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        bool matched = false;
        bool error = false;
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(matched);
        CHECK(!error);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 3. 两侧都没有表 → 无匹配且不置错。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        reset();
        bool matched = true;
        bool error = false;
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(!matched);
        CHECK(!error);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 4. 约束不匹配（承载侧约束非 Self）→ 无匹配、不置错。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[BIU_OP_IDX_ADD] = (biu_ptr)group({(biu_ptr)classX, (biu_ptr)classY, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        bool matched = true;
        bool error = false;
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(!matched);
        CHECK(!error);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 5. 畸形 op_impl_list（长度非 3 的倍数）→ 置错并报告 error。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[BIU_OP_IDX_ADD] = (biu_ptr)createGCTuple(f.state, true, 1); // 非法组长度
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        bool matched = true;
        bool error = false;
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(!matched);
        CHECK(error);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 6. 非法查询入参（Convert / 操作数 arity 不符）同样报告错误状态。
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);

        reset();
        bool matched = true;
        bool error = false;
        availability(BIU_OP_IDX_CONVERT, (biu_ptr)x, (biu_ptr)y, &matched, &error);
        CHECK(!matched);
        CHECK(error);
        CHECK(f.ctx.exception != nullptr);

        reset();
        availability(BIU_OP_IDX_ADD, (biu_ptr)x, nullptr, &matched, &error);
        CHECK(!matched);
        CHECK(error);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }
}

TEST_CASE("TypeSys.CallOpHash", "[type_sys]")
{
    // Hash（builtin.Operator 位置 21、__op_table 索引 15、arity 1）：**仅用于运算符重载**——
    // commonExp 中没有对应语法、不参与运算优先级排序，唯一入口是 biu_call_op 的显式分派。
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    auto inst = [&](biu_object *cls) {
        return createGCObject(f.state, true, (biu_ptr)cls, nullptr, 0);
    };
    auto newTable = [&]() {
        biu_tuple *t = createGCTuple(f.state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    };
    auto group = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };
    // 一元实现：只收 1 个位置实参（被哈希对象）
    biu_tuple *paramsOneAny = makeParamDesc(f.state, {"value"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *fnUnA = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                                               (biu_ptr)f.any, paramsOneAny), nullptr);
    biu_ptr opHash = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Hash");

    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *x = inst(classX);
    biu_tuple *t = newTable();
    t->value[15] = (biu_ptr)group({(biu_ptr)selfVar, nullptr, (biu_ptr)fnUnA}); // (Self, None, impl)
    object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);

    // 1. 索引 15 可派发：右操作数必须为 NULL，实现收到 1 个位置实参 = 被哈希对象
    g_opA = OpCallRecord{};
    g_opB = OpCallRecord{};
    f.ctx.exception = nullptr;
    biu_ptr r = biu_call_op(&f.ctx, opHash, (biu_ptr)x, nullptr);
    REQUIRE(r != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_opA.calls == 1);
    CHECK(g_opA.argCount == 1);
    CHECK(g_opA.arg0 == (biu_ptr)x);
    CHECK(g_opA.arg1 == nullptr);

    // 2. arity 1 约束：多传右操作数 → 置错，且不调用实现
    g_opA = OpCallRecord{};
    f.ctx.exception = nullptr;
    CHECK(biu_call_op(&f.ctx, opHash, (biu_ptr)x, (biu_ptr)x) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_opA.calls == 0);

    // 3. 单操作数运算符的 op_impl_list 右槽必须为 None：写成非 None → 表校验拒绝
    biu_object *classBad = f.makeClass(f.state, "Bad", nullptr, nullptr);
    biu_tuple *badTable = newTable();
    badTable->value[15] =
        (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classX, (biu_ptr)fnUnA}); // (Self, X, impl)
    object_set_field(classBad, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)badTable, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)badTable));
    CHECK(f.ctx.exception != nullptr);

    // 4. 合法表（Hash 槽为 (Self, None, impl)）通过校验
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)t));
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("TypeSys.CallOpErrors", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    auto inst = [&](biu_object *cls) {
        return createGCObject(f.state, true, (biu_ptr)cls, nullptr, 0);
    };
    auto newTable = [&]() {
        biu_tuple *t = createGCTuple(f.state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    };
    auto group = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };
    biu_tuple *paramsAny =
        makeParamDesc(f.state, {"left", "right"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_tuple *paramsOneAny = makeParamDesc(f.state, {"left"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *fnBinA = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                                                (biu_ptr)f.any, paramsAny), nullptr);
    biu_object *fnUnA = f.makeFunction(f.state, f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                                               (biu_ptr)f.any, paramsOneAny), nullptr);
    biu_ptr opAdd = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Add");
    biu_ptr opNeg = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Neg");
    auto reset = [&]() {
        g_opA = OpCallRecord{};
        g_opB = OpCallRecord{};
        f.ctx.exception = nullptr;
    };

    // 6. 不可直接分派的符号：六个比较符号（不占索引）与非 Operator 符号 → 错误
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        reset();
        CHECK(biu_call_op(&f.ctx, (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.LT"), (biu_ptr)x,
                          (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        // 短名（无 builtin.Operator. 前缀）不是符号量的完整名 → 同样不可识别
        CHECK(biu_call_op(&f.ctx, (biu_ptr)makeOpSymbol(f.state, "Add"), (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 7. 操作数个数与 arity 不符 / 左操作数缺失 → 错误
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *x = inst(classX);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, nullptr, (biu_ptr)x) == nullptr); // 左缺失
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, nullptr) == nullptr); // 二元缺右
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_call_op(&f.ctx, opNeg, (biu_ptr)x, (biu_ptr)x) == nullptr); // 一元多传右
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 8. 两侧均无匹配 → 分派失败（不静默返回 None，不调用任何实现）
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr); // 两表皆空
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 9. 另一操作数不满足约束（异 class）→ 该组不命中 → 反射后仍无匹配 → 错误
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *classZ = f.makeClass(f.state, "Z", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *z = inst(classZ);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)z) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 10. 表结构非法：长度非 3 的倍数 / 实现槽缺失 / 实现槽非函数 → 错误
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY}); // 长度 2
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 实现槽为 NULL（约束满足）→ 命中但实现非法
        biu_tuple *t2 = newTable();
        t2->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, nullptr});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t2, FIELD_TAG_COMMON);
        f.ctx.exception = nullptr;
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 实现槽为 class（非函数对象 / 函数描述对象）
        biu_tuple *t3 = newTable();
        t3->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)classY, (biu_ptr)classX});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t3, FIELD_TAG_COMMON);
        f.ctx.exception = nullptr;
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        CHECK(g_opA.calls == 0);
    }

    // 11. 不改写共享条目：分派后 op_impl_list 内函数对象的 self 槽保持原值，且无副本分配
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        // createGCObject 将 body 清零：共享条目的 self 槽初始为 NULL
        REQUIRE(biu_slot_ptr(fnBinA->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        // 共享条目未被改写，且被直接调用（不分配副本）
        CHECK(biu_slot_ptr(fnBinA->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(g_opA.callee == (biu_ptr)fnBinA);
        CHECK(g_opA.selfSlot == nullptr);
        CHECK(g_opA.argCount == 2);
        CHECK(g_opA.arg0 == (biu_ptr)x);
        CHECK(g_opA.arg1 == (biu_ptr)y);
    }

    // 12. 错误标志语义：失败后清零可再次成功；ctx == NULL 安全返回 NULL
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr); // 无实现 → 失败
        CHECK(f.ctx.exception != nullptr);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        f.ctx.exception = nullptr; // 清零后重新分派
        reset();
        CHECK(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) != nullptr);
        CHECK(f.ctx.exception == nullptr);
        // ctx == NULL：无法置错，安全返回 NULL
        CHECK(biu_call_op(nullptr, opAdd, (biu_ptr)x, (biu_ptr)y) == nullptr);
    }

    // 13. GC 健壮性：临时实参元组解除 pin 后不可达 → 回收后再次分派仍成功
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)fnBinA});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        REQUIRE(biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y) != nullptr);
        // 两个周期：新创建未 pin 对象第一轮只被标黑（gc.c PREPARE/sweep 注释）
        GCCollect(f.state, &f.ctx);
        GCCollect(f.state, &f.ctx);
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(g_opA.calls == 2);
        CHECK(g_opA.selfSlot == nullptr); // 共享条目仍未改写
    }

    // 14. 实现槽为函数描述对象（无 self 槽、不能直接作 callee）→ 包一层新函数对象：
    //     callee ≠ 条目、self 槽留空、实参仍为 (左, 右)、结果正确
    {
        biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
        biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
        biu_object *x = inst(classX);
        biu_object *y = inst(classY);
        biu_object *desc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA), (biu_ptr)f.any,
                                         paramsAny);
        biu_tuple *t = newTable();
        t->value[7] = (biu_ptr)group({(biu_ptr)selfVar, (biu_ptr)f.any, (biu_ptr)desc});
        object_set_field(classX, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)t, FIELD_TAG_COMMON);
        reset();
        biu_ptr r = biu_call_op(&f.ctx, opAdd, (biu_ptr)x, (biu_ptr)y);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(nativeValue(r) == 11);
        CHECK(g_opA.calls == 1);
        CHECK(g_opA.callee != (biu_ptr)desc);         // 包装函数对象，不是描述对象本身
        CHECK(((biu_object *)g_opA.callee)->type == (biu_ptr)desc); // type → 该描述对象
        CHECK(g_opA.selfSlot == nullptr);             // 包装对象的 self 槽留空（无绑定）
        CHECK(g_opA.argCount == 2);
        CHECK(g_opA.arg0 == (biu_ptr)x);
        CHECK(g_opA.arg1 == (biu_ptr)y);
    }
}

// ---------------------------------------------------------------------------
// 8. 运算符实现登记 biu_op_impl_add（docs/grammar/class.md §6.3）
// ---------------------------------------------------------------------------

namespace
{
    // 参数描述表（§4）：n 项，每项 名 / 约束 / 默认值（默认值留 NULL）
    biu_tuple *mkParamDescTable(GCState *s, const std::vector<biu_ptr> &constraints)
    {
        biu_tuple *t = createGCTuple(s, true, constraints.size() * BIU_PARAM_STRIDE);
        for (size_t i = 0; i < constraints.size(); ++i)
        {
            t->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)makeBytes(s, "p");
            t->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = constraints[i];
        }
        return t;
    }
} // namespace

TEST_CASE("OpImplAdd.Register", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr); // 不带名字 = Self
    REQUIRE(selfVar != nullptr);

    biu_object *cls = f.makeClass(f.state, "C", nullptr, nullptr);
    REQUIRE(cls != nullptr);

    // 二元（Add，arity 2）：参数约束 (Self, Any) → 三元组 (Self, Any, fn)
    biu_tuple *params2 = mkParamDescTable(f.state, {selfVar, (biu_ptr)f.any});
    biu_object *desc2 = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                       (biu_ptr)f.any, params2);
    biu_object *fn2 = f.makeFunction(f.state, desc2, nullptr);
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_ADD, (biu_ptr)fn2);
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr listPtr = biu_op_impl_list((biu_ptr)cls, BIU_OP_IDX_ADD);
    REQUIRE(listPtr != nullptr);
    biu_tuple *list = (biu_tuple *)listPtr;
    REQUIRE(list->size == BIU_OP_IMPL_STRIDE);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF]) == selfVar);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == (biu_ptr)f.any);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]) == (biu_ptr)fn2);

    // 懒建的表结构必须通过 §5.2.1 的格式校验
    biu_ptr table = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(table != nullptr);
    CHECK(((biu_object *)table)->head.type == GC_TYPE_TUPLE);
    CHECK(((biu_tuple *)table)->size == BIU_OP_COUNT);
    CHECK(biu_op_table_check(&f.ctx, table));
    CHECK(f.ctx.exception == nullptr);

    // 追加：保留既有顺序（§5.2.2 逆序匹配 ⇒ 后登记者优先）
    biu_object *desc2b = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplB),
                                        (biu_ptr)f.any, params2);
    biu_object *fn2b = f.makeFunction(f.state, desc2b, nullptr);
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_ADD, (biu_ptr)fn2b);
    CHECK(f.ctx.exception == nullptr);
    list = (biu_tuple *)biu_op_impl_list((biu_ptr)cls, BIU_OP_IDX_ADD);
    REQUIRE(list->size == 2 * BIU_OP_IMPL_STRIDE);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]) == (biu_ptr)fn2);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_STRIDE + BIU_OP_IMPL_FUNC_OFF]) == (biu_ptr)fn2b);

    // 一元（Neg，arity 1）：右槽必须为 NULL（builtin.None）
    biu_tuple *params1 = mkParamDescTable(f.state, {selfVar});
    biu_object *desc1 = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                       (biu_ptr)f.any, params1);
    biu_object *fn1 = f.makeFunction(f.state, desc1, nullptr);
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_NEG, (biu_ptr)fn1);
    CHECK(f.ctx.exception == nullptr);
    list = (biu_tuple *)biu_op_impl_list((biu_ptr)cls, BIU_OP_IDX_NEG);
    REQUIRE(list != nullptr);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF]) == selfVar);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == nullptr);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]) == (biu_ptr)fn1);
    CHECK(biu_op_table_check(&f.ctx, biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD])));
}

TEST_CASE("OpImplAdd.Rejects", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr); // 不带名字 = Self
    REQUIRE(selfVar != nullptr);
    biu_object *cls = f.makeClass(f.state, "C", nullptr, nullptr);
    REQUIRE(cls != nullptr);
    biu_object *notClass = createGCObject(f.state, true, nullptr, nullptr, 0);

    biu_tuple *params2 = mkParamDescTable(f.state, {selfVar, (biu_ptr)f.any});
    biu_object *desc2 = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                       (biu_ptr)f.any, params2);
    biu_object *fn2 = f.makeFunction(f.state, desc2, nullptr);
    biu_tuple *params1 = mkParamDescTable(f.state, {selfVar});
    biu_object *desc1 = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                       (biu_ptr)f.any, params1);
    biu_object *fn1 = f.makeFunction(f.state, desc1, nullptr);
    // 两个参数都没有 Self 约束
    biu_tuple *paramsNoSelf = mkParamDescTable(f.state, {(biu_ptr)f.any, (biu_ptr)f.any});
    biu_object *descNoSelf = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockOpImplA),
                                            (biu_ptr)f.any, paramsNoSelf);
    biu_object *fnNoSelf = f.makeFunction(f.state, descNoSelf, nullptr);

    // 目标不是 class
    biu_op_impl_add(&f.ctx, (biu_ptr)notClass, BIU_OP_IDX_ADD, (biu_ptr)fn2);
    CHECK(f.ctx.exception != nullptr);
    // 索引越界
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_COUNT, (biu_ptr)fn2);
    CHECK(f.ctx.exception != nullptr);
    // 实现不是函数对象 / 描述对象
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_ADD, (biu_ptr)notClass);
    CHECK(f.ctx.exception != nullptr);
    // 参数个数 != arity（Add 要 2 个，给了 1 个）
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_ADD, (biu_ptr)fn1);
    CHECK(f.ctx.exception != nullptr);
    // 一元运算符给了 2 个参数
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_NEG, (biu_ptr)fn2);
    CHECK(f.ctx.exception != nullptr);
    // 至少一个参数约束必须是 Self
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_ADD, (biu_ptr)fnNoSelf);
    CHECK(f.ctx.exception != nullptr);

    // 全部失败路径都不写入（__op_table 仍为 NULL，无残留半成品）
    CHECK(biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);
}

TEST_CASE("OpDecorator.NameTable", "[type_sys]")
{
    // 前端名字 / arity 表（src/biuc/op.hpp）与运行时 biu_op_index_table 必须逐项一致：
    // 任何一侧单方面增删运算符，这里先失败（另一侧在编译期由 static_assert 冻结个数）。
    REQUIRE(BIU_OP_COUNT == 17);
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        INFO("index: " << i);
        REQUIRE(biuc::opIndexNames[i] != nullptr);
        CHECK(std::string(biuc::opIndexNames[i]) == biu_op_index_table[i].name);
        CHECK(biuc::opIndexArities[i] == biu_op_index_table[i].arity);
        const std::u8string_view name(
            reinterpret_cast<const char8_t *>(biuc::opIndexNames[i]),
            std::char_traits<char>::length(biuc::opIndexNames[i]));
        CHECK(biuc::opIndexByName(name) == i);
        CHECK(biuc::opIsCompareName(name) == false);
        CHECK(std::string(biuc::opIndexName(i)) == biu_op_index_table[i].name);
        CHECK(biuc::opArityOfIndex(i) == biu_op_index_table[i].arity);
    }
    // 六比较符：是 builtin.Operator 成员，但**不占** __op_table 槽位
    for (const char *name : biuc::opCompareNames)
    {
        INFO("compare: " << name);
        const std::u8string_view view(reinterpret_cast<const char8_t *>(name),
                                      std::char_traits<char>::length(name));
        CHECK(biuc::opIsCompareName(view));
        CHECK(biuc::opIndexByName(view) == -1);
    }
    CHECK(biuc::opIndexByName(u8"Nope") == -1);
    CHECK(biuc::opIsCompareName(u8"Nope") == false);
    CHECK(biuc::opIndexName(-1) == nullptr);
    CHECK(biuc::opIndexName(BIU_OP_COUNT) == nullptr);
    CHECK(biuc::opArityOfIndex(-1) == 0);
    CHECK(biuc::opArityOfIndex(BIU_OP_COUNT) == 0);
}

// ---------------------------------------------------------------------------
// 14. Convert（§5.2.3）：目标类型注册 / 表校验 / 专用分派
// ---------------------------------------------------------------------------
namespace
{
    OpCallRecord g_convB;
    OpCallRecord g_convB2;
    OpCallRecord g_convC;
    OpCallRecord g_convSelf;
    biu_object *g_convertTarget = nullptr;

    biu_ptr mockConvertB(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_convB, callee, args);
        return (biu_ptr)createGCObject(ctx->state, true, (biu_ptr)g_convertTarget, nullptr, 0);
    }
    biu_ptr mockConvertB2(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_convB2, callee, args);
        return (biu_ptr)createGCObject(ctx->state, true, (biu_ptr)g_convertTarget, nullptr, 0);
    }
    biu_ptr mockConvertC(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_convC, callee, args);
        return (biu_ptr)createGCObject(ctx->state, true, (biu_ptr)g_convertTarget, nullptr, 0);
    }
    biu_ptr mockConvertSelf(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        opRecord(g_convSelf, callee, args);
        return (biu_ptr)createGCObject(ctx->state, true, (biu_ptr)g_convertTarget, nullptr, 0);
    }

    // 构造 Convert 实现：参数 (x: Self)、返回约束 = 目标类型；函数对象 Self 上下文 =
    // 源类（与 @op 的类方法形态一致，使 biu_call 能把参数 Self 解析为源类）。
    biu_object *makeConvertFn(TypeSysTestFixture &f, biu_object *srcClass, biu_ptr selfVar,
                              biu_ptr target, BIU_FN native)
    {
        biu_tuple *params = makeParamDesc(f.state, {"x"}, {selfVar}, {nullptr});
        biu_object *desc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, native), target,
                                          params);
        biu_object *fn = f.makeFunction(f.state, desc, nullptr);
        object_set_field(fn, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)srcClass, FIELD_TAG_COMMON);
        return fn;
    }

    biu_tuple *convertTable(GCState *state)
    {
        biu_tuple *t = createGCTuple(state, true, BIU_OP_COUNT);
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            t->value[i] = nullptr;
        return t;
    }
} // namespace

TEST_CASE("TypeSys.OpImplAddConvert", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr);
    biu_object *cls = f.makeClass(f.state, "A", nullptr, nullptr);
    biu_object *targetB = f.makeClass(f.state, "B", nullptr, nullptr);
    biu_tuple *paramsSelf = mkParamDescTable(f.state, {selfVar});
    biu_object *fn = makeConvertFn(f, cls, selfVar, (biu_ptr)targetB, mockConvertB);

    biu_op_impl_add(&f.ctx, (biu_ptr)cls, BIU_OP_IDX_CONVERT, (biu_ptr)fn);
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr listPtr = biu_op_impl_list((biu_ptr)cls, BIU_OP_IDX_CONVERT);
    REQUIRE(listPtr != nullptr);
    biu_tuple *list = (biu_tuple *)listPtr;
    REQUIRE(list->size == BIU_OP_IMPL_STRIDE);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF]) == (biu_ptr)targetB); // 左槽 = 目标
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == nullptr);         // 无第二操作数
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]) == (biu_ptr)fn);
    CHECK(biu_op_table_check(&f.ctx, biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD])));
    CHECK(f.ctx.exception == nullptr);

    // `-> Self`：左槽存 Self，分派时解析为源类（显式恒等重载）
    biu_object *clsSelf = f.makeClass(f.state, "S", nullptr, nullptr);
    biu_object *fnSelf = makeConvertFn(f, clsSelf, selfVar, selfVar, mockConvertSelf);
    biu_op_impl_add(&f.ctx, (biu_ptr)clsSelf, BIU_OP_IDX_CONVERT, (biu_ptr)fnSelf);
    CHECK(f.ctx.exception == nullptr);
    list = (biu_tuple *)biu_op_impl_list((biu_ptr)clsSelf, BIU_OP_IDX_CONVERT);
    REQUIRE(list != nullptr);
    CHECK(biu_is_self_type(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF])));
    CHECK(biu_op_table_check(&f.ctx, biu_slot_ptr(clsSelf->body[BIU_CLASS_OP_TABLE_FIELD])));

    // 返回 None（NULL）→ 拒绝，不写表
    biu_object *clsNone = f.makeClass(f.state, "N", nullptr, nullptr);
    biu_object *fnNone = makeConvertFn(f, clsNone, selfVar, nullptr, mockConvertB);
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)clsNone, BIU_OP_IDX_CONVERT, (biu_ptr)fnNone);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(clsNone->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);

    // 返回非类型对象 → 拒绝
    biu_object *clsBadRet = f.makeClass(f.state, "R", nullptr, nullptr);
    biu_object *fnBadRet = makeConvertFn(f, clsBadRet, selfVar, (biu_ptr)makeNative(f.state, mockInit),
                                         mockConvertB);
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)clsBadRet, BIU_OP_IDX_CONVERT, (biu_ptr)fnBadRet);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(clsBadRet->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);

    // 参数个数不是 1（2 个）→ 拒绝
    biu_object *clsTwo = f.makeClass(f.state, "T2", nullptr, nullptr);
    biu_tuple *params2 = mkParamDescTable(f.state, {selfVar, selfVar});
    biu_object *fnTwo = f.makeFunction(
        f.state,
        f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockConvertB), (biu_ptr)targetB, params2),
        nullptr);
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)clsTwo, BIU_OP_IDX_CONVERT, (biu_ptr)fnTwo);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(clsTwo->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);

    // 参数约束不是 Self → 拒绝
    biu_object *clsNoSelf = f.makeClass(f.state, "T3", nullptr, nullptr);
    biu_tuple *paramsAny = mkParamDescTable(f.state, {(biu_ptr)f.any});
    biu_object *fnNoSelf = f.makeFunction(
        f.state,
        f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockConvertB), (biu_ptr)targetB, paramsAny),
        nullptr);
    f.ctx.exception = nullptr;
    biu_op_impl_add(&f.ctx, (biu_ptr)clsNoSelf, BIU_OP_IDX_CONVERT, (biu_ptr)fnNoSelf);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(clsNoSelf->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);
    (void)paramsSelf;
}

TEST_CASE("TypeSys.OpTableCheckConvert", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *selfVar = f.makeTypeVar(f.state, nullptr);
    biu_object *targetB = f.makeClass(f.state, "B", nullptr, nullptr);
    biu_object *targetC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *fn = makeConvertFn(f, targetB, (biu_ptr)selfVar, (biu_ptr)targetB, mockConvertB);
    biu_object *desc = f.makeFuncDesc(f.state, (biu_ptr)makeNative(f.state, mockInit), (biu_ptr)targetB,
                                      nullptr);
    biu_object *fnDesc = f.makeFunction(f.state, desc, nullptr);

    auto list = [&](std::initializer_list<biu_ptr> items) {
        biu_tuple *t = createGCTuple(f.state, true, items.size());
        size_t i = 0;
        for (biu_ptr v : items)
            t->value[i++] = v;
        return t;
    };

    // 合法：(目标类型, None, impl) 与 (Self, None, impl)
    biu_tuple *okTarget = convertTable(f.state);
    okTarget->value[BIU_OP_IDX_CONVERT] =
        (biu_ptr)list({(biu_ptr)targetB, nullptr, (biu_ptr)fn});
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)okTarget));
    CHECK(f.ctx.exception == nullptr);

    biu_tuple *okSelf = convertTable(f.state);
    okSelf->value[BIU_OP_IDX_CONVERT] =
        (biu_ptr)list({(biu_ptr)selfVar, nullptr, (biu_ptr)fn});
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)okSelf));
    CHECK(f.ctx.exception == nullptr);

    // 合法：实现槽为函数描述对象
    biu_tuple *okDesc = convertTable(f.state);
    okDesc->value[BIU_OP_IDX_CONVERT] =
        (biu_ptr)list({(biu_ptr)targetB, nullptr, (biu_ptr)fnDesc});
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, (biu_ptr)okDesc));
    CHECK(f.ctx.exception == nullptr);

    // 非法：左槽 NULL / 右槽非 None / 左槽非类型对象 / 实现槽非函数
    for (int kind = 0; kind < 4; ++kind)
    {
        biu_tuple *bad = convertTable(f.state);
        if (kind == 0)
            bad->value[BIU_OP_IDX_CONVERT] = (biu_ptr)list({nullptr, nullptr, (biu_ptr)fn});
        else if (kind == 1)
            bad->value[BIU_OP_IDX_CONVERT] =
                (biu_ptr)list({(biu_ptr)targetB, (biu_ptr)targetC, (biu_ptr)fn});
        else if (kind == 2)
            bad->value[BIU_OP_IDX_CONVERT] =
                (biu_ptr)list({(biu_ptr)makeNative(f.state, mockInit), nullptr, (biu_ptr)fn});
        else
            bad->value[BIU_OP_IDX_CONVERT] =
                (biu_ptr)list({(biu_ptr)targetB, nullptr, (biu_ptr)targetC});
        f.ctx.exception = nullptr;
        CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)bad));
        CHECK(f.ctx.exception != nullptr);
    }

    // 普通一元规则不被 Convert 的放宽影响：BitNot 左槽仍须 Self
    biu_tuple *unary = convertTable(f.state);
    unary->value[BIU_OP_IDX_BIT_NOT] =
        (biu_ptr)list({(biu_ptr)targetC, nullptr, (biu_ptr)fn});
    f.ctx.exception = nullptr;
    CHECK(!biu_op_table_check(&f.ctx, (biu_ptr)unary));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("TypeSys.CallConvert", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr);
    biu_object *classT = f.makeClass(f.state, "T", nullptr, nullptr);
    biu_tuple *mixinsB = createGCTuple(f.state, true, 1);
    mixinsB->value[0] = (biu_ptr)classT;
    biu_object *classB = f.makeClass(f.state, "B", nullptr, mixinsB); // B extends T
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classA = f.makeClass(f.state, "A", nullptr, nullptr);
    biu_object *a = createGCObject(f.state, true, (biu_ptr)classA, nullptr, 0);

    biu_object *fnB = makeConvertFn(f, classA, selfVar, (biu_ptr)classB, mockConvertB);
    biu_object *fnB2 = makeConvertFn(f, classA, selfVar, (biu_ptr)classB, mockConvertB2);
    biu_object *fnC = makeConvertFn(f, classA, selfVar, (biu_ptr)classC, mockConvertC);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnB);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnC);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_op_table_check(&f.ctx, biu_slot_ptr(classA->body[BIU_CLASS_OP_TABLE_FIELD])));
    CHECK(f.ctx.exception == nullptr);

    auto reset = [&]() {
        g_convB = OpCallRecord{};
        g_convB2 = OpCallRecord{};
        g_convC = OpCallRecord{};
        g_convSelf = OpCallRecord{};
        f.ctx.exception = nullptr;
    };

    // 1. 目标 B：选中 -> B 的实现，obj 作唯一位置实参
    reset();
    g_convertTarget = classB;
    biu_ptr rB = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classB);
    REQUIRE(rB != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)rB)->type == (biu_ptr)classB);
    CHECK(g_convB.calls == 1);
    CHECK(g_convB.callee == (biu_ptr)fnB);
    CHECK(g_convB.argCount == 1);
    CHECK(g_convB.arg0 == (biu_ptr)a);
    CHECK(g_convB.selfSlot == nullptr); // 类方法条目：self 槽不被改写
    CHECK(biu_slot_ptr(fnB->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == (biu_ptr)classA);

    // 2. 目标 C：同一源类的另一条实现
    reset();
    g_convertTarget = classC;
    biu_ptr rC = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classC);
    REQUIRE(rC != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)rC)->type == (biu_ptr)classC);
    CHECK(g_convC.calls == 1);
    CHECK(g_convB.calls == 0);

    // 3. 精确匹配：B 扩展 T，但目标 T 不命中 -> B 的实现被拒绝
    reset();
    f.ctx.exception = nullptr;
    CHECK(biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classT) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_convB.calls == 0);
    CHECK(g_convC.calls == 0);
    f.ctx.exception = nullptr;

    // 4. 同一目标重复登记：后登记者优先
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnB2);
    REQUIRE(f.ctx.exception == nullptr);
    reset();
    g_convertTarget = classB;
    biu_ptr rB2 = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classB);
    REQUIRE(rB2 != nullptr);
    CHECK(g_convB.calls == 0);
    CHECK(g_convB2.calls == 1);

    // 5. `-> Self` 显式恒等重载：目标解析为源类
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_object *d = createGCObject(f.state, true, (biu_ptr)classD, nullptr, 0);
    biu_object *fnSelf = makeConvertFn(f, classD, selfVar, selfVar, mockConvertSelf);
    biu_op_impl_add(&f.ctx, (biu_ptr)classD, BIU_OP_IDX_CONVERT, (biu_ptr)fnSelf);
    REQUIRE(f.ctx.exception == nullptr);
    reset();
    g_convertTarget = classD;
    biu_ptr rD = biu_call_convert(&f.ctx, (biu_ptr)d, (biu_ptr)classD);
    REQUIRE(rD != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)rD)->type == (biu_ptr)classD);
    CHECK(g_convSelf.calls == 1);
    CHECK(g_convSelf.arg0 == (biu_ptr)d);

    // 输入对象未被修改
    CHECK(((biu_object *)a)->type == (biu_ptr)classA);
}

TEST_CASE("TypeSys.CallConvertErrors", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr);
    biu_object *classB = f.makeClass(f.state, "B", nullptr, nullptr);
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classA = f.makeClass(f.state, "A", nullptr, nullptr);
    biu_object *a = createGCObject(f.state, true, (biu_ptr)classA, nullptr, 0);
    biu_object *b = createGCObject(f.state, true, (biu_ptr)classB, nullptr, 0);

    biu_object *fnB = makeConvertFn(f, classA, selfVar, (biu_ptr)classB, mockConvertB);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnB);
    REQUIRE(f.ctx.exception == nullptr);

    auto expectError = [&](biu_ptr obj, biu_ptr target) {
        f.ctx.exception = nullptr;
        CHECK(biu_call_convert(&f.ctx, obj, target) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    };

    // 目标非法：NULL / 普通实例 / 未解析 type_var
    expectError((biu_ptr)a, nullptr);
    expectError((biu_ptr)a, (biu_ptr)b);
    expectError((biu_ptr)a, selfVar);
    // 源对象缺失 / 无 table / 无匹配
    expectError(nullptr, (biu_ptr)classB);
    biu_object *classE = f.makeClass(f.state, "E", nullptr, nullptr);
    biu_object *e = createGCObject(f.state, true, (biu_ptr)classE, nullptr, 0);
    expectError((biu_ptr)e, (biu_ptr)classB);
    expectError((biu_ptr)a, (biu_ptr)classC); // A 只有 -> B

    // 既有按操作数分派入口拒绝 Convert（没有目标类型）
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_CONVERT, (biu_ptr)a, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_ptr symConvert = (biu_ptr)makeOpSymbol(f.state, "builtin.Operator.Convert");
    f.ctx.exception = nullptr;
    CHECK(biu_call_op(&f.ctx, symConvert, (biu_ptr)a, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 表结构非法：Convert 右槽必须为 NULL
    biu_object *classG = f.makeClass(f.state, "G", nullptr, nullptr);
    biu_object *g = createGCObject(f.state, true, (biu_ptr)classG, nullptr, 0);
    biu_tuple *badTable = convertTable(f.state);
    biu_tuple *badList = createGCTuple(f.state, true, BIU_OP_IMPL_STRIDE);
    badList->value[BIU_OP_IMPL_LEFT_OFF] = (biu_ptr)classB;
    badList->value[BIU_OP_IMPL_RIGHT_OFF] = (biu_ptr)classC;
    badList->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)fnB;
    badTable->value[BIU_OP_IDX_CONVERT] = (biu_ptr)badList;
    object_set_field(classG, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)badTable, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK(biu_call_convert(&f.ctx, (biu_ptr)g, (biu_ptr)classB) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 结果类型不符：表项目标 B，但实现声明返回 C（结构上仍合法）
    biu_object *classH = f.makeClass(f.state, "H", nullptr, nullptr);
    biu_object *h = createGCObject(f.state, true, (biu_ptr)classH, nullptr, 0);
    biu_object *fnRetC = makeConvertFn(f, classH, selfVar, (biu_ptr)classC, mockConvertC);
    biu_tuple *mismatchTable = convertTable(f.state);
    biu_tuple *mismatchList = createGCTuple(f.state, true, BIU_OP_IMPL_STRIDE);
    mismatchList->value[BIU_OP_IMPL_LEFT_OFF] = (biu_ptr)classB;
    mismatchList->value[BIU_OP_IMPL_RIGHT_OFF] = nullptr;
    mismatchList->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)fnRetC;
    mismatchTable->value[BIU_OP_IDX_CONVERT] = (biu_ptr)mismatchList;
    object_set_field(classH, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)mismatchTable, FIELD_TAG_COMMON);
    g_convC = OpCallRecord{};
    g_convertTarget = classC;
    f.ctx.exception = nullptr;
    CHECK(biu_call_convert(&f.ctx, (biu_ptr)h, (biu_ptr)classB) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_convC.calls == 1); // 实现被调用后结果校验失败
}

TEST_CASE("TypeSys.CallConvertCallShape", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr);
    biu_object *classB = f.makeClass(f.state, "B", nullptr, nullptr);
    biu_object *classA = f.makeClass(f.state, "A", nullptr, nullptr);
    biu_object *a = createGCObject(f.state, true, (biu_ptr)classA, nullptr, 0);
    biu_object *fnB = makeConvertFn(f, classA, selfVar, (biu_ptr)classB, mockConvertB);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnB);
    REQUIRE(f.ctx.exception == nullptr);

    g_convB = OpCallRecord{};
    g_convertTarget = classB;
    f.ctx.exception = nullptr;
    biu_ptr r = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classB);
    REQUIRE(r != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 类方法形态：callee = 共享函数对象、self 槽 NULL、Self 上下文 = 源类、1 个位置实参
    CHECK(g_convB.callee == (biu_ptr)fnB);
    CHECK(g_convB.selfSlot == nullptr);
    CHECK(biu_slot_ptr(fnB->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == (biu_ptr)classA);
    CHECK(g_convB.argCount == 1);
    CHECK(g_convB.arg0 == (biu_ptr)a);
    CHECK(((biu_object *)r)->type == (biu_ptr)classB);
}

TEST_CASE("TypeSys.CallConvertGC", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_ptr selfVar = (biu_ptr)f.makeTypeVar(f.state, nullptr);
    biu_object *classB = f.makeClass(f.state, "B", nullptr, nullptr);
    biu_object *classA = f.makeClass(f.state, "A", nullptr, nullptr);
    biu_object *a = createGCObject(f.state, true, (biu_ptr)classA, nullptr, 0);
    biu_object *fnB = makeConvertFn(f, classA, selfVar, (biu_ptr)classB, mockConvertB);
    biu_op_impl_add(&f.ctx, (biu_ptr)classA, BIU_OP_IDX_CONVERT, (biu_ptr)fnB);
    REQUIRE(f.ctx.exception == nullptr);

    g_convertTarget = classB;
    f.ctx.exception = nullptr;
    biu_ptr before = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classB);
    REQUIRE(before != nullptr);
    CHECK(((biu_object *)before)->type == (biu_ptr)classB);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_op_table_check(&f.ctx, biu_slot_ptr(classA->body[BIU_CLASS_OP_TABLE_FIELD])));
    CHECK(f.ctx.exception == nullptr);

    biu_ptr after = biu_call_convert(&f.ctx, (biu_ptr)a, (biu_ptr)classB);
    REQUIRE(after != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)after)->type == (biu_ptr)classB);
}


TEST_CASE("TypeSys.TypeSpecDefaults", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_tuple *empty = createGCTuple(f.state, true, 0);

    auto typeSpecWith = [&](std::vector<biu_ptr> factories, std::vector<biu_ptr> constraints) {
        std::vector<const char *> names;
        for (size_t i = 0; i < constraints.size(); ++i)
            names.push_back(i == 0 ? "T" : "U");
        return f.makeClass(f.state, "Gen", nullptr, nullptr, nullptr,
                           (biu_ptr)makeParamDesc(f.state, names, constraints, factories));
    };
    biu_native *dfltD = makeNative(f.state, defaultTypeFactory);
    biu_native *dfltC = makeNative(f.state, defaultTypeFactory);

    // 全省略：D / C
    f.ctx.exception = nullptr;
    biu_object *gen = typeSpecWith({(biu_ptr)dfltD, (biu_ptr)dfltC}, {(biu_ptr)f.any, (biu_ptr)f.any});
    g_defaultType = (biu_ptr)classD;
    // 两个默认工厂共用 global；先只验证最后一个默认值，再分两步更精确：
    // 用工厂返回 classD 的 spec 验证尾部填充。
    biu_ptr spec0 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)empty);
    REQUIRE(spec0 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *layers0 = TypeSysTestFixture::specLayers((biu_object *)spec0);
    REQUIRE(layers0 != nullptr);
    REQUIRE(layers0->size == 1);
    biu_tuple *layer0 = (biu_tuple *)layers0->value[0];
    REQUIRE(layer0 != nullptr);
    CHECK(layer0->size == 2);
    CHECK(layer0->value[0] == (biu_ptr)classD);
    CHECK(layer0->value[1] == (biu_ptr)classD);

    // 部分省略：显式 C + 默认 D
    f.ctx.exception = nullptr;
    biu_tuple *one = createGCTuple(f.state, true, 1);
    one->value[0] = (biu_ptr)classC;
    biu_ptr spec1 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)one);
    REQUIRE(spec1 != nullptr);
    biu_tuple *layers1 = TypeSysTestFixture::specLayers((biu_object *)spec1);
    biu_tuple *layer1 = (biu_tuple *)layers1->value[0];
    CHECK(layer1->value[0] == (biu_ptr)classC);
    CHECK(layer1->value[1] == (biu_ptr)classD);

    // 显式提供全部实参 → 不调用任何默认工厂
    f.ctx.exception = nullptr;
    biu_tuple *two = createGCTuple(f.state, true, 2);
    two->value[0] = (biu_ptr)classC;
    two->value[1] = (biu_ptr)classC;
    g_defaultCalls = 0;
    biu_ptr spec2 = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)two);
    REQUIRE(spec2 != nullptr);
    CHECK(g_defaultCalls == 0);

    // 缺失参数无默认工厂
    f.ctx.exception = nullptr;
    biu_object *missing = typeSpecWith({nullptr, nullptr}, {(biu_ptr)f.any, (biu_ptr)f.any});
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)missing, (biu_ptr)empty) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 默认值不满足约束：约束 C，默认 D
    f.ctx.exception = nullptr;
    biu_object *bad = typeSpecWith({(biu_ptr)dfltC}, {(biu_ptr)classC});
    g_defaultType = (biu_ptr)classD;
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)bad, (biu_ptr)empty) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 默认工厂置错
    f.ctx.exception = nullptr;
    biu_native *errNative = makeNative(f.state, errorTypeFactory);
    biu_object *errGen = typeSpecWith({(biu_ptr)errNative}, {(biu_ptr)f.any});
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)errGen, (biu_ptr)empty) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // None 默认值：工厂返回 NULL（无错误）→ 实参 NULL
    f.ctx.exception = nullptr;
    biu_native *noneNative = makeNative(f.state, nullTypeFactory);
    biu_object *noneGen = typeSpecWith({(biu_ptr)noneNative}, {nullptr});
    biu_ptr noneSpec = biu_type_spec(&f.ctx, (biu_ptr)noneGen, (biu_ptr)empty);
    REQUIRE(noneSpec != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_tuple *noneLayer = (biu_tuple *)TypeSysTestFixture::specLayers((biu_object *)noneSpec)->value[0];
    CHECK(noneLayer->value[0] == nullptr);

    // 显式实参数多于参数数
    f.ctx.exception = nullptr;
    biu_tuple *three = createGCTuple(f.state, true, 3);
    CHECK(biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)three) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("TypeSys.FunctionSpecDefaults", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classC = f.makeClass(f.state, "C", nullptr, nullptr);
    biu_object *classD = f.makeClass(f.state, "D", nullptr, nullptr);
    biu_native *dfltD = makeNative(f.state, defaultTypeFactory);
    g_defaultType = (biu_ptr)classD;
    biu_object *desc = f.makeFuncDesc(f.state, nullptr, (biu_ptr)f.any, nullptr,
                                      (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any},
                                                             {(biu_ptr)dfltD}));
    biu_object *fn = f.makeFunction(f.state, desc, (biu_ptr)classC);
    biu_tuple *empty = createGCTuple(f.state, true, 0);
    f.ctx.exception = nullptr;
    biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)fn, (biu_ptr)empty);
    REQUIRE(spec != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(spec != (biu_ptr)fn);
    biu_object *specObj = (biu_object *)spec;
    CHECK(specObj->extendType == 0);
    CHECK(((biu_object *)specObj->type)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE);
    CHECK(biu_slot_ptr(specObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == (biu_ptr)classC);
    biu_tuple *layers = TypeSysTestFixture::specLayers((biu_object *)specObj->type);
    biu_tuple *layer = (biu_tuple *)layers->value[0];
    CHECK(layer->value[0] == (biu_ptr)classD);

    // 显式实参时不调用默认工厂
    biu_tuple *one = createGCTuple(f.state, true, 1);
    one->value[0] = (biu_ptr)classC;
    f.ctx.exception = nullptr;
    biu_ptr explicitSpec = biu_type_spec(&f.ctx, (biu_ptr)fn, (biu_ptr)one);
    REQUIRE(explicitSpec != nullptr);
    biu_tuple *explicitLayer = (biu_tuple *)TypeSysTestFixture::specLayers(
        (biu_object *)((biu_object *)explicitSpec)->type)->value[0];
    CHECK(explicitLayer->value[0] == (biu_ptr)classC);

    // class 定义处 closure 可由 biu_callee_closure 读取
    biu_tuple *closure = createGCTuple(f.state, true, 1);
    object_set_field(classC, BIU_CLASS_CLOSURE_FIELD, (biu_ptr)closure, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK(biu_callee_closure(&f.ctx, (biu_ptr)classC) == (biu_ptr)closure);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("TypeSys.NewRejectsBareGenericClass", "[type_sys]")
{
    TypeSysTestFixture f;
    // 无 spec_desc 的普通类：C() 合法
    biu_object *plain = f.makeClass(f.state, "Plain", makeMemberIndex(f.state, {{"__init__", nullptr}}), nullptr);
    f.ctx.exception = nullptr;
    biu_ptr plainInst = biu_new(&f.ctx, (biu_ptr)plain, nullptr, nullptr);
    REQUIRE(plainInst != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 带非空 spec_desc 的裸泛型类：C() 拒绝
    biu_tuple *specDesc = makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *generic = f.makeClass(f.state, "Generic", makeMemberIndex(f.state, {{"__init__", nullptr}}),
                                      nullptr, nullptr, (biu_ptr)specDesc);
    f.ctx.exception = nullptr;
    CHECK(biu_new(&f.ctx, (biu_ptr)generic, nullptr, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("TypeSys.InterfaceSignaturePlaceholderFill", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *tvT = f.makeTypeVar(f.state, "T");

    // 泛型函数 G{T} 与其特化环境 G{X}；接口方法约束中的 T 应按 env 消去。
    biu_object *gen = f.makeFuncDesc(
        f.state, nullptr, nullptr, nullptr,
        (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *env = f.makeSpec(f.state, gen, {{(biu_ptr)classX}});

    // (a) 返回约束已是具体类，只有方法签名表的参数约束是 T：必须识别签名表里的占位符。
    {
        biu_tuple *desc = f.makeIfaceDesc(f.state, {{"m", (biu_ptr)classY}});
        biu_tuple *sig = makeParamDesc(f.state, {"x"}, {(biu_ptr)tvT}, {nullptr});
        biu_tuple *sigs = createGCTuple(f.state, true, 1);
        sigs->value[0] = (biu_ptr)sig;
        biu_object *iface = f.makeInterfaceWithSigs(f.state, "ISig", desc, sigs);
        f.ctx.exception = nullptr;
        biu_ptr filled = biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)iface, nullptr);
        REQUIRE(filled != nullptr);
        CHECK(filled != (biu_ptr)iface);
        CHECK(f.ctx.exception == nullptr);
        biu_object *out = (biu_object *)filled;
        CHECK(out->extendType == BIU_INTERFACE_EXTEND_TYPE);
        biu_tuple *outDesc = (biu_tuple *)biu_slot_ptr(out->body[BIU_INTERFACE_DESC_FIELD]);
        REQUIRE(outDesc != nullptr);
        CHECK(biu_slot_ptr(outDesc->value[1]) == (biu_ptr)classY);
        biu_tuple *outSigs = (biu_tuple *)biu_slot_ptr(out->body[BIU_INTERFACE_METHOD_SIGS_FIELD]);
        REQUIRE(outSigs != nullptr);
        REQUIRE(outSigs->value[0] != nullptr);
        biu_tuple *outSig = (biu_tuple *)outSigs->value[0];
        CHECK(biu_slot_ptr(outSig->value[BIU_PARAM_TYPE_OFF]) == (biu_ptr)classX);
    }

    // (b) 返回约束是 T、参数约束已是具体类：描述表的返回约束按 env 消去。
    {
        biu_tuple *desc = f.makeIfaceDesc(f.state, {{"m", (biu_ptr)tvT}});
        biu_tuple *sig = makeParamDesc(f.state, {"x"}, {(biu_ptr)classY}, {nullptr});
        biu_tuple *sigs = createGCTuple(f.state, true, 1);
        sigs->value[0] = (biu_ptr)sig;
        biu_object *iface = f.makeInterfaceWithSigs(f.state, "IDesc", desc, sigs);
        f.ctx.exception = nullptr;
        biu_ptr filled = biu_resolve_param_constraint_self(&f.ctx, env, gen, (biu_ptr)iface, nullptr);
        REQUIRE(filled != nullptr);
        CHECK(filled != (biu_ptr)iface);
        CHECK(f.ctx.exception == nullptr);
        biu_object *out = (biu_object *)filled;
        biu_tuple *outDesc = (biu_tuple *)biu_slot_ptr(out->body[BIU_INTERFACE_DESC_FIELD]);
        REQUIRE(outDesc != nullptr);
        CHECK(biu_slot_ptr(outDesc->value[1]) == (biu_ptr)classX);
        biu_tuple *outSigs = (biu_tuple *)biu_slot_ptr(out->body[BIU_INTERFACE_METHOD_SIGS_FIELD]);
        REQUIRE(outSigs != nullptr);
        REQUIRE(outSigs->value[0] != nullptr);
        biu_tuple *outSig = (biu_tuple *)outSigs->value[0];
        CHECK(biu_slot_ptr(outSig->value[BIU_PARAM_TYPE_OFF]) == (biu_ptr)classY);
    }
}

TEST_CASE("TypeSys.InterfaceSignatureGCSurvival", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_tuple *desc = f.makeIfaceDesc(f.state, {{"m", (biu_ptr)classX}});
    biu_tuple *sig = makeParamDesc(f.state, {"x"}, {(biu_ptr)classX}, {nullptr});
    biu_tuple *sigs = createGCTuple(f.state, /*pin=*/true, 1);
    sigs->value[0] = (biu_ptr)sig;
    biu_object *itf = f.makeInterfaceWithSigs(f.state, "I", desc, sigs);

    // 只有接口对象本身被 pin；描述表、签名表与内部参数表都只能经接口 body 保活。
    unpinGCItem(desc);
    unpinGCItem(sig);
    unpinGCItem(sigs);
    GCCollect(f.state, &f.ctx);
    GCCollect(f.state, &f.ctx);

    biu_tuple *outDesc = (biu_tuple *)biu_slot_ptr(itf->body[BIU_INTERFACE_DESC_FIELD]);
    REQUIRE(outDesc != nullptr);
    CHECK(biu_slot_ptr(outDesc->value[1]) == (biu_ptr)classX);
    biu_tuple *outSigs = (biu_tuple *)biu_slot_ptr(itf->body[BIU_INTERFACE_METHOD_SIGS_FIELD]);
    REQUIRE(outSigs != nullptr);
    CHECK(outSigs == sigs);
    REQUIRE(outSigs->value[0] != nullptr);
    CHECK(outSigs->value[0] == (biu_ptr)sig);
    biu_tuple *outSig = (biu_tuple *)outSigs->value[0];
    CHECK(biu_slot_ptr(outSig->value[BIU_PARAM_TYPE_OFF]) == (biu_ptr)classX);
}

TEST_CASE("TypeSys.InterfaceViewTypeChecks", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_tuple *mi = makeMemberIndex(f.state, {{"x", (biu_ptr)f.any}});
    biu_object *cls = f.makeClass(f.state, "C", mi, nullptr);
    biu_object *inst = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 1);
    object_set_field(inst, 0, (biu_ptr)f.any, FIELD_TAG_COMMON);
    biu_object *itf = f.makeInterface(f.state, "I", f.makeIfaceDesc(f.state, {{"x", (biu_ptr)f.any}}));

    biu_ptr value = (biu_ptr)inst;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &value, (biu_ptr)itf));
    REQUIRE(value != (biu_ptr)inst);
    CHECK(((biu_object *)value)->head.type == GC_TYPE_IFACE);
    CHECK(((biu_iface *)value)->interfaceType == (biu_object *)itf);
    CHECK(biu_obj_is_type(&f.ctx, value, (biu_ptr)itf));
    CHECK(biu_obj_is_type(&f.ctx, value, (biu_ptr)cls));

    // 绑定到具体类约束时去掉接口上下文；类型检查仍按底层数据。
    biu_ptr stripped = value;
    REQUIRE(biu_apply_type_constraint(&f.ctx, &stripped, (biu_ptr)cls));
    CHECK(stripped == (biu_ptr)inst);
    CHECK(biu_obj_is_type(&f.ctx, stripped, (biu_ptr)cls));
}

TEST_CASE("TypeSys.GenericClassTypeSpecImplementsInterface", "[type_sys]")
{
    TypeSysTestFixture f;
    biu_object *classX = f.makeClass(f.state, "X", nullptr, nullptr);
    biu_object *classY = f.makeClass(f.state, "Y", nullptr, nullptr);
    biu_object *tvT = f.makeTypeVar(f.state, "T");
    // 类成员约束保存声明点占位符 T；接口要求成员约束为具体类 X。
    biu_object *gen = f.makeClass(
        f.state, "Gen", makeMemberIndex(f.state, {{"value", (biu_ptr)tvT}}), nullptr, nullptr,
        (biu_ptr)makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr}));
    biu_object *iface = f.makeInterface(f.state, "HasValue",
                                        f.makeIfaceDesc(f.state, {{"value", (biu_ptr)classX}}));
    biu_object *specX = f.makeSpec(f.state, gen, {{(biu_ptr)classX}});
    biu_object *specY = f.makeSpec(f.state, gen, {{(biu_ptr)classY}});
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)specX, (biu_ptr)iface));
    CHECK_FALSE(biu_type_is_type(&f.ctx, (biu_ptr)specY, (biu_ptr)iface));
    CHECK(f.ctx.exception == nullptr);
}
