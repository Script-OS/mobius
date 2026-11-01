#ifndef BIU_RT_OPS_H
#define BIU_RT_OPS_H

// runtime 通用操作（取成员 / 写成员 / import / 比较 / scope 定义）：
// biu_get・biu_get_fast・biu_set・biu_set_fast・biu_import・biu_compare・
// biu_bytes_new・biu_scope_define。实现见 ops.c；本文件头注释 = 契约主文档。
//
// 前五函数以「对象自身布局 + 对象所属 class 的成员索引表（docs/type_sys.md §5.3）」
// 执行成员定位与类型约束校验——定位统一规则见 §3；消费 type_sys.h 导出的
// biu_class_of（类型对象 → 其 class）与 module_cache（docs/runtime/call.md §3.1，
// 本轮首个消费方 = biu_import 缓存 + get/set 的子模块探测）。第六个操作
// biu_compare 承接「六个比较运算符 → Compare 协议 → True/False」的求值（§6）。

// ── 0. 支持的对象域 ─────────────────────────────────────────────
// obj 支持 biu_object 与 biu_iface（含特殊对象，如 module 对象；module 语义见 §2）。
// 不开放：
//   * hash-table 对象（hash map = biu_object + BIU_HASH_MAP_EXTEND_TYPE、type = NULL，
//     运行时内部结构、非语言层对象）——四个 get/set 函数不特判、不开放其内部布局
//     （keys/values/index/meta）：type 不可解析 → by-name 成员定位失败（error）；
//     set/set_fast 按「内部类型对象只读」拒绝；get_fast 的 index 仅指对象 body 槽序，
//     不承诺上述内部语义。语言层对 hash 的读写经 hash_map API。
//   * 非 OBJECT/IFACE（bytes / tuple / native / ref）→ error；NULL obj → error。
// type_spec 对象目标（type_spec 对象本身作为 obj——如 List<Int> 这类特化类型对象，
// type_sys.md §7）：**两条读路径（biu_get 与 biu_get_fast）同走目标替换**——raw
// （body[1]）为 class → 视同原始 class 对象解析：by-name 与该 class 对象按名访问
// 等价（元表核心槽 0..7 + 自身 body[7] 类级成员表 → 槽位 8+，读 raw 存储）；
// by-index 的 index = raw body 槽序，与 fast(raw, index) 逐槽等价（越界按 raw->size）。
// spec 无独立成员存储，__name 等返回 raw 类对象名，含实参的特化显示名如「List<Int>」
// 无存储、不提供；**spec 自身内部槽（0 = 分层实参 layers、1 = raw）不经 ops 开放**
// （type_sys 内部布局访问，type_sys.md §7.2）。raw 非 class（func_desc 等）→ error
// （成员语义未定义 / 无可穿透的实际类）。写（biu_set / biu_set_fast）维持「内部类型
// 对象只读」拒绝。
// 读：CONST/REF 槽位可读（经 biu_slot_ptr 归一，type_sys.h §槽位取值）；失败返回
// NULL 并置 ctx->error。
// 写（biu_set / biu_set_fast）：一律要求目标成员可写——
//   * field tag CONST → 拒绝；tag REF → 拒绝（ref 语义未实现，保守拒绝，roadmap 注明）；
//   * 内部类型对象（extendType != 0 且非 module：class / enum / symbol / func_desc /
//     type_spec / type_var / interface / type_exp / hash map）只读 → 拒绝；
//   * module：子模块只读、变量仅可覆盖已存在（不可新增），见 §2；
//   * 普通实例（extendType == 0）：写前校验类型约束（见 §3；约束 NULL/全 F = 无约束）。
// set / set_fast 返回 void：失败仅经 ctx->error 标志。

// ── 1. biu_iface 寻址（四函数一致）───────────────────────────────
// biu_iface = {vTable, data}：语义上是对 data（impl 对象）的寻址——
//   * get / set（by-name）：穿透——直接对 data 按名递归访问 impl 对象的具体成员
//     （等价于对 data 的递归调用；写校验按 data 自身规则：module → 变量/只读规则、
//     内部类型对象 → 只读、实例 → impl 自身 class 成员表的 tag 与约束）；
//   * get_fast / set_fast（by-index）：index 为 toType（接口）成员序数，经 vTable
//     field_index[index] 翻译到 impl 对象实际成员槽位后读写该槽；
//     nTo = (vt->size − 2·sizeof(uintptr_t) − 4)/4（field_index 长度），
//     index ≥ nTo → error。
// vTable 只定义 fast 索引，不携带写性元数据——写校验一律按 impl 对象自身成员表执行
// （穿透不绕过任何 impl 级校验）。get_fast 的 data 为 type_spec 时先解析到 raw class
// （目标替换同 §0）——vTable 坐标域 = raw class 布局，翻译边界按 raw->size；set_fast
// 不解析（写路径按 data 自身校验，type_spec data → 只读拒绝）。vTable / data 为
// NULL、vTable 非 biu_bytes、翻译结果槽位 ≥ 有效目标 data->size → error。

// ── 2. module 语义 ───────────────────────────────────────────────
// module = biu_object：extendType = BIU_MODULE_EXTEND_TYPE（与 func_desc 同为 1，
//   区分靠固定 size == 2）、body[0] = 完整名 biu_bytes（BIU_MODULE_NAME_FIELD）、
//   body[1] = closure（BIU_MODULE_VARS_FIELD：var_desc 数组，元素 size ≥ 2 的 tuple，
//   value[0] = 变量名 bytes、value[1] = 变量值，NULL = builtin.None 无错）。
//   * get：先子模块探测（body[0] 名 + "." + name 经 moduleCache 逐段寻径，命中已
//     导入子模块实例 → 返回该 module）；未命中再按模块变量按名匹配 → 返回 value[1]
//     （NULL = None 不置错）；均未命中 → error。
//   * set：子模块探测命中 → error「子 module 只读」；已存在变量 → 覆盖 value[1]
//     （可置 NULL = None）；未命中 → error「不可新增模块变量」。模块变量无
//     const/类型约束元数据（var_desc 仅 [名, 值]），变量级 const/约束随 var_desc
//     扩展收紧（roadmap 注明）。
//   * 探测依赖 ctx->state / ctx->moduleCache / ctx->callerFrame 可用（module_cache.h
//     降级契约：moduleCache 为 NULL → put false / get NULL）；不可用或分配失败 →
//     跳过探测按模块变量处理。
// module 识别谓词（ops_is_module）= OBJECT && extendType == 1 && size == 2。

// ── 3. 成员定位统一规则（get/set by-name 共用；docs/type_sys.md §5.3）──
// C = biu_class_of(obj->type)；C 的 body[3] 成员索引表（合法须为偶数长 biu_tuple）
// 平铺 n*2：[名@2k, 约束@2k+1]；按名匹配得 k → 槽位 = k、约束 = 2k+1 槽（经
// biu_slot_ptr 归一；NULL/全 F = 无约束——与参数描述表「NULL = strict None」两套
// 语义，勿混淆）。class 对象（obj 自身 extendType == BIU_CLASS_EXTEND_TYPE）在
// 元表未命中时另查自身 body[7] 类成员索引表 → 命中槽位 = 8 + 序数
// （BIU_CLASS_MEMBERS_BASE）。定位成功但槽位 ≥ obj->size → 成员缺失 error。
// 类型约束校验用 biu_obj_is_type（docs/type_sys.md §16.1）。
// type_spec 对象目标（obj 自身 extendType == BIU_TYPE_SPEC_EXTEND_TYPE）不落入上述
// obj->type 链定位——读分派见 §0：raw（body[1]）为 class → 目标替换为 raw class
// 对象后执行上述规则（by-name 含 class 对象双表；by-index 直读其 body 槽）；raw 非
// class → error（两条读路径一致）。

// ── 4. 错误与 GC 纪律 ────────────────────────────────────────────
// 八函数入口将 ctx->error 清 NULL（本次调用自洽，与「只置不清」的现网 call/type_sys
// 不同；biu_import 对 mod_init 的失败判定依赖入口清零后的非 NULL）；失败置静态哨兵
// 并返回 NULL（void 函数仅置错）。内部 helpers（module_cache / hash_map /
// biu_obj_is_type / biu_call_op / biu_int_impl_of）只可能「置」错（失败即非 NULL），
// 不再清零；清零点仅在本组入口。注意 biu_compare 的下游 biu_call_op / biu_call 是
// 「只置不清」，故入口清零即是它唯一的 error 基线。
// get / set / get_fast / set_fast 除 module 子模块探测键外零分配。
// 新建对象一律 pin=true；unpin 仅发生在已挂接入 pin=true 根表可达链或已不再使用后；
// 失败出口对已创建未挂接的 pin 对象逐一 unpin（防 pin 泄漏——pin 对象永不回收）。
// 入参（obj / name / value / base_mod）调用期间须保持可达（本组函数不 pin/恢复
// 入参对象的 GC 状态，与全仓 C API 惯例一致）。
// biu_import 返回 module 的 GC 契约：缓存可用 → 静止 unpin（经 ctx->moduleCache
// pin=true 根表可达链保活）；缓存不可用（降级）→ 保持 pin=true 返回（防悬垂、
// 每次调用新建、无去重）；长期持用方自行 pin/挂接。

// ── 5. import（biu_import）───────────────────────────────────────
// 实现 import 操作（逐级使用约定：name 为单段、不含 '.'）。
// 完整名 = 规范 module 名（docs/module.md §5.4）：代码生成从 **package 层**起调用——
// biu_import(NULL, "pkg", NULL)（package 段 = 目录型空白 module，包根 module 恒无实现
// 文件）→ biu_import(pkg, "a", init) → …，故末段 module 的 body[0] = "pkg.a"。
// moduleCache 的 trie 首层因此恒为 package 名 → 跨 package 的同名 module 落在不同子树，
// 互不共享条目。唯一无 package 段的名字是 runtime 内置的 "builtin"（全局名，直接位于根表）。
//   * 校验：ctx 非 NULL；name 为 biu_bytes、非空、不含 '.'；base_mod 为 NULL
//     （根模块）或合法 module 对象；ctx->state 非 NULL；违者 error + NULL。
//   * 完整名 = base_mod 的 body[0] 名 + "." + name（base_mod NULL → 即 name），
//     新分配 biu_bytes（复制非引用；body[0] 长期持用）。
//   * 缓存优先：moduleCache + callerFrame 可用时 module_cache_get 命中且叶条目
//     value[0] 非 NULL → 返回缓存 module（不执行 mod_init）。纯路径容器
//     （value[0] = NULL）视为未命中 → 继续构造，后续 put 补上 value[0]、子表保留。
//   * 构造 createGCObject(pin=true, size 2) + extendType = BIU_MODULE_EXTEND_TYPE
//     + body[0] = 完整名；body[1] / type 由 mod_init 填充。
//   * mod_init 非 NULL：按 layout.md §6.2 init 协议直调
//     mod_init(ctx, mod, state->emptyTuple)（body[1] / type 留空、body[0] 预填）；
//     失败（返回值 != mod，或 ctx->error 非 NULL）→ 释放 → NULL。
//   * mod_init == NULL：目录型空白 module——body[1] = 新建空 closure
//     （createGCTuple pin=true size 0）、type = builtin.Module 锚点（经 ctx->builtins
//     closure 变量环境扫 "Module" 变量；缺失 → type = NULL 防御容忍）。
//   * biu_module_cache_put(ctx, mod)：成功 → unpin mod/full → 返回 mod；失败
//     （缓存不可用 / OOM）→ mod 保持 pin=true 返回（降级保活，见 §4）。

// ── 6. 比较（biu_compare）────────────────────────────────────────
// 六个比较运算符的求值入口——把「比较协议 Compare」的结果推导成布尔：
//   op ∈ {builtin.Operator.LT, LE, GT, GE, EQ, NEQ}（Operator 符号表枚举位置
//   14..19；Compare 自身与其余运算符符号一律不受理）；left / right = 左右操作数。
// 执行：
//   1) 校验 ctx（NULL 直接返回 NULL，无法置错）/ ctx->state / ctx->callerFrame、
//      left、right 非 NULL；入口清 ctx->error（§4）；
//   2) 由 op 的 body[BIU_SYMBOL_NAME_FIELD] 全名定位六符之一（短名不认）；
//   3) 经 ctx->builtins 的 closure 变量环境解析 "Operator" → 其符号表
//      （body[BIU_ENUM_SYMBOLS_FIELD]）中全名 "builtin.Operator.Compare" 的成员；
//      builtin 未注册 / 非枚举 / 表畸形 → error；
//   4) biu_call_op(ctx, Compare, left, right) 分派（左表优先 → 逆序匹配 → 反射右表
//      → 类方法调用，操作数作位置实参、不改写 self 槽）；失败置错返回 NULL；
//   5) 结果必须是 builtin.Int 实例（协议要求，grammar/exp.md §5.2）→
//      biu_int_impl_of 取载荷；判定量 = 载荷 size 的符号（-1 / 0 / +1）——
//      载荷即「带符号 limb 数 + 幅值」，**无需任何大整数算术**；
//   6) 映射：LT → sign<0、LE → sign<=0、GT → sign>0、GE → sign>=0、EQ → sign==0、
//      NEQ → sign!=0。
// 返回：builtin.Bool.True / builtin.Bool.False 符号量对象（经 ctx->builtins 的
// closure 变量 "True" / "False" 解析；缺失 → error）。失败返回 NULL 并置 ctx->error。
// GC：本函数自身零分配（分派侧实参元组 / 包装函数对象由 biu_call_op 自理）；Compare
// 结果在推导期间临时 pin（推导结束即 unpin）；返回符号归 builtin module 所有（经其
// closure 可达），本函数不改其 pin 状态；入参须由调用方在调用期间保持可达。
// 已知限制：builtin.Int 目前没有 __op_table（内建 Int 的 Compare 实现属后续轮次）→
// 两个 Int 直接相比无匹配实现，按失败路径处理；Compare 返回非 builtin.Int → error。

// ── 7. scope 定义与字符串字面量（biu_bytes_new / biu_scope_define）──────────
// 供代码生成使用（消费方 = import 语句的 MLIR 降级，docs/grammar/import.md §6）：
//   biu_bytes_new(ctx, data, len, pin) —— MLIR 的 global 常量是裸字节，需转成 biu_bytes
//     才能交给 biu_import / biu_scope_define（名字载体）。代码生成一律 pin=true 创建、
//     用毕显式 unpinGCItem（期间即使触发 GC 也不会被回收）。
//   biu_scope_define(ctx, module, name, value, isConst) —— 把变量定义进模块的变量环境
//     （module body[1] closure）：追加 var_desc [name, 带 tag 的 value]。这是「赋值到
//     scope」的唯一入口——biu_set 对 module 只允许覆盖既有变量、不可新增。
// 权限（const）：值槽以 FIELD_TAG_CONST 标记写入，读侧 biu_get 归一化（biu_slot_ptr），
// 写侧 biu_set 拒绝覆盖；GC 的 tuple 槽位标记本就按 tag 掩码（docs/runtime/gc.md §3.4），
// 故带 tag 的值对 GC 安全。非 const 写入用 FIELD_TAG_COMMON（tag 0 = 裸指针，与既有
// builtin 变量兼容）。
// 错误与 GC 纪律：与 §4 一致（入口清 ctx->error、失败置哨兵）；两个函数失败的出口均
// 不遗留 pin 对象（已创建未挂接的一律 unpin）。
#include "call.h" // 完整 runtime_ctx 定义（含 biu_ptr / biu_bytes / BIU_FN / size_t）

#ifdef __cplusplus
extern "C"
{
#endif

    // 取成员（by-name）：返回 obj 名为 name 的成员（分派见上 §0/§1/§2/§3）——
    //   module → 子模块优先（已导入子模块实例）→ 模块变量（NULL = None 不置错）→
    //   未命中 error；biu_iface → 穿透 data 递归；其余 biu_object → §3 定位
    //   （class 对象含元表 + 自身 body[7] 双表）；type_spec 对象目标 → §0 分派
    //   （raw 为 class → 视同原始 class 对象；raw 非 class → error）；非
    //   OBJECT/IFACE、NULL 入参、空名/非 bytes 名 → error。命中返回成员值
    //   （CONST/REF 可读）；失败返回 NULL 并置 ctx->error。
    biu_ptr biu_get(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name);

    // 取成员（by-index，fast）：已知对象布局下直取，避免字符串匹配/搜索——
    //   biu_object（含 module）：index < obj->size → biu_slot_ptr(obj->body[index])；
    //   越界 → error。type_spec 对象目标（§0）：与 by-name 同走目标替换——raw 为
    //   class → 按 raw class 直读（fast(spec, i) ≡ fast(raw, i)，越界按 raw->size）；
    //   raw 非 class → error；spec 内部槽（args/raw）不经 fast 开放。biu_iface：
    //   index = toType 成员序数 → §1 vTable 翻译 → 读有效目标槽（data 为 type_spec
    //   时先解析到 raw class；data 非 OBJECT / vTable 缺失或畸形 / 越界 → error）。
    //   其余 / NULL → error。不分配、无字符串比较。
    biu_ptr biu_get_fast(runtime_ctx *ctx, biu_ptr obj, size_t index);

    // 写成员（by-name，返回 void，失败仅置 ctx->error）：
    //   分派同 biu_get（§0/§1/§2/§3）——
    //   biu_iface → 穿透写 data（§1）；module → 子模块只读 / 覆盖已存在变量 /
    //   不可新增（§2）；内部类型对象 → 只读 error；普通实例 → 定位 → 槽 tag
    //   CONST/REF → error → 约束校验（biu_obj_is_type）→ 通过则
    //   object_set_field(FIELD_TAG_COMMON)。value 可 NULL（= None，约束为 NULL
    //   或 Any 类时通过）。无分配；不 pin/不改 value 的 GC 状态。
    void biu_set(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name, biu_ptr value);

    // 写成员（by-index，返回 void，失败仅置 ctx->error）：
    //   biu_object：module → error（body[0]/[1] 为内部布局）；extendType != 0
    //   （内部类型对象，含 hash map）→ 只读 error；实例 → index < obj->size 否则
    //   error → 槽 tag CONST/REF → error → 约束可选校验（所属 class body[3] 合法
    //   且 2·index+1 在表内 → 非 NULL 约束经 biu_obj_is_type；表缺失/越界跳过）→
    //   通过则 object_set_field(FIELD_TAG_COMMON)。
    //   biu_iface：index = toType 序数 → §1 vTable 翻译得 data 槽 → 按 data 自身
    //   校验写（module / 内部类型对象 → error）。其余 / NULL → error。
    void biu_set_fast(runtime_ctx *ctx, biu_ptr obj, size_t index, biu_ptr value);

    // import：import base_mod 的子模块（逐级使用：name 为单段、不含 '.'）；
    // base_mod == NULL → 根模块（完整名即 name）。语义见上 §5。
    // 成功返回被 import 的 module 对象（缓存命中 / mod_init 构造 / 目录型空白构造
    // 三种形态；返回对象 GC 契约见 §4）；失败返回 NULL 并置 ctx->error。
    biu_ptr biu_import(runtime_ctx *ctx, biu_ptr base_mod, biu_bytes *name, BIU_FN mod_init);

    // 比较：六个比较运算符（builtin.Operator 的 LT/LE/GT/GE/EQ/NEQ 符号量）经比较协议
    // Compare 求值并推导成布尔。语义见上 §6。
    //   op     六符之一的 operator 符号量（Compare 自身 / 其余符号 → error）
    //   left   左操作数；right 右操作数（均须非 NULL）
    // 成功返回 builtin.Bool.True / builtin.Bool.False 符号量对象（归 builtin module
    // 所有，见 §6 GC 契约）；失败返回 NULL 并置 ctx->error。
    biu_ptr biu_compare(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right);

    // 新建 biu_bytes（§7，代码生成支撑）：data[0..len) 复制进新对象，pin 决定初始 pin
    // 状态（代码生成用 true，用毕由生成代码显式 unpinGCItem）。data 可为 NULL（len == 0）。
    // 成功返回新对象；失败（ctx/state 为 NULL、非法入参、OOM）返回 NULL 并置 ctx->error。
    biu_bytes *biu_bytes_new(runtime_ctx *ctx, const char *data, size_t len, bool pin);

    // 在 module 的变量环境（body[1] closure）中定义变量（§7，import 语句的落地原语）：
    //   module  须为 module 对象（extendType == BIU_MODULE_EXTEND_TYPE 且 size == 2）
    //   name    须为非空 biu_bytes（写入 var_desc 后与值相互保活）
    //   value   变量值（可为 NULL = builtin.None）
    //   isConst true → 值槽以 FIELD_TAG_CONST 标记（biu_get 读时归一化、biu_set 拒绝覆盖）
    // 同名已存在 → 失败。成功把 [name, 带 tag 的 value] 作为新 var_desc 追加到变量环境
    //（重建更长的 closure 元组，旧元素原样保留），并返回 true；失败返回 false 并置 ctx->error。
    bool biu_scope_define(runtime_ctx *ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_OPS_H
