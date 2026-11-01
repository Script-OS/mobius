// runtime 通用操作实现（契约主文档 = ops.h 头注释；模块缓存见 docs/runtime/call.md
// §3.1、成员索引表见 docs/type_sys.md §5.3、vTable 见 §9、类型检查见 §16.1）。
// 内容：取成员（biu_get / biu_get_fast）、写成员（biu_set / biu_set_fast）、
// import（biu_import）、比较（biu_compare：六个比较运算符经 Compare 协议求值）。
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
//   - 错误：ops 入口清 ctx->error（本次调用自洽）；失败置静态哨兵。GC：新建一律
//     pin=true、已挂接或已无用后 unpin，失败出口对未挂接 pin 对象逐一 unpin
//     （防 pin 泄漏）。内部 helpers（module_cache / hash_map / biu_obj_is_type）
//     不触碰 ctx->error。

#include "ops.h"
#include "bigint.h"        // biu_int_impl_of（比较结果 builtin.Int 的载荷符号，ops.h §6）
#include "module_cache.h" // moduleCache 读写（子模块探测 / import 缓存）
#include <string.h>

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。
static gc_head ops_error_sentinel = {0};

static void ops_error(runtime_ctx *ctx)
{
    ctx->error = (biu_ptr)&ops_error_sentinel;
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
    for (size_t i = 0; i < vars->size; i++)
    {
        biu_ptr vdPtr = vars->value[i];
        if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
            continue;
        biu_tuple *vd = (biu_tuple *)vdPtr;
        if (vd->size >= 2 && ops_bytes_equal(vd->value[0], name))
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
    for (size_t i = 0; i < vars->size; i++)
    {
        biu_ptr vdPtr = vars->value[i];
        if (vdPtr == NULL || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
            continue;
        biu_tuple *vd = (biu_tuple *)vdPtr;
        if (vd->size >= 2 && ops_bytes_eq_cstr(vd->value[0], "Module"))
            return vd->value[1];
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
    biu_object *meta = biu_class_of(obj->type);
    if (meta == NULL || meta->size <= BIU_CLASS_MEMBER_INDEX_FIELD)
        return false;
    biu_ptr miPtr = biu_slot_ptr(meta->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    if (miPtr == NULL || ((biu_object *)miPtr)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *mi = (biu_tuple *)miPtr;
    if (mi->size == 0 || mi->size % BIU_MEMBER_INDEX_STRIDE != 0)
        return false; // 空表 / 非 2 倍数 → 无成员可定位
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

// ---- 取成员 ----

biu_ptr biu_get(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name)
{
    if (ctx == NULL)
        return NULL;
    ctx->error = NULL; // ops 入口清错（ops.h §4）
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
        return biu_get(ctx, (biu_ptr)iv->data, name);
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_object *o = (biu_object *)obj;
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
        // 模块变量：命中 → value[1]（NULL = builtin.None，不置错）——值可带 field tag
        //（如 import 定义的 const 变量为 FIELD_TAG_CONST，见 ops.h §7），此处归一化后再返回
        biu_tuple *vd = ops_module_var_find(o, (biu_ptr)name);
        if (vd != NULL)
            return biu_slot_ptr(vd->value[1]);
        ops_error(ctx); // 变量未命中
        return NULL;
    }
    size_t slot;
    if (!ops_locate_member(o, (biu_ptr)name, &slot, NULL))
    {
        ops_error(ctx); // 无类型 / 元表缺失 / 名未命中 / 槽越界（成员缺失）
        return NULL;
    }
    return biu_slot_ptr(o->body[slot]);
}

biu_ptr biu_get_fast(runtime_ctx *ctx, biu_ptr obj, size_t index)
{
    if (ctx == NULL)
        return NULL;
    ctx->error = NULL; // ops 入口清错（ops.h §4）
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
        if (d != NULL && d->head.type == GC_TYPE_OBJECT &&
            d->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
        {
            if (!ops_resolve_spec_target(ctx, &d))
                return NULL; // error 已置（raw 非 class）
        }
        size_t f;
        if (!ops_iface_translate(ctx, iv, d, index, &f))
            return NULL; // error 已置
        return biu_slot_ptr(d->body[f]);
    }
    if (((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
    {
        ops_error(ctx);
        return NULL;
    }
    biu_object *o = (biu_object *)obj;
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
    return biu_slot_ptr(o->body[index]); // CONST/REF 可读
}

// ---- 写成员 ----

void biu_set(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name, biu_ptr value)
{
    if (ctx == NULL)
        return;
    ctx->error = NULL; // ops 入口清错（ops.h §4）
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
        if (biu_field_get_tag(vd->value[1]) == FIELD_TAG_CONST)
        {
            ops_error(ctx); // const 变量只读（import 定义的绑定，ops.h §7）
            return;
        }
        vd->value[1] = value; // 覆盖已存在变量（含置 NULL = None）；tuple 槽裸指针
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
    if (constraint != NULL && !biu_obj_is_type(ctx, value, constraint))
    {
        ops_error(ctx); // 类型约束校验失败
        return;
    }
    object_set_field(o, slot, value, FIELD_TAG_COMMON);
}

void biu_set_fast(runtime_ctx *ctx, biu_ptr obj, size_t index, biu_ptr value)
{
    if (ctx == NULL)
        return;
    ctx->error = NULL; // ops 入口清错（ops.h §4）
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
    // 非 NULL 约束经 biu_obj_is_type；表缺失 / 越界跳过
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
                    biu_ptr constraint = biu_slot_ptr(mi->value[2 * slot + 1]);
                    if (constraint != NULL && !biu_obj_is_type(ctx, value, constraint))
                    {
                        ops_error(ctx); // 类型约束校验失败
                        return;
                    }
                }
            }
        }
    }
    object_set_field(target, slot, value, FIELD_TAG_COMMON);
}

// ---- import ----

biu_ptr biu_import(runtime_ctx *ctx, biu_ptr base_mod, biu_bytes *name, BIU_FN mod_init)
{
    if (ctx == NULL)
        return NULL;
    ctx->error = NULL; // ops 入口清错：mod_init 失败判定依赖入口清零（ops.h §4/§5）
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
        // init 协议：callee = 不完全 module（body[0] 预填）、args = state->emptyTuple
        biu_ptr r = mod_init(ctx, (biu_ptr)mod, (biu_ptr)ctx->state->emptyTuple);
        if (r != (biu_ptr)mod || ctx->error != NULL)
        {
            if (ctx->error == NULL)
                ops_error(ctx); // 非标准 init：返回异常且未置错
            unpinGCItem(mod);   // 失败出口：已创建未挂接 → 逐一 unpin
            unpinGCItem(full);
            return NULL;
        }
    }
    else
    {
        // 目录型空白 module（mod_init == NULL）：body[1] = 空 closure、type =
        // builtin.Module 锚点（缺失 → NULL 防御容忍）
        biu_tuple *empty = createGCTuple(ctx->state, /*pin=*/true, 0);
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
// 此处给出符号表位置 14..19）。shortName 用于全名匹配 "builtin.Operator.<名>"。
typedef struct
{
    int enumPos;
    const char *shortName;
} ops_cmp_desc;

static const ops_cmp_desc ops_cmp_table[6] = {
    {14, "LT"},  // 0
    {15, "LE"},  // 1
    {16, "GT"},  // 2
    {17, "GE"},  // 3
    {18, "EQ"},  // 4
    {19, "NEQ"}, // 5
};

// 符号量判定（type_sys.h 的种类常量；type_sys.c 的同名谓词为 static）
static bool ops_is_symbol(biu_ptr p)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
        return false;
    return ((biu_object *)p)->extendType == BIU_SYMBOL_EXTEND_TYPE;
}

// 符号量完整名是否等于 "builtin.Operator.<shortName>"（短名不认——运算符符号量的
// body[0] 由 builtin 模块写成完整类型名，见 docs/builtin.md §3）
static bool ops_bytes_eq_op_full_name(biu_ptr p, const char *shortName)
{
    static const char prefix[] = "builtin.Operator.";
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *b = (biu_bytes *)p;
    const size_t plen = sizeof(prefix) - 1;
    const size_t slen = strlen(shortName);
    return b->size == plen + slen && memcmp(b->value, prefix, plen) == 0 &&
           memcmp(b->value + plen, shortName, slen) == 0;
}

// op 命中的局部索引（0..5）；非比较符号量 / NULL / 短名 → -1
static int ops_cmp_kind(biu_ptr op)
{
    if (!ops_is_symbol(op))
        return -1;
    biu_ptr namePtr = biu_slot_ptr(((biu_object *)op)->body[BIU_SYMBOL_NAME_FIELD]);
    if (namePtr == NULL)
        return -1;
    for (int i = 0; i < 6; i++)
    {
        if (ops_bytes_eq_op_full_name(namePtr, ops_cmp_table[i].shortName))
            return i;
    }
    return -1;
}

// builtin.Operator 枚举的成员符号（ops.h §6 步骤 3）：经 ctx->builtins 的 closure
// 变量环境解析 "Operator" → 校验为枚举 → 其符号表（body[BIU_ENUM_SYMBOLS_FIELD]）
// 中按全名查找。未注册 / 非枚举 / 表畸形 / 成员缺失 → NULL（调用方置错）。
static biu_ptr ops_operator_member(runtime_ctx *ctx, const char *shortName)
{
    biu_ptr enumPtr = biu_builtin_var(ctx, "Operator");
    if (enumPtr == NULL || ((biu_object *)enumPtr)->head.type != GC_TYPE_OBJECT)
        return NULL;
    if (((biu_object *)enumPtr)->extendType != BIU_ENUM_EXTEND_TYPE)
        return NULL;
    biu_ptr symsPtr = biu_slot_ptr(((biu_object *)enumPtr)->body[BIU_ENUM_SYMBOLS_FIELD]);
    if (symsPtr == NULL || ((biu_object *)symsPtr)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *syms = (biu_tuple *)symsPtr;
    for (size_t i = 0; i < syms->size; i++)
    {
        biu_ptr symPtr = syms->value[i];
        if (!ops_is_symbol(symPtr))
            continue;
        biu_ptr namePtr = biu_slot_ptr(((biu_object *)symPtr)->body[BIU_SYMBOL_NAME_FIELD]);
        if (ops_bytes_eq_op_full_name(namePtr, shortName))
            return symPtr;
    }
    return NULL;
}

biu_ptr biu_compare(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right)
{
    if (ctx == NULL)
        return NULL; // 无法置错（ops.h §4）
    ctx->error = NULL; // §4：ops 入口清 ctx->error（本次调用自洽）

    // ---- 1. 校验 ----
    if (ctx->state == NULL || ctx->callerFrame == NULL)
    {
        ops_error(ctx); // 无法装配分派调用
        return NULL;
    }
    int kind = ops_cmp_kind(op);
    if (kind < 0)
    {
        ops_error(ctx); // 非六个比较运算符（含 Compare 自身 / 其它运算符 / 非符号量）
        return NULL;
    }
    if (left == NULL || right == NULL)
    {
        ops_error(ctx); // 比较协议恒为二元（左右操作数都必需）
        return NULL;
    }

    // ---- 2. 解析 Compare 运算符符号（builtin.Operator 枚举成员）----
    biu_ptr compareSym = ops_operator_member(ctx, "Compare");
    if (compareSym == NULL)
    {
        ops_error(ctx); // builtin 未注册 / 枚举缺失 / 符号表无 Compare
        return NULL;
    }

    // ---- 3. 分派（type_sys.md §5.2.2：左表优先 → 逆序匹配 → 反射右表）----
    biu_ptr result = biu_call_op(ctx, compareSym, left, right);
    if (result == NULL)
    {
        if (ctx->error == NULL)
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
        if (ctx->error == NULL)
            ops_error(ctx); // 非 builtin.Int / 载荷非法（biu_int_impl_of 已置错）
        return NULL;
    }

    bool truth = false;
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
    ctx->error = NULL;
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

bool biu_scope_define(runtime_ctx *ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst)
{
    if (ctx == NULL)
        return false;
    ctx->error = NULL;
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
    // 同名已定义 → 拒绝（const 绑定不可重复定义；ops.h §7）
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
    // 新变量环境：旧元素逐个保留（槽位原样搬运，含已有 tag），末尾追加新 var_desc
    biu_tuple *vars = createGCTuple(ctx->state, /*pin=*/true, oldSize + 1);
    if (vars == NULL)
    {
        ops_error(ctx); // OOM
        return false;
    }
    biu_tuple *vd = biu_var_create(ctx->state, /*pin=*/true, 2);
    if (vd == NULL)
    {
        unpinGCItem(vars);
        ops_error(ctx);
        return false;
    }
    for (size_t i = 0; i < oldSize; i++)
        vars->value[i] = old->value[i];
    vd->value[0] = name; // var_desc = [名字, 值]；名字写入即相互保活（layout.md §4）
    vd->value[1] = (biu_ptr)biu_field_create(value, isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON);
    vars->value[oldSize] = (biu_ptr)vd;
    object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)vars, FIELD_TAG_COMMON); // 挂接 → 模块可达
    unpinGCItem(vd);
    unpinGCItem(vars);
    return true;
}
