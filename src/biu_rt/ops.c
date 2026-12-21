#include "exception.h"
// runtime 通用操作实现（契约主文档 = ops.h 头注释；模块缓存见 docs/runtime/call.md
// §3.1、成员索引表见 docs/type_sys.md §5.3、vTable 见 §9、类型检查见 §16.1）。
// 内容：取成员（biu_get / biu_get_fast）、写成员（biu_set / biu_set_fast）、
// import（biu_import）、比较（biu_compare：六个比较运算符经 Compare 协议求值），
// 以及代码生成支撑原语（§7 biu_bytes_new / biu_scope_define、§8 栈帧生命周期与
// 求值栈 biu_frame_* / 运算符符号按枚举位置直取 biu_op_symbol_at）。
//
// 设计要点：
//   - 成员定位：by-name 经 biu_class_of(obj->type) 的 body[3] 成员索引表（class 对象
//     另查自身 body[7] 类成员索引表 → 槽位 8+，ops.h §3）；by-index 直读 body 槽 /
//     biu_iface 经 vTable field_index 翻译（ops.h §1）。
//   - type_spec 对象目标（ops.h §0/§3）：by-name 与 by-index（get_fast）读同走目标
//     替换——raw（body[1]）为 class → 视同原始 class 对象（get(spec, name) ≡
//     get(raw, name)、get_fast(spec, i) ≡ get_fast(raw, i)，读 raw 存储；spec 内部
//     槽不开放）；raw 非 class → error；写（set/set_fast）维持内部类型对象只读。
//   - module（ops.h §2）：get 子模块探测（moduleCache）优先于模块变量；set 子模块
//     只读、已存在变量可覆盖（含置 NULL）、不可新增。
//   - biu_iface：get/set 穿透 data（按 data 自身规则递归）；get_fast/set_fast 经
//     vTable 翻译到 data 实际成员槽后按 data 自身校验。
//   - 内部类型对象（extendType != 0 且非 module）只读；hash map（type == NULL）不
//     开放——by-name 元表定位失败（error）、写按内部类型只读拒绝（ops.h §0）。
//   - 错误：ops 入口清 ctx->exception（本次调用自洽）；失败置静态哨兵。GC：新建一律
//     pin=true、已挂接或已无用后 unpin，失败出口对未挂接 pin 对象逐一 unpin
//     （防 pin 泄漏）。内部 helpers（module_cache / hash_map / biu_obj_is_type）
//     不触碰 ctx->exception。

#include "ops.h"
#include "debug.h" // 调试帧栈出口登记（biu_frame_leave）
#include "layout.h" // BIU_FUNC_OBJ_SELF_FIELD / BIU_FUNC_OBJ_SELF_TYPE_FIELD（函数对象两槽，ops.h §13）
#include "bigint.h"        // biu_int_impl_of（比较结果 builtin.Int 的载荷符号，ops.h §6）
#include "module_cache.h" // moduleCache 读写（子模块探测 / import 缓存）
#include <string.h>

static biu_object *ops_func_desc_of(biu_object *fnObj);

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。

static void ops_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}

// ---- 通用辅助 ----

// biu_bytes 相等（任一 NULL / 非 BYTES → false）
static bool ops_bytes_equal(biu_ptr a, biu_ptr b)
{
    if (a == NULL || b == NULL)
        return a == b;
    if (((biu_object *)a)->head.type != GC_TYPE_BYTES || ((biu_object *)b)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *ba = (biu_bytes *)a;
    biu_bytes *bb = (biu_bytes *)b;
    return ba->size == bb->size && memcmp(ba->value, bb->value, ba->size) == 0;
}

// biu_bytes 与 C 字符串比较（ops 自备——type_sys.c 的同名辅助为 static）
static bool ops_bytes_eq_cstr(biu_ptr p, const char *s)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *b = (biu_bytes *)p;
    size_t len = strlen(s);
    return b->size == len && memcmp(b->value, s, len) == 0;
}

// module 识别谓词（ops.h §2）：OBJECT && extendType == BIU_MODULE_EXTEND_TYPE &&
// size == 2——与 func_desc（同 extendType 1、6 槽）区分；畸形对象 → false（调用方
// 落入内部类型只读 / 元表定位路径）。
static bool ops_is_module(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)p;
    return o->extendType == BIU_MODULE_EXTEND_TYPE && o->size == 2;
}

// 模块完整名（body[0]，须为合法非空 biu_bytes）；非法 → NULL。
static biu_bytes *ops_module_name(biu_object *mod)
{
    biu_ptr nm = biu_slot_ptr(mod->body[BIU_MODULE_NAME_FIELD]);
    if (nm == NULL || ((biu_object *)nm)->head.type != GC_TYPE_BYTES)
        return NULL;
    biu_bytes *b = (biu_bytes *)nm;
    if (b->size == 0)
        return NULL;
    return b;
}

// 子模块探测（ops.h §2）：full = mod 名 + "." + name，经 moduleCache 逐段寻径；
// 命中（已导入子模块实例）→ 返回该 module；未命中 / 无法探测（ctx->state /
// moduleCache / callerFrame 缺失，或 OOM / 名非法）→ NULL（调用方按模块变量继续）。
// full 查询键 pin=true 创建、用毕立即 unpin（仅本次查询用，未入表）。
static biu_object *ops_module_probe_child(runtime_ctx *ctx, biu_object *mod, biu_bytes *name)
{
    if (ctx->state == NULL || ctx->moduleCache == NULL || ctx->callerFrame == NULL)
        return NULL; // 无法探测 → 跳过（降级契约，module_cache.h）
    if (name->head.type != GC_TYPE_BYTES || name->size == 0)
        return NULL;
    biu_bytes *mn = ops_module_name(mod);
    if (mn == NULL)
        return NULL;
    biu_bytes *full = createGCBytes(ctx->state, /*pin=*/true, mn->size + 1 + name->size);
    if (full == NULL)
        return NULL; // OOM → 跳过探测
    memcpy(full->value, mn->value, mn->size);
    full->value[mn->size] = '.';
    memcpy(full->value + mn->size + 1, name->value, name->size);
    biu_object *child = biu_module_cache_get(ctx, full);
    unpinGCItem(full); // 查询键用毕（未入表）→ 解除 pin
    return child;
}

// 模块变量按名查找（ops.h §2）：closure（body[1]，biu_tuple）元素为 var_desc
// （size ≥ 2 的 biu_tuple，value[0] = 变量名 bytes）→ 返回 var_desc；未找到 /
// closure 缺失或畸形 / 名不匹配 → NULL。
static biu_tuple *ops_module_var_find(biu_object *mod, biu_ptr name)
{
    biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    if (varsPtr == NULL || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *vars = (biu_tuple *)varsPtr;
    // value[0] 是父 closure（不是 var_desc），从 BIU_CLOSURE_VAR_BASE 起扫
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; i++)
    {
        biu_ptr vdPtr = vars->value[i];
        if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
            continue;
        biu_tuple *vd = (biu_tuple *)vdPtr;
        if (vd->size == BIU_VAR_SIZE && ops_bytes_equal(vd->value[BIU_VAR_NAME_FIELD], name))
            return vd;
    }
    return NULL;
}

// builtin.Module 锚点（dir module 的 type；ops.h §5）：经 ctx->builtins（builtin
// module 对象）closure 变量环境扫 "Module" 变量 → 其值（class 对象）；ctx 为 NULL /
// builtins 未注册 / 非 module / 变量缺失 → NULL（容忍：目录型 module 的 type 可
// NULL，module 布局与识别不依赖 type）。不分配（按 C 串匹配变量名）。
static biu_ptr ops_builtin_module_type(runtime_ctx *ctx)
{
    if (ctx == NULL || ctx->builtins == NULL)
        return NULL;
    biu_ptr b = ctx->builtins;
    if (((biu_object *)b)->head.type != GC_TYPE_OBJECT || !ops_is_module(b))
        return NULL;
    biu_object *mod = (biu_object *)b;
    biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    if (varsPtr == NULL || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *vars = (biu_tuple *)varsPtr;
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; i++)
    {
        biu_ptr vdPtr = vars->value[i];
        if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
            continue;
        biu_tuple *vd = (biu_tuple *)vdPtr;
        if (vd->size == BIU_VAR_SIZE && ops_bytes_eq_cstr(vd->value[BIU_VAR_NAME_FIELD], "Module"))
            return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
    }
    return NULL;
}

// 成员索引表内按名定位（表为偶数长 biu_tuple，平铺 n*2：[名@2k, 约束@2k+1]）：
// 匹配 → 返回序数 k；未找到 → (size_t)-1。
static size_t ops_member_index_find(biu_tuple *table, biu_ptr name)
{
    for (size_t k = 0; k + 1 < table->size; k += BIU_MEMBER_INDEX_STRIDE)
    {
        if (ops_bytes_equal(table->value[k + BIU_MEMBER_INDEX_NAME_OFF], name))
            return k / BIU_MEMBER_INDEX_STRIDE;
    }
    return (size_t)-1;
}

// by-name 成员定位（ops.h §3，普通 biu_object 非 module）：
//   元表 = biu_class_of(obj->type)；其 body[3] 成员索引表须为 size ≥ 4 的合法偶数
//   长 biu_tuple，按名匹配 → 槽位 = 序数 k；class 对象（obj->extendType ==
//   BIU_CLASS_EXTEND_TYPE 且自身含 body[7]）在元表未命中时另查 body[7] 类成员索引
//   表 → 槽位 = 8 + 序数。命中且槽位 < obj->size → *slot 与 *constraint（约束经
//   biu_slot_ptr 归一，NULL/全 F = 无约束）→ true。任何失败（无类型 / 元表缺失或
//   畸形 / 空表 / 名未命中 / 槽位越界）→ false，调用方置 error。
static bool ops_locate_member(biu_object *obj, biu_ptr name, size_t *slot, biu_ptr *constraint)
{
    *slot = (size_t)-1;
    if (constraint != NULL)
        *constraint = NULL;
    if (obj->type == NULL)
        return false; // 无类型对象（如 hash map）→ 无可解析的成员表
    // 元表成员索引表（ops.h §3）。**不可用时不得在此提前失败**：class 对象的类成员
    // 索引表在自身 body[7]，而其元类型 builtin.Class 自身没有成员索引表 —— 若提前
    // return false，下面「class 对象另查 body[7]」的分支将永远不可达（docs/grammar/class.md §3）。
    biu_object *meta = biu_class_of(obj->type);
    if (meta != NULL && meta->size > BIU_CLASS_MEMBER_INDEX_FIELD)
    {
        biu_ptr miPtr = biu_slot_ptr(meta->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
        if (miPtr != NULL && ((biu_object *)miPtr)->head.type == GC_TYPE_TUPLE)
        {
            biu_tuple *mi = (biu_tuple *)miPtr;
            if (mi->size != 0 && mi->size % BIU_MEMBER_INDEX_STRIDE == 0)
            {
                size_t k = ops_member_index_find(mi, name);
                if (k != (size_t)-1)
                {
                    if (k >= obj->size)
                        return false; // 成员缺失：表中声明但对象槽越界（不落入 body[7]）
                    if (constraint != NULL && 2 * k + 1 < mi->size)
                        *constraint = biu_slot_ptr(mi->value[2 * k + 1]);
                    *slot = k;
                    return true;
                }
            }
        }
    }
    // class 对象：自身类成员索引表（body[7]）→ 类级成员存 body[8+]
    if (obj->extendType == BIU_CLASS_EXTEND_TYPE && obj->size > BIU_CLASS_CLASS_MEMBER_INDEX_FIELD)
    {
        biu_ptr cmiPtr = biu_slot_ptr(obj->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
        if (cmiPtr != NULL && ((biu_object *)cmiPtr)->head.type == GC_TYPE_TUPLE)
        {
            biu_tuple *cmi = (biu_tuple *)cmiPtr;
            if (cmi->size != 0 && cmi->size % BIU_MEMBER_INDEX_STRIDE == 0)
            {
                size_t j = ops_member_index_find(cmi, name);
                if (j != (size_t)-1)
                {
                    size_t s = BIU_CLASS_MEMBERS_BASE + j; // 槽位 = 8 + 序数
                    if (s >= obj->size)
                        return false; // 成员缺失：表长超出对象容量
                    if (constraint != NULL && 2 * j + 1 < cmi->size)
                        *constraint = biu_slot_ptr(cmi->value[2 * j + 1]);
                    *slot = s;
                    return true;
                }
            }
        }
    }
    return false;
}

// fast 索引翻译（ops.h §1）：index = toType（接口）成员序数；
//   nTo = (vt->size − 2·sizeof(uintptr_t) − 4)/4（field_index 长度）；
//   index < nTo 时 memcpy 读 field_index[index]（uint32）→ 槽位 f。
// data = 有效目标对象（调用方传入——data 为 type_spec 时须先经
// ops_resolve_spec_target 解析到 raw class，vTable 坐标域即 raw class 布局）。
// vTable NULL / data NULL / vTable 非 BYTES / size 不足 / index 越界 / data 非
// OBJECT / f ≥ data->size → 置 error 并 false。
static bool ops_iface_translate(runtime_ctx *ctx, biu_iface *iv, biu_object *data,
                                size_t index, size_t *out)
{
    if (iv->vTable == NULL || data == NULL)
    {
        ops_error(ctx); // vTable / data 缺失
        return false;
    }
    if (((biu_object *)iv->vTable)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // vTable 须为 biu_bytes（格式见 runtime.h biu_iface）
        return false;
    }
    biu_bytes *vt = iv->vTable;
    size_t header = 2 * sizeof(uintptr_t) + 4;
    if (vt->size < header)
    {
        ops_error(ctx); // 头部不完整
        return false;
    }
    size_t nTo = (vt->size - header) / 4;
    if (index >= nTo)
    {
        ops_error(ctx); // 成员序数越界
        return false;
    }
    if (data->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // data 契约为 biu_object（防御）
        return false;
    }
    uint32_t f;
    memcpy(&f, vt->value + header + index * 4, sizeof(uint32_t));
    if ((size_t)f >= data->size)
    {
        ops_error(ctx); // 翻译槽位越界（防御：畸形 vTable / 布局不一致）
        return false;
    }
    *out = (size_t)f;
    return true;
}

// 接口描述表查询（语言层视图的接口成员标记）：按名 / 按接口成员序数取出 biu_field。
// 找不到或描述表畸形返回 false（调用方按“不在接口声明中”走具体类型路径）。
static bool ops_iface_desc_field_at(biu_object *iface, size_t index, biu_field *out)
{
    if (iface == NULL || iface->head.type != GC_TYPE_OBJECT ||
        iface->extendType != BIU_INTERFACE_EXTEND_TYPE)
        return false;
    biu_ptr descPtr = biu_slot_ptr(iface->body[BIU_INTERFACE_DESC_FIELD]);
    if (descPtr == NULL || ((biu_object *)descPtr)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *desc = (biu_tuple *)descPtr;
    if (desc->size % 2 != 0 || index >= desc->size / 2)
        return false;
    if (out != NULL)
        *out = (biu_field)desc->value[index * 2 + 1];
    return true;
}

static bool ops_iface_desc_field_by_name(biu_object *iface, biu_ptr name, biu_field *out)
{
    if (iface == NULL || iface->head.type != GC_TYPE_OBJECT ||
        iface->extendType != BIU_INTERFACE_EXTEND_TYPE ||
        name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
        return false;
    biu_ptr descPtr = biu_slot_ptr(iface->body[BIU_INTERFACE_DESC_FIELD]);
    if (descPtr == NULL || ((biu_object *)descPtr)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *desc = (biu_tuple *)descPtr;
    if (desc->size % 2 != 0)
        return false;
    for (size_t k = 0; k + 1 < desc->size; k += 2)
    {
        if (desc->value[k] != NULL && ops_bytes_equal(desc->value[k], name))
        {
            if (out != NULL)
                *out = (biu_field)desc->value[k + 1];
            return true;
        }
    }
    return false;
}

// 接口约束视图写入前的成员标记检查：仅对 interfaceType 非 NULL 的语言层视图生效；
// 接口 const（含方法）在接触底层数据前拒绝。不在接口声明中的成员按具体类型路径。
static bool ops_iface_write_allowed(runtime_ctx *ctx, biu_iface *iv, biu_bytes *name,
                                    bool byIndex, size_t index)
{
    if (iv->interfaceType == NULL)
        return true; // 手工 / 旧视图：保持既有“穿透写”行为
    biu_field field;
    const bool found = byIndex
                           ? ops_iface_desc_field_at(iv->interfaceType, index, &field)
                           : ops_iface_desc_field_by_name(iv->interfaceType, (biu_ptr)name, &field);
    if (found && biu_field_get_tag(field) == FIELD_TAG_CONST)
    {
        ops_error(ctx); // 接口成员声明为只读
        return false;
    }
    return true;
}

// 类成员索引中的占位符约束消解（泛型类实例 / 类成员检查）：owner 为实例或 class /
// type_spec 上下文；函数自身类型环境为空，使用所属类的特化环境与 Self 当前类型。
// 约束无占位符时原样返回（零成本），失败返回 NULL 并置错。
static biu_ptr ops_resolve_member_constraint(runtime_ctx *ctx, biu_object *owner, biu_ptr constraint)
{
    if (constraint == NULL)
        return NULL;
    biu_object *classEnv = NULL;
    biu_object *classRaw = NULL;
    biu_object *classType = biu_class_env_of((biu_ptr)owner);
    if (classType != NULL && classType->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        classEnv = classType;
        classRaw = biu_class_of((biu_ptr)classType);
    }
    else if (classType != NULL && classType->extendType == BIU_CLASS_EXTEND_TYPE)
    {
        classRaw = classType;
    }
    return biu_resolve_param_constraint_envs(ctx, NULL, NULL, classEnv, classRaw, constraint,
                                             (biu_ptr)owner);
}

// type_spec 对象 → 读取宿主解析（ops.h §0/§3）：*o 为 type_spec（extendType ==
// BIU_TYPE_SPEC_EXTEND_TYPE）时，raw（body[1]）为 class → 目标替换 *o = raw class
// 对象（后续成员定位 / body 槽直读按 raw 执行，读 raw 存储；spec 无独立成员存储，
// 内部槽 args/raw 不经 ops 开放）；raw 非 class / NULL → 置 error 返回 false。
// 非 type_spec → 不动返回 true。零分配、不触碰入参 GC 状态。
static bool ops_resolve_spec_target(runtime_ctx *ctx, biu_object **o)
{
    if ((*o)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        biu_object *raw = biu_class_of((biu_ptr)*o); // spec → raw（仅 raw 为 class 非 NULL）
        if (raw == NULL)
        {
            ops_error(ctx); // 特化原始类型非 class → 无可穿透的实际类
            return false;
        }
        *o = raw;
    }
    return true;
}

// 通过类型特化类访问类方法：共享函数对象原型带的是 raw class 的 Self 上下文；
// 读出时派生一份 self_type = type_spec 的副本，方法体才能取得类类型实参并保留
// 泛型类 / @classmethod 的 Self 身份。不是带 Self 上下文的函数对象时原样返回。
static biu_ptr ops_bind_type_spec_instance(runtime_ctx *ctx, biu_ptr value, biu_ptr typeSpec)
{
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_OBJECT)
        return value;
    biu_object *fn = (biu_object *)value;
    if (fn->extendType != 0 || ops_func_desc_of(fn) == NULL)
        return value;
    if (fn->size <= BIU_FUNC_OBJ_SELF_TYPE_FIELD)
        return value;
    biu_ptr selfType = biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]);
    if (selfType == NULL)
        return value; // 普通函数值成员 / 实例方法原型：无类 Self 上下文
    return biu_func_obj_derive_self_type(ctx, value, typeSpec, /*pin=*/false);
}

// ---- 取成员 ----

// 枚举对象按名取项（ops.h §3）：在 body[BIU_ENUM_SYMBOLS_FIELD] 的符号表中按
// 符号 body[BIU_SYMBOL_NAME_FIELD] 匹配。符号保存的是完整名 "<enum>.<item>"
// （如 builtin.Bool.True / Color.Red），而源码访问写的是项名（True / Red），故先做
// 精确匹配，再做 ".item" 后缀匹配。仅作查询，未命中返回 NULL（调用方置错）；
// 元字段（__name / __symbols）由 biu_get_impl 先经成员索引定位，优先于同名枚举项。
static biu_ptr ops_enum_symbol_find(biu_object *enumObj, biu_ptr name)
{
    if (enumObj == NULL || enumObj->head.type != GC_TYPE_OBJECT ||
        enumObj->extendType != BIU_ENUM_EXTEND_TYPE || enumObj->size <= BIU_ENUM_SYMBOLS_FIELD)
        return NULL;
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)name)->size == 0)
        return NULL;
    biu_ptr symsPtr = biu_slot_ptr(enumObj->body[BIU_ENUM_SYMBOLS_FIELD]);
    if (symsPtr == NULL || ((biu_object *)symsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_bytes *itemName = (biu_bytes *)name;
    biu_tuple *syms = (biu_tuple *)symsPtr;
    for (size_t i = 0; i < syms->size; ++i)
    {
        biu_ptr symPtr = biu_slot_ptr(syms->value[i]);
        if (symPtr == NULL || ((biu_object *)symPtr)->head.type != GC_TYPE_OBJECT)
            continue;
        biu_object *sym = (biu_object *)symPtr;
        if (sym->extendType != BIU_SYMBOL_EXTEND_TYPE || sym->size <= BIU_SYMBOL_NAME_FIELD)
            continue;
        biu_ptr symNamePtr = biu_slot_ptr(sym->body[BIU_SYMBOL_NAME_FIELD]);
        if (symNamePtr == NULL || ((biu_object *)symNamePtr)->head.type != GC_TYPE_BYTES)
            continue;
        biu_bytes *symName = (biu_bytes *)symNamePtr;
        if (ops_bytes_equal(symNamePtr, name) ||
            (symName->size > itemName->size &&
             symName->value[symName->size - itemName->size - 1] == '.' &&
             memcmp(symName->value + symName->size - itemName->size, itemName->value,
                    itemName->size) == 0))
            return symPtr;
    }
    return NULL;
}

static biu_ptr biu_get_impl(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name)
{
    if (ctx == NULL)
        return NULL;
    if (obj == NULL || name == NULL || name->head.type != GC_TYPE_BYTES || name->size == 0)
    {
        ops_error(ctx);
        return NULL;
    }
    if (((biu_object *)obj)->head.type == GC_TYPE_IFACE)
    {
        // 穿透（ops.h §1）：直接对 data 按名递归访问 impl 具体成员
        biu_iface *iv = (biu_iface *)obj;
        if (iv->data == NULL)
        {
            ops_error(ctx);
            return NULL;
        }
        return biu_get_impl(ctx, (biu_ptr)iv->data, name);
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_object *o = (biu_object *)obj;
    const bool fromTypeSpec = o->extendType == BIU_TYPE_SPEC_EXTEND_TYPE;
    biu_object *typeSpec = fromTypeSpec ? o : NULL;
    // type_spec 对象目标（ops.h §0/§3）：raw（body[1]）为 class → 目标替换为 raw
    // class 对象——按 class 对象既有规则（元表核心槽 + 自身 body[7] 类级成员表）
    // 定位并读 raw 存储（spec 无独立成员存储，与 get(raw, name) 等价）；raw 非
    // class（func_desc 等）→ error。逻辑见 ops_resolve_spec_target。
    if (!ops_resolve_spec_target(ctx, &o))
        return NULL; // error 已置
    if (ops_is_module((biu_ptr)o))
    {
        // 子模块优先（ops.h §2）：已导入子模块实例 → 返回（优先于同名变量）
        biu_object *child = ops_module_probe_child(ctx, o, name);
        if (child != NULL)
            return (biu_ptr)child;
        // 模块变量：命中 → value[BIU_VAR_VALUE_FIELD]（NULL = builtin.None，不置错）——
        // 值可带 field tag（如 import 定义的 const 变量为 FIELD_TAG_CONST，见 ops.h §7），
        // 此处归一化后再返回
        biu_tuple *vd = ops_module_var_find(o, (biu_ptr)name);
        if (vd != NULL)
            return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
        ops_error(ctx); // 变量未命中
        return NULL;
    }
    size_t slot;
    if (!ops_locate_member(o, (biu_ptr)name, &slot, NULL))
    {
        // 元字段（__name / __symbols）已在上一步匹配；未命中的枚举项名再查符号表。
        if (o->extendType == BIU_ENUM_EXTEND_TYPE)
        {
            biu_ptr symbol = ops_enum_symbol_find(o, (biu_ptr)name);
            if (symbol != NULL)
                return symbol;
        }
        ops_error(ctx); // 无类型 / 元表缺失 / 名未命中 / 槽越界（成员缺失）
        return NULL;
    }
    biu_ptr value = biu_slot_ptr(o->body[slot]);
    return fromTypeSpec ? ops_bind_type_spec_instance(ctx, value, (biu_ptr)typeSpec) : value;
}

biu_ptr biu_get_fast(runtime_ctx *ctx, biu_ptr obj, size_t index)
{
    if (ctx == NULL)
        return NULL;
    if (obj == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (((biu_object *)obj)->head.type == GC_TYPE_IFACE)
    {
        // fast 索引（ops.h §1）：index = toType 序数 → vTable 翻译 → 读有效目标槽。
        // data 为 type_spec 时先解析到 raw class（目标替换同 §0）——vTable 坐标域
        // = raw class 布局（spec 自身 body 不经 fast 读）；解析后翻译边界按 raw。
        biu_iface *iv = (biu_iface *)obj;
        biu_object *d = iv->data;
        biu_object *typeSpec = NULL;
        if (d != NULL && d->head.type == GC_TYPE_OBJECT &&
            d->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
        {
            typeSpec = d;
            if (!ops_resolve_spec_target(ctx, &d))
                return NULL; // error 已置（raw 非 class）
        }
        size_t f;
        if (!ops_iface_translate(ctx, iv, d, index, &f))
            return NULL; // error 已置
        biu_ptr value = biu_slot_ptr(d->body[f]);
        return typeSpec != NULL ? ops_bind_type_spec_instance(ctx, value, (biu_ptr)typeSpec) : value;
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_object *o = (biu_object *)obj;
    const bool fromTypeSpec = o->extendType == BIU_TYPE_SPEC_EXTEND_TYPE;
    biu_object *typeSpec = fromTypeSpec ? o : NULL;
    // type_spec 对象目标（ops.h §0/§3）：与 by-name 同走目标替换——raw（body[1]）
    // 为 class → 后续槽直读按 raw 执行（fast(spec, i) ≡ fast(raw, i)：i 为 raw
    // body 槽序 0..7 核心 + 8+ 类成员，越界按 raw->size）；raw 非 class → error。
    // spec 自身内部槽（0 = 分层实参、1 = raw）不经 fast 开放（type_sys 内部布局）。
    if (!ops_resolve_spec_target(ctx, &o))
        return NULL; // error 已置
    if (index >= o->size)
    {
        ops_error(ctx); // 越界（按有效目标 size）
        return NULL;
    }
    biu_ptr value = biu_slot_ptr(o->body[index]); // CONST/REF 可读
    return fromTypeSpec ? ops_bind_type_spec_instance(ctx, value, (biu_ptr)typeSpec) : value;
}

// ---- 写成员 ----

void biu_set(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name, biu_ptr value)
{
    if (ctx == NULL)
        return;
    if (obj == NULL || name == NULL || name->head.type != GC_TYPE_BYTES || name->size == 0)
    {
        ops_error(ctx);
        return;
    }
    if (((biu_object *)obj)->head.type == GC_TYPE_IFACE)
    {
        // 穿透写（ops.h §1）：落到 data——data 为 module/内部类型对象时按对应
        // 只读/变量规则处理，不绕过任何 impl 级校验
        biu_iface *iv = (biu_iface *)obj;
        if (iv->data == NULL)
        {
            ops_error(ctx);
            return;
        }
        if (!ops_iface_write_allowed(ctx, iv, name, /*byIndex=*/false, 0))
            return;
        biu_set(ctx, (biu_ptr)iv->data, name, value);
        return;
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return;
    }
    biu_object *o = (biu_object *)obj;
    if (ops_is_module((biu_ptr)o))
    {
        // 子模块只读（ops.h §2）
        biu_object *child = ops_module_probe_child(ctx, o, name);
        if (child != NULL)
        {
            ops_error(ctx); // 子 module 只读
            return;
        }
        biu_tuple *vd = ops_module_var_find(o, (biu_ptr)name);
        if (vd == NULL)
        {
            ops_error(ctx); // 不可新增模块变量（新增经 biu_scope_define，ops.h §7）
            return;
        }
        if (biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST)
        {
            ops_error(ctx); // const 变量只读（import 绑定 / const 定义的变量，ops.h §7）
            return;
        }
        // 类型约束：与 §11 的按槽写原语同规则——约束槽 NULL = builtin.None（不是 Any），
        // NULL 值（None）对任意约束恒真（docs/grammar/assign.md §3.2）。
        biu_ptr varType = biu_slot_ptr(vd->value[BIU_VAR_TYPE_FIELD]);
        if (varType != NULL)
        {
            if (!biu_apply_type_constraint(ctx, &value, varType))
                return; // 约束失败；原值保持不变
        }
        else
        {
            value = biu_value_unwrap(value); // 无约束位置不保留接口上下文
        }
        vd->value[BIU_VAR_VALUE_FIELD] = value; // 覆盖已存在变量（含置 NULL = None）；槽裸指针
        return;
    }
    if (o->extendType != 0)
    {
        ops_error(ctx); // 内部类型对象只读（class/enum/symbol/func_desc/type_spec/
                        // type_var/interface/type_exp/hash map）
        return;
    }
    // 普通实例（extendType == 0）
    size_t slot;
    biu_ptr constraint = NULL;
    if (!ops_locate_member(o, (biu_ptr)name, &slot, &constraint))
    {
        ops_error(ctx); // 成员缺失 / 元表非法
        return;
    }
    biu_field raw = o->body[slot];
    if (biu_field_get_tag(raw) == FIELD_TAG_CONST || biu_field_get_tag(raw) == FIELD_TAG_REF)
    {
        ops_error(ctx); // CONST/REF 槽位只读（REF 语义未实现，保守拒绝）
        return;
    }
    if (constraint != NULL)
    {
        constraint = ops_resolve_member_constraint(ctx, o, constraint);
        if (constraint == NULL)
            return; // 泛型类成员约束消解失败（error 已置）
        if (!biu_apply_type_constraint(ctx, &value, constraint))
            return; // 类型约束校验失败；不写
    }
    else
    {
        value = biu_value_unwrap(value); // 无约束成员不保留接口上下文
    }
    object_set_field(o, slot, value, FIELD_TAG_COMMON);
}

// 成员定义写入（ops.h §11 / docs/grammar/class.md §4）：与 biu_set 同一套定位，但显式打 tag，
// 并允许写 class 对象的类成员槽（biu_set 对 extendType != 0 的内部对象整体只读）。
bool biu_member_def(runtime_ctx *ctx, biu_ptr obj, biu_ptr name, biu_ptr value, bool isConst)
{
    if (ctx == NULL)
        return false;
    if (obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return false;
    }
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx); // 成员名须为非空 biu_bytes
        return false;
    }
    biu_object *o = (biu_object *)obj;
    // 只对普通实例（extendType == 0）或 class 对象开放；其余内部类型对象不开放。
    if (o->extendType != 0 && o->extendType != BIU_CLASS_EXTEND_TYPE)
    {
        ops_error(ctx);
        return false;
    }
    size_t slot = (size_t)-1;
    biu_ptr constraint = NULL;
    if (!ops_locate_member(o, name, &slot, &constraint) || slot >= o->size)
    {
        ops_error(ctx); // 成员缺失 / 元表非法 / 槽位越界
        return false;
    }
    const biu_field raw = o->body[slot];
    if (biu_field_get_tag(raw) == FIELD_TAG_CONST || biu_field_get_tag(raw) == FIELD_TAG_REF)
    {
        ops_error(ctx); // CONST/REF 槽位不可重定义
        return false;
    }
    if (constraint != NULL)
    {
        constraint = ops_resolve_member_constraint(ctx, o, constraint);
        if (constraint == NULL)
            return false; // 泛型类成员约束消解失败
        if (!biu_apply_type_constraint(ctx, &value, constraint))
            return false; // error 已置；不写
    }
    else
    {
        value = biu_value_unwrap(value); // 无约束成员不保留接口上下文
    }
    object_set_field(o, slot, value, isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    return true;
}

// 方法函数对象的 self 槽绑定（docs/grammar/class.md §6）：
//   生成代码在成员预填充函数里把 `def` 成员写进实例槽时调用，使**所有**实例方法
//   （不只 `__init__`）在填充阶段就带正确 self。类方法 / 函数值成员不调用。
//   与 biu_new 调用 `__init__` 前的既有写入同值、幂等；self 允许为 NULL（显式解绑）。
void biu_func_obj_bind_self(runtime_ctx *ctx, biu_ptr fn, biu_ptr self)
{
    if (ctx == NULL)
        return;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return;
    }
    if (fn == NULL || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)fn)->size <= BIU_FUNC_OBJ_SELF_FIELD)
    {
        ops_error(ctx); // 实参必须是函数对象（容量足以容纳 self 槽）
        return;
    }
    object_set_field((biu_object *)fn, BIU_FUNC_OBJ_SELF_FIELD, self, FIELD_TAG_COMMON);
}

// 类方法函数对象的 Self 上下文槽绑定（docs/grammar/class.md §6 / §7）：
//   生成代码在写类成员槽时调用，把 body[1] 置为所属 class；self 槽（body[0]）保持 NULL。
//   Self 约束的解析（biu_call / biu_func_param）据此得到“当前类型”。
//   允许 NULL（显式解绑；此后从 self 槽推导），与 biu_func_obj_bind_self 互相独立。
void biu_func_obj_bind_self_type(runtime_ctx *ctx, biu_ptr fn, biu_ptr self_source)
{
    if (ctx == NULL)
        return;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return;
    }
    if (fn == NULL || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)fn)->size <= BIU_FUNC_OBJ_SELF_TYPE_FIELD)
    {
        ops_error(ctx); // 实参必须是函数对象（容量足以容纳 Self 上下文槽）
        return;
    }
    object_set_field((biu_object *)fn, BIU_FUNC_OBJ_SELF_TYPE_FIELD, self_source,
                     FIELD_TAG_COMMON);
}

// 原型函数对象 → 派生函数对象（docs/grammar/class.md §7）：共享描述对象，写入 self 槽。
biu_ptr biu_func_obj_derive(runtime_ctx *ctx, biu_ptr proto, biu_ptr self, bool pin)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)proto)->size < BIU_FUNC_OBJ_SIZE ||
        ((biu_object *)proto)->extendType != 0)
    {
        ops_error(ctx); // 原型必须是**普通**函数对象（非类型对象 / 非内部对象）
        return NULL;
    }
    biu_object *desc = (biu_object *)((biu_object *)proto)->type;
    if (desc == NULL || desc->head.type != GC_TYPE_OBJECT ||
        (desc->extendType != BIU_FUNC_EXTEND_TYPE && desc->extendType != BIU_TYPE_SPEC_EXTEND_TYPE))
    {
        ops_error(ctx); // type 不是函数描述对象（普通 / 类型特化）
        return NULL;
    }
    biu_object *obj = createGCObject(ctx->state, pin, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (obj == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    object_set_field(obj, BIU_FUNC_OBJ_SELF_FIELD, self, FIELD_TAG_COMMON);
    return (biu_ptr)obj;
}

// 在 class 的**类成员索引表**（body[7]）中按 C 字符串名定位槽位（= 8 + 序数）。
// 只查类成员表（**不查**实例成员表 body[3]：`__init__` 在两者中同名，语义完全不同）。
static bool ops_locate_class_member_cstr(biu_object *cls, const char *name, size_t *slot)
{
    *slot = (size_t)-1;
    if (cls->size <= BIU_CLASS_CLASS_MEMBER_INDEX_FIELD)
        return false;
    biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    if (tablePtr == NULL || ((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *table = (biu_tuple *)tablePtr;
    if (table->size % BIU_MEMBER_INDEX_STRIDE != 0)
        return false; // 索引表畸形
    const size_t len = strlen(name);
    for (size_t k = 0; k + 1 < table->size; k += BIU_MEMBER_INDEX_STRIDE)
    {
        biu_ptr entry = table->value[k];
        if (entry == NULL || ((biu_object *)entry)->head.type != GC_TYPE_BYTES)
            continue;
        biu_bytes *b = (biu_bytes *)entry;
        if (b->size != len || memcmp(b->value, name, len) != 0)
            continue;
        const size_t ordinal = k / BIU_MEMBER_INDEX_STRIDE;
        if (ordinal > SIZE_MAX - BIU_CLASS_MEMBERS_BASE)
            return false;
        *slot = BIU_CLASS_MEMBERS_BASE + ordinal;
        return true;
    }
    return false;
}

// 编译器特殊函数 super 的运行期躯干（docs/grammar/class.md §7.1）。callee = 正在执行的
// 方法函数对象（生成代码直接传 BIU_FN 的 callee 参数），self 因此无需任何捕获状态。
biu_ptr biu_super(runtime_ctx *ctx, biu_ptr callee, biu_ptr cls, biu_ptr args)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 实参表须为 biu_tuple（零长 = 无额外实参）
        return NULL;
    }
    // ---- 1. self：正在执行的方法函数对象上的实例 ----
    //    实例 = 普通对象（extendType == 0）且其 type 是 class（biu_class_of 对 class /
    //    type_spec 返回非 NULL，对实例返回 NULL）。
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL || ((biu_object *)self)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)self)->extendType != 0 || ((biu_object *)self)->type == NULL ||
        biu_class_of(((biu_object *)self)->type) == NULL)
    {
        ops_error(ctx); // 无 self / self 不是普通实例（模块级、类方法、嵌套函数）
        return NULL;
    }
    // ---- 2. 目标类型：class / raw 为 class 的 type_spec（biu_class_of 一并处理） ----
    biu_object *target = biu_class_of(cls);
    if (target == NULL)
    {
        ops_error(ctx); // 第一个实参不是 class（及其特化）
        return NULL;
    }
    // ---- 3. 目标类的 __init__ 原型（类成员索引表 body[7]） ----
    size_t slot = (size_t)-1;
    if (!ops_locate_class_member_cstr(target, "__init__", &slot) || slot >= target->size)
    {
        ops_error(ctx); // 该类未定义 __init__（类成员索引不随 mixin 合并，见 class.md §7.1）
        return NULL;
    }
    biu_ptr proto = biu_slot_ptr(target->body[slot]);
    // ---- 4. 临时派生（self = 当前实例）+ 调用；原型本身不被改写 ----
    biu_ptr temp = biu_func_obj_derive(ctx, proto, self, /*pin=*/true);
    if (temp == NULL)
        return NULL; // error 已置
    biu_ptr result = biu_call(ctx, temp, args, NULL);
    unpinGCItem(temp); // 调用已结束，交出保活（结果若引用它 / 其闭包，GC 自会按可达性处理）
    return result;
}

// 运算符实现装饰器 `op(operator: Operator)` 的运行期躯干（docs/grammar/class.md §6.3）：
//   装饰器位置上编译器把它从运行期链摘除，因此本函数只在 `op(x)` 被直接调用时执行 ——
//   校验 x 是可重载运算符枚举成员（占 __op_table 槽位）并原样返回，供宿主 / 测试用。
biu_ptr biu_op_marker(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL || args == NULL ||
        ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    if (a->size != 1)
    {
        ops_error(ctx); // op 只接受 1 个位置实参（运算符枚举，docs/grammar/class.md §6.3）
        return NULL;
    }
    biu_ptr op = biu_slot_ptr(a->value[0]);
    if (biu_op_index_of_symbol(op) < 0)
    {
        // 非 builtin.Operator 成员 / 六比较符（经 Compare 协议统一实现、不占槽位）
        ops_error(ctx);
        return NULL;
    }
    return op;
}

void biu_set_fast(runtime_ctx *ctx, biu_ptr obj, size_t index, biu_ptr value)
{
    if (ctx == NULL)
        return;
    if (obj == NULL)
    {
        ops_error(ctx);
        return;
    }
    // 目标对象与槽位：普通 OBJECT → 自身；IFACE → vTable 翻译到 data 槽
    biu_object *target = NULL;
    size_t slot = index;
    if (((biu_object *)obj)->head.type == GC_TYPE_IFACE)
    {
        biu_iface *iv = (biu_iface *)obj;
        if (!ops_iface_write_allowed(ctx, iv, NULL, /*byIndex=*/true, index))
            return; // 接口 const 成员：接触底层数据前拒绝
        // data 原样为翻译边界目标（不解析 type_spec）：写路径按 data 自身校验——
        // type_spec data 经下方 extendType != 0 只读拒绝（与 by-name 穿透写一致）
        if (!ops_iface_translate(ctx, iv, iv->data, index, &slot))
            return; // error 已置
        target = iv->data;
    }
    else if (((biu_object *)obj)->head.type == GC_TYPE_OBJECT)
    {
        target = (biu_object *)obj;
    }
    else
    {
        ops_error(ctx);
        return;
    }
    if (ops_is_module((biu_ptr)target))
    {
        ops_error(ctx); // module body[0]/[1] 为内部布局，不经 fast 写
        return;
    }
    if (target->extendType != 0)
    {
        ops_error(ctx); // 内部类型对象只读（含 hash map）
        return;
    }
    if (slot >= target->size)
    {
        ops_error(ctx); // 越界
        return;
    }
    biu_field raw = target->body[slot];
    if (biu_field_get_tag(raw) == FIELD_TAG_CONST || biu_field_get_tag(raw) == FIELD_TAG_REF)
    {
        ops_error(ctx); // CONST/REF 槽位只读
        return;
    }
    // 约束可选校验（ops.h §4 声明）：所属 class body[3] 合法且 2·slot+1 在表内 →
    // 非 NULL 约束走统一的“检查后附加/移除接口视图”；表缺失 / 越界视为无约束。
    biu_ptr constraint = NULL;
    if (target->type != NULL)
    {
        biu_object *meta = biu_class_of(target->type);
        if (meta != NULL && meta->size > BIU_CLASS_MEMBER_INDEX_FIELD)
        {
            biu_ptr miPtr = biu_slot_ptr(meta->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
            if (miPtr != NULL && ((biu_object *)miPtr)->head.type == GC_TYPE_TUPLE)
            {
                biu_tuple *mi = (biu_tuple *)miPtr;
                if (mi->size != 0 && mi->size % BIU_MEMBER_INDEX_STRIDE == 0 &&
                    2 * slot + 1 < mi->size)
                {
                    constraint = biu_slot_ptr(mi->value[2 * slot + 1]);
                }
            }
        }
    }
    if (constraint != NULL)
    {
        constraint = ops_resolve_member_constraint(ctx, target, constraint);
        if (constraint == NULL)
            return; // 泛型类成员约束消解失败
        if (!biu_apply_type_constraint(ctx, &value, constraint))
            return; // 类型约束校验失败；不写
    }
    else
    {
        value = biu_value_unwrap(value); // 无约束成员不保留接口上下文
    }
    object_set_field(target, slot, value, FIELD_TAG_COMMON);
}

// ---- import ----

biu_ptr biu_import(runtime_ctx *ctx, biu_ptr base_mod, biu_bytes *name, BIU_FN mod_init)
{
    if (ctx == NULL)
        return NULL;
    if (name == NULL || name->head.type != GC_TYPE_BYTES || name->size == 0 ||
        memchr(name->value, '.', name->size) != NULL)
    {
        ops_error(ctx); // 名须为非空单段（不含 '.'，逐级使用约定）
        return NULL;
    }
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    // base_mod：NULL（根模块）或合法 module（body[0] 须有合法名——拼完整名用）
    biu_bytes *baseName = NULL;
    if (base_mod != NULL)
    {
        if (((biu_object *)base_mod)->head.type != GC_TYPE_OBJECT ||
            !ops_is_module(base_mod))
        {
            ops_error(ctx); // base_mod 不是 module
            return NULL;
        }
        baseName = ops_module_name((biu_object *)base_mod);
        if (baseName == NULL)
        {
            ops_error(ctx); // module 缺名 / 名非法
            return NULL;
        }
    }

    // 根 builtin 特例：ctx->builtins 是本 ctx 的 canonical builtin。已有合法锚点时
    // 直接返回同一对象，绝不创建新 shell、执行 mod_init 或让缓存提供另一个实例；
    // 非法锚点显式报错，避免在损坏状态下静默制造第二个 builtin。
    if (base_mod == NULL && ops_bytes_eq_cstr((biu_ptr)name, "builtin") &&
        ctx->builtins != NULL)
    {
        biu_ptr anchor = ctx->builtins;
        if (((biu_object *)anchor)->head.type != GC_TYPE_OBJECT ||
            !ops_is_module(anchor))
        {
            ops_error(ctx); // builtin 锚点不是合法 module
            return NULL;
        }
        biu_bytes *anchorName = ops_module_name((biu_object *)anchor);
        if (anchorName == NULL || !ops_bytes_eq_cstr((biu_ptr)anchorName, "builtin"))
        {
            ops_error(ctx); // 锚点 module 名非法
            return NULL;
        }
        // moduleCache 只是索引：尽力把根 builtin 条目对齐到 canonical 实例；
        // 缓存不可用或同步失败都不影响返回锚点。
        if (ctx->moduleCache != NULL && ctx->callerFrame != NULL)
            (void)biu_module_cache_put(ctx, (biu_object *)anchor);
        return anchor;
    }

    // 完整名 = base 名 + "." + name（base_mod NULL → 即 name）；新分配复制（非引用——
    // body[0] 长期持用，入参 name 归调用方）。baseName 在 base_mod == NULL 时为 NULL，
    // 长度与拷贝偏移须按 baseLen 折算（不得解引用 baseName）。
    size_t baseLen = (base_mod != NULL) ? baseName->size : 0;
    size_t dot = (base_mod != NULL) ? 1 : 0;
    biu_bytes *full = createGCBytes(ctx->state, /*pin=*/true, baseLen + dot + name->size);
    if (full == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (base_mod != NULL)
    {
        memcpy(full->value, baseName->value, baseName->size);
        full->value[baseName->size] = '.';
    }
    memcpy(full->value + baseLen + dot, name->value, name->size);

    // 缓存优先（ops.h §5）：命中已导入实例 → 直接返回（不执行 mod_init）
    if (ctx->moduleCache != NULL && ctx->callerFrame != NULL)
    {
        biu_object *cached = biu_module_cache_get(ctx, full);
        if (cached != NULL)
        {
            unpinGCItem(full); // 查询键用毕（未入表）
            return (biu_ptr)cached;
        }
        // 未命中（含纯路径容器 value[0] = NULL）→ 继续构造；后续 put 补上实例
    }

    // 构造 module 对象（pin=true）：body[0] = 完整名；body[1] / type 留空由
    // mod_init 填充（init 协议，layout.md §6.2）
    biu_object *mod = createGCObject(ctx->state, /*pin=*/true, NULL, NULL, 2);
    if (mod == NULL)
    {
        unpinGCItem(full);
        ops_error(ctx);
        return NULL;
    }
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)full, FIELD_TAG_COMMON);

    if (mod_init != NULL)
    {
        // init 协议：callee = 不完全 module（body[0] 预填）、args = state->emptyTuple。
        // entryDepth 保护：被 import 的 init 不执行入口兜底，异常留给导入方。
        ctx->entryDepth++;
        biu_ptr r = mod_init(ctx, (biu_ptr)mod, (biu_ptr)ctx->state->emptyTuple);
        if (ctx->entryDepth > 0)
            ctx->entryDepth--;
        if (r != (biu_ptr)mod || ctx->exception != NULL)
        {
            if (ctx->exception == NULL)
                ops_error(ctx); // 非标准 init：返回异常且未置错
            unpinGCItem(mod);   // 失败出口：已创建未挂接 → 逐一 unpin
            unpinGCItem(full);
            return NULL;
        }
    }
    else
    {
        // 目录型空白 module（mod_init == NULL）：body[1] = 空 closure（[0] = 父 closure
        // = NULL：模块作用域是链根，builtin 是链外静态兜底）、type = builtin.Module
        // 锚点（缺失 → NULL 防御容忍）
        biu_tuple *empty = biu_closure_create(ctx->state, /*pin=*/true, /*slots=*/0);
        if (empty == NULL)
        {
            unpinGCItem(mod);
            unpinGCItem(full);
            ops_error(ctx);
            return NULL;
        }
        object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)empty, FIELD_TAG_COMMON);
        unpinGCItem(empty); // 已挂接入 pin 的 mod → 可达
        mod->type = ops_builtin_module_type(ctx); // 直接赋值（GC 统一遍历 type）
    }

    // 入缓存（ops.h §5/§4）：成功 → mod/full 已挂接入 pin 根表可达链 → 静止 unpin；
    // 失败（moduleCache/callerFrame 缺失、OOM、名非法）→ 降级：保持 pin=true 返回
    // （防悬垂；每次调用新建、无去重——文档注明）
    if (biu_module_cache_put(ctx, mod))
    {
        unpinGCItem(mod);
        unpinGCItem(full);
        return (biu_ptr)mod;
    }
    return (biu_ptr)mod;
}

// ---- 比较（ops.h §6：六个比较运算符经 Compare 协议求值）----

// 六个比较运算符：表序即判定用的本地索引，enumPos = builtin.Operator 符号表位置
// （与 type_sys.c 的 biu_op_index_table 对比较符的「无索引」互补：那里返回 -1，
// 此处给出符号表位置 BIU_OP_POS_LT..BIU_OP_POS_NEQ）。位置取自 op_enum.h，无裸数字。
typedef struct
{
    biu_op_pos enumPos;
} ops_cmp_desc;

// 表长由枚举端点算出（BIU_OP_POS_LT..BIU_OP_POS_NEQ 恰 6 个连续位置），无裸数字。
#define OPS_CMP_COUNT ((size_t)BIU_OP_POS_NEQ - (size_t)BIU_OP_POS_LT + 1u)

static const ops_cmp_desc ops_cmp_table[OPS_CMP_COUNT] = {
    {BIU_OP_POS_LT},  // 0
    {BIU_OP_POS_LE},  // 1
    {BIU_OP_POS_GT},  // 2
    {BIU_OP_POS_GE},  // 3
    {BIU_OP_POS_EQ},  // 4
    {BIU_OP_POS_NEQ}, // 5
};

// 符号量判定（type_sys.h 的种类常量；type_sys.c 的同名谓词为 static）
static bool ops_is_symbol(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_SYMBOL_EXTEND_TYPE;
}

// builtin.Operator 的**符号表元组**（22 项按固定枚举顺序）。
// 缓存于 ctx->operatorSymbols：builtin 模块 init 时填充；未命中（手工构造的上下文 /
// 旧路径）则经 ctx->builtins 解析一次并回填——幂等，纯查询，**不改 ctx->exception**。
static biu_ptr ops_operator_symbols(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->operatorSymbols != NULL)
        return ctx->operatorSymbols;
    biu_ptr enumPtr = biu_builtin_var(ctx, "Operator");
    if (enumPtr == NULL || ((biu_object *)enumPtr)->head.type != GC_TYPE_OBJECT)
        return NULL;
    if (((biu_object *)enumPtr)->extendType != BIU_ENUM_EXTEND_TYPE)
        return NULL;
    biu_ptr symsPtr = biu_slot_ptr(((biu_object *)enumPtr)->body[BIU_ENUM_SYMBOLS_FIELD]);
    if (symsPtr == NULL || ((biu_object *)symsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    ctx->operatorSymbols = symsPtr; // 经 builtin module closure 可达，缓存的只是指针
    return symsPtr;
}

// op 命中的局部索引（0..5）；非六比较符之一 / NULL → -1。
// 比较的对象是缓存符号表里的**同一个对象**（指针比较），不做任何名字匹配。
static int ops_cmp_kind(runtime_ctx *ctx, biu_ptr op)
{
    biu_ptr symsPtr = ops_operator_symbols(ctx);
    if (symsPtr == NULL)
        return -1;
    const biu_tuple *syms = (const biu_tuple *)symsPtr;
    const biu_ptr sym = (biu_ptr)biu_slot_ptr(op);
    if (sym == NULL)
        return -1;
    for (size_t i = 0; i < OPS_CMP_COUNT; i++)
    {
        const size_t pos = (size_t)ops_cmp_table[i].enumPos;
        if (pos < syms->size && (biu_ptr)biu_slot_ptr(syms->value[pos]) == sym)
            return i;
    }
    return -1;
}

// builtin.Operator 的**符号量按枚举位置直取**（ops.h §8）：一次索引 + 边界/种类校验，
// 无名字遍历——枚举顺序是 builtin 模块的固定约定（见 ops.h §8 的位置表）。
biu_ptr biu_op_symbol_at(runtime_ctx *ctx, biu_op_pos enumPos)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    biu_ptr symsPtr = ops_operator_symbols(ctx);
    if (symsPtr == NULL)
    {
        ops_error(ctx); // builtin 未注册 / Operator 缺失 / 符号表畸形
        return NULL;
    }
    const biu_tuple *syms = (const biu_tuple *)symsPtr;
    if (enumPos < 0 || (size_t)enumPos >= syms->size)
    {
        ops_error(ctx); // 枚举位置越界（生成代码传入了非法常量）
        return NULL;
    }
    biu_ptr symbol = (biu_ptr)biu_slot_ptr(syms->value[enumPos]);
    if (!ops_is_symbol(symbol))
    {
        ops_error(ctx); // 符号表项不是符号量（畸形枚举）
        return NULL;
    }
    return symbol;
}

biu_ptr biu_compare(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right)
{
    if (ctx == NULL)
        return NULL; // 无法置错（ops.h §4）
    op = biu_value_unwrap(op);
    left = biu_value_unwrap(left);
    right = biu_value_unwrap(right);

    // ---- 1. 校验 ----
    if (ctx->state == NULL || ctx->callerFrame == NULL)
    {
        ops_error(ctx); // 无法装配分派调用
        return NULL;
    }
    int kind = ops_cmp_kind(ctx, op);
    if (kind < 0)
    {
        ops_error(ctx); // 非六个比较运算符（含 Compare 自身 / 其它运算符 / 非符号量）
        return NULL;
    }
    const bool equality = kind == 4 || kind == 5;
    if (!equality && (left == NULL || right == NULL))
    {
        ops_error(ctx); // 排序比较恒为二元且在 None 上无定义
        return NULL;
    }
    bool truth = false;
    bool haveTruth = false;
    if (equality && (left == NULL || right == NULL))
    {
        const bool identical = (left == right);
        truth = kind == 4 ? identical : !identical;
        haveTruth = true;
    }
    else if (equality)
    {
        // 先只查询 Compare 是否可匹配；无匹配才按身份回退。查询 / 匹配置错时不回退。
        bool queryError = false;
        const bool matched = biu_op_has_impl(ctx, BIU_OP_IDX_COMPARE, left, right, &queryError);
        if (queryError)
        {
            if (ctx->exception == NULL)
                ops_error(ctx);
            return NULL;
        }
        if (!matched)
        {
            const bool identical = (left == right);
            truth = kind == 4 ? identical : !identical;
            haveTruth = true;
        }
    }

    if (!haveTruth)
    {
        // ---- 2. 取 Compare 运算符符号（builtin.Operator 位置 20，常量索引）----
        biu_ptr compareSym = biu_op_symbol_at(ctx, BIU_OP_POS_COMPARE);
        if (compareSym == NULL)
        {
            ops_error(ctx); // builtin 未注册 / 枚举缺失 / Compare 位置非法
            return NULL;
        }

        // ---- 3. 分派（type_sys.md §5.2.2：左表优先 → 逆序匹配 → 反射右表）----
        biu_ptr result = biu_call_op(ctx, compareSym, left, right);
        if (result == NULL)
        {
            if (ctx->exception == NULL)
                ops_error(ctx); // 下游只置不清；此处兜底
            return NULL;
        }

        // ---- 4. 推导：Compare 结果须为 builtin.Int，符号即其载荷 size 的符号 ----
        //（载荷 = 带符号 limb 数 + 幅值，size 的符号就是数值符号——无需大整数算术，
        //  见 docs/runtime/bigint.md §3；推导期临时 pin 结果防悬垂）
        pinGCItem(ctx->state, result);
        const biu_int_impl *impl = biu_int_impl_of(ctx, result);
        int sign = 0;
        if (impl != NULL)
            sign = (impl->size > 0) - (impl->size < 0);
        unpinGCItem(result);
        if (impl == NULL)
        {
            if (ctx->exception == NULL)
                ops_error(ctx); // 非 builtin.Int / 载荷非法（biu_int_impl_of 已置错）
            return NULL;
        }

        switch (kind)
        {
        case 0: // LT
            truth = sign < 0;
            break;
        case 1: // LE
            truth = sign <= 0;
            break;
        case 2: // GT
            truth = sign > 0;
            break;
        case 3: // GE
            truth = sign >= 0;
            break;
        case 4: // EQ
            truth = sign == 0;
            break;
        default: // NEQ（kind == 5）
            truth = sign != 0;
            break;
        }
        haveTruth = true;
    }

    // ---- 5. 布尔结果（builtin.Bool 的两个符号量）----
    biu_ptr boolSym = biu_builtin_var(ctx, truth ? "True" : "False");
    if (boolSym == NULL)
    {
        ops_error(ctx); // builtin 未注册 / 缺 True / False 变量
        return NULL;
    }
    return boolSym;
}

// ---- scope 定义与字符串字面量（ops.h §7：import 语句的代码生成支撑）----

biu_bytes *biu_bytes_new(runtime_ctx *ctx, const char *data, size_t len, bool pin)
{
    if (ctx == NULL)
        return NULL; // 无法置错（ops.h §4）
    if (ctx->state == NULL || (data == NULL && len != 0))
    {
        ops_error(ctx);
        return NULL;
    }
    biu_bytes *bytes = createGCBytes(ctx->state, pin, len);
    if (bytes == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    if (len != 0)
        memcpy(bytes->value, data, len);
    return bytes;
}

// ---- 模块变量环境预分配（ops.h §7）----
//
// 模块初始化入口在所有顶层定义/绑定之前调用：分配一个足以容纳预扫描全部模块槽位的
// closure，后续定义只填空槽。这样顶层函数/类在定义点保存的 closure 指针不会随模块
// 变量增加而失效；未初始化槽保持 NULL（不是 None 值，也不会伪造 var_desc）。
bool biu_scope_reserve(runtime_ctx *ctx, biu_ptr module, size_t slots)
{
    if (ctx == NULL)
        return false;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return false;
    }
    if (module == NULL || ((biu_object *)module)->head.type != GC_TYPE_OBJECT || !ops_is_module(module))
    {
        ops_error(ctx); // 目标须为 module 对象
        return false;
    }
    if (slots > SIZE_MAX - (size_t)BIU_CLOSURE_VAR_BASE)
    {
        ops_error(ctx); // 槽数溢出
        return false;
    }
    const size_t desiredSize = (size_t)BIU_CLOSURE_VAR_BASE + slots;
    biu_object *mod = (biu_object *)module;
    biu_ptr oldPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    biu_tuple *old = NULL;
    if (oldPtr != NULL)
    {
        if (((biu_object *)oldPtr)->head.type != GC_TYPE_TUPLE)
        {
            ops_error(ctx); // 变量环境畸形
            return false;
        }
        old = (biu_tuple *)oldPtr;
        if (old->size >= desiredSize)
            return true; // 容量足够：保持同一 closure（no-op）
    }
    if (old == NULL && slots == 0)
        return true; // 没有模块变量槽、也没有既有环境：保持 body[1] 为空（既有布局）
    biu_tuple *reserved = createGCTuple(ctx->state, /*pin=*/true, desiredSize);
    if (reserved == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    if (old != NULL)
    {
        // 保留父槽（value[0]）与已有变量槽（含空槽）；新容量尾部由 createGCTuple 清零。
        for (size_t i = 0; i < old->size; i++)
            reserved->value[i] = old->value[i];
    }
    object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)reserved, FIELD_TAG_COMMON);
    unpinGCItem(reserved); // 已挂接到 module；env 由模块可达
    return true;
}

// ---- 变量环境追加的公共实现（ops.h §7）----
//
// biu_scope_define（import 绑定）与 biu_scope_var_def（模块级 let / const）共用：
// 校验目标 / 名字 / 同名冲突 → 优先写第一个空槽；没有空槽时才重建更长的 closure 元组
// 并追加新 var_desc。两者只在「类型槽来源 + 是否执行约束检查」上不同（checkType）。
static bool ops_scope_append(runtime_ctx *ctx, biu_ptr module, biu_ptr name, biu_ptr type,
                             biu_ptr value, bool isConst, bool checkType)
{
    if (ctx == NULL)
        return false;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return false;
    }
    // 目标须为 module 对象；名字须为非空 biu_bytes
    if (module == NULL || ((biu_object *)module)->head.type != GC_TYPE_OBJECT || !ops_is_module(module))
    {
        ops_error(ctx);
        return false;
    }
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES || ((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx);
        return false;
    }
    biu_object *mod = (biu_object *)module;
    // 类型约束检查（仅变量定义路径）：一律 biu_obj_is_type，**不做** type == NULL → Any
    // 的特判——NULL 保持本义 = builtin.None（只允许 None），省略约束时由生成代码显式传
    // builtin.Any（layout.h / docs/grammar/var.md §5）。
    if (checkType)
    {
        if (!biu_apply_type_constraint(ctx, &value, type))
            return false; // error 已置；初始化值不满足约束
    }
    // 同名已定义 → 拒绝（模块 closure 内一个名字只能有一条 var_desc；ops.h §7）
    if (ops_module_var_find(mod, name) != NULL)
    {
        ops_error(ctx);
        return false;
    }
    // 现有变量环境（body[1]，可为 NULL = 尚未定义任何变量）
    biu_ptr oldPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    biu_tuple *old = NULL;
    if (oldPtr != NULL)
    {
        if (((biu_object *)oldPtr)->head.type != GC_TYPE_TUPLE)
        {
            ops_error(ctx); // 变量环境畸形
            return false;
        }
        old = (biu_tuple *)oldPtr;
    }
    const size_t oldSize = old != NULL ? old->size : 0;
    // 先寻找预分配 closure 中的第一个空变量槽（父槽之后的 NULL / 未填槽）。
    size_t emptySlot = SIZE_MAX;
    if (old != NULL)
    {
        for (size_t i = (size_t)BIU_CLOSURE_VAR_BASE; i < old->size; ++i)
        {
            if (biu_slot_ptr(old->value[i]) == NULL)
            {
                emptySlot = i;
                break;
            }
        }
    }
    biu_tuple *vd = biu_var_create(ctx->state, /*pin=*/true);
    if (vd == NULL)
    {
        ops_error(ctx);
        return false;
    }
    // var_desc 三槽（layout.h）：名字写入即相互保活（layout.md §4）
    vd->value[BIU_VAR_NAME_FIELD] = name;
    // 类型约束槽：由调用方给出（变量定义 = 源码约束或生成代码显式填的 Any；import 绑定 =
    // 该路径自己取的 builtin.Any）。**不是**把 NULL 当 Any——NULL 恒为 builtin.None。
    vd->value[BIU_VAR_TYPE_FIELD] = type;
    vd->value[BIU_VAR_VALUE_FIELD] =
        (biu_ptr)biu_field_create(value, isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    if (emptySlot != SIZE_MAX)
    {
        // 预分配的稳定 closure：原位填入，body[1] 指针不变（函数/类保存的引用继续有效）。
        old->value[emptySlot] = (biu_ptr)vd;
        unpinGCItem(vd);
        return true;
    }
    // 没有空槽：保持旧的追加语义——旧元素逐个保留（含已有 tag 与 value[0] 的父 closure），
    // 末尾追加新 var_desc。closure 布局见 layout.h：value[0] = 父 closure、
    // value[BIU_CLOSURE_VAR_BASE..] = var_desc —— 故变量追加位置恒 >= BIU_CLOSURE_VAR_BASE
    //（旧环境缺失或过短时补到基准位，绝不写进父槽）。
    const size_t baseSize = oldSize > (size_t)BIU_CLOSURE_VAR_BASE ? oldSize : (size_t)BIU_CLOSURE_VAR_BASE;
    biu_tuple *vars = createGCTuple(ctx->state, /*pin=*/true, baseSize + 1);
    if (vars == NULL)
    {
        unpinGCItem(vd);
        ops_error(ctx); // OOM
        return false;
    }
    for (size_t i = 0; i < oldSize; i++)
        vars->value[i] = old->value[i]; // 含 value[0]（父 closure）原样搬运
    vars->value[baseSize] = (biu_ptr)vd;
    object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)vars, FIELD_TAG_COMMON); // 挂接 → 模块可达
    unpinGCItem(vd);
    unpinGCItem(vars);
    return true;
}

// import 绑定（ops.h §7）：无源码级约束语法 → 类型槽填 builtin.Any，且**不做**约束检查。
// 理由：绑定值可为任意对象（module / 变量值），且 builtin 锚点缺失时须能降级（该路径
// 不产生可诊断的语义错误）。锚点不可用时类型槽留 NULL（= builtin.None，无人依赖）。
bool biu_scope_define(runtime_ctx *ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst)
{
    return ops_scope_append(ctx, module, name, biu_builtin_var_at(ctx, BIU_BUILTIN_ANY), value,
                            isConst, /*checkType=*/false);
}

// 变量定义（ops.h §7 / docs/grammar/var.md §2）：模块级 `let` / `const` 落模块 closure，
// 类型约束槽由调用方给出并**执行**检查（省略约束时调用方已显式传 builtin.Any）。
bool biu_scope_var_def(runtime_ctx *ctx, biu_ptr module, biu_ptr name,
                       biu_ptr type, biu_ptr value, bool isConst)
{
    return ops_scope_append(ctx, module, name, type, value, isConst, /*checkType=*/true);
}

// ---- 7.1 变量按编译期位置直取（ops.h §7，docs/grammar/exp.md §9.8）----
//
// 词法作用域的运行期形态 = closure 链：closure[0] 指向上层作用域的 closure
//（layout.h）。名字只在编译期用于解析，运行期只认槽号。

// 函数对象 → 原始函数描述对象（类型特化的描述对象穿透到 raw，与 biu_call 步骤 2 同款）。
// 非函数对象 / 描述对象畸形 → NULL（**不置错**：让调用方决定错误语义）。
static biu_object *ops_func_desc_of(biu_object *fnObj)
{
    if (fnObj == NULL || fnObj->head.type != GC_TYPE_OBJECT || fnObj->extendType != 0)
        return NULL; // 类型对象自身 / 非对象
    if (fnObj->type == NULL || ((biu_object *)fnObj->type)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *desc = (biu_object *)fnObj->type;
    if (desc->extendType == BIU_FUNC_EXTEND_TYPE)
        return desc;
    if (desc->extendType == BIU_TYPE_SPEC_EXTEND_TYPE && desc->size > BIU_TYPE_SPEC_RAW_FIELD)
    {
        biu_ptr rawPtr = biu_slot_ptr(desc->body[BIU_TYPE_SPEC_RAW_FIELD]);
        if (rawPtr == NULL || ((biu_object *)rawPtr)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)rawPtr)->extendType != BIU_FUNC_EXTEND_TYPE)
            return NULL;
        return (biu_object *)rawPtr;
    }
    return NULL;
}

biu_ptr biu_callee_self(runtime_ctx *ctx, biu_ptr callee)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // 非对象
        return NULL;
    }
    biu_object *fn = (biu_object *)callee;
    if (ops_func_desc_of(fn) == NULL)
    {
        ops_error(ctx); // 不是函数对象（module / class / 类型对象等）
        return NULL;
    }
    if (fn->size <= BIU_FUNC_OBJ_SELF_FIELD)
    {
        ops_error(ctx); // 函数对象缺少 self 槽
        return NULL;
    }
    return biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_FIELD]); // NULL = builtin.None，合法
}

biu_ptr biu_callee_closure(runtime_ctx *ctx, biu_ptr callee)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // 非对象
        return NULL;
    }
    if (!ops_is_module(callee))
    {
        // class：定义处 closure 在 body[BIU_CLASS_CLOSURE_FIELD]（类型参数默认 thunk 用）。
        if (((biu_object *)callee)->extendType == BIU_CLASS_EXTEND_TYPE)
        {
            if (((biu_object *)callee)->size <= BIU_CLASS_CLOSURE_FIELD)
            {
                ops_error(ctx); // class 缺 closure 槽
                return NULL;
            }
            return biu_slot_ptr(((biu_object *)callee)->body[BIU_CLASS_CLOSURE_FIELD]);
        }
        // 函数描述对象：定义处 closure 记在 BIU_FUNC_CLOSURE_FIELD。
        // 函数对象：经描述对象读取（ops_func_desc_of）。NULL = 定义处无 closure，合法。
        biu_object *desc = ((biu_object *)callee)->extendType == BIU_FUNC_EXTEND_TYPE
                               ? (biu_object *)callee
                               : ops_func_desc_of((biu_object *)callee);
        if (desc == NULL || desc->size <= BIU_FUNC_CLOSURE_FIELD)
        {
            ops_error(ctx); // 非函数对象 / 描述对象无 closure 槽（实例等）
            return NULL;
        }
        return biu_slot_ptr(desc->body[BIU_FUNC_CLOSURE_FIELD]);
    }
    // module 的 __closure = 模块作用域 closure（import 执行期间会被替换 → 每次重新读）
    return biu_slot_ptr(((biu_object *)callee)->body[BIU_MODULE_VARS_FIELD]);
}

// closure 结构校验（biu_tuple）；失败置错并返回 NULL。
static biu_tuple *ops_closure_tuple(runtime_ctx *ctx, biu_ptr closure)
{
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *t = (biu_tuple *)closure;
    if (t->size < (size_t)BIU_CLOSURE_VAR_BASE)
    {
        ops_error(ctx); // 至少含父槽
        return NULL;
    }
    return t;
}

biu_ptr biu_closure_var_at(runtime_ctx *ctx, biu_ptr closure, size_t index)
{
    if (ctx == NULL)
        return NULL;
    biu_tuple *t = ops_closure_tuple(ctx, closure);
    if (t == NULL)
        return NULL;
    if (index > SIZE_MAX - (size_t)BIU_CLOSURE_VAR_BASE)
    {
        ops_error(ctx); // 偏移溢出防护
        return NULL;
    }
    const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + index;
    if (slot >= t->size)
    {
        ops_error(ctx); // 槽越界（生成代码与编译期分配不一致）
        return NULL;
    }
    biu_ptr vdPtr = t->value[slot];
    if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 槽未填充 / 非 var_desc
        return NULL;
    }
    biu_tuple *vd = (biu_tuple *)vdPtr;
    if (vd->size != BIU_VAR_SIZE)
    {
        ops_error(ctx); // var_desc 畸形（约定恒 3 槽：名 / 类型约束 / 值）
        return NULL;
    }
    // 值槽可能带 field tag（const 绑定），此处归一化
    return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
}

biu_ptr biu_closure_parent(runtime_ctx *ctx, biu_ptr closure)
{
    if (ctx == NULL)
        return NULL;
    biu_tuple *t = ops_closure_tuple(ctx, closure);
    if (t == NULL)
        return NULL;
    return t->value[BIU_CLOSURE_PARENT_FIELD]; // NULL = 链根，合法
}

// ---- 8. 栈帧生命周期与求值栈（ops.h §8）----
//
// 求值栈 = 帧的临时槽（layout.md §2.5）：槽号是编译期常量（帧容量按语句内槽位峰值
// 规划），运行期只做边界校验。错误纪律：本组函数只置不清 ctx->exception（§8 说明）。

// 帧内第 slot 个临时槽的位置；frame 非法 / 越界 → NULL（调用方置错）。
static biu_ptr *ops_frame_slot(biu_ptr frame, size_t slot)
{
    if (frame == NULL || ((biu_object *)frame)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *f = (biu_tuple *)frame;
    if (slot > SIZE_MAX - BIU_FRAME_VAR_BASE) // 偏移溢出防护
        return NULL;
    size_t index = BIU_FRAME_VAR_BASE + slot;
    if (index >= f->size)
        return NULL;
    return &f->value[index];
}

biu_ptr biu_frame_current(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    return (biu_ptr)ctx->callerFrame;
}

biu_ptr biu_frame_enter(runtime_ctx *ctx, size_t extraSlots)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL || ctx->callerFrame == NULL)
    {
        ops_error(ctx); // 无 GC 上下文 / 无调用方帧（无法挂链）
        return NULL;
    }
    if (extraSlots > SIZE_MAX - BIU_FRAME_VAR_BASE)
    {
        ops_error(ctx); // 容量溢出
        return NULL;
    }
    biu_tuple *caller = ctx->callerFrame;
    biu_tuple *frame = biu_frame_create(ctx->state, /*pin=*/false, BIU_FRAME_VAR_BASE + extraSlots);
    if (frame == NULL)
    {
        ops_error(ctx); // OOM / 状态非法
        return NULL;
    }
    // 挂链：caller->value[BIU_FRAME_NEXT] = 本帧 → 经 pin 的底部帧可达（layout.md §2.3/§2.4）
    biu_frame_link(caller, frame);
    ctx->callerFrame = frame; // 本帧成为「当前帧」（嵌套调用在被调方继续下行）
    return (biu_ptr)frame;
}

void biu_frame_leave(runtime_ctx *ctx, biu_ptr callerFrame)
{
    if (ctx == NULL)
        return;
    biu_debug_frame_leave(ctx); // 调试构建：在当前帧退出前弹出调试帧栈
    biu_tuple *caller = (biu_tuple *)callerFrame;
    if (caller != NULL && caller->head.type == GC_TYPE_TUPLE)
        biu_frame_unlink(caller); // 断链：本帧失去唯一可达路径 → 交 GC（layout.md §2.3）
    ctx->callerFrame = caller;    // 还原为调用方帧
}

void biu_frame_push(runtime_ctx *ctx, biu_ptr frame, size_t slot, biu_ptr value)
{
    if (ctx == NULL)
        return;
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx); // 非帧 / 槽越界（帧容量按峰值规划，越界即生成代码与规划不一致）
        return;
    }
    *cell = value; // 新对象一经写入即经帧（及其可达链）可达
}

biu_ptr biu_frame_read(runtime_ctx *ctx, biu_ptr frame, size_t slot)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    return *cell; // NULL（builtin.None）是合法内容，不置错
}

biu_ptr biu_frame_pop(runtime_ctx *ctx, biu_ptr frame, size_t slot)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr value = *cell;
    *cell = NULL; // 抛出：槽立即复用、清掉的引用交 GC
    return value;
}

// ---- 8.1 变量定义与按槽读取（ops.h §7.2，docs/grammar/var.md §5/§6）----
//
// 帧变量槽（[frameVarBase, …) 段）放 var_desc 指针；求值栈暂存槽放裸值。两段以编译期
// 常量 frameVarBase 分界，运行期不区分、只按槽号访问（编译期已规划好，此处只做边界校验）。

// 槽内 var_desc 校验：非 NULL、biu_tuple、且恒 3 槽（名 / 类型约束 / 值）；失败返回 NULL。
static biu_tuple *ops_var_desc_of(runtime_ctx *ctx, biu_ptr raw)
{
    if (raw == NULL || ((biu_object *)raw)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 槽未填充 / 非 var_desc
        return NULL;
    }
    biu_tuple *vd = (biu_tuple *)raw;
    if (vd->size != BIU_VAR_SIZE)
    {
        ops_error(ctx); // var_desc 畸形（约定恒 3 槽）
        return NULL;
    }
    return vd;
}

bool biu_var_def(runtime_ctx *ctx, biu_ptr frame, size_t slot,
                 biu_ptr name, biu_ptr type, biu_ptr value, bool isConst)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx); // 非帧 / 槽越界（帧容量按编译期规划，越界即生成代码与规划不一致）
        return false;
    }
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // 变量名须为 biu_bytes
        return false;
    }
    // 类型约束：**不做 type == NULL → Any 的特判**。NULL 保持本义 = builtin.None
    //（「只允许 None」的约束）；省略约束时由生成代码显式传 builtin.Any（layout.h /
    // var.md §5）。值 NULL（None）对任意 type 恒真（type_sys.h §14），故 `let x: Int`
    // 合法；type NULL 时仅值为 NULL 才通过，故 `let x: None = 1` 置错。
    // 接口类型约束在这里附加透明视图；非接口约束移除已有视图。
    if (!biu_apply_type_constraint(ctx, &value, type))
        return false;
    biu_tuple *vd = biu_var_create(ctx->state, /*pin=*/true);
    if (vd == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    vd->value[BIU_VAR_NAME_FIELD] = name;
    vd->value[BIU_VAR_TYPE_FIELD] = type;
    vd->value[BIU_VAR_VALUE_FIELD] =
        (biu_ptr)biu_field_create(value, isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    *cell = (biu_ptr)vd; // 写入帧槽即经帧（及 ctx->callerFrame 可达链）保活
    unpinGCItem(vd);
    return true;
}

biu_ptr biu_frame_var_value(runtime_ctx *ctx, biu_ptr frame, size_t slot)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *vd = ops_var_desc_of(ctx, *cell);
    if (vd == NULL)
        return NULL; // error 已置
    return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]); // 值槽可能带 tag，此处归一化
}

biu_ptr biu_frame_closure(runtime_ctx *ctx, biu_ptr frame)
{
    if (ctx == NULL)
        return NULL;
    if (frame == NULL || ((biu_object *)frame)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *f = (biu_tuple *)frame;
    if (f->size <= (size_t)BIU_FRAME_CLOSURE)
    {
        ops_error(ctx);
        return NULL;
    }
    return f->value[BIU_FRAME_CLOSURE]; // NULL = 本函数未创建自己的 closure（合法）
}

biu_ptr biu_frame_open_closure(runtime_ctx *ctx, biu_ptr frame, biu_ptr parent, size_t slots)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (frame == NULL || ((biu_object *)frame)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *f = (biu_tuple *)frame;
    if (f->size <= (size_t)BIU_FRAME_CLOSURE)
    {
        ops_error(ctx);
        return NULL;
    }
    // pin：创建后到写入帧之间不持有别的引用（本函数内无分配，但 pin 保证契约不依赖该细节）
    biu_tuple *closure = biu_closure_create_with_parent(ctx->state, /*pin=*/true, slots, parent);
    if (closure == NULL)
    {
        ops_error(ctx); // OOM / 容量溢出
        return NULL;
    }
    f->value[BIU_FRAME_CLOSURE] = (biu_ptr)closure; // 挂到帧 → 经帧链可达
    unpinGCItem(closure);
    return (biu_ptr)closure;
}

// `biu_op_symbol_at` 的定义在 §6（比较协议）附近——与 `ops_cmp_kind` 共用符号表缓存。

// ---- 9. 求值支撑原语（ops.h §9；契约见头注释）----
//
// 错误纪律同 §8（只置不清）。GC：本组会分配，返回的新对象由生成代码立即 push 进帧槽
//（docs/runtime/layout.md §2.5），故「返回后到下一次分配前」不会再发生 GC 判定问题。

biu_tuple *biu_tuple_new(runtime_ctx *ctx, size_t size)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_tuple *tuple = createGCTuple(ctx->state, /*pin=*/false, size); // 槽位全 NULL
    if (tuple == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    return tuple;
}

void biu_tuple_set(runtime_ctx *ctx, biu_ptr tuple, size_t index, biu_ptr value)
{
    if (ctx == NULL)
        return;
    if (tuple == NULL || ((biu_object *)tuple)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 非元组
        return;
    }
    biu_tuple *t = (biu_tuple *)tuple;
    if (index >= t->size)
    {
        ops_error(ctx); // 越界（生成代码按元素数规划槽位，越界即生成侧缺陷）
        return;
    }
    t->value[index] = value;
}

biu_ptr biu_self_type_var(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr typeVar = biu_builtin_var(ctx, "TypeVar");
    if (typeVar == NULL || ((biu_object *)typeVar)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / TypeVar 锚点缺失
        return NULL;
    }
    biu_object *selfVar = createGCObject(ctx->state, /*pin=*/false, typeVar, NULL, 1);
    if (selfVar == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    // 名字槽保持 createGCObject 的零初始化（NULL）→ 不带名字的 type_var = Self
    //（type_sys.md §8.1；biu_is_self_type 对「无名字槽 / NULL / 空 bytes」均判真）
    return (biu_ptr)selfVar;
}

biu_ptr biu_self_type_value(runtime_ctx *ctx, biu_ptr callee)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    // 只有函数对象才读取 Self 上下文槽；普通实例/类型对象传入时按无上下文处理。
    biu_ptr fnPtr = biu_value_unwrap(callee);
    if (fnPtr != NULL && ((biu_object *)fnPtr)->head.type == GC_TYPE_OBJECT &&
        ops_func_desc_of((biu_object *)fnPtr) != NULL)
    {
        biu_ptr selfSource = biu_func_obj_self_source(fnPtr);
        if (selfSource != NULL)
        {
            biu_ptr selfClass = biu_self_type_of(selfSource);
            if (selfClass != NULL)
                return selfClass;
        }
    }
    return biu_self_type_var(ctx);
}

// 函数 / 类特化辅助：type_spec 的最内层实参表（不做分配）。
static biu_tuple *ops_spec_innermost_layer(biu_object *spec)
{
    if (spec == NULL || spec->head.type != GC_TYPE_OBJECT ||
        spec->extendType != BIU_TYPE_SPEC_EXTEND_TYPE ||
        spec->size <= BIU_TYPE_SPEC_ARGS_FIELD)
        return NULL;
    biu_ptr layersPtr = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    if (layersPtr == NULL || ((biu_object *)layersPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *layers = (biu_tuple *)layersPtr;
    if (layers->size == 0)
        return NULL;
    biu_ptr innerPtr = layers->value[layers->size - 1];
    if (innerPtr == NULL || ((biu_object *)innerPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    return (biu_tuple *)innerPtr;
}

static bool ops_is_type_var_value(biu_ptr value)
{
    return value != NULL && ((biu_object *)value)->head.type == GC_TYPE_OBJECT &&
           ((biu_object *)value)->extendType == BIU_TYPE_VAR_EXTEND_TYPE;
}

biu_ptr biu_named_type_var(runtime_ctx *ctx, biu_ptr name, bool pin)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx); // 名字须为非空 biu_bytes
        return NULL;
    }
    biu_ptr typeVar = biu_builtin_var(ctx, "TypeVar");
    if (typeVar == NULL || ((biu_object *)typeVar)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / TypeVar 锚点缺失
        return NULL;
    }
    biu_object *var = createGCObject(ctx->state, pin, typeVar, NULL, 1);
    if (var == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    var->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    object_set_field(var, BIU_TYPE_VAR_NAME_FIELD, name, FIELD_TAG_COMMON);
    return (biu_ptr)var;
}

biu_ptr biu_gc_unpin(runtime_ctx *ctx, biu_ptr value)
{
    (void)ctx;
    if (value != NULL)
        unpinGCItem(value); // gc.h 的宏没有可链接符号；这个原语供生成 IR 调用
    return value;
}

biu_ptr biu_func_type_arg(runtime_ctx *ctx, biu_ptr callee, int64_t index)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr fnPtr = biu_value_unwrap(callee);
    if (fnPtr == NULL || ((biu_object *)fnPtr)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)fnPtr)->extendType != 0)
    {
        ops_error(ctx); // callee 必须为函数对象
        return NULL;
    }
    biu_object *fn = (biu_object *)fnPtr;
    if (ops_func_desc_of(fn) == NULL || fn->type == NULL ||
        ((biu_object *)fn->type)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)fn->type)->extendType != BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        ops_error(ctx); // 未特化函数 / 非函数对象没有函数自身类型实参
        return NULL;
    }
    biu_tuple *layer = ops_spec_innermost_layer((biu_object *)fn->type);
    if (layer == NULL || index < 0 || (uint64_t)index >= layer->size)
    {
        ops_error(ctx); // 特化实参下标越界
        return NULL;
    }
    biu_ptr arg = biu_slot_ptr(layer->value[(size_t)index]);
    if (arg == NULL || ops_is_type_var_value(arg))
    {
        ops_error(ctx); // 实参缺失 / 仍为占位符
        return NULL;
    }
    return arg;
}

biu_ptr biu_class_type_arg(runtime_ctx *ctx, biu_ptr context, int64_t index)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    context = biu_value_unwrap(context);
    biu_object *classEnv = biu_class_env_of(context);
    if (classEnv == NULL || classEnv->extendType != BIU_TYPE_SPEC_EXTEND_TYPE ||
        biu_class_of((biu_ptr)classEnv) == NULL)
    {
        ops_error(ctx); // 未特化类 / 非类上下文没有类类型实参
        return NULL;
    }
    biu_tuple *layer = ops_spec_innermost_layer(classEnv);
    if (layer == NULL || index < 0 || (uint64_t)index >= layer->size)
    {
        ops_error(ctx); // 类特化实参下标越界
        return NULL;
    }
    biu_ptr arg = biu_slot_ptr(layer->value[(size_t)index]);
    if (arg == NULL || ops_is_type_var_value(arg))
    {
        ops_error(ctx); // 实参缺失 / 仍为占位符
        return NULL;
    }
    return arg;
}

biu_ptr biu_callee_self_context(runtime_ctx *ctx, biu_ptr callee)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr fnPtr = biu_value_unwrap(callee);
    if (fnPtr == NULL || ((biu_object *)fnPtr)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)fnPtr)->extendType != 0 || ops_func_desc_of((biu_object *)fnPtr) == NULL)
    {
        ops_error(ctx); // callee 必须为函数对象
        return NULL;
    }
    // 普通函数两槽为空 → NULL（调用方按无类上下文处理）；类方法 / 该实例方法返回
    // self_type / self。
    return biu_func_obj_self_source(fnPtr);
}

biu_ptr biu_func_type_new(runtime_ctx *ctx, biu_ptr param_types, biu_ptr ret_type)
{
    if (ctx == NULL)
        return NULL;
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr funcMeta = biu_builtin_var(ctx, "Func");
    if (funcMeta == NULL || ((biu_object *)funcMeta)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / Func 锚点缺失
        return NULL;
    }
    if (param_types == NULL || ((biu_object *)param_types)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 参数类型表须为元组（可为空元组）
        return NULL;
    }
    biu_tuple *paramTypes = (biu_tuple *)param_types;
    for (size_t i = 0; i < paramTypes->size; i++)
    {
        if (!biu_is_type_object(paramTypes->value[i]))
        {
            ops_error(ctx); // 参数类型不是类型对象
            return NULL;
        }
    }
    if (!biu_is_type_object(ret_type))
    {
        ops_error(ctx); // 返回类型不是类型对象
        return NULL;
    }
    // 参数描述对象（docs/type_sys.md §4）：stride 3 = 名字 / 类型 / 默认值工厂。
    // 参数无名称（文法层 FuncType 的参数不带名字）→ 名字槽 NULL；无默认值 → 槽 NULL。
    size_t count = paramTypes->size;
    biu_tuple *argDesc = createGCTuple(ctx->state, /*pin=*/false, count * BIU_PARAM_STRIDE);
    if (argDesc == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    for (size_t i = 0; i < count; i++)
    {
        argDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = NULL;
        argDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = paramTypes->value[i];
        argDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = NULL;
    }
    // 函数描述对象（docs/type_sys.md §2）：6 槽；特化参数描述与函数指针留空 =
    // 无泛型参数、无实现（不可调用，biu_call 报「函数指针缺失」）。
    biu_object *desc = createGCObject(ctx->state, /*pin=*/false, funcMeta, NULL, 6);
    if (desc == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)argDesc, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, ret_type, FIELD_TAG_COMMON);
    return (biu_ptr)desc;
}

// keepRef = true → 走 `biu_call_keep_ref`（**不解 ref**）；false → `biu_call`（解）。
// class / type_spec 分支走 `biu_new`（实例化产物不是 ref，两条路径一致）。
static biu_ptr biu_invoke_impl(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs,
                               bool keepRef)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL || ctx->callerFrame == NULL)
    {
        ops_error(ctx); // 无法装配调用
        return NULL;
    }
    if (callee == NULL)
    {
        ops_error(ctx); // 被调对象缺失
        return NULL;
    }
    callee = biu_value_unwrap(callee);
    // 分派：class / class 的 type_spec → 实例化；其余 → 函数调用。
    // biu_class_of 的判定与 biu_new 的前置校验一致（type_sys.c：class → 自身、
    // type_spec → 其 raw class（仅 raw 为 class 时非 NULL）、其余 → NULL）。
    if (biu_class_of(callee) != NULL)
        return biu_new(ctx, callee, args, kwargs);
    return keepRef ? biu_call_keep_ref(ctx, callee, args, kwargs)
                   : biu_call(ctx, callee, args, kwargs);
}

biu_ptr biu_invoke(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    return biu_invoke_impl(ctx, callee, args, kwargs, /*keepRef=*/false);
}

biu_ptr biu_invoke_keep_ref(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    return biu_invoke_impl(ctx, callee, args, kwargs, /*keepRef=*/true);
}

// `builtin.Bool` 的两个符号量锚点（True / False）；锚点缺失 → 都返回 NULL。
static void ops_bool_anchors(runtime_ctx *ctx, biu_ptr *trueSym, biu_ptr *falseSym)
{
    *trueSym = biu_builtin_var(ctx, "True");
    *falseSym = biu_builtin_var(ctx, "False");
    if (*trueSym == NULL || *falseSym == NULL)
    {
        *trueSym = NULL;
        *falseSym = NULL;
    }
}

// 严格真值化：对象须恰是 True / False 锚点 → 1 / 0；否则 -1（调用方置错）。
static int ops_bool_truth(runtime_ctx *ctx, biu_ptr value)
{
    biu_ptr trueSym = NULL;
    biu_ptr falseSym = NULL;
    ops_bool_anchors(ctx, &trueSym, &falseSym);
    if (trueSym == NULL)
        return -1;
    value = biu_value_unwrap(value);
    if (biu_slot_ptr(value) == trueSym)
        return 1;
    if (biu_slot_ptr(value) == falseSym)
        return 0;
    return -1; // 非 builtin.Bool 值（不做隐式真值化）
}

biu_ptr biu_bool_is_type(runtime_ctx *ctx, biu_ptr obj, biu_ptr type)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr trueSym = NULL;
    biu_ptr falseSym = NULL;
    ops_bool_anchors(ctx, &trueSym, &falseSym);
    if (trueSym == NULL)
    {
        ops_error(ctx); // builtin 未注册 / Bool 符号缺失
        return NULL;
    }
    // 判定本身不置错（纯查询）；结果映射为符号量，不经 C bool 的返回 ABI。
    return biu_obj_is_type(ctx, (biu_ptr)biu_slot_ptr(obj), (biu_ptr)biu_slot_ptr(type)) ? trueSym : falseSym;
}

// `biu_bool_test`：严格真值化 → C bool。短路分支的真值条件（ops.h §9）。
bool biu_bool_test(runtime_ctx *ctx, biu_ptr value)
{
    if (ctx == NULL)
        return false; // 无法置错
    int truth = ops_bool_truth(ctx, value);
    if (truth < 0)
    {
        ops_error(ctx); // 非 builtin.Bool.True / False（不做隐式真值化）
        return false;
    }
    return truth != 0;
}

// `biu_bool_normalize`：确认 value 是 True / False 锚点并原样返回，否则置错返回 NULL。
biu_ptr biu_bool_normalize(runtime_ctx *ctx, biu_ptr value)
{
    if (ctx == NULL)
        return NULL;
    if (ops_bool_truth(ctx, value) < 0)
    {
        ops_error(ctx); // 短路分支的「结果」必须是 builtin.Bool
        return NULL;
    }
    return (biu_ptr)biu_slot_ptr(biu_value_unwrap(value)); // 归一化掉槽位 tag / 接口视图
}

// and / or / xor 的公共实现：两侧严格真值化 → 按 kind 组合 → 符号量。
//   kind 0 = and、1 = or、2 = xor
static biu_ptr ops_bool_logic(runtime_ctx *ctx, biu_ptr left, biu_ptr right, int kind)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr trueSym = NULL;
    biu_ptr falseSym = NULL;
    ops_bool_anchors(ctx, &trueSym, &falseSym);
    if (trueSym == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    int l = ops_bool_truth(ctx, left);
    if (l < 0)
    {
        ops_error(ctx); // 左操作数不是 builtin.Bool.True / False
        return NULL;
    }
    int r = ops_bool_truth(ctx, right);
    if (r < 0)
    {
        ops_error(ctx); // 右操作数不是 builtin.Bool.True / False
        return NULL;
    }
    int result = 0;
    switch (kind)
    {
    case 0:
        result = (l && r);
        break;
    case 1:
        result = (l || r);
        break;
    default:
        result = (l != r);
        break;
    }
    return result ? trueSym : falseSym;
}

biu_ptr biu_bool_and(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return ops_bool_logic(ctx, left, right, 0);
}

biu_ptr biu_bool_or(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return ops_bool_logic(ctx, left, right, 1);
}

biu_ptr biu_bool_xor(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return ops_bool_logic(ctx, left, right, 2);
}

// ---- §10：ref 对象（ops.h §10，docs/grammar/ref.md）----
//
// ref 是**值代理**：取值路径默认解 ref（调 getter），「保持 ref」由 refExp 的单参数
// 形式显式要求。解 ref 的产物必须是**值**——getter 再交出 ref 就是代理链无终点，
// 一律置错（ref.md §6 的不变量）。

biu_ptr biu_ref_new(runtime_ctx *ctx, biu_ptr getter, biu_ptr setter)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    // pin=false：与 biu_tuple_new 同一纪律——调用方（生成代码）立即存进帧槽保活。
    biu_ref *ref = createGCRef(ctx->state, /*pin=*/false, getter, setter);
    if (ref == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    return (biu_ptr)ref;
}

// 成员引用的 getter/setter 捕获读取：闭包槽 0 = 目标对象（可含 iface 视图），
// 槽 1 = 成员名 biu_bytes。闭包由 biu_member_ref_new 以 pin=true 构造，保存在
// getter/setter 函数对象中；目标对象因此随 ref 存活。
static bool ops_member_ref_capture(runtime_ctx *ctx, biu_ptr callee, biu_ptr *obj, biu_ptr *name)
{
    biu_ptr closure = biu_callee_closure(ctx, callee);
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)closure)->size < BIU_CLOSURE_VAR_BASE + 2)
    {
        ops_error(ctx);
        return false;
    }
    biu_tuple *c = (biu_tuple *)closure;
    *obj = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 0]);
    *name = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 1]);
    if (*name == NULL || ((biu_object *)*name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)*name)->size == 0)
    {
        ops_error(ctx);
        return false;
    }
    return true;
}

// getter：按名读取成员当前值（与普通成员读同一路径，默认解 ref）。
static biu_ptr ops_member_ref_get_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr obj = NULL;
    biu_ptr name = NULL;
    if (!ops_member_ref_capture(ctx, callee, &obj, &name))
        return NULL;
    return biu_get(ctx, obj, (biu_bytes *)name);
}

// setter：按普通成员写路径写回（const / 类型约束 / 只读目标 / 接口视图规则均复用）。
static biu_ptr ops_member_ref_set_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 1)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr value = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    biu_ptr obj = NULL;
    biu_ptr name = NULL;
    if (!ops_member_ref_capture(ctx, callee, &obj, &name))
        return NULL;
    biu_set(ctx, obj, (biu_bytes *)name, value);
    return NULL;
}

biu_ptr biu_member_ref_new(runtime_ctx *ctx, biu_ptr obj, biu_ptr name)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx); // 成员名须为非空 biu_bytes
        return NULL;
    }
    // 目标对象与成员名存入闭包原始槽（与 List/Dict Index ref 同款）；obj 原样捕获，
    // 若是 biu_iface 不解包，后续 get/set 仍从同一视图进入。
    biu_tuple *closure = biu_closure_create_with_parent(ctx->state, /*pin=*/true, 2, NULL);
    if (closure == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    closure->value[BIU_CLOSURE_VAR_BASE + 0] = obj;
    closure->value[BIU_CLOSURE_VAR_BASE + 1] = name;

    static const char getterName[] = "builtin.Member.__get";
    static const char setterName[] = "builtin.Member.__set";
    biu_ptr getterNameB = (biu_ptr)biu_bytes_new(ctx, getterName, sizeof(getterName) - 1, false);
    biu_ptr setterNameB = (biu_ptr)biu_bytes_new(ctx, setterName, sizeof(setterName) - 1, false);
    biu_ptr getterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&ops_member_ref_get_native);
    biu_ptr setterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&ops_member_ref_set_native);
    if (getterNameB == NULL || setterNameB == NULL || getterNative == NULL || setterNative == NULL)
    {
        unpinGCItem(closure);
        return NULL;
    }
    biu_tuple *setterArgs = createGCTuple(ctx->state, /*pin=*/true, BIU_PARAM_STRIDE);
    if (setterArgs == NULL)
    {
        unpinGCItem(closure);
        return NULL;
    }
    biu_ptr valueName = (biu_ptr)biu_bytes_new(ctx, "value", sizeof("value") - 1, false);
    if (valueName == NULL)
    {
        unpinGCItem(setterArgs);
        unpinGCItem(closure);
        return NULL;
    }
    setterArgs->value[BIU_PARAM_NAME_OFF] = valueName;
    setterArgs->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)biu_builtin_var(ctx, "Any");
    setterArgs->value[BIU_PARAM_DEFAULT_OFF] = NULL;
    biu_ptr anyType = (biu_ptr)biu_builtin_var(ctx, "Any");
    biu_ptr getter = biu_func_new(ctx, getterNameB, NULL, NULL, getterNative, anyType, (biu_ptr)closure);
    biu_ptr setter = biu_func_new(ctx, setterNameB, NULL, (biu_ptr)setterArgs, setterNative, anyType,
                                  (biu_ptr)closure);
    unpinGCItem(setterArgs);
    unpinGCItem(closure);
    if (getter == NULL || setter == NULL)
        return NULL;
    return biu_ref_new(ctx, getter, setter);
}

biu_ptr biu_ref_resolve(runtime_ctx *ctx, biu_ptr value)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    // 非 ref → 原样返回（幂等：解 ref 是取值路径的常规动作，不是「必须是 ref」的断言）
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_REF)
        return value;

    biu_ref *ref = (biu_ref *)value;
    if (ref->getter == NULL)
    {
        ops_error(ctx); // ref 没有 getter，无法取值
        return NULL;
    }
    // **keep_ref 变体**调用 getter：这样「getter 返回 ref」能被下面的检查显式捕获，
    // 而不会被 biu_call 自己的解 ref 静默穿透（只解一层，不递归）。
    biu_ptr result = biu_call_keep_ref(ctx, ref->getter, (biu_ptr)ctx->state->emptyTuple, NULL);
    if (ctx->exception != NULL)
        return NULL; // 调用失败，错误已置
    // 不变量：getter 不允许返回 ref 对象（代理链必须有终点）。
    // NULL（builtin.None）是合法结果——None 不是 ref。
    if (result != NULL && ((biu_object *)result)->head.type == GC_TYPE_REF)
    {
        ops_error(ctx);
        return NULL;
    }
    return result;
}

biu_ptr biu_ref_check(runtime_ctx *ctx, biu_ptr value)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (ctx->state == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_REF)
    {
        ops_error(ctx); // ref(...) 的单参数形式要求内层表达式的结果确实是一个 ref
        return NULL;
    }
    return value;
}

// 常规成员读取：先取裸值，再按「默认解 ref」纪律归一（见 ops.h §10）。
biu_ptr biu_get(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name)
{
    biu_ptr value = biu_get_impl(ctx, obj, name);
    if (ctx == NULL || ctx->exception != NULL)
        return value; // 失败：错误已置，不覆盖
    return biu_ref_resolve(ctx, value);
}

// ---- 11. 赋值落地原语（ops.h §11，docs/grammar/assign.md）----
//
// 三条原语的共同纪律：**只置不清** ctx->exception（参与线性生成代码，见 ops.h §8/§9）；
// 写入前先做 const / 类型约束检查（失败即不写，槽保持原值）。

// var_desc 写入的统一后半段：const 拒绝 → 类型约束校验 → 写值槽（裸指针 = COMMON tag）。
// 失败返回 false（错误已置）且不写。调用方负责定位 var_desc 本身。
static bool ops_var_desc_write(runtime_ctx *ctx, biu_tuple *vd, biu_ptr value)
{
    if (biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST)
    {
        ops_error(ctx); // const 变量只读（赋值仅允许发生在初始化过程中）
        return false;
    }
    // 类型约束槽 NULL 保持本义 = builtin.None（不是 Any）：value == NULL（None）对任意
    // 约束恒真，故 `let x: Int` 之后 `x = None` 合法（与 biu_var_def 的判定同一套）。
    biu_ptr type = biu_slot_ptr(vd->value[BIU_VAR_TYPE_FIELD]);
    if (type != NULL)
    {
        if (!biu_apply_type_constraint(ctx, &value, type))
            return false; // 赋值值不满足变量声明的类型约束；原值不变
    }
    else
    {
        value = biu_value_unwrap(value); // 无约束位置不保留接口上下文
    }
    vd->value[BIU_VAR_VALUE_FIELD] = value; // 裸指针：tag 归零 = FIELD_TAG_COMMON
    return true;
}

bool biu_frame_var_set(runtime_ctx *ctx, biu_ptr frame, size_t slot, biu_ptr value)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    biu_ptr *cell = ops_frame_slot(frame, slot);
    if (cell == NULL)
    {
        ops_error(ctx); // 非帧 / 槽越界
        return false;
    }
    biu_tuple *vd = ops_var_desc_of(ctx, *cell);
    if (vd == NULL)
        return false; // error 已置
    return ops_var_desc_write(ctx, vd, value);
}

bool biu_closure_var_set(runtime_ctx *ctx, biu_ptr closure, size_t index, biu_ptr value)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    biu_tuple *t = ops_closure_tuple(ctx, closure);
    if (t == NULL)
        return false; // 非 closure / 结构非法
    if (index > SIZE_MAX - (size_t)BIU_CLOSURE_VAR_BASE)
    {
        ops_error(ctx); // 偏移溢出防护
        return false;
    }
    const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + index;
    if (slot >= t->size)
    {
        ops_error(ctx); // 槽越界（生成代码与编译期分配不一致）
        return false;
    }
    biu_tuple *vd = ops_var_desc_of(ctx, t->value[slot]);
    if (vd == NULL)
        return false; // error 已置
    return ops_var_desc_write(ctx, vd, value);
}

bool biu_ref_assign(runtime_ctx *ctx, biu_ptr target, biu_ptr value)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    if (target == NULL || ((biu_object *)target)->head.type != GC_TYPE_REF)
    {
        ops_error(ctx); // 赋值目标求值结果不是 ref → 无法经 setter 赋值
        return false;
    }
    biu_ref *ref = (biu_ref *)target;
    if (ref->setter == NULL)
    {
        ops_error(ctx); // ref 没有 setter（只读代理 / ref(...) 单参数形式保留的对象）
        return false;
    }
    biu_tuple *args = createGCTuple(ctx->state, /*pin=*/true, 1);
    if (args == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    args->value[0] = value;
    // 不解 ref：setter 的返回值不参与赋值语义（若它恰是 ref，不该顺带调用其 getter）
    biu_call_keep_ref(ctx, ref->setter, (biu_ptr)args, NULL);
    unpinGCItem(args);
    if (ctx->exception != NULL)
        return false; // 装配/执行失败（错误由下游置，本函数不清除）
    return true;
}

// ---- §12：迭代协议原语（docs/grammar/iter.md）----
//
// 两个 builtin 接口描述协议（builtin.Iterable / builtin.Iterator，见 builtin.c）：
//   Iterable.iter() → builtin.Iterator；Iterator.done() → builtin.Bool；
//   Iterator.next() → Any。三者都是零参数方法调用，故实现只需「取成员 + 绑 self +
//   空实参调用」这一条通路（ops.h §12）。
//
// 错误纪律：**只置不清** ctx->exception（与 §8/§9/§11 一致）。注意 delegate 到
// biu_get / biu_call 时，那两个入口会按 §4 清错——生成代码不在每步之间检查错误，
// 故跨语句的错误可见性为「最后一次置错者」（ops.h §8 的同一说明）。

// 名字载体（不进 GC 根，调用方在消费前保持可达；本 runtime 的 GC 不在分配路径上触发）
static biu_bytes *ops_name_bytes(runtime_ctx *ctx, const char *text)
{
    size_t len = strlen(text);
    biu_bytes *b = createGCBytes(ctx->state, /*pin=*/false, len);
    if (b == NULL)
        return NULL;
    memcpy(b->value, text, len);
    return b;
}

// 零参数方法调用：obj.<name>()。成员缺失 / 不是函数对象 / 调用失败 → 置错 + NULL。
// self 槽的处理：**只读不写**——函数对象的 self 槽在初始化时填充（实例构造路径
// biu_new 给 __init__ 挂实例，type_sys.c §7），调用过程（biu_call）只读取它来解析
// Self 约束、从不修改。因此这里直接调用成员本身，既不复制函数对象、也不改写 self 槽。
static biu_ptr ops_method_call0(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name)
{
    biu_ptr member = biu_get(ctx, obj, name);
    if (member == NULL)
    {
        ops_error(ctx); // 成员缺失 / 取成员失败
        return NULL;
    }
    if (((biu_object *)member)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // 成员不是函数对象
        return NULL;
    }
    return biu_call(ctx, member, (biu_ptr)ctx->state->emptyTuple, NULL);
    // 失败时返回 NULL，error 由 biu_call 置
}

// obj 是否实现接口 iface（docs/grammar/iter.md §1）：
//   * 先走既有的实例级 duck-typing（biu_obj_is_type → 成员**值**对约束）；
//   * 未通过时再按**类成员索引表**的约束比较（biu_type_is_type(cls, iface)）。
// 两级的原因：接口成员里可能有「方法」，其约束槽写的是**返回值类型**（builtin.Iterator /
// Bool / Any）——函数对象本身不可能等于那个类型，实例级检查因此对方法成员天然不适用；
// 类级检查比较的是「类声明的成员约束 ↔ 接口声明的约束」，正是方法签名该比的那一侧。
static bool ops_implements(runtime_ctx *ctx, biu_ptr obj, biu_ptr iface)
{
    if (obj == NULL || iface == NULL)
        return false;
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false;
    if (biu_obj_is_type(ctx, obj, iface))
        return true;
    biu_object *o = (biu_object *)obj;
    if (o->extendType != 0)
        return false; // 类型对象自身：实例级检查已覆盖（其成员表语义不同）
    biu_object *cls = biu_class_of(o->type);
    return cls != NULL && biu_type_is_type(ctx, (biu_ptr)cls, iface);
}

biu_ptr biu_iter_new(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    obj = biu_value_unwrap(obj);
    // NULL = builtin.None 对任意类型都「实现」（type_sys.c §16.1 步骤 1），故显式排除：
    // `for x in None` 应当报错而不是拿 None 当迭代器。
    if (obj == NULL)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_ptr iteratorType = biu_builtin_var_at(ctx, BIU_BUILTIN_ITERATOR);
    biu_ptr iterableType = biu_builtin_var_at(ctx, BIU_BUILTIN_ITERABLE);
    // ① 本身已是迭代器 → 原样使用
    if (ops_implements(ctx, obj, iteratorType))
        return obj;
    // ② 可迭代对象 → 调 iter() 取实际迭代器（结果不再校验：协议由被调方负责）
    if (ops_implements(ctx, obj, iterableType))
    {
        biu_bytes *name = ops_name_bytes(ctx, "iter");
        if (name == NULL)
        {
            ops_error(ctx); // OOM
            return NULL;
        }
        biu_ptr it = ops_method_call0(ctx, obj, name);
        if (it == NULL)
        {
            ops_error(ctx); // 调用失败（error 由下游置，这里保证非空）
            return NULL;
        }
        return biu_value_unwrap(it); // 迭代器协议按底层对象推进
    }
    ops_error(ctx); // 不满足 builtin.Iterable / builtin.Iterator
    return NULL;
}

bool biu_iter_done(runtime_ctx *ctx, biu_ptr it)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    it = biu_value_unwrap(it);
    // 迭代器不可用（取迭代器失败 / 被降级成 NULL）→ 直接判「已结束」：
    // 生成代码在 biu_iter_new 之后无条件进入条件块，若这里返回 false 就会对着 NULL
    // 反复调 next() 形成死循环。错误已由 biu_iter_new 置位，这里只保证循环立即退出。
    if (it == NULL)
        return true;
    biu_bytes *name = ops_name_bytes(ctx, "done");
    if (name == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    biu_ptr result = ops_method_call0(ctx, it, name);
    if (result == NULL)
    {
        ops_error(ctx); // 缺方法 / 非函数对象 / 调用失败
        return false;
    }
    // 严格真值化（与 biu_bool_test 同纪律，ops.h §9）：只认两个 Bool 锚点
    if (result == biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE))
        return true;
    if (result == biu_builtin_var_at(ctx, BIU_BUILTIN_FALSE))
        return false;
    ops_error(ctx); // done 的返回值不是 builtin.Bool
    return false;
}

biu_ptr biu_iter_next(runtime_ctx *ctx, biu_ptr it)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    biu_bytes *name = ops_name_bytes(ctx, "next");
    if (name == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    it = biu_value_unwrap(it);
    biu_ptr result = ops_method_call0(ctx, it, name);
    if (result == NULL)
        ops_error(ctx); // 缺方法 / 非函数对象 / 调用失败
    return result; // 元素可为 NULL（= builtin.None）
}

// ---- 13. 函数定义与闭包定义槽（ops.h §13，docs/grammar/def.md）----
//
// `def` 的两个落地动作：① 把函数体（module 级 func.func，BIU_FN 签名）包装成函数对象
// （本组 biu_native_new + biu_func_new）；② 把它定义成 const 变量（复用 §7.2 / §11 的
// 槽原语，被内层函数捕获时用 biu_closure_var_def 落 closure）。

biu_ptr biu_native_new(runtime_ctx *ctx, biu_ptr fn_ptr)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (fn_ptr == NULL)
    {
        ops_error(ctx); // 函数指针缺失
        return NULL;
    }
    biu_native *native = createGCNative(ctx->state, /*pin=*/false, (uintptr_t)fn_ptr);
    if (native == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    return (biu_ptr)native;
}

// 参数 / 类型特化参数描述表校验：NULL（= 无）或长度整除 BIU_PARAM_STRIDE 的 biu_tuple。
static bool ops_param_table_ok(runtime_ctx *ctx, biu_ptr table)
{
    if (table == NULL)
        return true;
    if (((biu_object *)table)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 描述表须为元组
        return false;
    }
    if ((((biu_tuple *)table)->size % BIU_PARAM_STRIDE) != 0)
    {
        ops_error(ctx); // 描述表长度不是 stride 的整数倍
        return false;
    }
    return true;
}

biu_ptr biu_func_new(runtime_ctx *ctx, biu_ptr name, biu_ptr spec_desc, biu_ptr arg_desc,
                     biu_ptr fn_native, biu_ptr ret_type, biu_ptr closure)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // 函数名须为 biu_bytes
        return NULL;
    }
    if (!ops_param_table_ok(ctx, spec_desc) || !ops_param_table_ok(ctx, arg_desc))
        return NULL; // error 已置
    if (fn_native == NULL || ((biu_object *)fn_native)->head.type != GC_TYPE_NATIVE)
    {
        ops_error(ctx); // 函数指针须为 biu_native（见 biu_native_new）
        return NULL;
    }
    if (ret_type != NULL && !biu_is_type_object(ret_type))
    {
        ops_error(ctx); // 返回值约束须为类型对象
        return NULL;
    }
    biu_ptr funcMeta = biu_builtin_var(ctx, "Func");
    if (funcMeta == NULL || ((biu_object *)funcMeta)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / Func 锚点缺失
        return NULL;
    }
    // 函数描述对象（docs/type_sys.md §2）：6 槽，见 ops.h §13 的槽位表。
    biu_object *desc = createGCObject(ctx->state, /*pin=*/true, funcMeta, NULL, 6);
    if (desc == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, name, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_CLOSURE_FIELD, closure, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_SPEC_DESC_FIELD, spec_desc, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_PTR_FIELD, fn_native, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, ret_type, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, arg_desc, FIELD_TAG_COMMON);
    // 函数对象（docs/runtime/layout.md §5.1）：BIU_FUNC_OBJ_SIZE 槽
    //（self / Self 上下文均零初始化 = NULL，非成员方法）。
    biu_object *fnObj = createGCObject(ctx->state, /*pin=*/false, (biu_ptr)desc, NULL,
                                       BIU_FUNC_OBJ_SIZE);
    if (fnObj == NULL)
    {
        ops_error(ctx); // OOM
        unpinGCItem(desc);
        return NULL;
    }
    unpinGCItem(desc); // 已由 fnObj->type 保活
    return (biu_ptr)fnObj;
}

biu_ptr biu_arg_at(runtime_ctx *ctx, biu_ptr args, int64_t index)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 实参载体须为元组
        return NULL;
    }
    biu_tuple *t = (biu_tuple *)args;
    if (index < 0 || (uint64_t)index >= t->size)
    {
        ops_error(ctx); // 实参下标越界
        return NULL;
    }
    return t->value[index]; // 可 NULL（= builtin.None，合法）
}

biu_ptr biu_func_param(runtime_ctx *ctx, biu_ptr callee, int64_t index)
{
    if (ctx == NULL)
        return NULL; // 无法置错
    callee = biu_value_unwrap(callee);
    if (callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // 非对象
        return NULL;
    }
    biu_object *desc = ops_func_desc_of((biu_object *)callee);
    if (desc == NULL || desc->size <= BIU_FUNC_ARG_DESC_FIELD)
    {
        ops_error(ctx); // 非函数对象 / 描述对象缺参数表槽
        return NULL;
    }
    biu_ptr argPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    if (argPtr == NULL || ((biu_object *)argPtr)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 参数表缺失 / 非元组
        return NULL;
    }
    biu_tuple *argDesc = (biu_tuple *)argPtr;
    const size_t count = argDesc->size / BIU_PARAM_STRIDE;
    if (index < 0 || (uint64_t)index >= count)
    {
        ops_error(ctx); // 参数下标越界
        return NULL;
    }
    // 约束槽经 biu_slot_ptr 归一（防全 F / tag）；NULL = builtin.None 严格约束。
    // 两层解析：函数自身 type_spec → 当前类 type_spec（self_type 槽 / self 槽推导），
    // Self 解析为当前 class。函数体入口的 biu_var_def / biu_closure_var_def 因此拿到
    // 与 biu_call 装配期一致的参数约束（含泛型类方法 / 泛型函数）。
    biu_ptr constraint = biu_slot_ptr(argDesc->value[(size_t)index * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
    biu_ptr selfSource = biu_func_obj_self_source(callee);
    biu_object *funcEnv = NULL;
    biu_object *fn = (biu_object *)callee;
    if (fn->type != NULL && ((biu_object *)fn->type)->head.type == GC_TYPE_OBJECT &&
        ((biu_object *)fn->type)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
        funcEnv = (biu_object *)fn->type;
    biu_object *classEnv = NULL;
    biu_object *classRaw = NULL;
    biu_object *classType = biu_class_env_of(selfSource);
    if (classType != NULL && classType->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        classEnv = classType;
        classRaw = biu_class_of((biu_ptr)classType);
    }
    else if (classType != NULL && classType->extendType == BIU_CLASS_EXTEND_TYPE)
        classRaw = classType;
    return biu_resolve_param_constraint_envs(ctx, funcEnv, desc, classEnv, classRaw,
                                             constraint, selfSource);
}

bool biu_closure_var_def(runtime_ctx *ctx, biu_ptr closure, size_t index, biu_ptr name,
                         biu_ptr type, biu_ptr value, bool isConst)
{
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错
    biu_tuple *t = ops_closure_tuple(ctx, closure);
    if (t == NULL)
        return false; // error 已置
    if (index > SIZE_MAX - (size_t)BIU_CLOSURE_VAR_BASE)
    {
        ops_error(ctx); // 偏移溢出防护
        return false;
    }
    const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + index;
    if (slot >= t->size)
    {
        ops_error(ctx); // 槽越界（生成代码与编译期分配不一致）
        return false;
    }
    if (t->value[slot] != NULL)
    {
        ops_error(ctx); // 一个槽只定义一个变量
        return false;
    }
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // 变量名须为 biu_bytes
        return false;
    }
    // 约束语义与 biu_var_def 一致：NULL 保持本义 = builtin.None（省略约束由生成代码显式传 Any）
    if (!biu_apply_type_constraint(ctx, &value, type))
        return false;
    biu_tuple *vd = biu_var_create(ctx->state, /*pin=*/true);
    if (vd == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    vd->value[BIU_VAR_NAME_FIELD] = name;
    vd->value[BIU_VAR_TYPE_FIELD] = type;
    vd->value[BIU_VAR_VALUE_FIELD] =
        (biu_ptr)biu_field_create(value, isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    t->value[slot] = (biu_ptr)vd; // 写入 closure 槽即经 closure 链 / 帧保活
    unpinGCItem(vd);
    return true;
}

// ---- 14. enum 类型对象构造（ops.h §14，docs/grammar/enum.md §5）----
//
// 形状与 builtin.Bool / builtin.Operator **逐字段同构**（builtin.c 的 boolObj / mkSymbol
// 是唯一范式）：枚举对象 `type → builtin.Enum` + `extendType = BIU_ENUM_EXTEND_TYPE`，
// 符号对象 `type → builtin.Symbol` + `extendType = BIU_SYMBOL_EXTEND_TYPE`。
// 因此「用户 enum 是 builtin.Enum 的实例」（biu_type_is_type 步骤 5b）与
// 「符号量属于其枚举」（同函数第 10 条）两条既有规则直接生效，本函数不引入任何新规则。
biu_ptr biu_enum_new(runtime_ctx *ctx, biu_ptr name, biu_ptr symbol_names)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // 枚举名须为 biu_bytes
        return NULL;
    }
    if (((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx); // 枚举名不能为空
        return NULL;
    }
    if (symbol_names == NULL || ((biu_object *)symbol_names)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 符号名表须为 biu_tuple（空枚举传 size == 0 的元组，不用 NULL）
        return NULL;
    }
    biu_tuple *names = (biu_tuple *)symbol_names;
    for (size_t i = 0; i < names->size; i++)
    {
        biu_ptr item = names->value[i];
        if (item == NULL || ((biu_object *)item)->head.type != GC_TYPE_BYTES ||
            ((biu_bytes *)item)->size == 0)
        {
            ops_error(ctx); // 每个枚举项名须为非空 biu_bytes
            return NULL;
        }
    }
    biu_ptr enumMeta = biu_builtin_var(ctx, "Enum");
    biu_ptr symbolMeta = biu_builtin_var(ctx, "Symbol");
    if (enumMeta == NULL || ((biu_object *)enumMeta)->head.type != GC_TYPE_OBJECT ||
        symbolMeta == NULL || ((biu_object *)symbolMeta)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / Enum / Symbol 锚点缺失
        return NULL;
    }
    // 枚举对象（docs/type_sys.md §11）：2 槽。先建并 pin —— 符号对象的 body[1] 引用它，
    // 构造期间它必须存活；全部写完再 unpin（与 biu_func_new 的 pin/unpin 纪律一致）。
    biu_object *enumObj = createGCObject(ctx->state, /*pin=*/true, enumMeta, NULL, 2);
    if (enumObj == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    enumObj->extendType = BIU_ENUM_EXTEND_TYPE;
    object_set_field(enumObj, BIU_ENUM_NAME_FIELD, name, FIELD_TAG_COMMON);
    biu_tuple *symbols = createGCTuple(ctx->state, /*pin=*/true, names->size);
    if (symbols == NULL)
    {
        ops_error(ctx); // OOM
        unpinGCItem(enumObj);
        return NULL;
    }
    for (size_t i = 0; i < names->size; i++)
    {
        biu_object *sym = createGCObject(ctx->state, /*pin=*/true, symbolMeta, NULL, 2);
        if (sym == NULL)
        {
            ops_error(ctx); // OOM
            unpinGCItem(symbols);
            unpinGCItem(enumObj);
            return NULL;
        }
        sym->extendType = BIU_SYMBOL_EXTEND_TYPE;
        object_set_field(sym, BIU_SYMBOL_NAME_FIELD, names->value[i], FIELD_TAG_COMMON);
        object_set_field(sym, BIU_SYMBOL_ENUM_FIELD, (biu_ptr)enumObj, FIELD_TAG_COMMON);
        symbols->value[i] = (biu_ptr)sym; // 入表即经符号表保活
        unpinGCItem(sym);
    }
    object_set_field(enumObj, BIU_ENUM_SYMBOLS_FIELD, (biu_ptr)symbols, FIELD_TAG_COMMON);
    unpinGCItem(symbols); // 已由 enumObj->body[BIU_ENUM_SYMBOLS_FIELD] 保活
    unpinGCItem(enumObj); // 返回后由调用方写入变量槽 / 帧 / closure 保活
    return (biu_ptr)enumObj;
}

// ---- 15. interface 类型对象构造（ops.h §15，docs/grammar/interface.md §5）----
//
// 产出的对象与 builtin.c 的 mkInterface / mkIfaceDesc **逐字段一致**：
//   itf->type = builtin.Interface、extendType = BIU_INTERFACE_EXTEND_TYPE、
//   body[0] = 名、body[1] = 描述表（2n：成员名 + biu_field(约束, 可读写性 tag)）、
//   body[2] = 方法参数签名表（长度 n：NULL 属性 / 参数描述表）。
// 因此 biu_obj_interface_check / biu_fill_composite 能读取完整的接口签名。
biu_ptr biu_interface_new(runtime_ctx *ctx, biu_ptr name, biu_ptr desc, biu_ptr sigs,
                          int64_t constMask)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
    {
        ops_error(ctx); // 接口名须为 biu_bytes
        return NULL;
    }
    if (((biu_bytes *)name)->size == 0)
    {
        ops_error(ctx); // 接口名不能为空
        return NULL;
    }
    if (desc == NULL || ((biu_object *)desc)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 描述表须为 biu_tuple（空接口传 size == 0 的元组，不用 NULL）
        return NULL;
    }
    biu_tuple *rawDesc = (biu_tuple *)desc;
    if (rawDesc->size % 2 != 0)
    {
        ops_error(ctx); // 描述表长度必须是 2 的倍数（成员名 + 约束）
        return NULL;
    }
    const size_t count = rawDesc->size / 2;
    for (size_t i = 0; i < count; i++)
    {
        biu_ptr memberName = rawDesc->value[i * 2];
        if (memberName == NULL || ((biu_object *)memberName)->head.type != GC_TYPE_BYTES ||
            ((biu_bytes *)memberName)->size == 0)
        {
            ops_error(ctx); // 每个成员名须为非空 biu_bytes
            return NULL;
        }
        // 约束可为 NULL（= builtin.None 严格约束，biu_field_create 对 NULL 只留 tag）；
        // 非 NULL 时必须是**对象**（类型），否则判定路径无从比对。
        biu_ptr constraint = biu_slot_ptr(rawDesc->value[i * 2 + 1]);
        if (constraint != NULL && ((biu_object *)constraint)->head.type != GC_TYPE_OBJECT)
        {
            ops_error(ctx); // 成员约束不是类型对象
            return NULL;
        }
    }
    // 方法参数签名表：按成员索引对齐；NULL = 属性，元组 = 方法参数表
    //（每参数 BIU_PARAM_STRIDE 槽：名 / 约束 / 恒 NULL 的默认值槽）。
    if (sigs == NULL || ((biu_object *)sigs)->head.type != GC_TYPE_TUPLE)
    {
        ops_error(ctx); // 签名表须为 biu_tuple（空接口传空元组）
        return NULL;
    }
    biu_tuple *rawSigs = (biu_tuple *)sigs;
    if (rawSigs->size != count)
    {
        ops_error(ctx); // 签名表项数必须与成员表对齐
        return NULL;
    }
    for (size_t i = 0; i < count; i++)
    {
        biu_ptr sigPtr = rawSigs->value[i];
        if (sigPtr == NULL)
            continue; // 属性成员
        if (((biu_object *)sigPtr)->head.type != GC_TYPE_TUPLE)
        {
            ops_error(ctx); // 方法签名项须为元组或 NULL
            return NULL;
        }
        biu_tuple *sig = (biu_tuple *)sigPtr;
        if (sig->size % BIU_PARAM_STRIDE != 0)
        {
            ops_error(ctx); // 参数表长度须为 BIU_PARAM_STRIDE 的倍数
            return NULL;
        }
        for (size_t j = 0; j < sig->size / BIU_PARAM_STRIDE; j++)
        {
            biu_ptr paramName = sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF];
            if (paramName == NULL || ((biu_object *)paramName)->head.type != GC_TYPE_BYTES ||
                ((biu_bytes *)paramName)->size == 0)
            {
                ops_error(ctx); // 参数名须为非空 biu_bytes
                return NULL;
            }
            biu_ptr paramConstraint =
                biu_slot_ptr(sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
            if (paramConstraint != NULL &&
                ((biu_object *)paramConstraint)->head.type != GC_TYPE_OBJECT)
            {
                ops_error(ctx); // 参数约束不是类型对象
                return NULL;
            }
            if (biu_slot_ptr(sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) != NULL)
            {
                ops_error(ctx); // 接口方法参数不允许默认值
                return NULL;
            }
        }
    }
    biu_ptr interfaceMeta = biu_builtin_var(ctx, "Interface");
    if (interfaceMeta == NULL || ((biu_object *)interfaceMeta)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx); // builtin 未注册 / Interface 锚点缺失
        return NULL;
    }
    // 接口对象（docs/type_sys.md §12）：3 槽。先建并 pin —— 描述表在构造期间必须存活；
    // 全部写完再逆序 unpin（与 biu_enum_new 的 pin/unpin 纪律一致）。
    biu_object *itf = createGCObject(ctx->state, /*pin=*/true, interfaceMeta, NULL, 3);
    if (itf == NULL)
    {
        ops_error(ctx); // OOM
        return NULL;
    }
    itf->extendType = BIU_INTERFACE_EXTEND_TYPE;
    object_set_field(itf, BIU_INTERFACE_NAME_FIELD, name, FIELD_TAG_COMMON);

    // 真正的描述表：成员名原样 + biu_field(约束, tag)。tag 的可读写性由 constMask 的
    // 第 i 位决定（1 = FIELD_TAG_CONST 只读 / 0 = FIELD_TAG_COMMON 可写）。
    biu_tuple *newDesc = createGCTuple(ctx->state, /*pin=*/true, rawDesc->size);
    if (newDesc == NULL)
    {
        ops_error(ctx); // OOM
        unpinGCItem(itf);
        return NULL;
    }
    for (size_t i = 0; i < count; i++)
    {
        newDesc->value[i * 2] = rawDesc->value[i * 2]; // 成员名（biu_bytes）原样
        const bool isConst = (((uint64_t)constMask >> i) & 1u) != 0;
        newDesc->value[i * 2 + 1] =
            (biu_ptr)biu_field_create(biu_slot_ptr(rawDesc->value[i * 2 + 1]),
                                      isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    }
    object_set_field(itf, BIU_INTERFACE_DESC_FIELD, (biu_ptr)newDesc, FIELD_TAG_COMMON);
    object_set_field(itf, BIU_INTERFACE_METHOD_SIGS_FIELD, sigs, FIELD_TAG_COMMON);
    unpinGCItem(newDesc); // 已由 itf->body[BIU_INTERFACE_DESC_FIELD] 保活
    unpinGCItem(itf);     // 返回后由调用方写入变量槽 / 帧 / closure 保活
    return (biu_ptr)itf;
}
