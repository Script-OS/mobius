// builtin 内置模块（docs/builtin.md）：mobius 语言的内置模块实现。
//
// 定位：builtin 是所有其他模块都会引入的内置模块（语言层隐式引入）；
// 其实际实现是运行时（runtime）的一部分——不是由 .biu 源码编译而来，
// 而是本文件的 C 实现（动态库目标 biu_rt）。
//
// 作为标准模块，按 docs/runtime/layout.md §6.2 的约定提供两个标准 BIU_FN
// 入口（符号经 layout.h 宏 + asm 标签绑定，见 layout.h §6）：
//   biu_module$init$builtin  —— 初始化入口：构造 builtin module 对象
//                                （body[0] = biu_bytes 完整 module 名「builtin」、
//                                 body[1] = closure 变量环境（27 个模块变量，
//                                 builtin 内容对象见 docs/builtin.md §3）、
//                                 type = builtin.Module 类型对象）
//   biu_module$macro$builtin —— 宏入口：无操作（builtin 由 runtime 实现，
//                                无编译期宏机制需要；返回 callee 即可）
//
// 一般对象布局（builtin 中对象的基础，docs/builtin.md §2）：
//   gc 类型是 biu_object；type 指向对象的具体类型；extendType 是 0；
//   body 按顺序存储成员（与类成员索引表对应，见 type_sys.md §5.3）。
// module 对象是该布局的扩展形态（extendType != 0，见 layout.md §6.1）；
// builtin 中的元类型对象自身也是 class 对象（extendType != 0）——extendType
// 用于种类识别（type_sys.h），与 GC 标记无关（GC 对全部 biu_object 统一遍历
// type + body[0..size)，见 gc.md §3.4）。

#include "call.h" // runtime_ctx / BIU_FN（含 type_sys.h / layout.h / gc.h 依赖）
#include "bigint.h" // builtin.Int（载荷定义 / 构造 / biu_new 零值预填充，docs/runtime/bigint.md）
#include "str.h" // builtin.Str（class / 方法 / 只读迭代器，docs/runtime/string.md）
#include "flt.h" // builtin.Float（class / 算术 / 比较 / 转换，docs/runtime/float.md）
#include "list.h" // builtin.List（泛型容器 / 方法 / Index ref / 迭代器，docs/runtime/list.md）
#include "dict.h" // builtin.Dict
#include "exception.h" // builtin.Exception
#include "set.h" // builtin.Set
#include "ops.h"    // biu_op_marker（运算符实现装饰器 op 的运行期躯干，ops.h §6）
#include "layout.h"
#include "runtime.h"
#include <string.h>

// 前置声明携带 asm 标签绑定导出符号（GNU 扩展）；定义不可携带 asm
// （GCC 禁止 asm 规格出现在函数定义上），符号绑定经前置声明完成
// （layout.md §6.3；本文件为 C 翻译单元，无 C++ 名称修饰）。

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。

static void biu_builtin_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}
biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));
biu_ptr BIU_MODULE_MACRO_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_MACRO_SYMBOL(builtin));

// ---------------------------------------------------------------------------
// 构造辅助（全部 pin=false：新对象仅经 pin 的 module 对象 body 槽可达，
// GC 自动标记存活，见 gc.md §3.4 / docs/builtin.md §2）
// ---------------------------------------------------------------------------

// biu_bytes 字符串（对象 body 槽 / tuple 槽中的 biu_bytes 内容）
static biu_bytes *mkBytes(GCState *state, const char *text)
{
    size_t len = strlen(text);
    biu_bytes *b = createGCBytes(state, false, len);
    memcpy(b->value, text, len);
    return b;
}

// 成员索引表（type_sys.md §5.3）：biu_tuple，value 长度 2 的倍数；
// value[n*2] = biu_bytes 成员名、value[n*2+1] = 成员类型约束（NULL = 无约束，
// 与 type_sys_test 惯例一致；tuple 槽 NULL 由 GC 跳过，见 gc.md §3.4）。
static biu_tuple *mkMemberIndex(GCState *state, const char *const *names, size_t n)
{
    biu_tuple *mi = createGCTuple(state, false, n * BIU_MEMBER_INDEX_STRIDE);
    for (size_t i = 0; i < n; ++i)
    {
        mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
            (biu_ptr)mkBytes(state, names[i]);
        mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = NULL;
    }
    return mi;
}

// class 对象（type_sys.md §5.2）：body 容量 = BIU_CLASS_MEMBERS_BASE（builtin
// 元类型无代码定义成员，body[8+] 为 0）；type 由调用方赋值（builtin.Class 自指、
// 其余 → builtin.Class）；members == NULL → 成员索引表不填（成员名未定义）。
static biu_object *mkClass(GCState *state, const char *name,
                           const char *const *members, size_t nMembers)
{
    biu_object *cls = createGCObject(state, false, NULL, NULL, BIU_CLASS_MEMBERS_BASE);
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(state, name), FIELD_TAG_COMMON);
    if (members != NULL)
        object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                         (biu_ptr)mkMemberIndex(state, members, nMembers), FIELD_TAG_COMMON);
    return cls;
}

// 符号量对象（type_sys.md §11）：body[0] = biu_bytes 完整类型名、body[1] = 所属枚举
// （可 NULL = 独立符号量）；type（→ builtin.Symbol）由调用方赋值。
static biu_object *mkSymbol(GCState *state, const char *name, biu_ptr enumObj)
{
    biu_object *sym = createGCObject(state, false, NULL, NULL, 2);
    sym->extendType = BIU_SYMBOL_EXTEND_TYPE;
    object_set_field(sym, BIU_SYMBOL_NAME_FIELD, (biu_ptr)mkBytes(state, name), FIELD_TAG_COMMON);
    object_set_field(sym, BIU_SYMBOL_ENUM_FIELD, enumObj, FIELD_TAG_COMMON);
    return sym;
}

// 接口对象（type_sys.md §12）：body[0] = biu_bytes 完整类型名、
// body[1] = 接口描述表（biu_tuple，2 倍数：value[n*2] = 成员名、
// value[n*2+1] = biu_field(tag = 可读写性, ptr = 类型约束)）、
// body[2] = 方法参数签名表（按成员索引对齐；属性槽 NULL，方法槽为参数表）；type
// （→ builtin.Interface）由调用方给出。
//
// 接口成员表 = 「名字 + 类型约束」的 **duck-typing** 表；方法成员的约束槽写的是
// **返回值类型**，参数签名由 body[2] 补充（docs/grammar/iter.md §1）。
static biu_object *mkInterface(GCState *state, biu_ptr interfaceType, const char *name,
                               biu_tuple *desc, biu_tuple *sigs)
{
    biu_object *itf = createGCObject(state, false, interfaceType, NULL, 3);
    itf->extendType = BIU_INTERFACE_EXTEND_TYPE;
    object_set_field(itf, BIU_INTERFACE_NAME_FIELD, (biu_ptr)mkBytes(state, name), FIELD_TAG_COMMON);
    object_set_field(itf, BIU_INTERFACE_DESC_FIELD, (biu_ptr)desc, FIELD_TAG_COMMON);
    object_set_field(itf, BIU_INTERFACE_METHOD_SIGS_FIELD, (biu_ptr)sigs, FIELD_TAG_COMMON);
    return itf;
}

// 接口描述表：n 个「成员名 + 类型约束」（约束槽带 FIELD_TAG_CONST = 只读成员）。
// 约束可为 NULL（= builtin.None，严格约束）——biu_field_create 对 NULL 只留 tag，
// 经 biu_slot_ptr 读回仍是 NULL（与 type_sys_test 的夹具同款）。
static biu_tuple *mkIfaceDesc(GCState *state, size_t n, const char *const *names,
                              const biu_ptr *constraints)
{
    biu_tuple *desc = createGCTuple(state, false, n * 2);
    for (size_t i = 0; i < n; ++i)
    {
        desc->value[i * 2] = (biu_ptr)mkBytes(state, names[i]);
        desc->value[i * 2 + 1] = (biu_ptr)biu_field_create((uintptr_t)constraints[i], FIELD_TAG_CONST);
    }
    return desc;
}

// 内建迭代协议接口的成员全是无参数方法：签名表每项是空参数表。
static biu_tuple *mkIfaceNoArgMethodSigs(GCState *state, size_t n)
{
    biu_tuple *sigs = createGCTuple(state, false, n);
    for (size_t i = 0; i < n; ++i)
        sigs->value[i] = (biu_ptr)createGCTuple(state, false, 0);
    return sigs;
}

// var_desc（layout.md §4）：恒 3 槽——变量名 / 类型约束 / 值。
//   名字 = biu_bytes（仅诊断 / 内省，绝不参与运行期查找）
//   类型约束 = builtin.Any。builtin 的导出变量没有源码级约束声明 → 由本构造器显式填
//              Any 对象；**这不是把类型槽的 NULL 重解释成 Any**（NULL 恒为 builtin.None，
//              见 layout.h）。anyObj 在本函数调用点之前已构造完成。
//   值 = 变量值（None 无实体对象 → NULL = builtin.None）
static biu_tuple *mkVarDesc(GCState *state, const char *name, biu_ptr type, biu_ptr value)
{
    biu_tuple *vd = biu_var_create(state, false);
    vd->value[BIU_VAR_NAME_FIELD] = (biu_ptr)mkBytes(state, name);
    vd->value[BIU_VAR_TYPE_FIELD] = type;
    vd->value[BIU_VAR_VALUE_FIELD] = value;
    return vd;
}

// 运算符实现装饰器 `op(operator: Operator)`（docs/grammar/class.md §6.3）：builtin 导出的
// **真实函数对象**（constraint 2：不是符号量）。形状:
//   描述对象（type_sys.md §2）6 槽：name = builtin.op、spec_desc = NULL、
//     body[3] = biu_native → biu_op_marker、body[4] = Any、body[5] = 参数表 1 项
//     `operator: builtin.Operator`（无默认值）；
//   函数对象（layout.md §5.1）BIU_FUNC_OBJ_SIZE 槽，self / Self 上下文两槽留空。
// 编译器在装饰器位置静态识别并摘除它（槽位由实参在编译期定位）；直接调用时由
// biu_op_marker 校验实参是可重载运算符枚举成员并原样返回（ops.h §6）。
static biu_object *mkOpDecorator(GCState *state, biu_ptr funcMetatype, biu_ptr operatorType,
                                 biu_ptr anyType)
{
    biu_object *desc = createGCObject(state, /*pin=*/true, funcMetatype, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin.op"),
                     FIELD_TAG_COMMON);
    biu_tuple *argDesc = createGCTuple(state, /*pin=*/true, BIU_PARAM_STRIDE);
    biu_native *native = createGCNative(state, /*pin=*/true, (uintptr_t)biu_op_marker);
    if (argDesc == NULL || native == NULL)
    {
        if (argDesc != NULL)
            unpinGCItem(argDesc);
        if (native != NULL)
            unpinGCItem(native);
        unpinGCItem(desc);
        return NULL;
    }
    argDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(state, "operator");
    argDesc->value[BIU_PARAM_TYPE_OFF] = operatorType;
    argDesc->value[BIU_PARAM_DEFAULT_OFF] = NULL;
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)native, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, anyType, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)argDesc, FIELD_TAG_COMMON);
    biu_object *fn = createGCObject(state, /*pin=*/false, (biu_ptr)desc, NULL,
                                    BIU_FUNC_OBJ_SIZE);
    unpinGCItem(argDesc);
    unpinGCItem(native); // 已经由 desc->body[3] 保活
    unpinGCItem(desc);   // 已经由 fn->type 保活
    return fn;
}

// builtin.convert(obj, type) 的原生躯干（docs/grammar/exp.md §5.3）：
// 校验 2 槽实参元组，type 必须是具体类型对象（非 None / 非实例 / 非 type_var），
// 然后委托 biu_call_convert 按目标类型分派。错误由本函数或下游置 ctx->exception。
static biu_ptr biu_builtin_convert(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL)
        return NULL;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 2)
    {
        biu_builtin_error(ctx); // 参数个数 / 形状非法
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr obj = biu_slot_ptr(a->value[0]);
    biu_ptr target = biu_slot_ptr(a->value[1]);
    if (target == NULL || ((biu_object *)target)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)target)->extendType == 0 ||
        ((biu_object *)target)->extendType == BIU_TYPE_VAR_EXTEND_TYPE)
    {
        biu_builtin_error(ctx); // 目标必须是具体类型对象
        return NULL;
    }
    return biu_call_convert(ctx, obj, target);
}

// builtin.convert 的函数描述 / 函数对象（args = (obj: Any, type: Any) → Any）。
// 描述对象 6 槽（name / ptr / ret / arg_desc）；函数对象 BIU_FUNC_OBJ_SIZE 槽，
// self / Self 上下文留空（不是方法）。
static biu_object *mkConvertFunction(GCState *state, biu_ptr funcMetatype, biu_ptr anyType)
{
    biu_object *desc = createGCObject(state, true, funcMetatype, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin.convert"),
                     FIELD_TAG_COMMON);
    biu_tuple *argDesc = createGCTuple(state, true, 2 * BIU_PARAM_STRIDE);
    if (argDesc == NULL)
    {
        unpinGCItem(desc);
        return NULL;
    }
    argDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(state, "obj");
    argDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyType;
    argDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = NULL;
    argDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(state, "type");
    argDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyType;
    argDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = NULL;
    biu_native *native = createGCNative(state, true, (uintptr_t)biu_builtin_convert);
    if (native == NULL)
    {
        unpinGCItem(argDesc);
        unpinGCItem(desc);
        return NULL;
    }
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)native, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, anyType, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)argDesc, FIELD_TAG_COMMON);
    biu_object *fn = createGCObject(state, false, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    unpinGCItem(argDesc); // 经 desc 保活
    unpinGCItem(native);  // 经 desc 保活
    unpinGCItem(desc);    // 经 fn->type 保活
    return fn;
}

// 初始化入口（layout.md §6.2）：
//   callee = 不完全的 module 对象（extendType = BIU_MODULE_EXTEND_TYPE、body 2 槽，
//     body[1] 与 type 尚未填充）；args = 空的 biu_tuple；返回构造好的 module 对象
//     （即 callee 本身）。
// 构造内容（docs/builtin.md §3/§5）：
//   - builtin 内容对象：Class（自指：type → 自身）/ Any / Func / TypeSpec /
//     TypeVar / Enum / Symbol / Interface / TypeExp / Module 为 class 对象
//     （type → Class，成员索引表按 builtin.md §3——Class 8 名 / Func 6 名 /
//     Enum 2 名 / Symbol 2 名 / Interface 3 名，其余成员名未定义 → 不填）；
//     Bool 为枚举（type → Enum），符号 False / True（type → Symbol，属于 Bool，
//     完整类型名 builtin.Bool.False / builtin.Bool.True，type_sys.md §15）；
//     Operator 为枚举（type → Enum），符号表 23 项（docs/grammar/exp.md §builtin.Operator：
//     14 个直接可重载运算符 + 六个比较运算符 + Compare + Hash + Convert（后两者仅重载、
//     无 commonExp 语法；Convert 按目标类型分派）；成员符号仅经枚举符号表访问，
//     不进 closure 变量——与 Bool 的 False/True（可作字面量引用）不同，Operator 成员
//     是运算符名）；Int 为普通 class（唯一成员 $impl，承载大整数，
//     docs/runtime/bigint.md；class body[5] 装成员预填充函数，使 biu_new 的实例
//     $impl 恒为零值）；None 无实体对象（C NULL，closure 中变量值为 NULL）。
//   - body[0] = biu_bytes「builtin」；body[1] = closure（22 个 var_desc 模块变量，
//     按 builtin.md §3 表序：None, Any, Class, Func, TypeSpec, TypeVar, Enum,
//     Symbol, Interface, TypeExp, Module, Bool, False, True, Operator, Int,
//     Iterable, Iterator, classmethod, op, convert, Str）；
//     type = builtin.Module（layout.md §6.1 旧约定「构造 builtin module 时 type
//     可能尚未填充」随 builtin.Module 实体构造完成而解除）。
//   - ctx->builtins = (biu_ptr)mod（builtin 锚点迁移，docs/builtin.md §4：runtime_ctx 中
//     builtins 字段默认 NULL，由本入口填充为 builtin module 对象）。
biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args; // 标准约定：init 入口 args 恒为空的 biu_tuple，无实参可读

    biu_object *mod = (biu_object *)callee;
    GCState *state = ctx->state;

    // body[0] = biu_bytes，存储完整 module 名「builtin」（layout.md §6.1）
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin"), FIELD_TAG_COMMON);

    // --- 构造 builtin 内容对象（docs/builtin.md §3）---
    // 成员索引表名称（与 builtin.md §3 一致；约束槽全部 NULL）
    static const char *const classMembers[] = {
        "__name", "__closure", "__spec_desc", "__member_index",
        "__mixins", "__ast", "__op_table", "__class_member_index",
    };
    static const char *const funcMembers[] = {
        "__name", "__closure", "__spec_desc", "__ptr", "__ret", "__arg_desc",
    };
    static const char *const enumMembers[] = { "__name", "__symbols" };
    static const char *const symbolMembers[] = { "__name", "__enum" };
    static const char *const ifaceMembers[] = { "__name", "__desc", "__sigs" };
    // builtin.Int：唯一成员 $impl（biu_bytes 承载大整数实现数值，docs/runtime/bigint.md）
    static const char *const intMembers[] = { "$impl" };

    // builtin.Class：自指 class（type → 自身）；核心槽 8 名（body[0..7]，含 __op_table）
    biu_object *classObj = mkClass(state, "builtin.Class", classMembers, 8);
    classObj->type = (biu_ptr)classObj;

    // 其余 metatype class 对象（type → builtin.Class）：Any（顶类型，成员名未定义
    // → 成员索引不填）；Func / TypeSpec / TypeVar / Enum / Symbol / Interface /
    // TypeExp / Module（TypeSpec / TypeVar / TypeExp / Module 成员名未定义 → 不填）
    biu_object *anyObj = mkClass(state, "builtin.Any", NULL, 0);
    biu_object *funcType = mkClass(state, "builtin.Func", funcMembers, 6);
    biu_object *typeSpecType = mkClass(state, "builtin.TypeSpec", NULL, 0);
    biu_object *typeVarType = mkClass(state, "builtin.TypeVar", NULL, 0);
    biu_object *enumType = mkClass(state, "builtin.Enum", enumMembers, 2);
    biu_object *symbolType = mkClass(state, "builtin.Symbol", symbolMembers, 2);
    biu_object *interfaceType = mkClass(state, "builtin.Interface", ifaceMembers, 3);
    biu_object *typeExpType = mkClass(state, "builtin.TypeExp", NULL, 0);
    biu_object *moduleType = mkClass(state, "builtin.Module", NULL, 0);
    // builtin.Int：普通 class（唯一成员 $impl）；成员索引表恰 1 项，__op_table 留空
    //（运算符与算术均属下一轮，docs/runtime/bigint.md）
    biu_object *intType = mkClass(state, "builtin.Int", intMembers, 1);
    anyObj->type = (biu_ptr)classObj;
    funcType->type = (biu_ptr)classObj;
    typeSpecType->type = (biu_ptr)classObj;
    typeVarType->type = (biu_ptr)classObj;
    enumType->type = (biu_ptr)classObj;
    symbolType->type = (biu_ptr)classObj;
    interfaceType->type = (biu_ptr)classObj;
    typeExpType->type = (biu_ptr)classObj;
    moduleType->type = (biu_ptr)classObj;
    intType->type = (biu_ptr)classObj;

    // builtin.Int 的成员预填充函数（class body[5]）：biu_new(builtin.Int) 时把实例
    // 的 $impl 写成零值载荷，即 Int() = 0（docs/runtime/bigint.md §biu_new 预填充）
    biu_int_install_prefill(state, intType, funcType);

    // builtin.Bool：枚举（type → builtin.Enum，extendType = BIU_ENUM_EXTEND_TYPE）；
    // 符号 False / True（type → builtin.Symbol，body[1] = Bool）；符号表按序 [False, True]
    biu_object *boolObj = createGCObject(state, false, (biu_ptr)enumType, NULL, 2);
    boolObj->extendType = BIU_ENUM_EXTEND_TYPE;
    object_set_field(boolObj, BIU_ENUM_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin.Bool"), FIELD_TAG_COMMON);
    biu_object *falseSym = mkSymbol(state, "builtin.Bool.False", (biu_ptr)boolObj);
    biu_object *trueSym = mkSymbol(state, "builtin.Bool.True", (biu_ptr)boolObj);
    falseSym->type = (biu_ptr)symbolType;
    trueSym->type = (biu_ptr)symbolType;
    biu_tuple *boolSyms = createGCTuple(state, false, 2);
    boolSyms->value[0] = (biu_ptr)falseSym;
    boolSyms->value[1] = (biu_ptr)trueSym;
    object_set_field(boolObj, BIU_ENUM_SYMBOLS_FIELD, (biu_ptr)boolSyms, FIELD_TAG_COMMON);

    // builtin.Operator：可重载运算符枚举（docs/grammar/exp.md §builtin.Operator、
    // docs/builtin.md §3）。符号表 23 项 = 14 个直接可重载运算符（Index/Neg/LogicNot/
    // BitNot/Mul/Div/Mod/Add/Sub/ShiftLeft/ShiftRight/BitAnd/BitXor/BitOr）+ 六个比较
    // 运算符（LT/LE/GT/GE/EQ/NEQ，语言内统一经 Compare 协议重载）+ Compare（比较协议
    // 符号：重载函数参数数不含 self = 1，返回值必须是 builtin.Int——负/零/正 = 左<右/
    // 相等/左>右）+ Hash（**仅用于运算符重载**：commonExp 中没有对应语法、不参与运算
    // 优先级排序，只能经 biu_call_op 以重载方式分派）+ Convert（同样仅重载用；按目标
    // 类型分派，经 biu_call_convert / builtin.convert 求值，见 type_sys.md §5.2.3）。
    // 成员符号 type → builtin.Symbol、
    // body[1] = Operator；完整类型名 builtin.Operator.<名>。其中 17 项（14 个直接可重载
    // 运算符 + Compare + Hash + Convert）映射到连续 0..BIU_OP_COUNT-1 的索引（type_sys.c 的
    // biu_op_index_table），用于 class 的 __op_table 槽定位（type_sys.md §5.2.1）；
    // 六个比较符号不占索引。可重载运算符最终转换为一次类方法调用（操作数作位置实参，
    // 见 type_sys.md §5.2.2）。
    //
    // 表序 = op_enum.h 的 biu_op_pos（每行右侧注释即对应枚举名）；数组长度与循环上界
    // 都取 BIU_OP_POS_COUNT，不再出现裸数字——顺序表改动由 op_enum.h 的 static_assert
    // 与 [Builtin.OperatorEnum] / [TypeSys.OperatorIndexTable] 两处逐项对照共同守住。
    static const char *const operatorSymbols[BIU_OP_POS_COUNT] = {
        [BIU_OP_POS_INDEX] = "builtin.Operator.Index",
        [BIU_OP_POS_NEG] = "builtin.Operator.Neg",
        [BIU_OP_POS_LOGIC_NOT] = "builtin.Operator.LogicNot",
        [BIU_OP_POS_BIT_NOT] = "builtin.Operator.BitNot",
        [BIU_OP_POS_MUL] = "builtin.Operator.Mul",
        [BIU_OP_POS_DIV] = "builtin.Operator.Div",
        [BIU_OP_POS_MOD] = "builtin.Operator.Mod",
        [BIU_OP_POS_ADD] = "builtin.Operator.Add",
        [BIU_OP_POS_SUB] = "builtin.Operator.Sub",
        [BIU_OP_POS_SHIFT_LEFT] = "builtin.Operator.ShiftLeft",
        [BIU_OP_POS_SHIFT_RIGHT] = "builtin.Operator.ShiftRight",
        [BIU_OP_POS_BIT_AND] = "builtin.Operator.BitAnd",
        [BIU_OP_POS_BIT_XOR] = "builtin.Operator.BitXor",
        [BIU_OP_POS_BIT_OR] = "builtin.Operator.BitOr",
        [BIU_OP_POS_LT] = "builtin.Operator.LT",
        [BIU_OP_POS_LE] = "builtin.Operator.LE",
        [BIU_OP_POS_GT] = "builtin.Operator.GT",
        [BIU_OP_POS_GE] = "builtin.Operator.GE",
        [BIU_OP_POS_EQ] = "builtin.Operator.EQ",
        [BIU_OP_POS_NEQ] = "builtin.Operator.NEQ",
        [BIU_OP_POS_COMPARE] = "builtin.Operator.Compare",
        [BIU_OP_POS_HASH] = "builtin.Operator.Hash", // 仅重载用（无 commonExp 语法），索引 15
        [BIU_OP_POS_CONVERT] = "builtin.Operator.Convert", // 仅重载用，按目标类型分派，索引 16
    };
    biu_object *operatorObj = createGCObject(state, false, (biu_ptr)enumType, NULL, 2);
    operatorObj->extendType = BIU_ENUM_EXTEND_TYPE;
    object_set_field(operatorObj, BIU_ENUM_NAME_FIELD,
                     (biu_ptr)mkBytes(state, "builtin.Operator"), FIELD_TAG_COMMON);
    biu_tuple *operatorSyms = createGCTuple(state, false, BIU_OP_POS_COUNT);
    for (size_t i = 0; i < BIU_OP_POS_COUNT; ++i)
    {
        biu_object *opSym = mkSymbol(state, operatorSymbols[i], (biu_ptr)operatorObj);
        opSym->type = (biu_ptr)symbolType;
        operatorSyms->value[i] = (biu_ptr)opSym;
    }
    object_set_field(operatorObj, BIU_ENUM_SYMBOLS_FIELD, (biu_ptr)operatorSyms, FIELD_TAG_COMMON);
    // 符号表锚点缓存（call.h runtime_ctx.operatorSymbols）：ops 的 biu_op_symbol_at 按
    // 编译期常量索引直取符号量，不再做名字遍历（ops.h §8 的位置表）
    ctx->operatorSymbols = (biu_ptr)operatorSyms;

    // --- 迭代协议接口（docs/grammar/iter.md §1）---
    // builtin.Iterator：next → Any（取下一个元素）、done → Bool（是否已结束）。
    // builtin.Iterable：iter → builtin.Iterator（取实际迭代器）。
    // 顺序：先 Iterator（Iterable 的描述表引用它）。方法成员的「约束」槽按上文
    // mkInterface 的说明写**返回值类型**。
    static const char *const iteratorMembers[] = {"next", "done"};
    const biu_ptr iteratorConstraints[2] = {(biu_ptr)anyObj, (biu_ptr)boolObj};
    biu_object *iteratorObj = mkInterface(state, (biu_ptr)interfaceType, "builtin.Iterator",
                                          mkIfaceDesc(state, 2, iteratorMembers, iteratorConstraints),
                                          mkIfaceNoArgMethodSigs(state, 2));
    static const char *const iterableMembers[] = {"iter"};
    const biu_ptr iterableConstraints[1] = {(biu_ptr)iteratorObj};
    biu_object *iterableObj = mkInterface(state, (biu_ptr)interfaceType, "builtin.Iterable",
                                          mkIfaceDesc(state, 1, iterableMembers, iterableConstraints),
                                          mkIfaceNoArgMethodSigs(state, 1));

    // builtin.Str：UTF-8 字符串 class（doc/runtime/string.md）。在 Iterable / Iterator
    // 接口对象构造之后创建：Str 的 class 成员索引需要 builtin.Iterator 作为 iter 的
    // 返回约束；Int class 已在前面构造，供 char/order 的参数 / 返回约束使用。
    biu_object *strType = biu_str_create_class(state, classObj, funcType, intType, anyObj,
                                               boolObj, iteratorObj, typeVarType);
    // builtin.Float：binary64 class（docs/runtime/float.md）。Int class 已构造，供 Convert 目标使用。
    biu_object *floatType = biu_float_create_class(state, classObj, funcType, intType,
                                                   anyObj, typeVarType);
    // builtin.List：泛型可变顺序容器（docs/runtime/list.md）。
    biu_object *listType = biu_list_create_class(state, classObj, funcType, intType, anyObj,
                                                 boolObj, iteratorObj, typeVarType);
    // builtin.Dict：泛型键值容器（docs/runtime/dict.md）。
    biu_object *dictType = biu_dict_create_class(state, classObj, funcType, intType, anyObj,
                                                 boolObj, iteratorObj, typeVarType);
    // builtin.Exception：内部异常基类（message / trace；docs/runtime/exception.md）。
    biu_object *exceptionType = biu_exception_create_class(state, classObj, funcType, strType, anyObj);
    // builtin.Set：泛型唯一元素容器（docs/runtime/set.md），尾部追加导出。
    biu_object *setType = biu_set_create_class(state, classObj, funcType, intType, anyObj,
                                               boolObj, iteratorObj, typeVarType);

    // --- closure 变量环境（layout.md §3/§4）：[0] = 父 closure + 27 个 var_desc ---
    // （None 无实体对象 → 变量值为 NULL = 语言层 builtin.None，builtin.md §3）
    // closure 布局（layout.h）：[0] = 父 closure（builtin 是模块作用域之外的全局
    // 作用域 → 链根，父 = NULL）、[BIU_CLOSURE_VAR_BASE + i] = 第 i 个导出变量。
    // 名字与顺序的唯一来源是 builtin_var_enum.h（biu_builtin_var_index / _name）。
    biu_tuple *vars = biu_closure_create_with_parent(state, false, BIU_BUILTIN_COUNT, NULL);
    if (vars == NULL)
        return callee; // OOM：保持 callee 原样（与既有失败路径一致，调用方可观察到锚点缺失）
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_NONE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_NONE), (biu_ptr)anyObj, NULL);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_ANY] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_ANY), (biu_ptr)anyObj, (biu_ptr)anyObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_CLASS] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_CLASS), (biu_ptr)anyObj, (biu_ptr)classObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_FUNC] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_FUNC), (biu_ptr)anyObj, (biu_ptr)funcType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_TYPE_SPEC] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_TYPE_SPEC), (biu_ptr)anyObj, (biu_ptr)typeSpecType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_TYPE_VAR] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_TYPE_VAR), (biu_ptr)anyObj, (biu_ptr)typeVarType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_ENUM] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_ENUM), (biu_ptr)anyObj, (biu_ptr)enumType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_SYMBOL] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_SYMBOL), (biu_ptr)anyObj, (biu_ptr)symbolType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_INTERFACE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_INTERFACE), (biu_ptr)anyObj, (biu_ptr)interfaceType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_TYPE_EXP] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_TYPE_EXP), (biu_ptr)anyObj, (biu_ptr)typeExpType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_MODULE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_MODULE), (biu_ptr)anyObj, (biu_ptr)moduleType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_BOOL] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_BOOL), (biu_ptr)anyObj, (biu_ptr)boolObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_FALSE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_FALSE), (biu_ptr)anyObj, (biu_ptr)falseSym);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_TRUE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_TRUE), (biu_ptr)anyObj, (biu_ptr)trueSym);
    // Operator：枚举对象本身进 closure（成员符号不进，见上 operatorObj 注释与 builtin.md §3）
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_OPERATOR] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_OPERATOR), (biu_ptr)anyObj, (biu_ptr)operatorObj);
    // Int：大整数 class 对象（docs/runtime/bigint.md）
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_INT] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_INT), (biu_ptr)anyObj, (biu_ptr)intType);
    // 迭代协议接口对象（docs/grammar/iter.md §1）：Iterable / Iterator
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_ITERABLE] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_ITERABLE), (biu_ptr)anyObj,
                           (biu_ptr)iterableObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_ITERATOR] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_ITERATOR), (biu_ptr)anyObj,
                           (biu_ptr)iteratorObj);
    // 类方法标记（docs/grammar/class.md §6）：builtin 导出的**符号量对象**，不可调用。
    // 它只是一个标记值 —— 编译器识别 `@classmethod` 这个裸标识符后把它从运行期装饰链里
    // 摘掉，并据此在编译期判定成员落点（类成员 / 实例成员）。
    // 形状与 builtin.False / True 同款：独立符号量（无所属枚举）、type → builtin.Symbol。
    biu_object *classmethodMarker = mkSymbol(state, "builtin.classmethod", NULL);
    classmethodMarker->type = (biu_ptr)symbolType;
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_CLASSMETHOD] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_CLASSMETHOD), (biu_ptr)anyObj,
                           (biu_ptr)classmethodMarker);
    // 运算符实现装饰器（docs/grammar/class.md §6.3）：**真实函数对象**（不是符号量）——
    // 与 classmethod 不同，它必须可按「函数调用」的形式出现在装饰器位置。
    biu_object *opDecorator = mkOpDecorator(state, (biu_ptr)funcType, (biu_ptr)operatorObj,
                                            (biu_ptr)anyObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_OP] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_OP), (biu_ptr)anyObj,
                           (biu_ptr)opDecorator);
    // 类型转换入口（docs/grammar/exp.md §5.3）：真实函数对象 convert(obj, type) → Any
    biu_object *convertFn = mkConvertFunction(state, (biu_ptr)funcType, (biu_ptr)anyObj);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_CONVERT] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_CONVERT), (biu_ptr)anyObj,
                           (biu_ptr)convertFn);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_STR] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_STR), (biu_ptr)anyObj,
                           (biu_ptr)strType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_FLOAT] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_FLOAT), (biu_ptr)anyObj,
                           (biu_ptr)floatType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_LIST] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_LIST), (biu_ptr)anyObj,
                           (biu_ptr)listType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_EXCEPTION] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_EXCEPTION), (biu_ptr)anyObj,
                           (biu_ptr)exceptionType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_DICT] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_DICT), (biu_ptr)anyObj,
                           (biu_ptr)dictType);
    vars->value[BIU_CLOSURE_VAR_BASE + BIU_BUILTIN_SET] =
        (biu_ptr)mkVarDesc(state, biu_builtin_var_name(BIU_BUILTIN_SET), (biu_ptr)anyObj,
                           (biu_ptr)setType);
    object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)vars, FIELD_TAG_COMMON);
    // Float / List / Dict class 在 closure 中已可达；解除构造期的 pin。
    unpinGCItem(floatType);
    unpinGCItem(listType);
    unpinGCItem(dictType);
    unpinGCItem(setType);

    // builtin.Int 的 __op_table（docs/runtime/bigint.md §9）：closure 已挂接，intType
    // 经 module closure 可达；装配 14 个原生运算符实现（Index / LogicNot 保持 NULL）。
    // 随后追加 Convert → Float 条目（docs/runtime/float.md）。
    // 失败时保持 __op_table 为 NULL（Int 运算符退化为分派报错），不阻塞 builtin 初始化。
    biu_int_install_ops(state, intType, funcType, typeVarType);
    biu_int_install_convert(state, intType, floatType, funcType, typeVarType);

    // type = builtin.Module（module 对象的类型，layout.md §6.1；直接赋值——type 为
    // 普通 biu_ptr 字段，GC 统一遍历，见 gc.md §3.4）
    mod->type = (biu_ptr)moduleType;

    // builtin 锚点迁移（docs/builtin.md §4）：ctx->builtins = 本 module 对象（biu_ptr）。
    // 类型检查经 ctx->builtins 的 closure 变量环境按名解析锚点（Any / TypeSpec / TypeExp /
    // Interface / Union / Intersection）；本模块当前未定义 Union / Intersection 变量 →
    // 对应 type_exp 分支保守降级。runtime_ctx 构造时清零（默认 NULL），由本入口填充。
    ctx->builtins = (biu_ptr)mod;

    // 通用异常模板在 closure / 锚点装配完成后再创建（prefill 需要 builtin.Str）。
    biu_exception_init_runtime(ctx, (biu_ptr)exceptionType);

    return callee;
}

// 宏入口（layout.md §6.2）：无操作——builtin 由 runtime 实现，不存在需经
// 编译期宏机制处理的源码；按标准返回 callee（已初始化 module 对象）。
biu_ptr BIU_MODULE_MACRO_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)ctx;
    (void)args;
    return callee;
}
