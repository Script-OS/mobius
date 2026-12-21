// 单元测试：builtin 内置模块（docs/builtin.md + src/biu_rt/builtin.c）
//
// 覆盖：
//   1. 标准模块入口符号（biu_module$init$builtin / biu_module$macro$builtin）
//      经 layout.h 宏 + asm 标签绑定，导出符号可由测试链接（取址验证，
//      同 layout_test.cpp Layout.ModuleMacros 模式）
//   2. init 入口构造 builtin module 对象（layout.md §6.2）：body[0] = 「builtin」、
//      body[1] = closure 变量环境（27 个 var_desc 模块变量）、type = builtin.Module；
//      返回 callee 本身；整图（module → closure → var_desc → 对象 → 成员索引/名）
//      经 GC 标记在两周期收集后仍存活（gc.md §3.4/§3.5）
//   3. closure 变量环境（builtin.md §3）：27 个变量（None/Any/Class/Func/TypeSpec/
//      TypeVar/Enum/Symbol/Interface/TypeExp/Module/Bool/False/True/Operator/Int/…/convert）逐一
//      存在；None 值为 NULL（C NULL 实现）；其余为对应种类（class/enum/symbol）
//      对象
//   4. 元类型对象细节（builtin.md §3）：Class 自指（type → 自身）、各 metatype
//      type → Class、成员索引表逐名一致（Class 8 / Func 6 / Enum 2 / Symbol 2 /
//      Interface 2，其余 NULL）、Bool 枚举符号表 [False, True]、False/True 的
//      enum backref → Bool
//   5. 类型系统集成（builtin.md §4 锚点迁移）：init 入口自动填充 ctx->builtins =
//      builtin module 对象；biu_type_is_type 经其 closure 变量环境按名解析锚点，
//      对真实 builtin 对象的 Any 规则（步骤 4/5）、
//      5b 元类型规则、步骤 10 枚举符号判定正确；零锚点保守降级
//   6. 宏入口无操作（返回 callee，不触碰任何状态）
//   7. builtin.Operator 枚举（docs/grammar/exp.md §builtin.Operator + builtin.md §3）：
//      枚举对象进 closure（type → Enum、extendType = BIU_ENUM_EXTEND_TYPE、符号表
//      23 项按规格序）；23 个成员符号（type → Symbol、extendType =
//      BIU_SYMBOL_EXTEND_TYPE、body[1] = Operator）仅经枚举符号表访问、不进 closure
//      ——与 False/True（可作字面量引用的值、进 closure）不同；末尾的 Hash 为
//      「仅用于运算符重载」的成员（无 commonExp 语法、不参与优先级排序，占
//      __op_table 索引 15、arity 1）；末尾的 Convert 同为仅重载成员（索引 16、arity 1，按目标类型分派）
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <iterator> // std::size（kVarNames 与 BIU_BUILTIN_COUNT 对表）
#include <string>

#include "../src/biu_rt/call.h" // 完整 runtime_ctx 定义（经 layout.h / gc.h 引入）

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
// （定义不可携带 asm，GCC 禁止 asm 规格出现在函数定义上），C++ 翻译单元须
// extern "C"——与 layout_test.cpp foo_bar 同机制；本处引用 .so 导出的
// biu_module$init$builtin / biu_module$macro$builtin（实现于 src/biu_rt/builtin.c）。
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));
extern "C" biu_ptr BIU_MODULE_MACRO_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_MACRO_SYMBOL(builtin));

// 符号串宏经 #name 字符串化，编译期验证展开结果（layout.md §6.3）
static_assert(sizeof(BIU_MODULE_INIT_SYMBOL(builtin)) == sizeof("biu_module$init$builtin"));
static_assert(sizeof(BIU_MODULE_MACRO_SYMBOL(builtin)) == sizeof("biu_module$macro$builtin"));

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

    // closure 变量环境的 27 个变量名（builtin.md §3 表序；末尾 op / convert / Str / Float / List 为函数/类对象）
    static const char *const kVarNames[] = {
        "None", "Any", "Class", "Func", "TypeSpec", "TypeVar", "Enum",
        "Symbol", "Interface", "TypeExp", "Module", "Bool", "False", "True",
        "Operator", "Int", "Iterable", "Iterator", "classmethod", "op", "convert", "Str", "Float", "List", "Dict", "Exception", "Set",
    };

    // 夹具：独立 GCState + pin 固定底部帧 + runtime_ctx
    // （init 入口构造后填充 ctx->builtins = module 对象（锚点迁移，builtin.md §4），
    // 其余字段由夹具预置）
    struct BuiltinTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;

        BuiltinTestFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, BIU_FRAME_VAR_BASE)),
              ctx()
        {
            ctx.state = state;
            ctx.callerFrame = frame;
            ctx.exception = nullptr;
        }

        ~BuiltinTestFixture()
        {
            releaseGCState(state);
        }

        // 不完全的 module 对象外壳（layout.md §6.2 init 入口的 callee 约定）：
        // biu_object、extendType = BIU_MODULE_EXTEND_TYPE、body 2 槽，
        // type / body[1] 尚未填充（未来由 biu_runtime_create_module 创建）
        biu_object *makeModuleShell()
        {
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            return mod;
        }

        // 在 closure 变量环境中按名查找 var_desc（找不到返回 nullptr）
        biu_tuple *findVar(biu_object *mod, const char *name)
        {
            biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr == nullptr || varsPtr->type != GC_TYPE_TUPLE)
                return nullptr;
            biu_tuple *vars = (biu_tuple *)varsPtr;
            // value[0] = 父 closure（layout.md §4），18 个导出变量从 BIU_CLOSURE_VAR_BASE 起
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
    };
}

TEST_CASE("Builtin.ModuleEntries", "[builtin]")
{
    // 两个标准入口的导出符号已编译链接（src/biu_rt/builtin.c；oracle: builtin.md §5）
    CHECK(BIU_MODULE_INIT_FN(builtin) != nullptr);
    CHECK(BIU_MODULE_MACRO_FN(builtin) != nullptr);
}

TEST_CASE("Builtin.InitEntryConstructsModule", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    biu_ptr result = BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    // 返回构造好的 module 对象（即 callee 本身，layout.md §6.2）
    CHECK(result == (biu_ptr)mod);

    // builtin 锚点迁移（builtin.md §4）：init 入口填充 ctx->builtins = 本 module 对象
    CHECK(f.ctx.builtins == (biu_ptr)mod);

    // gc 类型是 biu_object；extendType 保持 BIU_MODULE_EXTEND_TYPE（非 0）
    CHECK(mod->head.type == GC_TYPE_OBJECT);
    CHECK(mod->extendType == BIU_MODULE_EXTEND_TYPE);

    // body[0] = biu_bytes 完整 module 名「builtin」
    CHECK(bytesEqCStr(biu_slot_ptr(mod->body[BIU_MODULE_NAME_FIELD]), "builtin"));

    // body[1] = closure 变量环境：[0] = 父 closure + 27 个 var_desc 模块变量
    //（builtin.md §3 / layout.md §3/§4）
    biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(varsPtr != nullptr);
    REQUIRE(varsPtr->type == GC_TYPE_TUPLE);
    CHECK(((biu_tuple *)varsPtr)->size == (size_t)BIU_CLOSURE_VAR_BASE + (size_t)BIU_BUILTIN_COUNT);
    CHECK(biu_slot_ptr(((biu_tuple *)varsPtr)->value[BIU_CLOSURE_PARENT_FIELD]) == nullptr); // 全局作用域 = 链根

    // type = builtin.Module（layout.md §6.1）：与 closure 中 Module 变量是同一对象
    biu_ptr moduleType = f.closureVar(mod, "Module");
    REQUIRE(moduleType != nullptr);
    CHECK(mod->type == moduleType);

    // 整图经 GC 标记：module 对象 pin 存活，两周期收集后 body 槽内引用仍有效
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(mod->extendType == BIU_MODULE_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(mod->body[BIU_MODULE_NAME_FIELD]), "builtin"));
    biu_ptr varsAfter = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    CHECK(varsAfter == varsPtr);
    CHECK(((biu_tuple *)varsAfter)->size == (size_t)BIU_CLOSURE_VAR_BASE + (size_t)BIU_BUILTIN_COUNT);
    // 两周期后每个变量名仍可解析，type 与 Module 变量仍一致
    for (const char *name : kVarNames)
        REQUIRE(f.findVar(mod, name) != nullptr);
    CHECK(mod->type == f.closureVar(mod, "Module"));
    // 锚点迁移（builtin.md §4）：ctx->builtins 为普通指针字段（GC 不追踪），
    // 两周期收集后仍指向同一 module 对象
    CHECK(f.ctx.builtins == (biu_ptr)mod);
}

TEST_CASE("Builtin.ClosureVariables", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    // 27 个变量逐一存在；每个元素均为 var_desc（biu_tuple size 3：名 / 类型约束 / 值）
    for (const char *name : kVarNames)
        REQUIRE(f.findVar(mod, name) != nullptr);
    biu_tuple *vars = (biu_tuple *)biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i) // 跳过父 closure 槽
    {
        REQUIRE(vars->value[i] != nullptr);
        REQUIRE(vars->value[i]->type == GC_TYPE_TUPLE);
        CHECK(((biu_tuple *)vars->value[i])->size == BIU_VAR_SIZE);
        // 类型约束槽 = builtin.Any 对象（构造器自填，**非 NULL**——NULL 恒为 builtin.None）
        CHECK(((biu_tuple *)vars->value[i])->value[BIU_VAR_TYPE_FIELD] == f.closureVar(mod, "Any"));
    }

    // None 无实体对象 → 变量值为 NULL（C NULL 实现 = 语言层 builtin.None，builtin.md §3）
    CHECK(f.closureVar(mod, "None") == nullptr);

    // class 对象：Any/Class/Func/TypeSpec/TypeVar/Enum/Symbol/Interface/TypeExp/Module
    // 以及 builtin.Int / builtin.Str / builtin.Float / builtin.List / builtin.Dict（type → Class 的实例；extendType = BIU_CLASS_EXTEND_TYPE；
    // body[0] = 完整类型名）
    const char *classVars[] = {
        "Any", "Class", "Func", "TypeSpec", "TypeVar",
        "Enum", "Symbol", "Interface", "TypeExp", "Module", "Int", "Str", "Float", "List", "Dict", "Exception",
    };
    for (const char *name : classVars)
    {
        biu_object *o = (biu_object *)f.closureVar(mod, name);
        REQUIRE(o != nullptr);
        CHECK(o->head.type == GC_TYPE_OBJECT);
        CHECK(o->extendType == BIU_CLASS_EXTEND_TYPE);
        CHECK(bytesEqCStr(biu_slot_ptr(o->body[BIU_CLASS_NAME_FIELD]), (std::string("builtin.") + name).c_str()));
    }

    // Bool：枚举对象（type → Enum 的实例；extendType = BIU_ENUM_EXTEND_TYPE）
    biu_object *boolObj = (biu_object *)f.closureVar(mod, "Bool");
    REQUIRE(boolObj != nullptr);
    CHECK(boolObj->head.type == GC_TYPE_OBJECT);
    CHECK(boolObj->extendType == BIU_ENUM_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(boolObj->body[BIU_ENUM_NAME_FIELD]), "builtin.Bool"));

    // False / True：符号对象（type → Symbol 的实例；extendType = BIU_SYMBOL_EXTEND_TYPE；
    // 完整类型名 builtin.Bool.False / builtin.Bool.True，type_sys.md §15）
    biu_object *falseSym = (biu_object *)f.closureVar(mod, "False");
    biu_object *trueSym = (biu_object *)f.closureVar(mod, "True");
    REQUIRE(falseSym != nullptr);
    REQUIRE(trueSym != nullptr);
    CHECK(falseSym->extendType == BIU_SYMBOL_EXTEND_TYPE);
    CHECK(trueSym->extendType == BIU_SYMBOL_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(falseSym->body[BIU_SYMBOL_NAME_FIELD]), "builtin.Bool.False"));
    CHECK(bytesEqCStr(biu_slot_ptr(trueSym->body[BIU_SYMBOL_NAME_FIELD]), "builtin.Bool.True"));

    // Operator：枚举对象（type → Enum 的实例；extendType = BIU_ENUM_EXTEND_TYPE；
    // 符号表 23 项按序 [Index…Compare, Hash, Convert]，成员符号仅经枚举符号表访问、不进
    // closure——与 False/True（可作字面量引用的值）不同，详见 Builtin.OperatorSymbols）
    biu_object *operatorObj = (biu_object *)f.closureVar(mod, "Operator");
    REQUIRE(operatorObj != nullptr);
    CHECK(operatorObj->head.type == GC_TYPE_OBJECT);
    CHECK(operatorObj->extendType == BIU_ENUM_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(operatorObj->body[BIU_ENUM_NAME_FIELD]), "builtin.Operator"));
}

TEST_CASE("Builtin.MetatypeDetails", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    biu_object *classObj = (biu_object *)f.closureVar(mod, "Class");
    REQUIRE(classObj != nullptr);

    // Class 自指：type → 自身（builtin.md §3）
    CHECK(classObj->type == (biu_ptr)classObj);

    // 其余 14 个 class 对象（含 builtin.Int / builtin.Str / builtin.Float / builtin.List / builtin.Dict）的 type → Class
    const char *classVars[] = {
        "Any", "Func", "TypeSpec", "TypeVar", "Enum",
        "Symbol", "Interface", "TypeExp", "Module", "Int", "Str", "Float", "List", "Dict", "Exception",
    };
    for (const char *name : classVars)
        CHECK(((biu_object *)f.closureVar(mod, name))->type == (biu_ptr)classObj);

    // Bool 枚举的 type → Enum；False/True 符号的 type → Symbol
    CHECK(((biu_object *)f.closureVar(mod, "Bool"))->type == f.closureVar(mod, "Enum"));
    CHECK(((biu_object *)f.closureVar(mod, "False"))->type == f.closureVar(mod, "Symbol"));
    CHECK(((biu_object *)f.closureVar(mod, "True"))->type == f.closureVar(mod, "Symbol"));

    // Operator 枚举的 type → Enum（成员符号的 type → Symbol 见 Builtin.OperatorSymbols）
    CHECK(((biu_object *)f.closureVar(mod, "Operator"))->type == f.closureVar(mod, "Enum"));

    // 成员索引表（type_sys.md §5.3）：(名, 约束) 2 倍数；约束槽均为 NULL
    auto checkIndex = [&](biu_object *cls, std::initializer_list<const char *> expected) {
        biu_ptr miPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
        REQUIRE(miPtr != nullptr);
        REQUIRE(miPtr->type == GC_TYPE_TUPLE);
        biu_tuple *mi = (biu_tuple *)miPtr;
        CHECK(mi->size == expected.size() * BIU_MEMBER_INDEX_STRIDE);
        size_t i = 0;
        for (const char *name : expected)
        {
            CHECK(bytesEqCStr(mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF], name));
            CHECK(biu_slot_ptr(mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF]) == nullptr);
            ++i;
        }
    };
    checkIndex(classObj, {"__name", "__closure", "__spec_desc", "__member_index",
                          "__mixins", "__ast", "__op_table", "__class_member_index"});
    checkIndex((biu_object *)f.closureVar(mod, "Func"),
               {"__name", "__closure", "__spec_desc", "__ptr", "__ret", "__arg_desc"});
    checkIndex((biu_object *)f.closureVar(mod, "Enum"), {"__name", "__symbols"});
    checkIndex((biu_object *)f.closureVar(mod, "Symbol"), {"__name", "__enum"});
    checkIndex((biu_object *)f.closureVar(mod, "Interface"), {"__name", "__desc", "__sigs"});
    // builtin.Int：唯一成员 $impl（docs/runtime/bigint.md）
    checkIndex((biu_object *)f.closureVar(mod, "Int"), {"$impl"});

    // 成员名未定义 → 成员索引表 NULL：Any/TypeSpec/TypeVar/TypeExp/Module（builtin.md §3）
    const char *noIndexVars[] = {"Any", "TypeSpec", "TypeVar", "TypeExp", "Module"};
    for (const char *name : noIndexVars)
        CHECK(biu_slot_ptr(((biu_object *)f.closureVar(mod, name))->body[BIU_CLASS_MEMBER_INDEX_FIELD]) == nullptr);

    // Bool 枚举：符号表按序 [False, True]（builtin.md §3）
    biu_object *boolObj = (biu_object *)f.closureVar(mod, "Bool");
    biu_ptr symsPtr = biu_slot_ptr(boolObj->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(symsPtr != nullptr);
    REQUIRE(symsPtr->type == GC_TYPE_TUPLE);
    biu_tuple *syms = (biu_tuple *)symsPtr;
    CHECK(syms->size == 2);
    CHECK(syms->value[0] == f.closureVar(mod, "False"));
    CHECK(syms->value[1] == f.closureVar(mod, "True"));

    // False/True 符号的 enum backref → Bool（type_sys.md §11）
    CHECK(biu_slot_ptr(((biu_object *)f.closureVar(mod, "False"))->body[BIU_SYMBOL_ENUM_FIELD]) == (biu_ptr)boolObj);
    CHECK(biu_slot_ptr(((biu_object *)f.closureVar(mod, "True"))->body[BIU_SYMBOL_ENUM_FIELD]) == (biu_ptr)boolObj);
}

TEST_CASE("Builtin.BoolLogicNotDispatch", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    REQUIRE(f.ctx.exception == nullptr);

    // Bool 仍是 enum，不是带 __op_table 的 class；not 的特判不落到类成员/运算符表。
    biu_object *boolObj = (biu_object *)f.closureVar(mod, "Bool");
    CHECK(boolObj->extendType == BIU_ENUM_EXTEND_TYPE);

    biu_ptr trueSym = f.closureVar(mod, "True");
    biu_ptr falseSym = f.closureVar(mod, "False");
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_LOGIC_NOT, trueSym, nullptr) == falseSym);
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_LOGIC_NOT, falseSym, nullptr) == trueSym);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Builtin.TypeSystemIntegration", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    // 锚点迁移（builtin.md §4）：init 入口自动填充 ctx->builtins = builtin module 对象；
    // 类型系统经其 closure 变量环境按名解析锚点（Any/TypeSpec/TypeExp/Interface）；
    // unionSym / interSym 不在 builtin 内容对象中 → 解析 NULL（type_exp 分支保守降级）
    REQUIRE(f.ctx.builtins == (biu_ptr)mod);

    biu_object *anyObj = (biu_object *)f.closureVar(mod, "Any");
    biu_object *classObj = (biu_object *)f.closureVar(mod, "Class");
    biu_object *enumType = (biu_object *)f.closureVar(mod, "Enum");
    biu_object *symbolType = (biu_object *)f.closureVar(mod, "Symbol");
    biu_object *boolObj = (biu_object *)f.closureVar(mod, "Bool");
    biu_object *falseSym = (biu_object *)f.closureVar(mod, "False");

    // Any 顶类型（type_sys.md §16.1 步骤 4/5）：所有类型都是 Any 的扩展、
    // 只有 Any 是 Any 的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classObj, (biu_ptr)anyObj));
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)boolObj, (biu_ptr)anyObj));
    CHECK(!biu_type_is_type(&f.ctx, (biu_ptr)anyObj, (biu_ptr)classObj));

    // 5b 元类型规则：类型对象是其 metatype 的实例（经 tobj->type 与 base 比对）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)classObj, (biu_ptr)classObj)); // Class 自指（恒等）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)boolObj, (biu_ptr)enumType)); // Bool 是 Enum 的实例
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)falseSym, (biu_ptr)symbolType)); // False 是 Symbol 的实例

    // 步骤 10：base 为枚举 → type 是其符号量（body[1] == base）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)falseSym, (biu_ptr)boolObj));

    // 零锚点（未注册）→ 保守降级：Any 规则不生效；5b 元类型规则不依赖锚点仍成立
    runtime_ctx zero = f.ctx;
    zero.builtins = nullptr; // 清零内置锚点（等价于未注册）
    CHECK(!biu_type_is_type(&zero, (biu_ptr)classObj, (biu_ptr)anyObj));
    CHECK(biu_type_is_type(&zero, (biu_ptr)boolObj, (biu_ptr)enumType));
}

TEST_CASE("Builtin.MacroEntryNoop", "[builtin]")
{
    BuiltinTestFixture f;

    // 任意对象作为 callee（宏入口约定：已初始化 module 对象；无操作不区分）
    biu_object *obj = createGCObject(f.state, true, nullptr, nullptr, 1);
    object_set_field(obj, 0, (biu_ptr)f.state->emptyTuple, FIELD_TAG_COMMON);

    biu_ptr result = BIU_MODULE_MACRO_FN(builtin)(&f.ctx, (biu_ptr)obj, (biu_ptr)f.state->emptyTuple);

    // 无操作：返回同一 callee，对象各字段不变
    CHECK(result == (biu_ptr)obj);
    CHECK(biu_slot_ptr(obj->body[0]) == (biu_ptr)f.state->emptyTuple);
    CHECK(obj->type == nullptr);
    CHECK(obj->extendType == 0);
}

TEST_CASE("Builtin.OperatorSymbols", "[builtin]")
{
    BuiltinTestFixture f;

    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    // Operator 枚举对象进 closure：type → Enum、extendType = BIU_ENUM_EXTEND_TYPE、
    // body[0] = 完整类型名「builtin.Operator」（builtin.md §3）
    biu_object *operatorObj = (biu_object *)f.closureVar(mod, "Operator");
    REQUIRE(operatorObj != nullptr);
    CHECK(operatorObj->head.type == GC_TYPE_OBJECT);
    CHECK(operatorObj->type == f.closureVar(mod, "Enum"));
    CHECK(operatorObj->extendType == BIU_ENUM_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(operatorObj->body[BIU_ENUM_NAME_FIELD]), "builtin.Operator"));

    // 23 个成员符号按规格序（docs/grammar/exp.md §builtin.Operator）：
    // 14 个直接可重载运算符 + 六个比较运算符（语言内统一经 Compare 协议重载）+ Compare
    // + Hash（末尾追加：**仅用于运算符重载**，无 commonExp 语法、不参与优先级排序）
    const char *memberNames[] = {
        "Index", "Neg", "LogicNot", "BitNot", "Mul", "Div", "Mod",
        "Add", "Sub", "ShiftLeft", "ShiftRight", "BitAnd", "BitXor", "BitOr",
        "LT", "LE", "GT", "GE", "EQ", "NEQ", "Compare",
        "Hash", "Convert",
    };

    // body[1] = 符号表：23 项 biu_tuple，按序与 memberNames 一致
    biu_ptr symsPtr = biu_slot_ptr(operatorObj->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(symsPtr != nullptr);
    REQUIRE(symsPtr->type == GC_TYPE_TUPLE);
    biu_tuple *syms = (biu_tuple *)symsPtr;
    CHECK(syms->size == (size_t)BIU_OP_POS_COUNT);
    for (size_t i = 0; i < (size_t)BIU_OP_POS_COUNT; ++i)
    {
        INFO("member #" << i << " = " << memberNames[i]);
        biu_object *sym = (biu_object *)syms->value[i];
        REQUIRE(sym != nullptr);
        // 每个成员符号：type → Symbol、extendType = BIU_SYMBOL_EXTEND_TYPE、
        // body[0] 完整类型名 builtin.Operator.<名>、body[1] enum backref → Operator
        CHECK(sym->head.type == GC_TYPE_OBJECT);
        CHECK(sym->type == f.closureVar(mod, "Symbol"));
        CHECK(sym->extendType == BIU_SYMBOL_EXTEND_TYPE);
        CHECK(bytesEqCStr(biu_slot_ptr(sym->body[BIU_SYMBOL_NAME_FIELD]),
                          (std::string("builtin.Operator.") + memberNames[i]).c_str()));
        CHECK(biu_slot_ptr(sym->body[BIU_SYMBOL_ENUM_FIELD]) == (biu_ptr)operatorObj);
    }

    // 成员符号不进 closure（Q2 裁定 / builtin.md §3）：与 False/True（可作字面量引用的
    // 值、进 closure）不同，Operator 成员是运算符名，仅经枚举符号表访问
    for (const char *name : memberNames)
        CHECK(f.findVar(mod, (std::string("Operator.") + name).c_str()) == nullptr);
    // 反向确认：closure 中「Operator」变量值正是符号表所在的枚举对象
    CHECK(f.closureVar(mod, "Operator") == (biu_ptr)operatorObj);

    // 运算符索引表映射一致（type_sys.md §5.2.1 / docs/grammar/exp.md §5.1）：
    // biu_op_index_table[i].enumPos 指向本枚举符号表的同一位置，短名一致
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        int pos = biu_op_index_table[i].enumPos;
        INFO("index #" << i << " → enumPos " << pos);
        REQUIRE(pos >= 0);
        REQUIRE((size_t)pos < (size_t)BIU_OP_POS_COUNT);
        CHECK(std::string(biu_op_index_table[i].name) == memberNames[pos]);
        CHECK(biu_op_index_of_symbol(syms->value[pos]) == i);
        CHECK(biu_op_index_of_name(memberNames[pos]) == i);
    }
    // 六个比较运算符（BIU_OP_POS_LT..BIU_OP_POS_NEQ）无索引槽位
    for (size_t i = (size_t)BIU_OP_POS_LT; i <= (size_t)BIU_OP_POS_NEQ; ++i)
    {
        INFO("comparison symbol " << memberNames[i]);
        CHECK(biu_op_index_of_symbol(syms->value[i]) == -1);
    }
    // Hash（BIU_OP_POS_HASH）有索引槽位 BIU_OP_IDX_HASH、arity 1——**仅重载用**，
    // 不参与优先级排序
    CHECK(biu_op_index_of_symbol(syms->value[BIU_OP_POS_HASH]) == BIU_OP_IDX_HASH);
    CHECK(biu_op_arity_of_index(BIU_OP_IDX_HASH) == 1);
    CHECK(std::string(biu_op_index_name(BIU_OP_IDX_HASH)) == "Hash");
    // Convert（BIU_OP_POS_CONVERT）有索引 BIU_OP_IDX_CONVERT、arity 1——同样仅重载用
    CHECK(biu_op_index_of_symbol(syms->value[BIU_OP_POS_CONVERT]) == BIU_OP_IDX_CONVERT);
    CHECK(biu_op_arity_of_index(BIU_OP_IDX_CONVERT) == 1);
    CHECK(std::string(biu_op_index_name(BIU_OP_IDX_CONVERT)) == "Convert");
}

// ---------------------------------------------------------------------------
// 导出下标契约（builtin_var_enum.h，docs/builtin.md §3）：
//   closure[BIU_CLOSURE_VAR_BASE + i] 恰好是第 i 个导出变量；
//   biu_builtin_var_at(下标) 与按名版 biu_builtin_var(名字) 给出同一对象；
//   生成代码的「builtin 默认可见」正是经下标直取（ops.h §7，docs/grammar/exp.md §9.8）。
// ---------------------------------------------------------------------------
TEST_CASE("Builtin.VarIndexContract", "[builtin]")
{
    BuiltinTestFixture f;
    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    REQUIRE(f.ctx.exception == nullptr);
    REQUIRE(f.ctx.builtins == (biu_ptr)mod);

    biu_tuple *vars = (biu_tuple *)biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(vars != nullptr);
    CHECK(vars->value[BIU_CLOSURE_PARENT_FIELD] == nullptr); // builtin 是链根（全局作用域）

    // 每个下标：槽位名 == 名字表 == 测试侧 oracle（kVarNames 按枚举顺序）
    REQUIRE(std::size(kVarNames) == (size_t)BIU_BUILTIN_COUNT);
    for (int i = 0; i < (int)BIU_BUILTIN_COUNT; ++i)
    {
        INFO("index: " << i);
        const char *expected = biu_builtin_var_name((biu_builtin_var_index)i);
        REQUIRE(expected != nullptr);
        CHECK(std::string(expected) == kVarNames[(size_t)i]); // 名字表与顺序表一致

        biu_tuple *vd = (biu_tuple *)vars->value[BIU_CLOSURE_VAR_BASE + i];
        REQUIRE(vd != nullptr);
        REQUIRE(vd->head.type == GC_TYPE_TUPLE);
        REQUIRE(vd->size == BIU_VAR_SIZE); // 恒 3 槽：名 / 类型约束 / 值（layout.md §4）
        CHECK(bytesEqCStr(vd->value[BIU_VAR_NAME_FIELD], expected)); // 该槽确实叫这个名字
        // 类型约束槽 = builtin.Any 对象（由 builtin 构造器显式填入；**不是** NULL——
        // NULL 在类型槽里恒为 builtin.None，见 layout.h / docs/builtin.md §3）
        CHECK(vd->value[BIU_VAR_TYPE_FIELD] == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ANY));

        // 下标直取 == 按名解析（同一对象；None 为 NULL）
        CHECK(biu_builtin_var_at(&f.ctx, (biu_builtin_var_index)i) == biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]));
        CHECK(biu_builtin_var_at(&f.ctx, (biu_builtin_var_index)i) == biu_builtin_var(&f.ctx, expected));
    }

    // 越界 → NULL（纯查询，不置错）
    CHECK(biu_builtin_var_at(&f.ctx, (biu_builtin_var_index)BIU_BUILTIN_COUNT) == nullptr);
    CHECK(biu_builtin_var_at(&f.ctx, (biu_builtin_var_index)(-1)) == nullptr);
    CHECK(biu_builtin_var(&f.ctx, "NoSuchVar") == nullptr);
    CHECK(biu_builtin_var(&f.ctx, nullptr) == nullptr);

    // 未注册 builtin → 两条路径都 NULL（容忍态，不崩）
    f.ctx.builtins = nullptr;
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_INT) == nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Int") == nullptr);
}

TEST_CASE("Builtin.OpDecorator", "[builtin]")
{
    // `op` 是 builtin 导出的**真实函数对象**（docs/grammar/class.md §6.3）——
    // 与 `classmethod`（符号量、不可调用）不同，`@op(...)` 必须是合法的函数调用形式。
    BuiltinTestFixture f;
    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    REQUIRE(f.ctx.exception == nullptr);

    biu_object *opFn = (biu_object *)f.closureVar(mod, "op");
    REQUIRE(opFn != nullptr);
    CHECK(opFn->head.type == GC_TYPE_OBJECT);
    CHECK(opFn->extendType == 0); // 函数对象不是类型对象（layout.md §5.1）
    CHECK(opFn->size == BIU_FUNC_OBJ_SIZE);
    CHECK(biu_slot_ptr(opFn->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    CHECK(biu_slot_ptr(opFn->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);

    // type → 6 槽函数描述对象（不是 builtin.Symbol 之类）
    biu_object *desc = (biu_object *)opFn->type;
    REQUIRE(desc != nullptr);
    CHECK(desc->head.type == GC_TYPE_OBJECT);
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK(desc->size == 6);
    CHECK(bytesEqCStr(biu_slot_ptr(desc->body[BIU_FUNC_NAME_FIELD]), "builtin.op"));
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) != nullptr);

    // 参数表 1 项 `operator: builtin.Operator`（无默认值）；返回约束 Any
    biu_ptr argPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    REQUIRE(argPtr != nullptr);
    CHECK(((biu_object *)argPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *argDesc = (biu_tuple *)argPtr;
    REQUIRE(argDesc->size == BIU_PARAM_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(argDesc->value[BIU_PARAM_NAME_OFF]), "operator"));
    CHECK(biu_slot_ptr(argDesc->value[BIU_PARAM_TYPE_OFF]) == f.closureVar(mod, "Operator"));
    CHECK(biu_slot_ptr(argDesc->value[BIU_PARAM_DEFAULT_OFF]) == nullptr);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == f.closureVar(mod, "Any"));
}

TEST_CASE("Builtin.ConvertFunction", "[builtin]")
{
    // `convert` 是 builtin 导出的真实函数对象（docs/grammar/exp.md §5.3）：
    // convert(obj, type) -> Any；默认可见（无需 import builtin）。
    BuiltinTestFixture f;
    biu_object *mod = f.makeModuleShell();
    BIU_MODULE_INIT_FN(builtin)(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    REQUIRE(f.ctx.exception == nullptr);

    biu_object *convertFn = (biu_object *)f.closureVar(mod, "convert");
    REQUIRE(convertFn != nullptr);
    CHECK(convertFn->head.type == GC_TYPE_OBJECT);
    CHECK(convertFn->extendType == 0); // 函数对象（不是类型对象）
    CHECK(convertFn->size == BIU_FUNC_OBJ_SIZE);
    CHECK(biu_slot_ptr(convertFn->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    CHECK(biu_slot_ptr(convertFn->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
    CHECK(biu_builtin_var(&f.ctx, "convert") == (biu_ptr)convertFn); // 默认可见

    biu_object *desc = (biu_object *)convertFn->type;
    REQUIRE(desc != nullptr);
    CHECK(desc->head.type == GC_TYPE_OBJECT);
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK(desc->size == 6);
    CHECK(bytesEqCStr(biu_slot_ptr(desc->body[BIU_FUNC_NAME_FIELD]), "builtin.convert"));
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) != nullptr);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == f.closureVar(mod, "Any"));

    biu_ptr argPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    REQUIRE(argPtr != nullptr);
    REQUIRE(((biu_object *)argPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *argDesc = (biu_tuple *)argPtr;
    REQUIRE(argDesc->size == 2 * BIU_PARAM_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(argDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]), "obj"));
    CHECK(bytesEqCStr(biu_slot_ptr(argDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]), "type"));
    for (size_t i = 0; i < 2; ++i)
    {
        CHECK(biu_slot_ptr(argDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]) ==
              f.closureVar(mod, "Any"));
        CHECK(biu_slot_ptr(argDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) == nullptr);
    }
}
