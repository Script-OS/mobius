// 类型系统实现（docs/type_sys.md）。
// 内容：builtin 锚点（经 runtime_ctx.builtins = builtin module 对象按名解析，无全局注册表）、
// biu_type_is_type / biu_obj_is_type（判定顺序见 type_sys.md §16.1；
// NULL = builtin.None 底类型，无约束用 builtin.Any 表达）、
// biu_resolve_param_constraint（§16.2 特化调用参数约束惰性消解；_self 变体额外解析
// Self = 不带名字的 type_var，§8.2）、
// 可重载运算符索引表与 __op_table / op_impl_list 查询校验（§5.2.1）、
// 运算符重载分派与求值 biu_call_op（§5.2.2：查表 → 逆序匹配 → 按类方法调用，操作数作
// 位置实参、不改写 self 槽）、
// biu_type_spec（§7.3）、biu_fill_type_var（§8.2）、biu_new（§5.4-§5.6）、
// biu_vtable_create / biu_vtable_get 与引用计数访问器（§9.3/§9.4）。
// 类型种类识别经 biu_object.extendType（各 BIU_*_EXTEND_TYPE 互异）分派，与注册表无关。
//
// 说明：biu_ptr 即 gc_head*（runtime.h）；访问 biu_object 成员须显式转型
// ((biu_object *)p)，本文件统一采用该内联转型写法。

#include "call.h"
#include "exception.h" // 包含 type_sys.h；提供完整 runtime_ctx 定义与 biu_call 声明
#include "ops.h"  // biu_call_keep_ref（Index keep-ref 分派）
#include "hash_map.h" // biu_hash_map_*（biu_vtable_get 的全局缓存，§9.4）
#include <string.h>

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。

static void biu_type_sys_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}

// ---- 通用辅助 ----

static bool biu_bytes_equal(biu_ptr a, biu_ptr b)
{
    if (a == NULL || b == NULL)
        return a == b;
    if (((biu_object *)a)->head.type != GC_TYPE_BYTES || ((biu_object *)b)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *ba = (biu_bytes *)a;
    biu_bytes *bb = (biu_bytes *)b;
    return ba->size == bb->size && memcmp(ba->value, bb->value, ba->size) == 0;
}

static bool biu_bytes_eq_cstr(biu_ptr p, const char *s)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *b = (biu_bytes *)p;
    size_t len = strlen(s);
    return b->size == len && memcmp(b->value, s, len) == 0;
}

// builtin 锚点解析（docs/builtin.md §3/§4；type_sys.h 公开声明）：
//   - biu_builtin_var_at：按**导出下标**直取（下标契约见 builtin_var_enum.h），
//     closure 布局见 layout.h §closure（[0] = 父 closure，[1..] = var_desc）；
//   - biu_builtin_var：按名字表查下标后委托前者（C 侧按名使用，行为与旧实现一致）。
// ctx == NULL / builtins == NULL / 非 module 对象 / 越界 / 变量不存在 → NULL
// （锚点未注册 → 对应分支保守降级；纯查询，不置错）。
biu_ptr biu_builtin_var_at(runtime_ctx *ctx, biu_builtin_var_index index)
{
    if (ctx == NULL || ctx->builtins == NULL)
        return NULL;
    if ((int)index < 0 || index >= BIU_BUILTIN_COUNT)
        return NULL;
    biu_ptr modPtr = ctx->builtins;
    if (((biu_object *)modPtr)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)modPtr)->extendType != BIU_MODULE_EXTEND_TYPE)
        return NULL;
    biu_object *mod = (biu_object *)modPtr;
    biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    if (varsPtr == NULL || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *vars = (biu_tuple *)varsPtr;
    const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + (size_t)index;
    if (slot >= vars->size)
        return NULL; // closure 尚未填充到该下标（builtin init 未完成）
    biu_ptr vdPtr = vars->value[slot];
    if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *vd = (biu_tuple *)vdPtr;
    if (vd->size != BIU_VAR_SIZE)
        return NULL; // var_desc 畸形（约定恒 3 槽：名 / 类型约束 / 值）
    return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
}

// 按名解析（C 侧使用；生成代码不走这条路径）：
//   1. 先查 builtin_var_enum.h 的名字表（16 个契约导出变量）→ 命中则走下标直取；
//   2. 未命中再按名扫描 closure（**行为与旧实现一致**）——锚点集比 16 个导出变量更宽，
//      包含 Any / TypeSpec / TypeExp / Interface / Union / Intersection 等
//      （docs/builtin.md §4：Union / Intersection 当前未在 builtin init 中定义，消费点
//      保守降级；测试夹具也会按名注入这些锚点）。
biu_ptr biu_builtin_var(runtime_ctx *ctx, const char *name)
{
    if (name == NULL)
        return NULL;
    for (int i = 0; i < (int)BIU_BUILTIN_COUNT; i++)
    {
        const char *candidate = biu_builtin_var_name((biu_builtin_var_index)i);
        if (candidate == NULL || strcmp(candidate, name) != 0)
            continue;
        // 下标直取前先确认该槽确实是这个名字的 var_desc：真实 builtin 严格按契约顺序
        // 填充，故恒命中；合成 / 部分填充的 closure（测试夹具、未来子集模块）不会命中，
        // 落到下面的按名扫描——两条路径给出的对象始终是「closure 里同名的那个变量」。
        biu_ptr modPtr = ctx != NULL ? ctx->builtins : NULL;
        if (modPtr != NULL && ((biu_object *)modPtr)->head.type == GC_TYPE_OBJECT &&
            ((biu_object *)modPtr)->extendType == BIU_MODULE_EXTEND_TYPE)
        {
            biu_ptr varsPtr = biu_slot_ptr(((biu_object *)modPtr)->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr != NULL && ((biu_object *)varsPtr)->head.type == GC_TYPE_TUPLE)
            {
                biu_tuple *vars = (biu_tuple *)varsPtr;
                const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + (size_t)i;
                if (slot < vars->size && vars->value[slot] != NULL &&
                    ((biu_object *)vars->value[slot])->head.type == GC_TYPE_TUPLE &&
                    ((biu_tuple *)vars->value[slot])->size == BIU_VAR_SIZE &&
                    biu_bytes_eq_cstr(((biu_tuple *)vars->value[slot])->value[BIU_VAR_NAME_FIELD], name))
                    return biu_builtin_var_at(ctx, (biu_builtin_var_index)i);
            }
        }
        break; // 名字命中但槽位不是它 → 交给按名扫描
    }
    // 名字表未覆盖的锚点：按名扫描（closure[0] 是父 closure，从基准位起）
    if (ctx == NULL || ctx->builtins == NULL)
        return NULL;
    biu_ptr modPtr = ctx->builtins;
    if (((biu_object *)modPtr)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)modPtr)->extendType != BIU_MODULE_EXTEND_TYPE)
        return NULL;
    biu_ptr varsPtr = biu_slot_ptr(((biu_object *)modPtr)->body[BIU_MODULE_VARS_FIELD]);
    if (varsPtr == NULL || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *vars = (biu_tuple *)varsPtr;
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; i++)
    {
        biu_ptr vdPtr = vars->value[i];
        if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
            continue;
        biu_tuple *vd = (biu_tuple *)vdPtr;
        if (vd->size == BIU_VAR_SIZE && biu_bytes_eq_cstr(vd->value[BIU_VAR_NAME_FIELD], name))
            return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
    }
    return NULL;
}

// 识别辅助（种类经 biu_object.extendType 分派，各 BIU_*_EXTEND_TYPE 互异；与注册表无关）：
static bool biu_is_class(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_CLASS_EXTEND_TYPE;
}

static bool biu_is_func_desc(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_FUNC_EXTEND_TYPE;
}

static bool biu_is_type_spec(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_TYPE_SPEC_EXTEND_TYPE;
}

static bool biu_is_type_var(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_TYPE_VAR_EXTEND_TYPE;
}

static bool biu_is_enum(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_ENUM_EXTEND_TYPE;
}

static bool biu_is_symbol(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_SYMBOL_EXTEND_TYPE;
}

static bool biu_is_interface(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_INTERFACE_EXTEND_TYPE;
}

static bool biu_is_type_exp(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_TYPE_EXP_EXTEND_TYPE;
}

// 透明接口视图解包（docs/grammar/interface.md）：普通值操作只看底层数据。
biu_ptr biu_value_unwrap(biu_ptr value)
{
    if (value != NULL && ((biu_object *)value)->head.type == GC_TYPE_IFACE)
        return (biu_ptr)((biu_iface *)value)->data;
    return value;
}

// type_spec 分层实参：body[0] = biu_tuple of biu_tuple（最外层 → 最内层）
static biu_tuple *biu_spec_layers(biu_object *spec)
{
    biu_ptr layers = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    if (layers == NULL || ((biu_object *)layers)->head.type != GC_TYPE_TUPLE)
        return NULL;
    return (biu_tuple *)layers;
}

static biu_ptr biu_spec_raw(biu_object *spec)
{
    return biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]);
}

// 最内层（最后一层）实参
static biu_tuple *biu_spec_innermost_layer(biu_object *spec)
{
    biu_tuple *layers = biu_spec_layers(spec);
    if (layers == NULL || layers->size == 0)
        return NULL;
    biu_ptr layer = layers->value[layers->size - 1];
    if (layer == NULL || ((biu_object *)layer)->head.type != GC_TYPE_TUPLE)
        return NULL;
    return (biu_tuple *)layer;
}

// 类型特化的结构等价（docs/type_sys.md §7.2 / §16.1 步骤 6）：
//   原始类型对象同一、层数相同、每层实参数量与顺序相同，对应实参按类型等价关系
//   相互等价；其中 type_spec 实参递归应用本规则，其它类型实参沿用互相扩展的精确
//   等价。class 仍按对象身份（互相扩展对两个不同 class 恒为假）区分。
// 不驻留 / 不合并对象：两个等价 type_spec 仍是不同运行期对象。
#define BIU_TYPE_SPEC_EQUAL_MAX_DEPTH 256

static bool biu_type_arg_equivalent(runtime_ctx *ctx, biu_ptr a, biu_ptr b, unsigned depth);

static bool biu_type_spec_equal(runtime_ctx *ctx, biu_ptr a, biu_ptr b, unsigned depth)
{
    if (a == b)
        return a != NULL;
    if (depth > BIU_TYPE_SPEC_EQUAL_MAX_DEPTH)
        return false; // 畸形图 / 环保护
    if (!biu_is_type_spec(a) || !biu_is_type_spec(b))
        return false;
    biu_object *ao = (biu_object *)a;
    biu_object *bo = (biu_object *)b;
    biu_ptr aRaw = biu_spec_raw(ao);
    biu_ptr bRaw = biu_spec_raw(bo);
    if (aRaw == NULL || aRaw != bRaw)
        return false; // 原始类型必须同一对象（class 身份 / func_desc 身份）
    biu_tuple *al = biu_spec_layers(ao);
    biu_tuple *bl = biu_spec_layers(bo);
    if (al == NULL || bl == NULL || al->size != bl->size)
        return false;
    for (size_t i = 0; i < al->size; i++)
    {
        biu_ptr aLayerPtr = al->value[i];
        biu_ptr bLayerPtr = bl->value[i];
        if (aLayerPtr == NULL || bLayerPtr == NULL)
            return false;
        if (((biu_object *)aLayerPtr)->head.type != GC_TYPE_TUPLE ||
            ((biu_object *)bLayerPtr)->head.type != GC_TYPE_TUPLE)
            return false;
        biu_tuple *aLayer = (biu_tuple *)aLayerPtr;
        biu_tuple *bLayer = (biu_tuple *)bLayerPtr;
        if (aLayer->size != bLayer->size)
            return false;
        for (size_t j = 0; j < aLayer->size; j++)
            if (!biu_type_arg_equivalent(ctx, aLayer->value[j], bLayer->value[j], depth))
                return false;
    }
    return true;
}

static bool biu_type_arg_equivalent(runtime_ctx *ctx, biu_ptr a, biu_ptr b, unsigned depth)
{
    if (a == b)
        return true;
    if (a == NULL || b == NULL)
        return false;
    if (!biu_is_type_object(a) || !biu_is_type_object(b))
        return false;
    if (biu_is_type_spec(a) || biu_is_type_spec(b))
        return biu_is_type_spec(a) && biu_is_type_spec(b) &&
               biu_type_spec_equal(ctx, a, b, depth + 1);
    // 其它类型实参沿用现有精确等价（互相扩展）：class 身份、interface / type_exp
    // 的既有结构规则都保持不变。
    return biu_type_is_type(ctx, a, b) && biu_type_is_type(ctx, b, a);
}

// class / 类型特化的 class → 原始 class 对象
biu_object *biu_class_of(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return NULL;
    if (biu_is_class(p))
        return (biu_object *)p;
    if (biu_is_type_spec(p))
    {
        biu_ptr raw = biu_spec_raw((biu_object *)p);
        if (raw != NULL && biu_is_class(raw))
            return (biu_object *)raw;
    }
    return NULL;
}

// 在参数描述对象（§4 格式）中按名查找参数位置；未找到返回 SIZE_MAX
static size_t biu_param_lookup(biu_tuple *specDesc, biu_ptr name)
{
    if (specDesc == NULL || name == NULL)
        return (size_t)-1;
    for (size_t i = 0; i + BIU_PARAM_STRIDE - 1 < specDesc->size; i += BIU_PARAM_STRIDE)
    {
        if (biu_bytes_equal(specDesc->value[i + BIU_PARAM_NAME_OFF], name))
            return i / BIU_PARAM_STRIDE;
    }
    return (size_t)-1;
}

// ---- Self（当前类型，§8） ----

// 不带名字的 type_var 即 Self 占位符（body[0] 槽为 NULL 或长度 0 的 biu_bytes）
bool biu_is_self_type(biu_ptr type)
{
    if (type == NULL || ((biu_object *)type)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *tv = (biu_object *)type;
    if (tv->extendType != BIU_TYPE_VAR_EXTEND_TYPE)
        return false;
    if (tv->size <= BIU_TYPE_VAR_NAME_FIELD)
        return true; // 无名字槽 → Self
    biu_ptr name = biu_slot_ptr(tv->body[BIU_TYPE_VAR_NAME_FIELD]);
    if (name == NULL)
        return true; // 名字槽为空 → Self
    if (((biu_object *)name)->head.type != GC_TYPE_BYTES)
        return false; // 非 bytes → 畸形，不视为 Self
    return ((biu_bytes *)name)->size == 0;
}

// 「当前类型」对应的 class（Self 的解析结果）：class → 自身；type_spec → 原始类型
// 递归；普通实例 → 其 type 递归；其余 → NULL。纯结构查询（不改 ctx、不分配）。
biu_ptr biu_self_type_of(biu_ptr source)
{
    if (source == NULL || ((biu_object *)source)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *o = (biu_object *)source;
    if (biu_is_type_spec(source))
        return biu_self_type_of(biu_spec_raw(o));
    if (biu_is_class(source))
        return source;
    if (o->extendType != 0)
        return NULL; // 其余类型对象（函数描述 / 枚举 / 符号 / 接口 / 类型表达式 / 占位符）
    if (o->type == source)
        return NULL; // 畸形自指实例 → 防御性终止
    return biu_self_type_of(o->type);
}

// 当前类特化身份：保留 type_spec（不降成 raw class）。实例沿其 type 取；class / class
// 的 type_spec 直接返回；其余类型对象与 NULL → NULL。
biu_object *biu_class_env_of(biu_ptr source)
{
    if (source == NULL || ((biu_object *)source)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *o = (biu_object *)source;
    if (o->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        biu_ptr raw = biu_spec_raw(o);
        if (raw != NULL && biu_is_class(raw))
            return o;
        return NULL;
    }
    if (o->extendType == BIU_CLASS_EXTEND_TYPE)
        return o;
    if (o->extendType != 0)
        return NULL;
    if (o->type == source)
        return NULL;
    return biu_class_env_of(o->type);
}

static void biu_derive_class_env(biu_ptr source, biu_object **env, biu_object **raw)
{
    *env = NULL;
    *raw = NULL;
    biu_object *t = biu_class_env_of(source);
    if (t == NULL)
        return;
    if (t->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        *env = t;
        *raw = biu_class_of((biu_ptr)t);
    }
    else if (t->extendType == BIU_CLASS_EXTEND_TYPE)
        *raw = t;
}

// 派生函数对象并改写 Self 上下文槽：共享描述对象 / closure，self 槽保持 NULL，用于
// 通过类型特化类访问类方法 / @op 分派时保留类特化身份（不修改共享原型）。
biu_ptr biu_func_obj_derive_self_type(runtime_ctx *ctx, biu_ptr proto, biu_ptr selfType, bool pin)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)proto)->extendType != 0 ||
        ((biu_object *)proto)->size < BIU_FUNC_OBJ_SIZE)
    {
        biu_type_sys_error(ctx); // 原型必须是普通函数对象
        return NULL;
    }
    biu_object *p = (biu_object *)proto;
    if (p->type == NULL || ((biu_object *)p->type)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx);
        return NULL;
    }
    biu_object *desc = (biu_object *)p->type;
    if (desc->extendType != BIU_FUNC_EXTEND_TYPE &&
        desc->extendType != BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        biu_type_sys_error(ctx); // type 必须是函数描述对象（普通或特化）
        return NULL;
    }
    biu_object *obj = createGCObject(ctx->state, pin, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (obj == NULL)
    {
        biu_type_sys_error(ctx); // OOM
        return NULL;
    }
    // self 槽保持 createGCObject 的零初始化（NULL）；只写 Self 上下文槽。
    object_set_field(obj, BIU_FUNC_OBJ_SELF_TYPE_FIELD, selfType, FIELD_TAG_COMMON);
    return (biu_ptr)obj;
}

// ---- 运算符索引表与 op_impl_list（§5.2.1 / docs/grammar/exp.md §5.1） ----

// 表项顺序即索引（biu_op_index：0..BIU_OP_COUNT-1）；enumPos = builtin.Operator
// 符号表位置（biu_op_pos）。两套编号都由 op_enum.h 定义，本表不再出现裸数字。
// arity = 三元素组的操作数个数：1 = 仅左操作数（右操作数必须为 None，即 Neg/LogicNot/
// BitNot 三个单操作数运算符 + Hash）；2 = 左操作数 + 另一个操作数（含 Index 的下标
// 操作数与全部二元运算符）。六个比较运算符经 Compare 协议实现，不在表内；Hash 在表内
// （BIU_OP_IDX_HASH、arity 1）但**没有 commonExp 语法**——不参与运算优先级排序，只能由
// biu_call_op 显式分派（docs/grammar/exp.md §5.1）。
const biu_op_desc biu_op_index_table[BIU_OP_COUNT] = {
    {BIU_OP_POS_INDEX, "Index", 2},              // BIU_OP_IDX_INDEX
    {BIU_OP_POS_NEG, "Neg", 1},                  // BIU_OP_IDX_NEG
    {BIU_OP_POS_LOGIC_NOT, "LogicNot", 1},       // BIU_OP_IDX_LOGIC_NOT
    {BIU_OP_POS_BIT_NOT, "BitNot", 1},           // BIU_OP_IDX_BIT_NOT
    {BIU_OP_POS_MUL, "Mul", 2},                  // BIU_OP_IDX_MUL
    {BIU_OP_POS_DIV, "Div", 2},                  // BIU_OP_IDX_DIV
    {BIU_OP_POS_MOD, "Mod", 2},                  // BIU_OP_IDX_MOD
    {BIU_OP_POS_ADD, "Add", 2},                  // BIU_OP_IDX_ADD
    {BIU_OP_POS_SUB, "Sub", 2},                  // BIU_OP_IDX_SUB
    {BIU_OP_POS_SHIFT_LEFT, "ShiftLeft", 2},     // BIU_OP_IDX_SHIFT_LEFT
    {BIU_OP_POS_SHIFT_RIGHT, "ShiftRight", 2},   // BIU_OP_IDX_SHIFT_RIGHT
    {BIU_OP_POS_BIT_AND, "BitAnd", 2},           // BIU_OP_IDX_BIT_AND
    {BIU_OP_POS_BIT_XOR, "BitXor", 2},           // BIU_OP_IDX_BIT_XOR
    {BIU_OP_POS_BIT_OR, "BitOr", 2},             // BIU_OP_IDX_BIT_OR
    {BIU_OP_POS_COMPARE, "Compare", 2},          // BIU_OP_IDX_COMPARE
    {BIU_OP_POS_HASH, "Hash", 1},                // BIU_OP_IDX_HASH（仅重载用）
    {BIU_OP_POS_CONVERT, "Convert", 1},          // BIU_OP_IDX_CONVERT（仅重载用，按目标类型分派）
};

int biu_op_index_of_enum_pos(biu_op_pos enumPos)
{
    for (int i = 0; i < BIU_OP_COUNT; i++)
    {
        if (biu_op_index_table[i].enumPos == enumPos)
            return i;
    }
    return -1;
}

// 运算符名匹配：接受短名（"Add"）与完整名（"builtin.Operator.Add"）
static bool biu_op_name_matches(const char *candidate, const char *shortName)
{
    static const char prefix[] = "builtin.Operator.";
    const size_t plen = sizeof(prefix) - 1;
    if (candidate == NULL || shortName == NULL)
        return false;
    if (strcmp(candidate, shortName) == 0)
        return true;
    return strncmp(candidate, prefix, plen) == 0 && strcmp(candidate + plen, shortName) == 0;
}

// 符号量的完整名（biu_bytes）是否等于 "builtin.Operator.<shortName>"
static bool biu_bytes_eq_op_full_name(biu_ptr p, const char *shortName)
{
    static const char prefix[] = "builtin.Operator.";
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *b = (biu_bytes *)p;
    size_t plen = sizeof(prefix) - 1;
    size_t slen = strlen(shortName);
    return b->size == plen + slen && memcmp(b->value, prefix, plen) == 0 &&
           memcmp(b->value + plen, shortName, slen) == 0;
}

int biu_op_index_of_name(const char *name)
{
    for (int i = 0; i < BIU_OP_COUNT; i++)
    {
        if (biu_op_name_matches(name, biu_op_index_table[i].name))
            return i;
    }
    return -1;
}

int biu_op_index_of_symbol(biu_ptr symbol)
{
    if (!biu_is_symbol(symbol))
        return -1;
    biu_ptr name = biu_slot_ptr(((biu_object *)symbol)->body[BIU_SYMBOL_NAME_FIELD]);
    if (name == NULL)
        return -1;
    for (int i = 0; i < BIU_OP_COUNT; i++)
    {
        if (biu_bytes_eq_op_full_name(name, biu_op_index_table[i].name))
            return i;
    }
    return -1;
}

const char *biu_op_index_name(int index)
{
    if (index < 0 || index >= BIU_OP_COUNT)
        return NULL;
    return biu_op_index_table[index].name;
}

int biu_op_arity_of_index(int index)
{
    if (index < 0 || index >= BIU_OP_COUNT)
        return 0;
    return biu_op_index_table[index].arity;
}

// 实现槽对象：函数对象（type → 函数描述对象，普通或类型特化）或函数描述对象本身
static bool biu_is_op_impl_func(biu_ptr fn)
{
    if (fn == NULL || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT)
        return false;
    if (biu_is_func_desc(fn))
        return true;
    biu_object *o = (biu_object *)fn;
    if (biu_is_type_spec(fn))
    {
        biu_ptr raw = biu_spec_raw(o);
        return raw != NULL && biu_is_func_desc(raw);
    }
    biu_ptr descPtr = o->type;
    if (descPtr == NULL || ((biu_object *)descPtr)->head.type != GC_TYPE_OBJECT)
        return false;
    if (biu_is_func_desc(descPtr))
        return true;
    if (biu_is_type_spec(descPtr))
    {
        biu_ptr raw = biu_spec_raw((biu_object *)descPtr);
        return raw != NULL && biu_is_func_desc(raw);
    }
    return false;
}

biu_ptr biu_op_impl_list(biu_ptr cls, int index)
{
    if (index < 0 || index >= BIU_OP_COUNT)
        return NULL;
    if (!biu_is_class(cls))
        return NULL;
    biu_object *c = (biu_object *)cls;
    if (c->size <= BIU_CLASS_OP_TABLE_FIELD)
        return NULL;
    biu_ptr tablePtr = biu_slot_ptr(c->body[BIU_CLASS_OP_TABLE_FIELD]);
    if (tablePtr == NULL || ((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *table = (biu_tuple *)tablePtr;
    if ((size_t)index >= table->size)
        return NULL;
    return biu_slot_ptr(table->value[index]);
}

bool biu_op_table_check(runtime_ctx *ctx, biu_ptr opTable)
{
    if (opTable == NULL)
        return true; // 该类完全未重载任何运算符（§5.2.1 规则 8）
    if (ctx == NULL)
        return false;
    if (((biu_object *)opTable)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // 运算符重载表须为 biu_tuple
        return false;
    }
    biu_tuple *table = (biu_tuple *)opTable;
    if (table->size != BIU_OP_COUNT)
    {
        biu_type_sys_error(ctx); // 长度须恰为可重载运算符数量
        return false;
    }
    for (int i = 0; i < BIU_OP_COUNT; i++)
    {
        biu_ptr listPtr = biu_slot_ptr(table->value[i]);
        if (listPtr == NULL)
            continue; // 该运算符完全未重载（规则 7）
        if (((biu_object *)listPtr)->head.type != GC_TYPE_TUPLE)
        {
            biu_type_sys_error(ctx); // op_impl_list 须为 biu_tuple
            return false;
        }
        biu_tuple *list = (biu_tuple *)listPtr;
        if (list->size % BIU_OP_IMPL_STRIDE != 0)
        {
            biu_type_sys_error(ctx); // 长度须为 3 的整数倍（规则 4）
            return false;
        }
        int arity = biu_op_arity_of_index(i);
        for (size_t g = 0; g < list->size; g += BIU_OP_IMPL_STRIDE)
        {
            biu_ptr left = biu_slot_ptr(list->value[g + BIU_OP_IMPL_LEFT_OFF]);
            biu_ptr right = biu_slot_ptr(list->value[g + BIU_OP_IMPL_RIGHT_OFF]);
            biu_ptr fn = biu_slot_ptr(list->value[g + BIU_OP_IMPL_FUNC_OFF]);
            if (arity == 1)
            {
                // 单操作数运算符：右操作数类型必须为 None（NULL）（规则 6）
                if (right != NULL)
                {
                    biu_type_sys_error(ctx);
                    return false;
                }
                if (i == (int)BIU_OP_IDX_CONVERT)
                {
                    // Convert 的左槽是目标类型（具体类型或 Self），不是操作数约束
                    if (left == NULL || !biu_is_type_object(left))
                    {
                        biu_type_sys_error(ctx);
                        return false;
                    }
                }
                else if (!biu_is_self_type(left))
                {
                    // 其余一元：右为 None → Self 只能出现在左操作数（规则 5）
                    biu_type_sys_error(ctx);
                    return false;
                }
            }
            else if (!biu_is_self_type(left) && !biu_is_self_type(right))
            {
                biu_type_sys_error(ctx); // 左/右操作数类型至少一个为 Self（规则 5）
                return false;
            }
            if (!biu_is_op_impl_func(fn))
            {
                biu_type_sys_error(ctx); // 实现槽须指向函数对象
                return false;
            }
        }
    }
    return true;
}

// ---- 运算符实现登记（docs/grammar/class.md §6.3） ----

// 函数对象 / 描述对象 → 其**函数描述对象**（与 ops.c 的 ops_func_desc_of 同义；
// 类型特化的描述对象取原始类型）。非函数 → NULL。
static biu_object *biu_op_desc_of(biu_ptr fn)
{
    if (fn == NULL || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *o = (biu_object *)fn;
    if (biu_is_func_desc(fn))
        return o;
    if (biu_is_type_spec(fn))
    {
        biu_ptr raw = biu_spec_raw(o);
        return (raw != NULL && biu_is_func_desc(raw)) ? (biu_object *)raw : NULL;
    }
    biu_ptr descPtr = o->type;
    if (descPtr == NULL || ((biu_object *)descPtr)->head.type != GC_TYPE_OBJECT)
        return NULL;
    if (biu_is_func_desc(descPtr))
        return (biu_object *)descPtr;
    if (biu_is_type_spec(descPtr))
    {
        biu_ptr raw = biu_spec_raw((biu_object *)descPtr);
        return (raw != NULL && biu_is_func_desc(raw)) ? (biu_object *)raw : NULL;
    }
    return NULL;
}

// 运算符实现登记（声明见 type_sys.h）：按 fn 的**声明参数约束**组三元组并追加到
// class __op_table[index]。校验失败 → 置错且不写入（表 / 列表的懒建只在通过校验后发生）。
void biu_op_impl_add(runtime_ctx *ctx, biu_ptr cls, size_t index, biu_ptr fn)
{
    if (ctx == NULL)
        return; // 无法置错
    if (ctx->state == NULL)
    {
        biu_type_sys_error(ctx);
        return;
    }
    if (!biu_is_class(cls))
    {
        biu_type_sys_error(ctx); // 目标必须是 class 对象
        return;
    }
    if (index >= (size_t)BIU_OP_COUNT)
    {
        biu_type_sys_error(ctx); // 索引越界（生成代码传入了非法常量）
        return;
    }
    biu_object *desc = biu_op_desc_of(fn);
    if (desc == NULL || desc->size <= BIU_FUNC_ARG_DESC_FIELD)
    {
        biu_type_sys_error(ctx); // 实现必须是函数对象 / 函数描述对象
        return;
    }
    biu_ptr argPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    if (argPtr == NULL || ((biu_object *)argPtr)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // 参数描述表缺失 / 非元组
        return;
    }
    biu_tuple *argDesc = (biu_tuple *)argPtr;
    const int arity = biu_op_arity_of_index((int)index);
    const size_t count = argDesc->size / BIU_PARAM_STRIDE;
    if ((size_t)arity != count)
    {
        biu_type_sys_error(ctx); // 参数个数必须等于运算符 arity（一元 1 / 二元 2）
        return;
    }
    // 约束槽经 biu_slot_ptr 归一（防全 F / tag）；NULL = builtin.None。
    biu_ptr left = biu_slot_ptr(argDesc->value[BIU_PARAM_TYPE_OFF]);
    biu_ptr right = arity == 2
                        ? biu_slot_ptr(argDesc->value[BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF])
                        : NULL;
    if (index == BIU_OP_IDX_CONVERT)
    {
        // Convert：参数 = 被转换对象（必须 Self）；返回约束 = 目标类型，存进左槽。
        if (arity != 1 || !biu_is_self_type(left))
        {
            biu_type_sys_error(ctx); // Convert 只允许 1 个 Self 参数（源类型）
            return;
        }
        if (desc->size <= BIU_FUNC_RET_FIELD)
        {
            biu_type_sys_error(ctx); // 函数描述缺返回约束槽
            return;
        }
        biu_ptr target = biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]);
        if (target == NULL || !biu_is_type_object(target))
        {
            biu_type_sys_error(ctx); // 目标类型必须是非 None 的类型对象
            return;
        }
        left = target;  // 左槽 = 目标类型（不是左操作数）
        right = NULL;   // Convert 没有第二个操作数
    }
    else if ((arity == 1 && !biu_is_self_type(left)) ||
             (arity == 2 && !biu_is_self_type(left) && !biu_is_self_type(right)))
    {
        // 至少一个参数的约束必须是 Self（§5.2.1 规则 5：承载侧据此匹配）
        biu_type_sys_error(ctx);
        return;
    }

    biu_object *c = (biu_object *)cls;
    biu_ptr tablePtr = c->size > BIU_CLASS_OP_TABLE_FIELD
                           ? biu_slot_ptr(c->body[BIU_CLASS_OP_TABLE_FIELD])
                           : NULL;
    biu_tuple *table = NULL;
    bool freshTable = false;
    if (tablePtr == NULL)
    {
        table = createGCTuple(ctx->state, /*pin=*/true, BIU_OP_COUNT);
        if (table == NULL)
        {
            biu_type_sys_error(ctx); // OOM
            return;
        }
        for (int i = 0; i < BIU_OP_COUNT; i++)
            table->value[i] = NULL;
        freshTable = true;
    }
    else
    {
        if (((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE ||
            ((biu_tuple *)tablePtr)->size != BIU_OP_COUNT)
        {
            biu_type_sys_error(ctx); // __op_table 结构非法（长度必须恰为 BIU_OP_COUNT）
            return;
        }
        table = (biu_tuple *)tablePtr;
    }

    biu_ptr listPtr = biu_slot_ptr(table->value[index]);
    biu_tuple *list = NULL;
    size_t size = 0;
    if (listPtr != NULL)
    {
        if (((biu_object *)listPtr)->head.type != GC_TYPE_TUPLE ||
            ((biu_tuple *)listPtr)->size % BIU_OP_IMPL_STRIDE != 0)
        {
            biu_type_sys_error(ctx); // op_impl_list 结构非法
            if (freshTable)
                unpinGCItem(table);
            return;
        }
        list = (biu_tuple *)listPtr;
        size = list->size;
    }

    biu_tuple *grown = createGCTuple(ctx->state, /*pin=*/true, size + BIU_OP_IMPL_STRIDE);
    if (grown == NULL)
    {
        biu_type_sys_error(ctx); // OOM
        if (freshTable)
            unpinGCItem(table);
        return;
    }
    for (size_t i = 0; i < size; i++)
        grown->value[i] = list->value[i];
    grown->value[size + BIU_OP_IMPL_LEFT_OFF] = left;
    grown->value[size + BIU_OP_IMPL_RIGHT_OFF] = right;
    grown->value[size + BIU_OP_IMPL_FUNC_OFF] = fn;
    // 注意：table 是 **biu_tuple**（value[] 布局），不能用 object_set_field（那是 biu_object
    // 的 body[] 布局）——直接写 value 槽（与 builtin.c 装配元组的写法一致）。
    table->value[index] = (biu_ptr)grown;
    if (freshTable)
        object_set_field(c, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
    unpinGCItem(grown); // 已由 table 保活
    if (freshTable)
        unpinGCItem(table); // 已由 class body[6] 保活
}

// ---- 运算符重载分派与求值（§5.2.2） ----
// 单侧检索（规则 1/2/3/4）：在承载侧操作数 owner 所属 class 的 __op_table[index] 中
// 逆序匹配 op_impl_list 组。ownerPos / otherPos 是承载侧 / 另一侧在组内的槽偏移
// （BIU_OP_IMPL_LEFT_OFF / BIU_OP_IMPL_RIGHT_OFF）。返回命中的实现槽；NULL = 该侧无匹配。
// 仅在表结构非法时置错并把 *ok 置 false（结构错误不静默跳过）。
static biu_ptr biu_op_match_side(runtime_ctx *ctx, biu_ptr owner, biu_ptr other, int index,
                                 int ownerPos, int otherPos, int arity, bool *ok,
                                 biu_ptr *outOwnerType)
{
    *ok = true;
    if (outOwnerType != NULL)
        *outOwnerType = (biu_ptr)biu_class_env_of(owner); // 保留现代 type_spec 身份
    // 承载侧的「当前类型」：实例 → 其 class、class → 自身、type_spec → 原始类型（§8.2）；
    // 再取原始 class 定位 __op_table（biu_op_impl_list 只接受 class）
    biu_object *ownerClass = biu_class_of(biu_self_type_of(owner));
    if (ownerClass == NULL)
        return NULL; // 承载侧不是 class → 该侧无表（如原生值、元类型）
    biu_ptr listPtr = biu_op_impl_list((biu_ptr)ownerClass, index);
    if (listPtr == NULL)
        return NULL; // 该类未重载该运算符（§5.2.1 规则 7/8）
    if (((biu_object *)listPtr)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // op_impl_list 须为 biu_tuple
        *ok = false;
        return NULL;
    }
    biu_tuple *list = (biu_tuple *)listPtr;
    if (list->size % BIU_OP_IMPL_STRIDE != 0)
    {
        biu_type_sys_error(ctx); // 长度须为 3 的整数倍（§5.2.1 规则 4）
        *ok = false;
        return NULL;
    }
    // 逆序匹配（规则 2）：同一运算符多组实现时后写入者优先
    for (size_t g = list->size; g >= BIU_OP_IMPL_STRIDE; g -= BIU_OP_IMPL_STRIDE)
    {
        size_t base = g - BIU_OP_IMPL_STRIDE;
        biu_ptr cOwner = biu_slot_ptr(list->value[base + ownerPos]);
        if (!biu_is_self_type(cOwner))
            continue; // 承载侧约束须为 Self（规则 3）
        biu_ptr cOther = biu_slot_ptr(list->value[base + otherPos]);
        if (arity == 1)
        {
            if (cOther != NULL)
                continue; // 单操作数运算符右操作数类型须为 None（§5.2.1 规则 6）
        }
        else
        {
            if (biu_is_self_type(cOther))
                cOther = (biu_ptr)biu_self_type_of(owner); // 组内 Self = 承载侧当前类型（规则 5）
            if (!biu_obj_is_type(ctx, other, cOther))
                continue; // 另一操作数不满足该侧类型约束（规则 4）
        }
        biu_ptr fn = biu_slot_ptr(list->value[base + BIU_OP_IMPL_FUNC_OFF]);
        if (fn == NULL || !biu_is_op_impl_func(fn))
        {
            biu_type_sys_error(ctx); // 命中但实现槽非法（构建期缺陷，不静默跳过）
            *ok = false;
            return NULL;
        }
        return fn;
    }
    return NULL;
}

// 规则 1 的完整匹配阶段：先左表，失败后反射右表。只读取 / 判定，不调用实现、不装配 callee。
// *ok=false 表示表结构错误（ctx->exception 已置）；无匹配时 impl == NULL 且 *ok == true。
static biu_ptr biu_op_lookup_impl(runtime_ctx *ctx, int index, biu_ptr left, biu_ptr right,
                                  int arity, bool *ok, biu_ptr *outOwnerType)
{
    *ok = true;
    biu_ptr ownerType = NULL;
    biu_ptr impl = biu_op_match_side(ctx, left, right, index, BIU_OP_IMPL_LEFT_OFF,
                                     BIU_OP_IMPL_RIGHT_OFF, arity, ok, &ownerType);
    if (impl == NULL && *ok && arity == 2)
    {
        // 反射：承载侧换成右操作数（组内 Self 随之解析为右操作数的当前类型）
        biu_ptr rightOwnerType = NULL;
        impl = biu_op_match_side(ctx, right, left, index, BIU_OP_IMPL_RIGHT_OFF,
                                 BIU_OP_IMPL_LEFT_OFF, arity, ok, &rightOwnerType);
        ownerType = rightOwnerType;
    }
    if (outOwnerType != NULL)
        *outOwnerType = ownerType;
    return impl;
}

bool biu_op_has_impl(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right,
                     bool *error)
{
    if (error != NULL)
        *error = false;
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法做类型侧检查；不置错（与分派不可装配时一致）
    left = biu_value_unwrap(left);
    if (right != NULL)
        right = biu_value_unwrap(right);
    if (opIndex < 0 || (size_t)opIndex >= (size_t)BIU_OP_COUNT)
    {
        biu_type_sys_error(ctx); // 索引越界
        if (error != NULL)
            *error = true;
        return false;
    }
    if (opIndex == BIU_OP_IDX_CONVERT)
    {
        biu_type_sys_error(ctx); // Convert 需要目标类型，不属于普通索引匹配
        if (error != NULL)
            *error = true;
        return false;
    }
    const int arity = biu_op_arity_of_index((int)opIndex);
    if (left == NULL || (arity == 1 ? right != NULL : right == NULL))
    {
        biu_type_sys_error(ctx); // 操作数个数与运算符 arity 不符
        if (error != NULL)
            *error = true;
        return false;
    }
    bool ok = true;
    biu_ptr ownerType = NULL;
    biu_ptr impl = biu_op_lookup_impl(ctx, (int)opIndex, left, right, arity, &ok, &ownerType);
    if (!ok || ctx->exception != NULL)
    {
        if (error != NULL)
            *error = true;
        return false;
    }
    return impl != NULL;
}

// 命中运算符实现后的可调用对象：类方法形态要求 self 槽为空、Self 上下文为承载实现的
// 类特化身份。非泛型类（raw class）直接复用共享条目（不改写 self / selfType 槽）；泛型
// 类 type_spec、描述对象条目、泛型方法条目需要派生或包装（pin 到调用结束）。
static biu_object *biu_op_make_callee(runtime_ctx *ctx, biu_object *impl, biu_ptr ownerType,
                                      bool *created)
{
    *created = false;
    if (biu_is_func_desc(impl) || biu_is_type_spec(impl))
    {
        biu_object *callee = createGCObject(ctx->state, /*pin=*/true, (biu_ptr)impl, NULL,
                                            BIU_FUNC_OBJ_SIZE);
        if (callee == NULL)
        {
            biu_type_sys_error(ctx);
            return NULL;
        }
        object_set_field(callee, BIU_FUNC_OBJ_SELF_TYPE_FIELD, ownerType, FIELD_TAG_COMMON);
        *created = true;
        return callee;
    }
    // 只有承载侧是类型特化类（泛型类）时才需要派生，以保留 type_spec 身份。raw class /
    // 无类环境（原生值、旧测试里手工构造的函数对象）保持原条目原样：不改写 self 槽，
    // 也不引入多余的函数对象副本（Self 约束仍从条目自身 self / selfType 槽解析）。
    if (ownerType == NULL || !biu_is_type_spec(ownerType))
        return impl;
    biu_ptr currentSelfType = NULL;
    if (impl->size > BIU_FUNC_OBJ_SELF_TYPE_FIELD)
        currentSelfType = biu_slot_ptr(impl->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]);
    if (currentSelfType == ownerType)
        return impl;
    biu_ptr derived = biu_func_obj_derive_self_type(ctx, (biu_ptr)impl, ownerType, /*pin=*/true);
    if (derived == NULL)
        return NULL;
    *created = true;
    return (biu_object *)derived;
}

static biu_ptr biu_call_op_at_impl(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left,
                                   biu_ptr right, bool keepRef)
{
    if (ctx == NULL || ctx->state == NULL || ctx->callerFrame == NULL)
        return NULL; // 无法装配调用（ctx == NULL 亦无法置错，与既有函数一致）
    // 操作数可能是接口约束视图：运算符分派按底层数据执行。
    left = biu_value_unwrap(left);
    if (right != NULL)
        right = biu_value_unwrap(right);
    if (opIndex < 0 || (size_t)opIndex >= (size_t)BIU_OP_COUNT)
    {
        biu_type_sys_error(ctx); // 索引越界（生成代码传入了非法常量）
        return NULL;
    }
    if (opIndex == BIU_OP_IDX_CONVERT)
    {
        biu_type_sys_error(ctx); // Convert 需要目标类型；用 biu_call_convert
        return NULL;
    }
    const int index = (int)opIndex;
    int arity = biu_op_arity_of_index(index);
    if (left == NULL)
    {
        biu_type_sys_error(ctx); // 左操作数缺失
        return NULL;
    }
    if (arity == 1 ? (right != NULL) : (right == NULL))
    {
        biu_type_sys_error(ctx); // 操作数个数与运算符 arity 不符
        return NULL;
    }
    // builtin.Bool 的 LogicNot 特判：True / False 直接互反。Bool 本身没有 __op_table，
    // 也不为它增加类成员或运算符实现；这里在分派前完成两锚点的身份判定。其它值仍走
    // 既有 __op_table 路径（用户类 LogicNot 不变；Int 等未重载类型仍分派失败）。
    if (opIndex == BIU_OP_IDX_LOGIC_NOT)
    {
        biu_ptr trueSym = biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
        biu_ptr falseSym = biu_builtin_var_at(ctx, BIU_BUILTIN_FALSE);
        biu_ptr value = biu_slot_ptr(left);
        if (trueSym != NULL && falseSym != NULL)
        {
            if (value == trueSym)
                return falseSym;
            if (value == falseSym)
                return trueSym;
        }
    }
    // 规则 1：先检索左操作数的 __op_table，无法正确匹配时再检索右操作数的；与
    // biu_op_has_impl 共用同一匹配 helper。
    bool ok = true;
    biu_ptr ownerType = NULL;
    biu_ptr impl = biu_op_lookup_impl(ctx, index, left, right, arity, &ok, &ownerType);
    if (!ok)
        return NULL;
    if (impl == NULL)
    {
        biu_type_sys_error(ctx); // 分派失败：两侧操作数均无匹配实现
        return NULL;
    }
    // 规则 6：重载实现按「类方法」执行——self 槽（body[0]）不指向操作数实例；Self 上下文
    // 应为承载实现的类特化身份（泛型类的 type_spec 不能降成 raw class）。操作数仍只作
    // 位置实参（二元 2 个：左、右；一元 1 个：左）。
    bool createdCallee = false;
    biu_object *callee = biu_op_make_callee(ctx, (biu_object *)impl, ownerType, &createdCallee);
    if (callee == NULL)
        return NULL; // error 已置
    biu_tuple *args = createGCTuple(ctx->state, /*pin=*/true, arity == 2 ? 2 : 1);
    if (args == NULL)
    {
        if (createdCallee)
            unpinGCItem(callee);
        biu_type_sys_error(ctx);
        return NULL;
    }
    args->value[0] = left; // 一元 = 被操作对象；二元 = 左操作数
    if (arity == 2)
        args->value[1] = right;
    biu_ptr result = keepRef ? biu_call_keep_ref(ctx, (biu_ptr)callee, (biu_ptr)args, NULL)
                            : biu_call(ctx, (biu_ptr)callee, (biu_ptr)args, NULL);
    // 实参元组与（描述对象形态的）包装函数对象均为本函数私有：调用结束即解除 pin
    //（不可达 → 交 GC 回收）
    unpinGCItem(args);
    if (createdCallee)
        unpinGCItem(callee);
    if (ctx->exception != NULL)
        return NULL; // 装配/执行失败（错误标志由 biu_call 置，本函数不清除）
    return result;
}

biu_ptr biu_call_op_at(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right)
{
    return biu_call_op_at_impl(ctx, opIndex, left, right, /*keepRef=*/false);
}

// 保持 ref 的运算符分派：与 biu_call_op_at 同语义，但实现返回 ref 时不调用
// biu_ref_resolve（Index 赋值目标 / ref(...) 内层使用，docs/runtime/list.md §5）。
biu_ptr biu_call_op_at_keep_ref(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right)
{
    return biu_call_op_at_impl(ctx, opIndex, left, right, /*keepRef=*/true);
}

// 符号量入口（§5.2.2）：先解析出索引再委托。运算符符号量的生产方（生成代码）走
// biu_call_op_at 直取索引；本包装保留给以符号量为入口的调用方（测试 / 反射路径）。
biu_ptr biu_call_op(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right)
{
    if (ctx == NULL)
        return NULL;
    op = biu_value_unwrap(op);
    const int index = biu_op_index_of_symbol(op);
    if (index < 0)
    {
        biu_type_sys_error(ctx); // 非 Operator 符号量 / 六个比较符号（不占索引，§5.1）
        return NULL;
    }
    return biu_call_op_at(ctx, (biu_op_index)index, left, right);
}

// 类型精确相等（§5.2.3）：同一类型对象，或互相扩展（结构相同的 type_spec / interface
// 视为同一类型；类仍按身份精确匹配）。仅用于 Convert 的目标类型匹配。
static bool biu_type_exact_equal(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    if (a == b)
        return a != NULL;
    if (a == NULL || b == NULL)
        return false;
    if (!biu_is_type_object(a) || !biu_is_type_object(b))
        return false;
    return biu_type_is_type(ctx, a, b) && biu_type_is_type(ctx, b, a);
}

biu_ptr biu_call_convert(runtime_ctx *ctx, biu_ptr obj, biu_ptr targetType)
{
    if (ctx == NULL || ctx->state == NULL || ctx->callerFrame == NULL)
        return NULL; // 无法装配调用（ctx == NULL 亦无法置错）
    obj = biu_value_unwrap(obj);
    targetType = biu_value_unwrap(targetType);
    if (obj == NULL)
    {
        biu_type_sys_error(ctx); // 被转换对象缺失（None 没有所属类）
        return NULL;
    }
    if (targetType == NULL || ((biu_object *)targetType)->head.type != GC_TYPE_OBJECT ||
        !biu_is_type_object(targetType) ||
        ((biu_object *)targetType)->extendType == BIU_TYPE_VAR_EXTEND_TYPE)
    {
        biu_type_sys_error(ctx); // 目标必须是具体类型对象（非 None / 实例 / 类型占位符）
        return NULL;
    }

    biu_object *srcClass = biu_class_of(biu_self_type_of(obj));
    if (srcClass == NULL)
    {
        biu_type_sys_error(ctx); // 源对象没有可承载 __op_table 的 class
        return NULL;
    }
    biu_ptr listPtr = biu_op_impl_list((biu_ptr)srcClass, BIU_OP_IDX_CONVERT);
    if (listPtr == NULL)
    {
        biu_type_sys_error(ctx); // 源类没有 Convert 重载
        return NULL;
    }
    if (((biu_object *)listPtr)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // op_impl_list 须为 biu_tuple
        return NULL;
    }
    biu_tuple *list = (biu_tuple *)listPtr;
    if (list->size % BIU_OP_IMPL_STRIDE != 0)
    {
        biu_type_sys_error(ctx); // 长度须为 3 的整数倍
        return NULL;
    }

    // 逆序匹配：同目标多实现时后登记者优先（与 §5.2.2 规则 2 一致）
    for (size_t g = list->size; g >= BIU_OP_IMPL_STRIDE; g -= BIU_OP_IMPL_STRIDE)
    {
        size_t base = g - BIU_OP_IMPL_STRIDE;
        biu_ptr declared = biu_slot_ptr(list->value[base + BIU_OP_IMPL_LEFT_OFF]);
        biu_ptr right = biu_slot_ptr(list->value[base + BIU_OP_IMPL_RIGHT_OFF]);
        if (right != NULL)
        {
            biu_type_sys_error(ctx); // Convert 没有第二个操作数（构建期缺陷，不静默跳过）
            return NULL;
        }
        if (declared == NULL || !biu_is_type_object(declared))
        {
            biu_type_sys_error(ctx); // 目标类型槽非法（构建期缺陷）
            return NULL;
        }
        if (biu_is_self_type(declared))
            declared = (biu_ptr)srcClass; // `-> Self`：显式恒等重载的目标 = 源类
        if (!biu_type_exact_equal(ctx, declared, targetType))
            continue;

        biu_ptr fn = biu_slot_ptr(list->value[base + BIU_OP_IMPL_FUNC_OFF]);
        if (fn == NULL || !biu_is_op_impl_func(fn))
        {
            biu_type_sys_error(ctx); // 命中但实现槽非法
            return NULL;
        }

        // 与 biu_call_op_at 相同的类方法调用形态，且保留源对象的类特化身份
        //（泛型类的 Convert 实现 / 泛型方法描述对象）。操作数只有 obj 一个位置实参。
        bool createdCallee = false;
        biu_object *callee = biu_op_make_callee(ctx, (biu_object *)fn,
                                                (biu_ptr)biu_class_env_of(obj), &createdCallee);
        if (callee == NULL)
            return NULL; // error 已置
        biu_tuple *args = createGCTuple(ctx->state, /*pin=*/true, 1);
        if (args == NULL)
        {
            if (createdCallee)
                unpinGCItem(callee);
            biu_type_sys_error(ctx);
            return NULL;
        }
        args->value[0] = obj;
        biu_ptr result = biu_call(ctx, (biu_ptr)callee, (biu_ptr)args, NULL);
        unpinGCItem(args);
        if (createdCallee)
            unpinGCItem(callee);
        if (ctx->exception != NULL)
            return NULL; // 实现自身失败（错误标志由 biu_call / 实现置）
        if (result == NULL || !biu_obj_is_type(ctx, result, targetType))
        {
            biu_type_sys_error(ctx); // 结果不满足目标类型（None 也不是有效转换结果）
            return NULL;
        }
        return result;
    }

    biu_type_sys_error(ctx); // 无匹配实现
    return NULL;
}

// ---- 占位符消去辅助（§8.2 规则 5 复合实参递归） ----

// 值（或其内部）是否含占位符 type_var
static bool biu_contains_placeholder(biu_ptr value)
{
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)value;
    if (biu_is_type_var(value))
        return true;
    if (biu_is_type_spec(value))
    {
        biu_tuple *layers = biu_spec_layers(o);
        if (layers == NULL)
            return false;
        for (size_t i = 0; i < layers->size; i++)
        {
            biu_ptr layerPtr = layers->value[i];
            if (layerPtr == NULL || ((biu_object *)layerPtr)->head.type != GC_TYPE_TUPLE)
                continue;
            biu_tuple *layer = (biu_tuple *)layerPtr;
            for (size_t j = 0; j < layer->size; j++)
            {
                if (biu_contains_placeholder(layer->value[j]))
                    return true;
            }
        }
        return false;
    }
    if (biu_is_type_exp(value))
    {
        for (uint32_t m = 0; m + BIU_TYPE_EXP_MEMBERS_BASE < o->size; m++)
        {
            if (biu_contains_placeholder(biu_slot_ptr(o->body[BIU_TYPE_EXP_MEMBERS_BASE + m])))
                return true;
        }
        return false;
    }
    if (biu_is_interface(value))
    {
        biu_ptr d = biu_slot_ptr(o->body[BIU_INTERFACE_DESC_FIELD]);
        if (d == NULL || ((biu_object *)d)->head.type != GC_TYPE_TUPLE)
            return false;
        biu_tuple *desc = (biu_tuple *)d;
        for (size_t k = 1; k < desc->size; k += 2)
        {
            if (biu_contains_placeholder(biu_slot_ptr(desc->value[k])))
                return true;
        }
        // 方法参数签名表同样可能携带占位符（例如接口作为泛型实参时）。
        biu_ptr sigsPtr = o->size > BIU_INTERFACE_METHOD_SIGS_FIELD
                              ? biu_slot_ptr(o->body[BIU_INTERFACE_METHOD_SIGS_FIELD])
                              : NULL;
        biu_tuple *sigs = (sigsPtr != NULL && ((biu_object *)sigsPtr)->head.type == GC_TYPE_TUPLE)
                              ? (biu_tuple *)sigsPtr
                              : NULL;
        if (sigs != NULL)
        {
            for (size_t i = 0; i < sigs->size; i++)
            {
                biu_ptr sigPtr = sigs->value[i];
                if (sigPtr == NULL || ((biu_object *)sigPtr)->head.type != GC_TYPE_TUPLE)
                    continue;
                biu_tuple *sig = (biu_tuple *)sigPtr;
                if (sig->size % BIU_PARAM_STRIDE != 0)
                    continue;
                for (size_t j = 0; j < sig->size / BIU_PARAM_STRIDE; j++)
                {
                    biu_ptr constraint =
                        biu_slot_ptr(sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
                    if (biu_contains_placeholder(constraint))
                        return true;
                }
            }
        }
        return false;
    }
    return false;
}

// 类型占位符消解上下文：最多两层声明环境（函数自身 → 所属类）。legacyTypeSpec=true
// 保持既有“type_spec 按相同层数 env 位置填充”的行为（biu_fill_type_var /
// biu_resolve_param_constraint_self 既有路径）；新约束解析用 false，对 type_spec 的
// 层内实参递归消解，支持 `List{T}` 中 T 来自任意一层声明环境。
typedef struct
{
    runtime_ctx *ctx;
    biu_object *env1;
    biu_object *env2;
    biu_tuple *names1;
    biu_tuple *names2;
    biu_ptr selfType;
    bool legacyTypeSpec;
} biu_type_fill_ctx;

static biu_ptr biu_fill_named_var_ctx(biu_type_fill_ctx *fc, biu_ptr typeVar)
{
    runtime_ctx *ctx = fc->ctx;
    if (biu_is_self_type(typeVar))
    {
        if (fc->selfType == NULL)
        {
            biu_type_sys_error(ctx); // 无当前类型上下文 → 无法解析 Self
            return NULL;
        }
        return fc->selfType;
    }
    biu_ptr name = biu_slot_ptr(((biu_object *)typeVar)->body[BIU_TYPE_VAR_NAME_FIELD]);
    for (int layer = 0; layer < 2; ++layer)
    {
        biu_object *env = layer == 0 ? fc->env1 : fc->env2;
        biu_tuple *nameTable = layer == 0 ? fc->names1 : fc->names2;
        if (nameTable == NULL)
            continue;
        size_t p = biu_param_lookup(nameTable, name);
        if (p == (size_t)-1)
            continue;
        if (env == NULL)
        {
            biu_type_sys_error(ctx); // 名字在表中但缺少对应特化环境
            return NULL;
        }
        biu_tuple *envInner = biu_spec_innermost_layer(env);
        if (envInner == NULL || p >= envInner->size)
        {
            biu_type_sys_error(ctx); // env 最内层缺对应实参
            return NULL;
        }
        biu_ptr arg = envInner->value[p];
        if (arg == NULL || biu_is_type_var(arg))
        {
            biu_type_sys_error(ctx); // env 对应实参缺失 / 仍为占位符 → 无法完全消去
            return NULL;
        }
        return arg;
    }
    biu_type_sys_error(ctx); // 名字不在任何参数名表
    return NULL;
}

// 用已解析层表重建 type_spec（raw 保持共享）。
static biu_ptr biu_type_spec_with_layers(runtime_ctx *ctx, biu_ptr raw, biu_tuple *layers)
{
    biu_ptr typeSpec = biu_builtin_var(ctx, "TypeSpec");
    if (typeSpec == NULL || ((biu_object *)typeSpec)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx); // 锚点未注册 → 无法构造
        return NULL;
    }
    biu_object *spec = createGCObject(ctx->state, false, typeSpec, NULL, 2);
    if (spec == NULL)
    {
        biu_type_sys_error(ctx); // OOM
        return NULL;
    }
    spec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    object_set_field(spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)layers, FIELD_TAG_COMMON);
    object_set_field(spec, BIU_TYPE_SPEC_RAW_FIELD, raw, FIELD_TAG_COMMON);
    return (biu_ptr)spec;
}

static biu_ptr biu_fill_composite_ctx(biu_type_fill_ctx *fc, biu_ptr value)
{
    runtime_ctx *ctx = fc->ctx;
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_OBJECT)
        return value;
    if (biu_is_type_var(value))
        return biu_fill_named_var_ctx(fc, value);
    if (!biu_contains_placeholder(value))
        return value; // 无占位符 → 原样
    biu_object *o = (biu_object *)value;
    if (biu_is_type_spec(value))
    {
        if (fc->legacyTypeSpec)
            return biu_fill_type_var(ctx, (biu_ptr)fc->env1, value);
        biu_ptr layersPtr = biu_slot_ptr(o->body[BIU_TYPE_SPEC_ARGS_FIELD]);
        biu_ptr rawPtr = biu_slot_ptr(o->body[BIU_TYPE_SPEC_RAW_FIELD]);
        if (layersPtr == NULL || ((biu_object *)layersPtr)->head.type != GC_TYPE_TUPLE ||
            rawPtr == NULL || ((biu_object *)rawPtr)->head.type != GC_TYPE_OBJECT)
        {
            biu_type_sys_error(ctx); // type_spec 布局非法
            return NULL;
        }
        biu_tuple *layers = (biu_tuple *)layersPtr;
        biu_tuple *newLayers = createGCTuple(ctx->state, true, layers->size);
        if (newLayers == NULL)
        {
            biu_type_sys_error(ctx); // OOM
            return NULL;
        }
        for (size_t li = 0; li < layers->size; ++li)
        {
            biu_ptr layerPtr = layers->value[li];
            if (layerPtr == NULL || ((biu_object *)layerPtr)->head.type != GC_TYPE_TUPLE)
            {
                unpinGCItem(newLayers);
                biu_type_sys_error(ctx);
                return NULL;
            }
            biu_tuple *layer = (biu_tuple *)layerPtr;
            biu_tuple *newLayer = createGCTuple(ctx->state, true, layer->size);
            if (newLayer == NULL)
            {
                unpinGCItem(newLayers);
                biu_type_sys_error(ctx);
                return NULL;
            }
            for (size_t ai = 0; ai < layer->size; ++ai)
            {
                biu_ptr filled = biu_fill_composite_ctx(fc, layer->value[ai]);
                if (filled == NULL && ctx->exception != NULL)
                {
                    unpinGCItem(newLayer);
                    unpinGCItem(newLayers);
                    return NULL;
                }
                newLayer->value[ai] = filled;
            }
            newLayers->value[li] = (biu_ptr)newLayer;
            unpinGCItem(newLayer);
        }
        biu_ptr result = biu_type_spec_with_layers(ctx, rawPtr, newLayers);
        unpinGCItem(newLayers);
        return result;
    }
    if (biu_is_type_exp(value))
    {
        // 类型表达式：成员逐个消去（type_var 成员按名解析——简化，见 §16.3）
        biu_ptr typeExpType = biu_builtin_var(ctx, "TypeExp");
        if (typeExpType == NULL)
        {
            biu_type_sys_error(ctx); // 锚点未注册 → 无法构造
            return NULL;
        }
        biu_object *result = createGCObject(ctx->state, false, typeExpType, NULL, o->size);
        result->extendType = BIU_TYPE_EXP_EXTEND_TYPE;
        object_set_field(result, BIU_TYPE_EXP_KIND_FIELD, biu_slot_ptr(o->body[BIU_TYPE_EXP_KIND_FIELD]), FIELD_TAG_COMMON);
        for (uint32_t m = 0; m + BIU_TYPE_EXP_MEMBERS_BASE < o->size; m++)
        {
            biu_ptr member = biu_slot_ptr(o->body[BIU_TYPE_EXP_MEMBERS_BASE + m]);
            biu_ptr filled = biu_fill_composite_ctx(fc, member);
            if (filled == NULL && ctx->exception != NULL)
                return NULL;
            object_set_field(result, BIU_TYPE_EXP_MEMBERS_BASE + m, filled, FIELD_TAG_COMMON);
        }
        return (biu_ptr)result;
    }
    if (biu_is_interface(value))
    {
        // 接口：描述表约束与方法参数签名逐个消去（保留 tag 可读写性）
        biu_ptr interfaceType = biu_builtin_var(ctx, "Interface");
        if (interfaceType == NULL)
        {
            biu_type_sys_error(ctx); // 锚点未注册 → 无法构造
            return NULL;
        }
        const uint32_t resultSize = o->size > BIU_INTERFACE_METHOD_SIGS_FIELD
                                        ? o->size
                                        : (BIU_INTERFACE_METHOD_SIGS_FIELD + 1);
        biu_object *result = createGCObject(ctx->state, false, interfaceType, NULL, resultSize);
        result->extendType = BIU_INTERFACE_EXTEND_TYPE;
        object_set_field(result, BIU_INTERFACE_NAME_FIELD, biu_slot_ptr(o->body[BIU_INTERFACE_NAME_FIELD]), FIELD_TAG_COMMON);
        biu_ptr descPtr = biu_slot_ptr(o->body[BIU_INTERFACE_DESC_FIELD]);
        biu_tuple *desc = (descPtr != NULL && ((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)descPtr : NULL;
        if (desc != NULL)
        {
            biu_tuple *newDesc = createGCTuple(ctx->state, false, desc->size);
            for (size_t k = 0; k < desc->size; k += 2)
            {
                newDesc->value[k] = desc->value[k]; // 成员名原样
                uintptr_t rawConstraint = (uintptr_t)desc->value[k + 1];
                biu_ptr constraint = biu_slot_ptr((biu_ptr)rawConstraint);
                biu_ptr filled = constraint;
                if (constraint != NULL)
                {
                    filled = biu_fill_composite_ctx(fc, constraint);
                    if (filled == NULL && ctx->exception != NULL)
                        return NULL;
                }
                newDesc->value[k + 1] = (biu_ptr)biu_field_create(filled, biu_field_get_tag(rawConstraint));
            }
            object_set_field(result, BIU_INTERFACE_DESC_FIELD, (biu_ptr)newDesc, FIELD_TAG_COMMON);
        }
        biu_ptr sigsPtr = o->size > BIU_INTERFACE_METHOD_SIGS_FIELD
                              ? biu_slot_ptr(o->body[BIU_INTERFACE_METHOD_SIGS_FIELD])
                              : NULL;
        biu_tuple *sigs = (sigsPtr != NULL && ((biu_object *)sigsPtr)->head.type == GC_TYPE_TUPLE)
                              ? (biu_tuple *)sigsPtr
                              : NULL;
        if (sigs != NULL)
        {
            biu_tuple *newSigs = createGCTuple(ctx->state, false, sigs->size);
            for (size_t i = 0; i < sigs->size; i++)
            {
                biu_ptr sigPtr = sigs->value[i];
                if (sigPtr == NULL)
                {
                    newSigs->value[i] = NULL;
                    continue;
                }
                if (((biu_object *)sigPtr)->head.type != GC_TYPE_TUPLE)
                {
                    newSigs->value[i] = sigPtr; // 防御：畸形项原样保留
                    continue;
                }
                biu_tuple *sig = (biu_tuple *)sigPtr;
                if (sig->size % BIU_PARAM_STRIDE != 0)
                {
                    newSigs->value[i] = sigPtr; // 防御：畸形表原样保留
                    continue;
                }
                biu_tuple *newSig = createGCTuple(ctx->state, false, sig->size);
                for (size_t j = 0; j < sig->size / BIU_PARAM_STRIDE; j++)
                {
                    newSig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] =
                        sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF];
                    biu_ptr constraint =
                        biu_slot_ptr(sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
                    biu_ptr filled = constraint;
                    if (constraint != NULL)
                    {
                        filled = biu_fill_composite_ctx(fc, constraint);
                        if (filled == NULL && ctx->exception != NULL)
                            return NULL;
                    }
                    newSig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = filled;
                    newSig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] =
                        sig->value[j * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF];
                }
                newSigs->value[i] = (biu_ptr)newSig;
            }
            object_set_field(result, BIU_INTERFACE_METHOD_SIGS_FIELD, (biu_ptr)newSigs,
                             FIELD_TAG_COMMON);
        }
        else
        {
            object_set_field(result, BIU_INTERFACE_METHOD_SIGS_FIELD, NULL, FIELD_TAG_COMMON);
        }
        return (biu_ptr)result;
    }
    return value;
}

// 既有单环境接口包装（供 biu_fill_type_var / biu_resolve_param_constraint_self 使用）。
static biu_ptr biu_fill_named_var(runtime_ctx *ctx, biu_object *env, biu_ptr typeVar, biu_tuple *nameTable,
                                  biu_ptr selfType)
{
    biu_type_fill_ctx fc = {ctx, env, NULL, nameTable, NULL, selfType, true};
    return biu_fill_named_var_ctx(&fc, typeVar);
}

static biu_ptr biu_fill_composite(runtime_ctx *ctx, biu_object *env, biu_ptr value, biu_tuple *nameTable,
                                  biu_ptr selfType)
{
    biu_type_fill_ctx fc = {ctx, env, NULL, nameTable, NULL, selfType, true};
    return biu_fill_composite_ctx(&fc, value);
}

// ---- 特化调用参数约束惰性消解（§16.2 / call.md §4.2） ----

// 将参数描述对象的类型约束中的占位符按 env（type_spec 分层实参）消解为具体类型；
// nameTable = rawDesc（原始函数描述对象）的特化参数名表（body[BIU_FUNC_SPEC_DESC_FIELD]）。
//   constraint == NULL → 返回 NULL（= builtin.None 约束，不置错）；
//   env == NULL 且无 Self 上下文 → 约束即最终形态，原样返回；
//   type_var → Self（不带名字）→ selfType；其余 biu_fill_named_var（按名 → env 最内层实参）；
//   复合含占位符 → biu_fill_composite 递归消去；其余 → 原样。
// 出错返回 NULL 且置 ctx->exception（与 biu_fill_type_var 的消去失败约定一致）。
biu_ptr biu_resolve_param_constraint_self(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc,
                                          biu_ptr constraint, biu_ptr selfSource)
{
    if (ctx == NULL)
        return constraint; // 无 ctx → 无法消解，原样返回（保守）
    if (constraint == NULL)
        return NULL; // builtin.None 约束：严格，仅 NULL 实参通过
    biu_ptr selfType = biu_self_type_of(selfSource);
    if (env == NULL)
    {
        // 非特化调用：约束本即最终形态；仅裸 Self 可解析为当前类型（复合 Self 保留原样，
        // 见 docs/type_sys.md §8.2 已知限制）
        if (selfType != NULL && biu_is_self_type(constraint))
            return selfType;
        return constraint;
    }
    biu_tuple *nameTable = NULL;
    if (rawDesc != NULL && ((biu_object *)rawDesc)->head.type == GC_TYPE_OBJECT)
    {
        biu_ptr specDescPtr = biu_slot_ptr(rawDesc->body[BIU_FUNC_SPEC_DESC_FIELD]);
        if (specDescPtr != NULL && ((biu_object *)specDescPtr)->head.type == GC_TYPE_TUPLE)
            nameTable = (biu_tuple *)specDescPtr;
    }
    if (biu_is_type_var(constraint))
        return biu_fill_named_var(ctx, env, constraint, nameTable, selfType);
    if (biu_contains_placeholder(constraint))
        return biu_fill_composite(ctx, env, constraint, nameTable, selfType);
    return constraint;
}

// 函数自身特化环境 + 所属类特化环境的两层消解：名字先在函数名表找，再在类名表找；
// 复合约束（含嵌套 type_spec / type_exp / interface）递归消去。无占位符时原样返回，
// 因此非泛型函数 / 固定类型约束保持零成本。失败置 ctx->exception 并返回 NULL。
biu_ptr biu_resolve_param_constraint_envs(runtime_ctx *ctx, biu_object *funcEnv,
                                          biu_object *funcRawDesc, biu_object *classEnv,
                                          biu_object *classRawDesc, biu_ptr constraint,
                                          biu_ptr selfSource)
{
    if (ctx == NULL)
        return constraint; // 无 ctx → 无法消解，原样返回（保守）
    if (constraint == NULL)
        return NULL; // builtin.None 约束：严格，仅 NULL 实参通过
    biu_ptr selfType = biu_self_type_of(selfSource);
    biu_tuple *funcNames = NULL;
    if (funcRawDesc != NULL && funcRawDesc->head.type == GC_TYPE_OBJECT &&
        funcRawDesc->extendType == BIU_FUNC_EXTEND_TYPE &&
        funcRawDesc->size > BIU_FUNC_SPEC_DESC_FIELD)
    {
        biu_ptr p = biu_slot_ptr(funcRawDesc->body[BIU_FUNC_SPEC_DESC_FIELD]);
        if (p != NULL && ((biu_object *)p)->head.type == GC_TYPE_TUPLE)
            funcNames = (biu_tuple *)p;
    }
    biu_tuple *classNames = NULL;
    if (classRawDesc != NULL && classRawDesc->head.type == GC_TYPE_OBJECT &&
        classRawDesc->extendType == BIU_CLASS_EXTEND_TYPE &&
        classRawDesc->size > BIU_CLASS_SPEC_DESC_FIELD)
    {
        biu_ptr p = biu_slot_ptr(classRawDesc->body[BIU_CLASS_SPEC_DESC_FIELD]);
        if (p != NULL && ((biu_object *)p)->head.type == GC_TYPE_TUPLE)
            classNames = (biu_tuple *)p;
    }
    // 无任何特化环境、也没有类型参数名表（普通函数 / 普通方法 / 普通类）：保留旧
    // `biu_resolve_param_constraint_self(env == NULL)` 的保守语义——裸 Self 按当前类型
    // 解析（没有当前类型则原样返回），复合约束原样返回。若声明带类型参数但缺少对应
    // 特化环境，则继续进入下面的解析并按需置错（不能静默保留占位符）。
    if (funcEnv == NULL && classEnv == NULL)
    {
        if (biu_is_self_type(constraint))
            return selfType != NULL ? selfType : constraint;
        if (funcNames == NULL && classNames == NULL)
            return constraint;
    }
    biu_type_fill_ctx fc = {ctx, funcEnv, classEnv, funcNames, classNames, selfType,
                            /*legacyTypeSpec=*/false};
    if (biu_is_type_var(constraint))
        return biu_fill_named_var_ctx(&fc, constraint);
    if (biu_contains_placeholder(constraint))
        return biu_fill_composite_ctx(&fc, constraint);
    return constraint;
}

// 不携带 Self 上下文（selfSource == NULL）的版本：Self 占位符无法解析，
// 复合 Self 原样保留（docs/type_sys.md §8.2 已知限制）。
biu_ptr biu_resolve_param_constraint(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc, biu_ptr constraint)
{
    return biu_resolve_param_constraint_self(ctx, env, rawDesc, constraint, NULL);
}

// ---- biu_type_is_type（§16.1 判定顺序） ----

// 函数描述对象扩展判定（§3）：f1 是 f2 的扩展
static bool biu_func_desc_is_type(runtime_ctx *ctx, biu_object *f1, biu_object *f2)
{
    biu_ptr d1Ptr = biu_slot_ptr(f1->body[BIU_FUNC_ARG_DESC_FIELD]);
    biu_ptr d2Ptr = biu_slot_ptr(f2->body[BIU_FUNC_ARG_DESC_FIELD]);
    biu_tuple *pd1 = NULL;
    biu_tuple *pd2 = NULL;
    if (d1Ptr != NULL)
    {
        if (((biu_object *)d1Ptr)->head.type != GC_TYPE_TUPLE)
            return false; // 非空但畸形的参数表不视为空参数表
        pd1 = (biu_tuple *)d1Ptr;
        if (pd1->size % BIU_PARAM_STRIDE != 0)
            return false;
    }
    if (d2Ptr != NULL)
    {
        if (((biu_object *)d2Ptr)->head.type != GC_TYPE_TUPLE)
            return false;
        pd2 = (biu_tuple *)d2Ptr;
        if (pd2->size % BIU_PARAM_STRIDE != 0)
            return false;
    }
    // 缺失参数表与空参数表等价零参数签名；两侧数量必须一致。
    size_t n1 = pd1 != NULL ? pd1->size / BIU_PARAM_STRIDE : 0;
    size_t n2 = pd2 != NULL ? pd2->size / BIU_PARAM_STRIDE : 0;
    if (n1 != n2)
        return false;
    for (size_t i = 0; i < n1; i++)
    {
        // (a) 双方每参数均无默认值
        if (biu_slot_ptr(pd1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) != NULL)
            return false;
        if (biu_slot_ptr(pd2->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) != NULL)
            return false;
        // (d) 目标侧没有参数名时不比较名称；目标侧有名称时仍要求按序一致。
        biu_ptr name2 = biu_slot_ptr(pd2->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]);
        if (name2 != NULL)
        {
            biu_ptr name1 = biu_slot_ptr(pd1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]);
            if (!biu_bytes_equal(name1, name2))
                return false;
        }
        // (e) 逆变：f2 约束是 f1 约束的扩展（biu_type_is_type(ctx, f2.c, f1.c)）
        biu_ptr c1 = biu_slot_ptr(pd1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        biu_ptr c2 = biu_slot_ptr(pd2->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        if (!biu_type_is_type(ctx, c2, c1))
            return false;
    }
    // (f) 协变：f1 返回值是 f2 返回值的扩展
    biu_ptr r1 = biu_slot_ptr(f1->body[BIU_FUNC_RET_FIELD]);
    biu_ptr r2 = biu_slot_ptr(f2->body[BIU_FUNC_RET_FIELD]);
    return biu_type_is_type(ctx, r1, r2);
}

// 类实现接口 / 接口扩展（§16.1 步骤 8）：type 的成员来源为 class 成员索引表（原始类）
// 或接口自身描述表；逐成员约束 biu_type_is_type(ctx, 约束_C, 约束_I)
static bool biu_type_interface_check(runtime_ctx *ctx, biu_ptr type, biu_object *iface)
{
    biu_tuple *source = NULL;
    biu_object *classEnv = NULL;
    biu_object *classRaw = NULL;
    if (biu_is_interface(type))
    {
        biu_ptr d = biu_slot_ptr(((biu_object *)type)->body[BIU_INTERFACE_DESC_FIELD]);
        source = (d != NULL && ((biu_object *)d)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)d : NULL;
    }
    else
    {
        biu_object *cls = biu_class_of(type);
        if (cls == NULL)
            return false;
        if (biu_is_type_spec(type))
            classEnv = (biu_object *)type;
        classRaw = cls;
        biu_ptr mi = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
        source = (mi != NULL && ((biu_object *)mi)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)mi : NULL;
    }
    // 接口描述表
    biu_ptr descPtr = biu_slot_ptr(iface->body[BIU_INTERFACE_DESC_FIELD]);
    biu_tuple *desc = (descPtr != NULL && ((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)descPtr : NULL;
    if (desc == NULL)
        return true; // 空接口 → 恒真
    if (desc->size % 2 != 0 || source == NULL)
        return false;
    for (size_t k = 0; k < desc->size; k += 2)
    {
        // 约束槽 NULL = builtin.None（严格）：仅当类侧约束同为 NULL（恒等）时满足
        biu_ptr constraintI = biu_slot_ptr(desc->value[k + 1]);
        biu_ptr name = desc->value[k];
        if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
            return false;
        size_t pos = (size_t)-1;
        for (size_t j = 0; j + 1 < source->size; j += 2)
        {
            if (biu_bytes_equal(source->value[j], name))
            {
                pos = j / 2;
                break;
            }
        }
        if (pos == (size_t)-1)
            return false; // 成员缺失
        biu_ptr constraintC = biu_slot_ptr(source->value[pos * 2 + 1]);
        // 泛型类：成员约束仍是声明点占位符 → 按类特化环境解析后再比较（接口约束自身
        // 不参与类类型参数消解；Self 解析为当前类）。
        if (classRaw != NULL && constraintC != NULL)
        {
            constraintC = biu_resolve_param_constraint_envs(ctx, NULL, NULL, classEnv, classRaw,
                                                            constraintC, type);
            if (constraintC == NULL && ctx->exception != NULL)
                return false;
        }
        // 类侧约束为全 F 无意义值 → NULL（= builtin.None）→ 仅 NULL 满足（底类型语义）
        if (!biu_type_is_type(ctx, constraintC, constraintI))
            return false;
    }
    return true;
}

// 基类链遍历（§16.1 步骤 9）：type 沿其基类列表是否可达 base；
// 链上类型特化条目按原始类型参与（depth 上限防循环）
static bool biu_class_chain_reach(runtime_ctx *ctx, biu_ptr type, biu_ptr base, unsigned depth)
{
    if (depth > 1024)
        return false;
    if (type == NULL || ((biu_object *)type)->head.type != GC_TYPE_OBJECT)
        return false;
    if (biu_is_type_spec(type))
    {
        biu_ptr raw = biu_spec_raw((biu_object *)type);
        if (raw == NULL)
            return false;
        if (raw == base)
            return true;
        return biu_class_chain_reach(ctx, raw, base, depth + 1);
    }
    if (!biu_is_class(type))
        return false;
    if (type == base)
        return true;
    biu_ptr mixins = biu_slot_ptr(((biu_object *)type)->body[BIU_CLASS_MIXINS_FIELD]);
    if (mixins == NULL || ((biu_object *)mixins)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *m = (biu_tuple *)mixins;
    for (size_t i = 0; i < m->size; i++)
    {
        if (biu_class_chain_reach(ctx, m->value[i], base, depth + 1))
            return true;
    }
    return false;
}

bool biu_type_is_type(runtime_ctx *ctx, biu_ptr type, biu_ptr base)
{
    // 类型实参本身也可能来自接口约束位置：按底层类型对象比较。
    type = biu_value_unwrap(type);
    base = biu_value_unwrap(base);
    // builtin 锚点（docs/builtin.md §4）：经 ctx->builtins（builtin module 对象）按名
    // 解析；NULL = 未注册 → 相关分支保守降级（biu_builtin_var 对 ctx == NULL 安全）
    biu_ptr any = biu_builtin_var(ctx, "Any");
    biu_ptr unionSym = biu_builtin_var(ctx, "Union");
    biu_ptr interSym = biu_builtin_var(ctx, "Intersection");
    // 1. 恒等
    if (type == base)
        return true;
    // 2. NULL（builtin.None）是所有类型的扩展（§14）
    if (type == NULL)
        return true;
    // 3. base == NULL → 仅 NULL（恒等已覆盖）
    if (base == NULL)
        return false;
    // 4. base == Any → 真（所有类型都是 Any 的扩展）
    if (any != NULL && base == any)
        return true;
    // 5. type == Any → 假（只有 Any 是 Any 的扩展）
    if (any != NULL && type == any)
        return false;
    if (((biu_object *)type)->head.type != GC_TYPE_OBJECT)
        return false; // 非对象不是类型 → 保守
    biu_object *tobj = (biu_object *)type;
    // 5b. metatype 规则：类型对象是其 metatype 的实例（§11 符号量 → builtin.Symbol 等）
    if (tobj->extendType != 0 && tobj->type == base)
        return true;
    // 6. 类型侧 type_spec：基类侧也是 type_spec → 结构等价（§7.2）；否则按原始
    //    类型递归（原始类型 / 基类关系保持，特化不会变成其原始类的子类反向扩展）。
    if (biu_is_type_spec(type))
    {
        if (biu_is_type_spec(base))
            return biu_type_spec_equal(ctx, type, base, 0);
        biu_ptr raw = biu_spec_raw(tobj);
        if (raw == NULL)
            return false;
        // 泛型类实现接口：保留 type_spec 让接口检查按类特化环境消解成员约束
        //（不能先降成 raw class，否则 T 会丢失）。type_spec 的 raw 是接口时仍按原始
        // 接口路径处理。
        if (biu_is_interface(base) && biu_is_class(raw))
            return biu_type_interface_check(ctx, type, (biu_object *)base);
        return biu_type_is_type(ctx, raw, base);
    }
    // 6b. 类型侧 type_exp：union → 全部成员均为 base 的扩展（与）；intersection → 任一（或）
    //     （充分条件，§13 注）
    if (biu_is_type_exp(type))
    {
        biu_ptr kind = biu_slot_ptr(tobj->body[BIU_TYPE_EXP_KIND_FIELD]);
        uint32_t n = tobj->size > BIU_TYPE_EXP_MEMBERS_BASE ? tobj->size - BIU_TYPE_EXP_MEMBERS_BASE : 0;
        if (unionSym != NULL && kind == unionSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (!biu_type_is_type(ctx, biu_slot_ptr(tobj->body[BIU_TYPE_EXP_MEMBERS_BASE + m]), base))
                    return false;
            }
            return true;
        }
        if (interSym != NULL && kind == interSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (biu_type_is_type(ctx, biu_slot_ptr(tobj->body[BIU_TYPE_EXP_MEMBERS_BASE + m]), base))
                    return true;
            }
            return false;
        }
        // 未知 kind / 锚点未注册 → 落入后续步骤（保守）
    }
    // 7. 基类侧 type_exp：union → 任一成员被扩展（或）；intersection → 全部（与）
    if (biu_is_type_exp(base))
    {
        biu_object *exp = (biu_object *)base;
        biu_ptr kind = biu_slot_ptr(exp->body[BIU_TYPE_EXP_KIND_FIELD]);
        uint32_t n = exp->size > BIU_TYPE_EXP_MEMBERS_BASE ? exp->size - BIU_TYPE_EXP_MEMBERS_BASE : 0;
        if (unionSym != NULL && kind == unionSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (biu_type_is_type(ctx, type, biu_slot_ptr(exp->body[BIU_TYPE_EXP_MEMBERS_BASE + m])))
                    return true;
            }
            return false;
        }
        if (interSym != NULL && kind == interSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (!biu_type_is_type(ctx, type, biu_slot_ptr(exp->body[BIU_TYPE_EXP_MEMBERS_BASE + m])))
                    return false;
            }
            return true;
        }
    }
    // 8. base 为接口 → 接口扩展 / 类实现接口（duck-type）
    if (biu_is_interface(base))
        return biu_type_interface_check(ctx, type, (biu_object *)base);
    // 9. base 为 class → 基类链遍历（类是其任意基类的扩展）
    if (biu_is_class(base))
        return biu_class_chain_reach(ctx, type, base, 0);
    // 10. base 为枚举 → 仅当 type 是其符号量（body[1] == base）
    if (biu_is_enum(base))
    {
        if (!biu_is_symbol(type))
            return false;
        return biu_slot_ptr(((biu_object *)type)->body[BIU_SYMBOL_ENUM_FIELD]) == base;
    }
    // 11. base 为函数描述对象 → §3 规则（双方须均为函数描述对象）
    if (biu_is_func_desc(base))
    {
        if (!biu_is_func_desc(type))
            return false;
        return biu_func_desc_is_type(ctx, tobj, (biu_object *)base);
    }
    // 12. type_var / 未知 → 保守：仅恒等（步骤 1）
    return false;
}

// ---- biu_obj_is_type（§16.1 判定顺序） ----

// biu_func_object_desc 的定义在 biu_type_spec 附近；接口方法签名判定先声明使用。
static biu_object *biu_func_object_desc(biu_object *obj);

static biu_ptr biu_interface_resolve_self(runtime_ctx *ctx, biu_ptr constraint, biu_ptr selfSource)
{
    if (constraint == NULL || selfSource == NULL)
        return constraint;
    return biu_resolve_param_constraint_self(ctx, NULL, NULL, constraint, selfSource);
}

// 接口方法签名兼容（§16.1 步骤 5 / docs/grammar/interface.md §5）：
//   actualDesc 为实例成员函数对象的原始函数描述对象；ifaceParams 为接口签名表
//   中的参数描述表；ifaceRet 为接口描述表中的返回约束。actual 必须能替换接口：
//   参数数量 / 参数名 / 无默认值一致，参数约束逆变、返回约束协变；Self 以被判定
//   实例的类型解析后比较。
static bool biu_interface_signature_compatible(runtime_ctx *ctx, biu_object *actualDesc,
                                               biu_tuple *ifaceParams, biu_ptr ifaceRet,
                                               biu_ptr selfSource)
{
    if (actualDesc == NULL || actualDesc->size <= BIU_FUNC_RET_FIELD)
        return false;
    biu_object *classEnv = NULL;
    biu_object *classRaw = NULL;
    biu_derive_class_env(selfSource, &classEnv, &classRaw);
    biu_ptr p1Ptr = biu_slot_ptr(actualDesc->body[BIU_FUNC_ARG_DESC_FIELD]);
    biu_tuple *p1 = NULL;
    if (p1Ptr != NULL)
    {
        if (((biu_object *)p1Ptr)->head.type != GC_TYPE_TUPLE)
            return false;
        p1 = (biu_tuple *)p1Ptr;
        if (p1->size % BIU_PARAM_STRIDE != 0)
            return false;
    }
    if (ifaceParams != NULL && ((biu_object *)ifaceParams)->head.type != GC_TYPE_TUPLE)
        return false;
    if (ifaceParams != NULL && ifaceParams->size % BIU_PARAM_STRIDE != 0)
        return false;
    const size_t n1 = p1 != NULL ? p1->size / BIU_PARAM_STRIDE : 0;
    const size_t n2 = ifaceParams != NULL ? ifaceParams->size / BIU_PARAM_STRIDE : 0;
    if (n1 != n2)
        return false;
    for (size_t i = 0; i < n1; i++)
    {
        if (biu_slot_ptr(p1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) != NULL)
            return false;
        if (biu_slot_ptr(ifaceParams->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]) != NULL)
            return false;
        if (!biu_bytes_equal(p1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF],
                             ifaceParams->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]))
            return false;
        biu_ptr c1 = biu_slot_ptr(p1->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        biu_ptr c2 = biu_slot_ptr(ifaceParams->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        // 实际方法签名可能来自泛型类：先按类特化环境解析类类型参数与 Self。
        c1 = biu_resolve_param_constraint_envs(ctx, NULL, NULL, classEnv, classRaw, c1, selfSource);
        if (c1 == NULL && ctx->exception != NULL)
            return false;
        c2 = biu_interface_resolve_self(ctx, c2, selfSource);
        if (!biu_type_is_type(ctx, c2, c1))
            return false;
    }
    biu_ptr r1 = biu_slot_ptr(actualDesc->body[BIU_FUNC_RET_FIELD]);
    biu_ptr r2 = ifaceRet;
    r1 = biu_resolve_param_constraint_envs(ctx, NULL, NULL, classEnv, classRaw, r1, selfSource);
    if (r1 == NULL && ctx->exception != NULL)
        return false;
    r2 = biu_interface_resolve_self(ctx, r2, selfSource);
    return biu_type_is_type(ctx, r1, r2);
}

// 实例 duck-type 检查（§16.1 步骤 5）：经实例所属 class 的成员索引表定位成员名
static bool biu_obj_interface_check(runtime_ctx *ctx, biu_ptr obj, biu_object *iface)
{
    if (obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)obj;
    // 接口描述表
    biu_ptr descPtr = biu_slot_ptr(iface->body[BIU_INTERFACE_DESC_FIELD]);
    biu_tuple *desc = (descPtr != NULL && ((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)descPtr : NULL;
    if (desc == NULL)
        return true; // 空接口 → 恒真
    if (desc->size % 2 != 0)
        return false;
    // 无类型对象：NULL 是所有类型的扩展（与 biu_type_is_type(NULL, X) 一致）
    if (o->type == NULL)
        return true;
    biu_object *cls = biu_class_of(o->type);
    if (cls == NULL)
        return false;
    biu_ptr mi = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    biu_tuple *memberIndex = (mi != NULL && ((biu_object *)mi)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)mi : NULL;
    if (memberIndex == NULL || memberIndex->size % 2 != 0)
        return false;
    // 方法参数签名表与描述表按成员索引对齐；缺失 / 长度不匹配时按纯属性接口兼容。
    biu_ptr sigsPtr = iface->size > BIU_INTERFACE_METHOD_SIGS_FIELD
                          ? biu_slot_ptr(iface->body[BIU_INTERFACE_METHOD_SIGS_FIELD])
                          : NULL;
    biu_tuple *sigs = (sigsPtr != NULL && ((biu_object *)sigsPtr)->head.type == GC_TYPE_TUPLE &&
                       ((biu_tuple *)sigsPtr)->size == desc->size / 2)
                          ? (biu_tuple *)sigsPtr
                          : NULL;
    for (size_t k = 0; k < desc->size; k += 2)
    {
        // 约束槽 NULL = builtin.None（严格）：仅当实例成员值同为 NULL（obj == NULL 已覆盖）
        // 时满足（biu_obj_is_type(NULL, NULL) 恒等）
        biu_ptr constraint = biu_slot_ptr(desc->value[k + 1]);
        biu_ptr name = desc->value[k];
        if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
            return false;
        size_t slot = (size_t)-1;
        for (size_t j = 0; j + 1 < memberIndex->size; j += 2)
        {
            if (biu_bytes_equal(memberIndex->value[j], name))
            {
                slot = j / 2;
                break;
            }
        }
        if (slot == (size_t)-1)
            return false; // 成员缺失
        if (slot >= o->size)
            return false; // 索引越界 → 成员缺失
        biu_ptr value = biu_slot_ptr(o->body[slot]);
        if (sigs != NULL)
        {
            biu_ptr sigPtr = sigs->value[k / 2];
            if (sigPtr != NULL)
            {
                if (((biu_object *)sigPtr)->head.type != GC_TYPE_TUPLE)
                    return false;
                biu_object *actualDesc = biu_func_object_desc((biu_object *)value);
                if (actualDesc == NULL)
                    return false; // 方法成员必须存函数对象
                if (!biu_interface_signature_compatible(
                        ctx, actualDesc, (biu_tuple *)sigPtr, constraint, obj))
                    return false;
                continue;
            }
        }
        // 属性成员：仍按成员值与类型约束判定（只读性由类成员定义侧负责）。
        if (!biu_obj_is_type(ctx, value, constraint))
            return false;
    }
    return true;
}

bool biu_obj_is_type(runtime_ctx *ctx, biu_ptr obj, biu_ptr type)
{
    // 透明接口视图：对象与类型实参都按底层数据解释（`is` / 约束检查不把视图当新类型）。
    obj = biu_value_unwrap(obj);
    type = biu_value_unwrap(type);
    // builtin 锚点（docs/builtin.md §4）：经 ctx->builtins（builtin module 对象）按名
    // 解析；NULL = 未注册 → 相关分支保守降级（biu_builtin_var 对 ctx == NULL 安全）
    biu_ptr any = biu_builtin_var(ctx, "Any");
    biu_ptr unionSym = biu_builtin_var(ctx, "Union");
    biu_ptr interSym = biu_builtin_var(ctx, "Intersection");
    // 1. NULL（builtin.None）是所有类型的扩展（§14）
    if (obj == NULL)
        return true;
    // 2. type == NULL → 仅 obj == NULL
    if (type == NULL)
        return false;
    // 3. type == Any → 真
    if (any != NULL && type == any)
        return true;
    // 4. type 为 type_exp → union：任一成员（或）；intersection：全部（与）
    if (biu_is_type_exp(type))
    {
        biu_object *exp = (biu_object *)type;
        biu_ptr kind = biu_slot_ptr(exp->body[BIU_TYPE_EXP_KIND_FIELD]);
        uint32_t n = exp->size > BIU_TYPE_EXP_MEMBERS_BASE ? exp->size - BIU_TYPE_EXP_MEMBERS_BASE : 0;
        if (unionSym != NULL && kind == unionSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (biu_obj_is_type(ctx, obj, biu_slot_ptr(exp->body[BIU_TYPE_EXP_MEMBERS_BASE + m])))
                    return true;
            }
            return false;
        }
        if (interSym != NULL && kind == interSym)
        {
            for (uint32_t m = 0; m < n; m++)
            {
                if (!biu_obj_is_type(ctx, obj, biu_slot_ptr(exp->body[BIU_TYPE_EXP_MEMBERS_BASE + m])))
                    return false;
            }
            return true;
        }
        return false; // 未知 kind / 锚点未注册 → 保守
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false; // 非对象（native/bytes/tuple/...）
    biu_object *o = (biu_object *)obj;
    // 5. type 为接口 → duck-type 实例检查
    if (biu_is_interface(type))
        return biu_obj_interface_check(ctx, obj, (biu_object *)type);
    // 6. type 为枚举 → obj 是其符号量（委托 biu_type_is_type）
    if (biu_is_enum(type))
        return biu_type_is_type(ctx, obj, type);
    // 7. obj 本身是类型对象 → 类型对象间的实现关系
    if (o->extendType != 0)
        return biu_type_is_type(ctx, obj, type);
    // 8. 普通实例 → 其类型（class）与 type 的扩展关系
    return biu_type_is_type(ctx, o->type, type);
}

// ---- biu_type_spec（§7.3） ----

// 函数对象（type → 函数描述对象 / 类型特化函数描述对象）→ 原始函数描述对象。
// 与 ops.c 的 ops_func_desc_of 同规则，但本文件不依赖 ops 内部 helper。
static biu_object *biu_func_object_desc(biu_object *obj)
{
    if (obj == NULL || obj->head.type != GC_TYPE_OBJECT || obj->extendType != 0)
        return NULL;
    if (obj->type == NULL || ((biu_object *)obj->type)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *desc = (biu_object *)obj->type;
    if (desc->extendType == BIU_FUNC_EXTEND_TYPE)
        return desc;
    if (desc->extendType == BIU_TYPE_SPEC_EXTEND_TYPE && desc->size > BIU_TYPE_SPEC_RAW_FIELD)
    {
        biu_ptr raw = biu_slot_ptr(desc->body[BIU_TYPE_SPEC_RAW_FIELD]);
        if (raw != NULL && ((biu_object *)raw)->head.type == GC_TYPE_OBJECT &&
            ((biu_object *)raw)->extendType == BIU_FUNC_EXTEND_TYPE)
            return (biu_object *)raw;
    }
    return NULL;
}

// 类型特化（§7.3）：尾部参数可由 spec_desc 的默认工厂补齐；函数对象特化时
// 返回保留 body 的新函数对象（type = 特化函数描述对象）。
biu_ptr biu_type_spec(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    callee = biu_value_unwrap(callee);
    biu_ptr typeSpec = biu_builtin_var(ctx, "TypeSpec");
    if (typeSpec == NULL)
    {
        biu_type_sys_error(ctx); // 锚点未注册 → 无法构造可识别的 type_spec
        return NULL;
    }
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // args 须为 biu_tuple
        return NULL;
    }
    biu_tuple *argTuple = (biu_tuple *)args;
    if (callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx); // callee 不是可特化类型
        return NULL;
    }
    biu_object *calleeObj = (biu_object *)callee;
    biu_ptr raw = NULL;
    biu_tuple *existingLayers = NULL;
    biu_object *functionObj = NULL; // 非 NULL = 特化一个函数对象（返回新函数对象）
    if (biu_is_type_spec(callee))
    {
        // 缺最后一层：现有层 + 追加本层
        raw = biu_spec_raw(calleeObj);
        existingLayers = biu_spec_layers(calleeObj);
        if (raw == NULL || existingLayers == NULL)
        {
            biu_type_sys_error(ctx);
            return NULL;
        }
    }
    else if (biu_is_class(callee) || biu_is_func_desc(callee))
    {
        raw = callee; // 普通类 / 函数描述对象 → 首层
    }
    else
    {
        biu_object *desc = biu_func_object_desc(calleeObj);
        if (desc == NULL)
        {
            biu_type_sys_error(ctx); // callee 不是可特化类型 / 函数对象
            return NULL;
        }
        raw = (biu_ptr)desc; // 函数对象 → 以它携带的原始函数描述对象为 raw
        functionObj = calleeObj;
    }
    // 原始类型的特化参数描述（class 与函数描述对象均为 body[2]）
    biu_object *rawObj = (biu_object *)raw;
    biu_ptr specDescPtr = biu_slot_ptr(rawObj->body[BIU_FUNC_SPEC_DESC_FIELD]);
    biu_tuple *specDesc = (specDescPtr != NULL && ((biu_object *)specDescPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)specDescPtr : NULL;
    const size_t n = specDesc != NULL ? specDesc->size / BIU_PARAM_STRIDE : 0;
    if (specDesc != NULL && specDesc->size % BIU_PARAM_STRIDE != 0)
    {
        biu_type_sys_error(ctx); // 参数描述畸形
        return NULL;
    }
    if (argTuple->size > n)
    {
        biu_type_sys_error(ctx); // 实参数多于特化参数数
        return NULL;
    }
    // 显式实参先校验；默认值在下方按序补齐。layer 先 pin 住，防止工厂分配期间被回收。
    biu_tuple *newLayer = createGCTuple(ctx->state, true, n);
    if (newLayer == NULL)
    {
        biu_type_sys_error(ctx);
        return NULL;
    }
    for (size_t i = 0; i < argTuple->size; i++)
    {
        biu_ptr arg = biu_slot_ptr(argTuple->value[i]);
        if (!biu_is_type_object(arg))
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx); // 实参不是类型
            return NULL;
        }
        biu_ptr constraint = biu_slot_ptr(specDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        if (!biu_type_is_type(ctx, arg, constraint))
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx); // 实参不满足约束
            return NULL;
        }
        newLayer->value[i] = arg;
    }
    // 尾部缺省：默认工厂契约见 docs/type_sys.md §4 / §7.3。
    // callee 传给工厂：class → raw class；函数描述 → raw；函数对象 → 原函数对象。
    biu_ptr defaultCallee = functionObj != NULL ? (biu_ptr)functionObj : raw;
    for (size_t i = argTuple->size; i < n; i++)
    {
        biu_ptr factoryPtr = biu_slot_ptr(specDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF]);
        if (factoryPtr == NULL || ((biu_object *)factoryPtr)->head.type != GC_TYPE_NATIVE)
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx); // 缺失参数没有默认值工厂
            return NULL;
        }
        BIU_FN factory = (BIU_FN)((biu_native *)factoryPtr)->value;
        if (factory == NULL)
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx);
            return NULL;
        }
        const biu_ptr priorError = ctx->exception;
        biu_ptr fallback = factory(ctx, defaultCallee, (biu_ptr)ctx->state->emptyTuple);
        if (ctx->exception != priorError)
        {
            unpinGCItem(newLayer);
            return NULL; // 默认工厂失败
        }
        if (!biu_is_type_object(fallback))
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx); // 默认值不是类型
            return NULL;
        }
        biu_ptr constraint = biu_slot_ptr(specDesc->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
        if (!biu_type_is_type(ctx, fallback, constraint))
        {
            unpinGCItem(newLayer);
            biu_type_sys_error(ctx); // 默认值不满足约束
            return NULL;
        }
        if (fallback != NULL)
            pinGCItem(ctx->state, fallback); // 工厂结果在写入 layer 前保活
        newLayer->value[i] = fallback;
        if (fallback != NULL)
            unpinGCItem(fallback); // layer 已 pin，写入即可达
    }
    // 层列表：现有层 + 本层
    size_t nOld = existingLayers != NULL ? existingLayers->size : 0;
    biu_tuple *layers = createGCTuple(ctx->state, true, nOld + 1);
    if (layers == NULL)
    {
        unpinGCItem(newLayer);
        biu_type_sys_error(ctx);
        return NULL;
    }
    for (size_t i = 0; i < nOld; i++)
        layers->value[i] = existingLayers->value[i];
    layers->value[nOld] = (biu_ptr)newLayer;
    unpinGCItem(newLayer); // layers 已持有
    // 构造 type_spec
    biu_object *spec = createGCObject(ctx->state, false, typeSpec, NULL, 2);
    if (spec == NULL)
    {
        unpinGCItem(layers);
        biu_type_sys_error(ctx);
        return NULL;
    }
    spec->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    object_set_field(spec, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)layers, FIELD_TAG_COMMON);
    object_set_field(spec, BIU_TYPE_SPEC_RAW_FIELD, raw, FIELD_TAG_COMMON);
    unpinGCItem(layers); // spec 已持有
    if (functionObj != NULL)
    {
        // 函数对象特化：保留 body（self / self_type 等），只替换 type 为特化描述对象。
        // spec 在 clone 分配前 pin 住，clone 的 type 槽写入后即可达。
        pinGCItem(ctx->state, (biu_ptr)spec);
        biu_object *clone = createGCObject(ctx->state, false, (biu_ptr)spec, NULL, functionObj->size);
        if (clone == NULL)
        {
            unpinGCItem((biu_ptr)spec);
            biu_type_sys_error(ctx);
            return NULL;
        }
        for (uint32_t i = 0; i < functionObj->size; i++)
            object_set_field(clone, i, biu_slot_ptr(functionObj->body[i]), FIELD_TAG_COMMON);
        unpinGCItem((biu_ptr)spec);
        return (biu_ptr)clone;
    }
    return (biu_ptr)spec;
}

// ---- biu_fill_type_var（§8.2） ----

biu_ptr biu_fill_type_var(runtime_ctx *ctx, biu_ptr envPtr, biu_ptr targetPtr)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    if (!biu_is_type_spec(envPtr) || !biu_is_type_spec(targetPtr))
    {
        biu_type_sys_error(ctx); // env / target 均须为类型特化对象
        return NULL;
    }
    biu_object *env = (biu_object *)envPtr;
    biu_object *target = (biu_object *)targetPtr;
    biu_tuple *envLayers = biu_spec_layers(env);
    biu_tuple *targetLayers = biu_spec_layers(target);
    if (envLayers == NULL || targetLayers == NULL || envLayers->size != targetLayers->size)
    {
        biu_type_sys_error(ctx); // 层数必须一致
        return NULL;
    }
    // 最内层 scope 参数名表 = target 原始类型的 spec_desc（§8.2 规则 4）
    biu_ptr targetRawPtr = biu_spec_raw(target);
    if (targetRawPtr == NULL || ((biu_object *)targetRawPtr)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx);
        return NULL;
    }
    biu_object *targetRaw = (biu_object *)targetRawPtr;
    biu_ptr specDescPtr = biu_slot_ptr(targetRaw->body[BIU_FUNC_SPEC_DESC_FIELD]);
    biu_tuple *nameTable = (specDescPtr != NULL && ((biu_object *)specDescPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)specDescPtr : NULL;

    size_t nLayers = envLayers->size;
    biu_ptr selfType = biu_self_type_of(envPtr); // Self 解析结果 = env（当前类型对应 class）
    biu_tuple *newLayers = createGCTuple(ctx->state, false, nLayers);
    for (size_t li = 0; li < nLayers; li++)
    {
        size_t src = nLayers - 1 - li; // 内层 → 外层
        bool isInnermost = (src == nLayers - 1);
        biu_ptr envLayerPtr = envLayers->value[src];
        biu_ptr targetLayerPtr = targetLayers->value[src];
        if (envLayerPtr == NULL || ((biu_object *)envLayerPtr)->head.type != GC_TYPE_TUPLE ||
            targetLayerPtr == NULL || ((biu_object *)targetLayerPtr)->head.type != GC_TYPE_TUPLE)
        {
            biu_type_sys_error(ctx);
            return NULL;
        }
        biu_tuple *envLayer = (biu_tuple *)envLayerPtr;
        biu_tuple *targetLayer = (biu_tuple *)targetLayerPtr;
        if (envLayer->size != targetLayer->size)
        {
            biu_type_sys_error(ctx); // 同层实参数不一致
            return NULL;
        }
        biu_tuple *newLayer = createGCTuple(ctx->state, false, targetLayer->size);
        for (size_t ji = 0; ji < targetLayer->size; ji++)
        {
            biu_ptr targetArg = targetLayer->value[ji];
            if (biu_is_type_var(targetArg))
            {
                // 占位符 → 取 env 同层同位置实参替换
                biu_ptr envArg = envLayer->value[ji];
                if (biu_is_type_var(envArg))
                {
                    biu_type_sys_error(ctx); // env 对应实参仍为占位符 → 无法完全消去
                    return NULL;
                }
                if (isInnermost)
                {
                    // 名字校验：占位符名 == 该层 scope 参数名表（按位置）
                    biu_ptr pname = biu_slot_ptr(((biu_object *)targetArg)->body[BIU_TYPE_VAR_NAME_FIELD]);
                    if (nameTable == NULL ||
                        ji * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF >= nameTable->size ||
                        !biu_bytes_equal(pname, nameTable->value[ji * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]))
                    {
                        biu_type_sys_error(ctx); // 占位符名字与 scope 参数名表不符
                        return NULL;
                    }
                }
                newLayer->value[ji] = envArg;
            }
            else
            {
                // 非占位符：复合实参递归消去，否则原样
                newLayer->value[ji] = biu_fill_composite(ctx, env, targetArg, nameTable, selfType);
                if (newLayer->value[ji] == NULL && ctx->exception != NULL)
                    return NULL;
            }
        }
        newLayers->value[src] = (biu_ptr)newLayer;
    }
    // 结果 = 新建 type_spec（原始类型引用共享；typeSpec 锚点经 ctx->builtins 按名解析）
    biu_object *result = createGCObject(ctx->state, false, biu_builtin_var(ctx, "TypeSpec"), NULL, 2);
    result->extendType = BIU_TYPE_SPEC_EXTEND_TYPE;
    object_set_field(result, BIU_TYPE_SPEC_ARGS_FIELD, (biu_ptr)newLayers, FIELD_TAG_COMMON);
    object_set_field(result, BIU_TYPE_SPEC_RAW_FIELD, targetRawPtr, FIELD_TAG_COMMON);
    return (biu_ptr)result;
}

// ---- biu_new（§5.4-§5.6） ----

// 取函数对象的实际 BIU_FN（经其函数描述对象 body[BIU_FUNC_PTR_FIELD]；
// 描述对象可为类型特化的函数描述对象 → 取原始描述对象）
static BIU_FN biu_func_obj_native(biu_ptr fnObj)
{
    if (fnObj == NULL || ((biu_object *)fnObj)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_ptr descPtr = ((biu_object *)fnObj)->type;
    if (descPtr == NULL || ((biu_object *)descPtr)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *desc = (biu_object *)descPtr;
    if (biu_is_type_spec(descPtr))
        desc = (biu_object *)biu_spec_raw(desc);
    if (desc == NULL || !biu_is_func_desc((biu_ptr)desc))
        return NULL;
    // 预填充函数恒非泛型：spec_desc 非空 → 拒绝（健全性检查，与可调用性无关；
    // 泛型函数描述对象须先经 biu_type_spec 特化方可调用，见 call.md §4.1）
    if (biu_slot_ptr(desc->body[BIU_FUNC_SPEC_DESC_FIELD]) != NULL)
        return NULL;
    biu_ptr nativePtr = biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]);
    if (nativePtr == NULL || ((biu_object *)nativePtr)->head.type != GC_TYPE_NATIVE)
        return NULL;
    BIU_FN fn = (BIU_FN)((biu_native *)nativePtr)->value;
    return fn;
}

// 执行一个成员预填充函数（§5.5）：args = (实例, 填充后索引表, 所属 class)，直调 BIU_FN；
// 无预填充函数（body[5] 为 NULL）→ 跳过返回 true。
// 第 3 项（class）供预填充体派生 `__init__` 副本：类定义处生成的原型写在类成员槽里
// （biu_get(cls, "__init__") → biu_func_obj_derive），因此 `__init__` 只生成**一份**函数体
// （docs/grammar/class.md §7）。
static bool biu_run_prefill(runtime_ctx *ctx, biu_ptr clsObj, biu_object *inst, biu_tuple *fillIndex)
{
    if (clsObj == NULL || ((biu_object *)clsObj)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx);
        return false;
    }
    biu_object *cls = (biu_object *)clsObj;
    biu_ptr astPtr = biu_slot_ptr(cls->body[BIU_CLASS_AST_FIELD]);
    if (astPtr == NULL)
        return true; // 无预填充函数
    BIU_FN prefill = biu_func_obj_native(astPtr);
    if (prefill == NULL)
    {
        biu_type_sys_error(ctx); // 预填充函数不可用
        return false;
    }
    biu_tuple *pArgs = createGCTuple(ctx->state, false, 3);
    pArgs->value[0] = (biu_ptr)inst;
    pArgs->value[1] = (biu_ptr)fillIndex;
    pArgs->value[2] = clsObj;
    ctx->callerFrame->value[BIU_FRAME_ARGS] = (biu_ptr)pArgs; // 挂载（GC 保护）
    const biu_ptr priorError = ctx->exception;
    prefill(ctx, astPtr, (biu_ptr)pArgs);
    ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL;
    // 预填充函数**新置**错误（如 List() 缺少 Elem、用户 __init__ 预填充失败）→ 构造失败；
    // 调用前已有的错误不归本次预填充负责（下游只置不清的纪律）。
    return ctx->exception == priorError || ctx->exception == NULL;
}

// 成员索引表消占位（§8.2 规则经 biu_new 复用）：名字槽原样复制；
// 约束槽为占位符 → Self 取当前类型；其余按名在原始 class 的 spec_desc 中定位 → env 最内层实参
static biu_tuple *biu_fill_member_index(runtime_ctx *ctx, biu_object *env, biu_object *cls, biu_tuple *memberIndex)
{
    biu_tuple *result = createGCTuple(ctx->state, false, memberIndex->size);
    for (size_t j = 0; j + 1 < memberIndex->size; j += BIU_MEMBER_INDEX_STRIDE)
    {
        result->value[j] = memberIndex->value[j]; // 名字原样
        biu_ptr constraint = biu_slot_ptr(memberIndex->value[j + 1]);
        if (constraint != NULL)
        {
            // 用统一的“类特化环境 + 命名占位符递归消解”路径：成员约束里嵌套的
            // type_spec（如 `List{E}`）按名字取类实参，不再要求占位符名恰好等于
            // 被嵌套类型的参数名。Self 解析为当前类。
            biu_ptr filled = biu_resolve_param_constraint_envs(ctx, NULL, NULL, env, cls, constraint,
                                                               (biu_ptr)env);
            if (filled == NULL && ctx->exception != NULL)
                return NULL;
            result->value[j + 1] = filled;
        }
        else
        {
            result->value[j + 1] = memberIndex->value[j + 1]; // NULL / 全 F 原样
        }
    }
    return result;
}

// ---- 成员索引表合并（docs/grammar/class.md §3）----
// 成员索引表的项数（stride = 2）；NULL / 非 tuple / 非偶数长 → 0。
static size_t biu_class_member_index_count(biu_ptr tablePtr)
{
    if (tablePtr == NULL || ((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE)
        return 0;
    biu_tuple *t = (biu_tuple *)tablePtr;
    if (t->size % BIU_MEMBER_INDEX_STRIDE != 0)
        return 0;
    return t->size / BIU_MEMBER_INDEX_STRIDE;
}

// 一个基类项的成员索引表；非 class / 表不可用 → NULL（合并侧静默跳过，
// 校验责任仍留在 biu_new，避免改变既有错误语义）。
static biu_ptr biu_class_base_member_index(biu_ptr basePtr)
{
    if (basePtr == NULL || ((biu_object *)basePtr)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *base = (biu_object *)basePtr;
    if (base->extendType != BIU_CLASS_EXTEND_TYPE || base->size <= BIU_CLASS_MEMBER_INDEX_FIELD)
        return NULL;
    return biu_slot_ptr(base->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
}

// 把 table 的**首次出现**成员名追加进 names（同名的后续出现不再追加）。
// names 是**一般 GC 对象**（pinned 元组）的元素容器，容量由调用方按上界给出。
static void biu_member_names_add(biu_tuple *names, size_t *count, biu_tuple *table)
{
    if (table == NULL)
        return;
    const size_t n = biu_class_member_index_count((biu_ptr)table);
    for (size_t k = 0; k < n; k++)
    {
        biu_ptr name = biu_slot_ptr(table->value[k * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF]);
        bool seen = false;
        for (size_t j = 0; j < *count; j++)
        {
            if (biu_bytes_equal(names->value[j], name))
            {
                seen = true;
                break;
            }
        }
        if (!seen)
            names->value[(*count)++] = name;
    }
}

// 把 src 的各项写入 dst（槽位 = 该名在 names 中的序数）：**后写者覆盖前者**，
// 因此调用顺序「基类… → 自身」即为「后增加的字段信息覆盖原有」。
static void biu_member_index_apply(biu_tuple *dst, const biu_tuple *names, size_t unique,
                                   biu_tuple *src)
{
    if (src == NULL)
        return;
    const size_t n = biu_class_member_index_count((biu_ptr)src);
    for (size_t k = 0; k < n; k++)
    {
        biu_ptr name = biu_slot_ptr(src->value[k * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF]);
        size_t slot = (size_t)-1;
        for (size_t j = 0; j < unique; j++)
        {
            if (biu_bytes_equal(names->value[j], name))
            {
                slot = j;
                break;
            }
        }
        if (slot == (size_t)-1)
            continue; // 理论不可达（names 已收集全部名字）
        dst->value[slot * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] = name;
        dst->value[slot * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] =
            src->value[k * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF];
    }
}

// 合并成员索引表：后根序（基类按 mixin 列表顺序 → 自身）+ 同名字段覆盖。
//   基类自身的表已在其定义点合并过 ⇒ 递归 / 传递性自动成立；
//   同名项只保留一项（槽位取首次出现的位置），约束信息由**后出现者**覆盖。
// 无基类 / 基类表全不可用 → 原样返回 ownPtr（调用方据此保持指针同一性）。
// 返回 != ownPtr 时为**新分配的 pinned 元组**，调用方存好后须 unpin。
static biu_tuple *biu_class_merge_member_index(runtime_ctx *ctx, biu_ptr ownPtr, biu_ptr mixinsPtr)
{
    if (mixinsPtr == NULL || ((biu_object *)mixinsPtr)->head.type != GC_TYPE_TUPLE)
        return (biu_tuple *)ownPtr;
    biu_tuple *mixins = (biu_tuple *)mixinsPtr;
    if (mixins->size == 0)
        return (biu_tuple *)ownPtr;
    biu_tuple *own = (biu_tuple *)ownPtr;

    // 一遍：统计「去重后」的项数上界（唯一名数量）
    size_t total = biu_class_member_index_count(ownPtr);
    for (size_t i = 0; i < mixins->size; i++)
        total += biu_class_member_index_count(biu_class_base_member_index(mixins->value[i]));
    if (total == 0)
        return own;

    // 临时名表同样用**一般 GC 对象**（pinned 元组）承载，不用裸堆内存
    biu_tuple *names = createGCTuple(ctx->state, /*pin=*/true, total);
    if (names == NULL)
    {
        biu_type_sys_error(ctx); // OOM（临时名表）
        return NULL;
    }
    size_t unique = 0;
    for (size_t i = 0; i < mixins->size; i++) // 基类（列表顺序 = 源码顺序）
        biu_member_names_add(names, &unique, (biu_tuple *)biu_class_base_member_index(mixins->value[i]));
    biu_member_names_add(names, &unique, own); // 自身最后 = 后增加
    if (unique == 0)
    {
        unpinGCItem(names); // 临时表交 GC
        return own;
    }

    biu_tuple *merged = createGCTuple(ctx->state, /*pin=*/true,
                                      unique * BIU_MEMBER_INDEX_STRIDE);
    if (merged == NULL)
    {
        unpinGCItem(names); // 临时表交 GC
        biu_type_sys_error(ctx); // OOM
        return NULL;
    }
    for (size_t i = 0; i < mixins->size; i++)
        biu_member_index_apply(merged, names, unique,
                               (biu_tuple *)biu_class_base_member_index(mixins->value[i]));
    biu_member_index_apply(merged, names, unique, own);
    unpinGCItem(names); // 临时表交 GC（不再可达即回收）
    return merged;
}

// 类对象构造（docs/grammar/class.md §4）：定义点建一个 class 类型对象。
//   type → builtin.Class、extendType = BIU_CLASS_EXTEND_TYPE；body[0..7] 按需写入；
//   容量 = BIU_CLASS_MEMBERS_BASE + 类成员数（类成员槽位 = 8 + 序数，由 biu_member_def 填）。
// 只校验结构与类型，不做语义检查（成员索引表第 0 项是否为 __init__ 由代码生成保证）。
biu_ptr biu_class_new(runtime_ctx *ctx, biu_ptr name, biu_ptr closure, biu_ptr spec_desc,
                      biu_ptr member_index, biu_ptr mixins, biu_ptr prefill,
                      biu_ptr op_table, biu_ptr class_member_index)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL; // 无法置错
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)name)->size == 0)
    {
        biu_type_sys_error(ctx); // 类名须为非空 biu_bytes
        return NULL;
    }
    if (member_index == NULL || ((biu_object *)member_index)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)member_index)->size % BIU_MEMBER_INDEX_STRIDE != 0)
    {
        biu_type_sys_error(ctx); // 成员索引表缺失 / 非偶数长元组
        return NULL;
    }
    size_t class_member_count = 0;
    if (class_member_index != NULL)
    {
        if (((biu_object *)class_member_index)->head.type != GC_TYPE_TUPLE ||
            ((biu_tuple *)class_member_index)->size % BIU_MEMBER_INDEX_STRIDE != 0)
        {
            biu_type_sys_error(ctx); // 类成员索引表非偶数长元组
            return NULL;
        }
        class_member_count = ((biu_tuple *)class_member_index)->size / BIU_MEMBER_INDEX_STRIDE;
    }
    if (mixins != NULL && ((biu_object *)mixins)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx); // 基类列表须为元组或 NULL
        return NULL;
    }
    if (prefill != NULL && ((biu_object *)prefill)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx); // 预填充函数须为函数对象或 NULL
        return NULL;
    }
    if (op_table != NULL && !biu_op_table_check(ctx, op_table))
        return NULL; // error 已置
    // ---- 成员索引合并（docs/grammar/class.md §3）：后根序 + 同名字段覆盖 ----
    // 无基类时**不做合并**，body[3] 原样存传入指针（保持既有指针同一性）。
    biu_ptr merged_index = member_index;
    if (mixins != NULL && ((biu_tuple *)mixins)->size > 0)
    {
        biu_tuple *merged = biu_class_merge_member_index(ctx, member_index, mixins);
        if (merged == NULL)
            return NULL; // ctx->exception 已置（OOM）
        merged_index = (biu_ptr)merged;
    }
    biu_ptr class_type = biu_builtin_var_at(ctx, BIU_BUILTIN_CLASS);
    if (class_type == NULL || ((biu_object *)class_type)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx); // builtin.Class 锚点缺失
        return NULL;
    }
    biu_object *cls = createGCObject(ctx->state, /*pin=*/true, class_type, NULL,
                                     BIU_CLASS_MEMBERS_BASE + class_member_count);
    if (cls == NULL)
    {
        biu_type_sys_error(ctx); // OOM
        return NULL;
    }
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, name, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_CLOSURE_FIELD, closure, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_SPEC_DESC_FIELD, spec_desc, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD, merged_index, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_MIXINS_FIELD, mixins, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_AST_FIELD, prefill, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_OP_TABLE_FIELD, op_table, FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, class_member_index, FIELD_TAG_COMMON);
    if (merged_index != member_index)
        unpinGCItem(merged_index); // 已由 cls->body[3] 保活
    unpinGCItem(cls);
    return (biu_ptr)cls;
}

// ---- 后根序成员预填充（docs/grammar/class.md §7）----
// visited 去重集合用**一般 GC 对象**（biu_tuple）承载，不用裸堆内存：这样其中的 class
// 指针在整段预填充期间对 GC **可达**（预填充会执行用户代码、触发大量分配）。
// 初值 8 项；不足时按 GC 元组翻倍扩容（新建 pinned → 复制 → unpin 旧 → 换指针）。
#define BIU_VISITED_INIT_CAP 8

typedef struct
{
    biu_tuple *items; // pinned GC 元组：value[0..count) 为已访问的 class 指针
    size_t count;
} biu_visited;

static bool biu_visited_init(runtime_ctx *ctx, biu_visited *visited)
{
    visited->count = 0;
    visited->items = createGCTuple(ctx->state, /*pin=*/true, BIU_VISITED_INIT_CAP);
    if (visited->items == NULL)
    {
        biu_type_sys_error(ctx); // OOM
        return false;
    }
    return true;
}

static bool biu_visited_contains(const biu_visited *visited, biu_ptr value)
{
    for (size_t i = 0; i < visited->count; i++)
    {
        if (visited->items->value[i] == value)
            return true;
    }
    return false;
}

// 追加：**先扩容、再写入**（扩容是唯一可能分配的位置；失败置错返回 false）。
static bool biu_visited_add(runtime_ctx *ctx, biu_visited *visited, biu_ptr value)
{
    if (visited->count >= visited->items->size)
    {
        const size_t cap = visited->items->size * 2;
        biu_tuple *grown = createGCTuple(ctx->state, /*pin=*/true, cap);
        if (grown == NULL)
        {
            biu_type_sys_error(ctx); // OOM（visited 扩容）
            return false;
        }
        for (size_t i = 0; i < visited->count; i++)
            grown->value[i] = visited->items->value[i];
        unpinGCItem(visited->items); // 旧表已复制，交 GC
        visited->items = grown;
    }
    visited->items->value[visited->count++] = value;
    return true;
}

// 收尾：成功 / 失败都解除 pin（不再可达即由 GC 回收）
static void biu_visited_dispose(biu_visited *visited)
{
    if (visited->items != NULL)
    {
        unpinGCItem(visited->items);
        visited->items = NULL;
    }
    visited->count = 0;
}

// 后根序预填充：visit(Cls) = postorder(各基类，按 mixin 列表顺序) ++ prefill(Cls)。
//   * 每个类**恰好执行一次**（visited 去重）—— 菱形继承的共同基类只跑一次，
//     否则它会把自己的字段再写一遍，把更派生类已覆盖的值**盖回去**，并重复求值
//     初始化表达式（副作用翻倍）；
//   * 不是为防死循环：构造期基类必然先于派生类存在，环不可能出现。
static bool biu_class_prefill_postorder(runtime_ctx *ctx, biu_ptr clsPtr, biu_object *inst,
                                        biu_tuple *fillIndex, biu_tuple *nameTable, bool isSpec,
                                        biu_ptr env, biu_ptr selfType, biu_visited *visited)
{
    if (clsPtr == NULL || ((biu_object *)clsPtr)->head.type != GC_TYPE_OBJECT)
        return true; // 非 class 的基类项：跳过（callee 自身的校验在 biu_new 入口）
    if (biu_visited_contains(visited, clsPtr))
        return true; // 已访问（菱形 / 重复基类）→ 只跑一次
    if (!biu_visited_add(ctx, visited, clsPtr))
        return false; // ctx->exception 已置（visited 扩容 OOM）
    biu_object *cls = (biu_object *)clsPtr;
    biu_ptr mixinsPtr = biu_slot_ptr(cls->body[BIU_CLASS_MIXINS_FIELD]);
    if (mixinsPtr != NULL)
    {
        if (((biu_object *)mixinsPtr)->head.type != GC_TYPE_TUPLE)
        {
            biu_type_sys_error(ctx); // 基类列表非 tuple（保持既有错误语义）
            return false;
        }
        biu_tuple *mixins = (biu_tuple *)mixinsPtr;
        for (size_t i = 0; i < mixins->size; i++)
        {
            biu_ptr baseEntry = mixins->value[i];
            biu_ptr resolved = baseEntry;
            if (isSpec && baseEntry != NULL)
            {
                // mixin 实参同样可能携带类类型参数占位符（如 `mixin(Base{T})`）：
                // 使用统一的类环境递归消解，避免嵌套 type_spec 的名字位置限制。
                resolved = biu_resolve_param_constraint_envs(ctx, NULL, NULL, (biu_object *)env,
                                                             biu_class_of(env), baseEntry, env);
                if (resolved == NULL && ctx->exception != NULL)
                    return false;
            }
            if (!biu_class_prefill_postorder(ctx, resolved, inst, fillIndex, nameTable, isSpec,
                                             env, selfType, visited))
                return false;
        }
    }
    return biu_run_prefill(ctx, clsPtr, inst, fillIndex); // 后根位置：本类最后
}

biu_ptr biu_new(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    // ---- 1. 校验 ----
    if (ctx == NULL || ctx->state == NULL || ctx->callerFrame == NULL)
        return NULL;
    callee = biu_value_unwrap(callee);
    if (callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT)
    {
        biu_type_sys_error(ctx); // callee 不是类
        return NULL;
    }
    if (args != NULL && ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        biu_type_sys_error(ctx);
        return NULL;
    }
    if (kwargs != NULL && (((biu_object *)kwargs)->head.type != GC_TYPE_TUPLE || ((biu_tuple *)kwargs)->size % 2 != 0))
    {
        biu_type_sys_error(ctx); // 命名参数须成对
        return NULL;
    }
    biu_object *calleeObj = (biu_object *)callee;
    biu_object *cls = NULL; // 原始 class
    bool isSpec = false;
    if (biu_is_class(callee))
    {
        cls = calleeObj;
    }
    else if (biu_is_type_spec(callee))
    {
        isSpec = true;
        biu_ptr raw = biu_spec_raw(calleeObj);
        if (raw == NULL || !biu_is_class(raw))
        {
            biu_type_sys_error(ctx); // 类型特化对象的原始类型不是 class
            return NULL;
        }
        cls = (biu_object *)raw;
    }
    else
    {
        biu_type_sys_error(ctx); // callee 不是类
        return NULL;
    }
    // 裸泛型类必须先经 `{}` 特化；无 spec_desc / 空 spec_desc 的普通类不受限。
    if (!isSpec)
    {
        biu_ptr specDescPtr = biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]);
        if (specDescPtr != NULL && ((biu_object *)specDescPtr)->head.type == GC_TYPE_TUPLE &&
            ((biu_tuple *)specDescPtr)->size > 0)
        {
            biu_type_sys_error(ctx); // 泛型类须显式类型特化（List() / C() 非法）
            return NULL;
        }
    }
    // ---- 2. 成员索引表（原始 class body[3]）→ 实例 body 容量 ----
    biu_ptr miPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    if (miPtr == NULL || ((biu_object *)miPtr)->head.type != GC_TYPE_TUPLE || ((biu_tuple *)miPtr)->size % BIU_MEMBER_INDEX_STRIDE != 0)
    {
        biu_type_sys_error(ctx); // 缺成员索引表
        return NULL;
    }
    biu_tuple *memberIndex = (biu_tuple *)miPtr;
    uint32_t N = (uint32_t)(memberIndex->size / BIU_MEMBER_INDEX_STRIDE);
    // ---- 3. 建空实例（pin 固定，结束时 unpin；type=callee） ----
    biu_object *inst = createGCObject(ctx->state, true, callee, NULL, N);
    // ---- 4. 实例化用成员索引表（spec'd 时消占位） ----
    biu_tuple *fillIndex = memberIndex;
    if (isSpec)
    {
        biu_tuple *filledIndex = biu_fill_member_index(ctx, calleeObj, cls, memberIndex);
        if (filledIndex == NULL)
        {
            unpinGCItem(inst);
            return NULL; // ctx->exception 已置
        }
        fillIndex = filledIndex;
    }
    // ---- 5+6. 后根序预填充（docs/grammar/class.md §7）----
    //   postorder(D) = postorder(各基类，按 mixin 列表顺序) ++ [D]，**每类恰好一次**。
    //   同名成员的写入顺序因此是「基类 → … → 最派生类」，最后写者胜；与 biu_class_new
    //   的成员索引合并（同名字段原位覆盖信息、槽位取首次出现）配合成立。
    biu_ptr nameTablePtr = biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]);
    biu_tuple *nameTable = (nameTablePtr != NULL && ((biu_object *)nameTablePtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)nameTablePtr : NULL;
    biu_visited visited;
    bool prefillOk = biu_visited_init(ctx, &visited) &&
                     biu_class_prefill_postorder(ctx, (biu_ptr)cls, inst, fillIndex, nameTable,
                                                 isSpec, (biu_ptr)calleeObj,
                                                 biu_self_type_of(callee), &visited);
    biu_visited_dispose(&visited); // 成功 / 失败都解除 pin（不留悬挂）
    if (!prefillOk)
    {
        if (fillIndex != memberIndex)
            unpinGCItem(fillIndex);
        unpinGCItem(inst);
        return NULL; // ctx->exception 已置
    }
    // ---- 7. __init__：按名在成员索引表定位并调用 ----
    size_t initSlot = (size_t)-1;
    for (size_t j = 0; j + 1 < memberIndex->size; j += BIU_MEMBER_INDEX_STRIDE)
    {
        if (biu_bytes_eq_cstr(memberIndex->value[j], "__init__"))
        {
            initSlot = j / BIU_MEMBER_INDEX_STRIDE;
            break;
        }
    }
    if (initSlot != (size_t)-1)
    {
        biu_ptr initFnPtr = biu_slot_ptr(inst->body[initSlot]);
        if (initFnPtr != NULL)
        {
            if (((biu_object *)initFnPtr)->head.type != GC_TYPE_OBJECT)
            {
                if (fillIndex != memberIndex)
                    unpinGCItem(fillIndex);
                unpinGCItem(inst);
                biu_type_sys_error(ctx); // __init__ 不是函数对象
                return NULL;
            }
            biu_object *initFn = (biu_object *)initFnPtr;
            object_set_field(initFn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)inst, FIELD_TAG_COMMON); // 先挂实例（self 槽）
            biu_ptr initArgs = (biu_ptr)args;
            if (initArgs == NULL)
                initArgs = (biu_ptr)ctx->state->emptyTuple;
            biu_call(ctx, (biu_ptr)initFn, initArgs, kwargs);
            if (ctx->exception != NULL)
            {
                if (fillIndex != memberIndex)
                    unpinGCItem(fillIndex);
                unpinGCItem(inst);
                return NULL; // __init__ 调用出错
            }
        }
    }
    // ---- 8. 结束：unpin 并返回实例 ----
    if (fillIndex != memberIndex)
        unpinGCItem(fillIndex);
    unpinGCItem(inst);
    return (biu_ptr)inst;
}

// ---- biu_vtable_create / biu_vtable_get / 引用计数访问器（§9.3/§9.4） ----

// vTable 引用计数槽 refcount（头部后固定偏移 2*sizeof(uintptr_t)、field_index 之前）
// uint32_t 编码：bit 31 = cache-managed 标志（仅 biu_vtable_get 缓存前经
// biu_vtable_mark_cached 置位），低 31 位 = 引用计数（引用该 vTable 的活 biu_iface 数）。
#define BIU_VTABLE_RC_MANAGED 0x80000000u
#define BIU_VTABLE_RC_MASK    0x7FFFFFFFu

// 计数槽位置 = 头部后固定偏移（size 守护：至少含头部 + 计数槽）——固定偏移使
// 读/写与数据长度（field_index 数量）解耦，无需每次计算 size - sizeof(uint32_t)。
static uint32_t biu_vtable_rc_word(const biu_bytes *vt)
{
    if (vt == NULL || vt->size < 2 * sizeof(uintptr_t) + sizeof(uint32_t))
        return 0;
    uint32_t word = 0;
    memcpy(&word, vt->value + 2 * sizeof(uintptr_t), sizeof(uint32_t));
    return word;
}

uint32_t biu_vtable_refcount(const biu_bytes *vt)
{
    uint32_t word = biu_vtable_rc_word(vt);
    return (word & BIU_VTABLE_RC_MANAGED) != 0 ? (word & BIU_VTABLE_RC_MASK) : 0;
}

void biu_vtable_retain(biu_bytes *vt)
{
    uint32_t word = biu_vtable_rc_word(vt); // NULL / 非 vTable 数据 → 0 → 下方直接返回
    if ((word & BIU_VTABLE_RC_MANAGED) == 0)
        return; // 非 cache-managed vTable（普通 bytes / 直接 create 结果）→ no-op
    uint32_t rc = word & BIU_VTABLE_RC_MASK;
    if (rc < BIU_VTABLE_RC_MASK)
        rc++;
    uint32_t next = BIU_VTABLE_RC_MANAGED | rc;
    memcpy(vt->value + 2 * sizeof(uintptr_t), &next, sizeof(uint32_t));
}

void biu_vtable_release(biu_bytes *vt)
{
    uint32_t word = biu_vtable_rc_word(vt); // NULL / 非 vTable 数据 → 0 → 下方直接返回
    if ((word & BIU_VTABLE_RC_MANAGED) == 0)
        return; // 非 cache-managed vTable → no-op
    uint32_t rc = word & BIU_VTABLE_RC_MASK;
    if (rc > 0)
        rc--;
    uint32_t next = BIU_VTABLE_RC_MANAGED | rc;
    memcpy(vt->value + 2 * sizeof(uintptr_t), &next, sizeof(uint32_t));
}

void biu_vtable_mark_cached(biu_bytes *vt)
{
    if (vt == NULL || vt->size < 2 * sizeof(uintptr_t) + sizeof(uint32_t))
        return;
    uint32_t word = 0;
    memcpy(&word, vt->value + 2 * sizeof(uintptr_t), sizeof(uint32_t));
    word |= BIU_VTABLE_RC_MANAGED; // 保留低位计数（create 写 0，防御性 OR）
    memcpy(vt->value + 2 * sizeof(uintptr_t), &word, sizeof(uint32_t));
}

biu_bytes *biu_vtable_create(runtime_ctx *ctx, biu_object *fromType, biu_object *toType)
{
    if (ctx == NULL || fromType == NULL || toType == NULL)
        return NULL;
    GCState *state = ctx->state;
    if (state == NULL)
        return NULL;
    biu_object *fromCls = biu_class_of((biu_ptr)fromType);
    if (fromCls == NULL)
        return NULL;
    biu_ptr fromPtr = biu_slot_ptr(fromCls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    biu_tuple *fromIndex = (fromPtr != NULL && ((biu_object *)fromPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)fromPtr : NULL;
    // toType 可以是 class / type_spec，也可以是接口对象（接口成员描述表作为成员名表）。
    biu_tuple *toIndex = NULL;
    if (biu_is_interface((biu_ptr)toType))
    {
        biu_ptr toPtr = biu_slot_ptr(toType->body[BIU_INTERFACE_DESC_FIELD]);
        toIndex = (toPtr != NULL && ((biu_object *)toPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)toPtr : NULL;
    }
    else
    {
        biu_object *toCls = biu_class_of((biu_ptr)toType);
        if (toCls == NULL)
            return NULL;
        biu_ptr toPtr = biu_slot_ptr(toCls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
        toIndex = (toPtr != NULL && ((biu_object *)toPtr)->head.type == GC_TYPE_TUPLE) ? (biu_tuple *)toPtr : NULL;
    }
    if (fromIndex == NULL || toIndex == NULL ||
        fromIndex->size % 2 != 0 || toIndex->size % 2 != 0)
        return NULL;
    size_t nTo = toIndex->size / 2;
    // 数据 = 头部（fromType/toType）+ 引用计数槽 + field_index[nTo]
    size_t dataSize = 2 * sizeof(uintptr_t) + sizeof(uint32_t) + nTo * sizeof(uint32_t);
    biu_bytes *vt = createGCBytes(state, false, dataSize);
    uint8_t *p = vt->value;
    uintptr_t fromV = (uintptr_t)fromType;
    uintptr_t toV = (uintptr_t)toType;
    memcpy(p, &fromV, sizeof(uintptr_t));
    p += sizeof(uintptr_t);
    memcpy(p, &toV, sizeof(uintptr_t));
    p += sizeof(uintptr_t);
    uint32_t refcount = 0; // 计数槽（头部后固定偏移）：直接 create 未标记 cache-managed
    memcpy(p, &refcount, sizeof(uint32_t));
    p += sizeof(uint32_t);
    for (size_t t = 0; t < nTo; t++)
    {
        biu_ptr name = toIndex->value[t * 2];
        if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
            return NULL; // toType 成员名缺失 → 无效（已分配字节交 GC 回收）
        size_t f = (size_t)-1;
        for (size_t k = 0; k + 1 < fromIndex->size; k += 2)
        {
            if (biu_bytes_equal(fromIndex->value[k], name))
            {
                f = k / 2;
                break;
            }
        }
        if (f == (size_t)-1)
            return NULL; // fromType 缺该成员
        uint32_t idx = (uint32_t)f;
        memcpy(p, &idx, sizeof(uint32_t));
        p += sizeof(uint32_t);
    }
    return vt;
}

// ---- biu_vtable_get（§9.4 全局缓存） ----
// key = (uintptr_t)fromType ++ (uintptr_t)toType 指针拼接的 biu_bytes（与 vTable 头部字节
// 一致，但为独立对象）；哈希/判等经 biu_hash_map_hash_bytes / biu_hash_map_eq_bytes
// （按内容 murmur + 内容判等，纯函数零分配）——相同指针对恒命中同一条目。
//
// GC 安全论证：key 在 get/set 期间经 hash/eq 挂载的 args 槽（callerFrame->value[
// BIU_FRAME_ARGS]）被 GC 保护；hash/eq 为固定纯函数（不分配、不收集）；GC 全显式
// （仅 GCCollect/GCLoop 收集），本函数窗口内不可能发生回收；缓存 pin=true 在非扫描的
// runtime_ctx 字段中每轮 PREPARE 重新置灰而存活；set 失败时废弃的 key 无引用，下轮回收。
// 命中条目不按 rc==0 判陈旧：rc==0 只可能是「尚无 iface 引用的新鲜条目」（iface 死亡 →
// release → rc 归 0 的条目已在同一 sweep 的 releaseGCItem IFACE 分支同步移除，见
// gc.c），不存在陈旧条目残留；对命中做 rc==0 判断会误删新鲜条目、破坏连续 get 恒等。
biu_bytes *biu_vtable_get(runtime_ctx *ctx, biu_object *fromType, biu_object *toType)
{
    if (ctx == NULL || fromType == NULL || toType == NULL)
        return NULL;
    GCState *state = ctx->state;
    if (state == NULL)
        return NULL;
    if (ctx->vtableCache == NULL)
        return biu_vtable_create(ctx, fromType, toType); // 未初始化 / OOM → 不缓存降级
    biu_bytes *key = createGCBytes(state, false, 2 * sizeof(uintptr_t));
    if (key == NULL)
        return NULL; // OOM
    uintptr_t fromV = (uintptr_t)fromType;
    uintptr_t toV = (uintptr_t)toType;
    memcpy(key->value, &fromV, sizeof(uintptr_t));
    memcpy(key->value + sizeof(uintptr_t), &toV, sizeof(uintptr_t));
    biu_ptr hit = biu_hash_map_get(ctx, ctx->vtableCache, key);
    if (hit != NULL)
        return (biu_bytes *)hit; // 命中（值为 vTable，永不为 NULL）
    biu_bytes *vt = biu_vtable_create(ctx, fromType, toType);
    if (vt == NULL)
        return NULL; // 无效类型对 → 不缓存失败（避免无效键无限膨胀）
    biu_vtable_mark_cached(vt);
    biu_hash_map_set(ctx, ctx->vtableCache, key, (biu_ptr)vt); // 失败仍返回 vt（缓存是优化）
    return vt;
}

// 存储约束点统一入口：检查值是否满足 type，并在接口约束上下文中附加/移除透明视图。
// 类型检查按底层数据解释已有视图；接口约束视图的 interfaceType 由 GC 追踪，vTable
// 经 ctx->vtableCache 复用，视图死亡时按既有引用计数移除缓存条目。
bool biu_apply_type_constraint(runtime_ctx *ctx, biu_ptr *value, biu_ptr type)
{
    if (ctx == NULL || value == NULL)
    {
        if (ctx != NULL)
            biu_type_sys_error(ctx);
        return false;
    }
    biu_ptr targetType = biu_value_unwrap(type);
    biu_ptr underlying = biu_value_unwrap(*value);
    if (!biu_obj_is_type(ctx, underlying, targetType))
    {
        biu_type_sys_error(ctx);
        return false;
    }
    if (underlying == NULL)
    {
        *value = NULL;
        return true;
    }
    if (targetType != NULL && biu_is_interface(targetType))
    {
        // 同一接口视图幂等：避免同一约束点重复包一层。
        if (*value != NULL && ((biu_object *)*value)->head.type == GC_TYPE_IFACE &&
            ((biu_iface *)*value)->interfaceType == (biu_object *)targetType)
            return true;
        biu_object *data = (biu_object *)underlying;
        if (data->head.type != GC_TYPE_OBJECT)
        {
            *value = underlying; // 非对象不可能通过接口检查；防御性去除视图
            return true;
        }
        biu_bytes *vt = NULL;
        if (data->type != NULL)
            vt = biu_vtable_get(ctx, (biu_object *)data->type, (biu_object *)targetType);
        biu_ptr descPtr = biu_slot_ptr(((biu_object *)targetType)->body[BIU_INTERFACE_DESC_FIELD]);
        bool emptyInterface = descPtr != NULL && ((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE &&
                              ((biu_tuple *)descPtr)->size == 0;
        if (vt == NULL && !emptyInterface)
        {
            biu_type_sys_error(ctx);
            return false;
        }
        biu_iface *view = createGCIface(ctx->state, false, vt, data);
        if (view == NULL)
        {
            biu_type_sys_error(ctx); // OOM
            return false;
        }
        view->interfaceType = (biu_object *)targetType;
        *value = (biu_ptr)view;
        return true;
    }
    *value = underlying; // 非接口约束：去掉接口上下文
    return true;
}
