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
// NULL 并置 ctx->exception。
// 写（biu_set / biu_set_fast）：一律要求目标成员可写——
//   * field tag CONST → 拒绝；tag REF → 拒绝（ref 语义未实现，保守拒绝，roadmap 注明）；
//   * 内部类型对象（extendType != 0 且非 module：class / enum / symbol / func_desc /
//     type_spec / type_var / interface / type_exp / hash map）只读 → 拒绝；
//   * module：子模块只读、变量仅可覆盖已存在（不可新增），见 §2；
//   * 普通实例（extendType == 0）：写前校验类型约束（见 §3；约束 NULL/全 F = 无约束）。
// set / set_fast 返回 void：失败仅经 ctx->exception 标志。

// ── 1. biu_iface 寻址（四函数一致）───────────────────────────────
// biu_iface = {vTable, data, interfaceType}：语义上是对 data（impl 对象）的寻址——
//   * get / set（by-name）：穿透——直接对 data 按名递归访问 impl 对象的具体成员
//     （等价于对 data 的递归调用；写校验按 data 自身规则：module → 变量/只读规则、
//     内部类型对象 → 只读、实例 → impl 自身 class 成员表的 tag 与约束）；
//   * get_fast / set_fast（by-index）：index 为 toType（接口）成员序数，经 vTable
//     field_index[index] 翻译到 impl 对象实际成员槽位后读写该槽；
//     nTo = (vt->size − 2·sizeof(uintptr_t) − 4)/4（field_index 长度），
//     index ≥ nTo → error。
// 语言层接口约束视图的 interfaceType 非 NULL：写路径（by-name / by-index）先按该接口
// 描述表查成员标记——接口 const（含方法）在接触 data 前拒绝；接口 let 继续走 data 的
// 具体规则（const/类型约束/module/内部类型只读）；接口未声明成员按 data 规则。手工/旧视图
// interfaceType 为 NULL，保持纯穿透语义。vTable 仍只定义 fast 索引，不携带写性元数据。
// get_fast 的 data 为 type_spec 时先解析到 raw class（目标替换同 §0）——vTable 坐标域 =
// raw class 布局，翻译边界按 raw->size；set_fast 不解析（写路径按 data 自身校验，type_spec
// data → 只读拒绝）。vTable / data 为 NULL、vTable 非 biu_bytes、翻译结果槽位 ≥ 有效目标
// data->size → error。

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
// 元表未命中、**或元表自身没有可用的成员索引表**（如 builtin.Class 的 body[3] 为 NULL）
// 时，另查自身 body[7] 类成员索引表 → 命中槽位 = 8 + 序数
// （BIU_CLASS_MEMBERS_BASE）。定位成功但槽位 ≥ obj->size → 成员缺失 error。
// 类型约束校验用 biu_obj_is_type（docs/type_sys.md §16.1）。
// type_spec 对象目标（obj 自身 extendType == BIU_TYPE_SPEC_EXTEND_TYPE）不落入上述
// obj->type 链定位——读分派见 §0：raw（body[1]）为 class → 目标替换为 raw class
// 对象后执行上述规则（by-name 含 class 对象双表；by-index 直读其 body 槽）；raw 非
// class → error（两条读路径一致）。
// 枚举项（obj 自身 extendType == BIU_ENUM_EXTEND_TYPE，get by-name）：先按上表定位
// 元字段（__name / __symbols）；未命中时在 body[1] 符号表中按符号 body[0] 名字匹配并
// 返回该符号对象。符号 body[0] 是完整名 "<enum>.<item>"，按项名访问时同时接受完整名
// 精确匹配与 ".item" 后缀匹配。元字段访问始终优先。未知项 → error；写仍按内部类型
// 对象只读拒绝。

// ── 4. 错误与 GC 纪律 ────────────────────────────────────────────
// 八函数入口将 ctx->exception 清 NULL（本次调用自洽，与「只置不清」的现网 call/type_sys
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
// 每次调用新建、无去重）；长期持用方自行 pin/挂接。根 builtin 返回 canonical
// ctx->builtins 锚点时保持其既有 pin 状态，缓存同步只改索引、不替换锚点。

// ── 5. import（biu_import）───────────────────────────────────────
// 实现 import 操作（逐级使用约定：name 为单段、不含 '.'）。
// 完整名 = 规范 module 名（docs/module.md §5.4）：代码生成从 **package 层**起调用——
// biu_import(NULL, "pkg", NULL)（package 段 = 目录型空白 module，包根 module 恒无实现
// 文件）→ biu_import(pkg, "a", init) → …，故末段 module 的 body[0] = "pkg.a"。
// moduleCache 的 trie 首层因此恒为 package 名 → 跨 package 的同名 module 落在不同子树，
// 互不共享条目。唯一无 package 段的名字是 runtime 内置的 "builtin"（全局名，直接位于根表）。
//   * 根 builtin 特例：base_mod NULL 且 name == "builtin" 时，若 ctx->builtins 非空，
//     先校验它是合法 module 且 body[0] 名为 "builtin"；合法则直接返回锚点（不建 shell、
//     不查缓存、不调 mod_init；缓存可用时尽力把根 builtin 条目对齐到该锚点），非法则
//     error。ctx->builtins 为空时继续常规路径（首次 import 构造/初始化后由 builtin init
//     填入锚点）。缓存只是索引，不能提供第二个 builtin 实例。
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
//     失败（返回值 != mod，或 ctx->exception 非 NULL）→ 释放 → NULL。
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
//      left、right 非 NULL；入口清 ctx->exception（§4）；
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
// closure 变量 "True" / "False" 解析；缺失 → error）。失败返回 NULL 并置 ctx->exception。
// GC：本函数自身零分配（分派侧实参元组 / 包装函数对象由 biu_call_op 自理）；Compare
// 结果在推导期间临时 pin（推导结束即 unpin）；返回符号归 builtin module 所有（经其
// closure 可达），本函数不改其 pin 状态；入参须由调用方在调用期间保持可达。
// builtin.Int 的 __op_table 由 builtin init 装配 14 个原生实现（含 Compare），两个
// Int 可直接相比；Compare 返回非 builtin.Int → error（协议校验）。

// ── 7. scope 定义与字符串字面量（biu_bytes_new / biu_scope_define）──────────
// 供代码生成使用（消费方 = import 语句的 MLIR 降级，docs/grammar/import.md §6）：
//   biu_bytes_new(ctx, data, len, pin) —— MLIR 的 global 常量是裸字节，需转成 biu_bytes
//     才能交给 biu_import / biu_scope_define（名字载体）。代码生成一律 pin=true 创建、
//     用毕显式 unpinGCItem（期间即使触发 GC 也不会被回收）。
//   biu_scope_reserve(ctx, module, slots) —— 模块初始化入口预分配稳定 closure：
//     module.body[1] 为空或容量不足时创建/替换为 [父槽 + slots 个变量槽] 的 closure，
//     保留已有父槽与变量槽；容量足够时 no-op。模块环境保持同一指针后，顶层函数/类
//     在后续模块绑定初始化前保存的 closure 仍能读到那些绑定。
//   biu_scope_define(ctx, module, name, value, isConst) —— 把变量定义进模块的变量环境
//     （module body[1] closure）：优先填入第一个空变量槽；没有空槽时才追加并重建更长
//     的 closure [name, 带 tag 的 value]。这是「赋值到 scope」的唯一入口——biu_set 对
//     module 只允许覆盖既有变量、不可新增。
// 权限（const）：值槽以 FIELD_TAG_CONST 标记写入，读侧 biu_get 归一化（biu_slot_ptr），
// 写侧 biu_set 拒绝覆盖；GC 的 tuple 槽位标记本就按 tag 掩码（docs/runtime/gc.md §3.4），
// 故带 tag 的值对 GC 安全。非 const 写入用 FIELD_TAG_COMMON（tag 0 = 裸指针，与既有
// builtin 变量兼容）。
// 错误与 GC 纪律：这三个函数失败时置 ctx->exception 并返回 false（**入口不清**，与 §4 的
// 自洽清零不同）；失败出口均不遗留 pin 对象（已创建未挂接的一律 unpin）。

// ── 8. 栈帧生命周期与求值栈（biu_frame_* / biu_op_symbol_at）──────────────────
// 供代码生成使用（消费方 = 表达式语句的 MLIR 降级，docs/grammar/exp.md §9）：
// 表达式求值的**中间结果一律 push 进当前函数栈帧的变量槽、消费后 pop**——栈帧即
// 求值栈（docs/runtime/layout.md §2.5）。槽位从 BIU_FRAME_VAR_BASE（= 3）起算，参数
// slot 为帧内偏移（0 = 第一个临时槽）；帧容量在编译期按「语句内的槽位峰值」规划
// （layout.md §2.2），故「栈指针」是编译期常量——运行期只做边界校验，不做动态扩容。
// 为什么必须落进帧：MLIR 的 SSA 值不是 GC 根，只被寄存器持有的临时对象（builtin.Int
// 实例、成员读取结果、运算符结果）会被一次显式 GCCollect 回收；写进帧槽后随
//「底部帧 → 帧链」（layout.md §2.4）可达。
//
//   biu_frame_current(ctx) —— 返回 ctx->callerFrame（纯查询；NULL 不置错）。
//   biu_frame_enter(ctx, extraSlots) —— 被调用方入口建帧：biu_frame_create(state, false,
//     BIU_FRAME_VAR_BASE + extraSlots) → biu_frame_link(调用方帧, 本帧) → 把
//     ctx->callerFrame 切换到本帧；返回本帧。失败（ctx / state / callerFrame 为 NULL、
//     容量溢出、OOM）→ NULL 并置错。生成的代码在函数入口先取 current 存下调用方帧，
//     再 enter（layout.md §2.1「入口建帧 / 挂链」的落地形态）。
//   biu_frame_leave(ctx, callerFrame) —— 出口断链（callerFrame->value[0] = NULL）并把
//     ctx->callerFrame 还原为 callerFrame；与 enter 严格配对（生成代码在 func.return 前调用）。
//   biu_frame_push(ctx, frame, slot, value) —— frame->value[BIU_FRAME_VAR_BASE + slot] = value
//     （新对象一经写入即经帧可达）。frame 非 biu_tuple / 槽越界 → 置错。
//   biu_frame_read(ctx, frame, slot) —— 非破坏读取；槽内为 NULL（builtin.None）不置错，
//     仅 frame 非法 / 越界 → NULL 并置错。
//   biu_frame_pop(ctx, frame, slot) —— 读并清槽（置 NULL 交 GC，槽可复用）后返回原值。
//   biu_op_symbol_at(ctx, enumPos) —— 运算符符号量按**枚举位置**直取（22 项，含六个
//     不占 __op_table 索引的比较符）。位置用 op_enum.h 的 `biu_op_pos`
//     （BIU_OP_POS_INDEX … BIU_OP_POS_HASH，共 BIU_OP_POS_COUNT 个）表达，调用点不写
//     裸数字。builtin.Operator 的符号顺序是固定约定，故生成代码把位置当编译期常量
//     传入，本函数只做一次索引 + 边界校验，**没有名字遍历**。
//     符号表由 ctx->operatorSymbols 缓存（builtin init 填充；缺失时经 ctx->builtins
//     解析一次并回填）。返回符号量对象（归 builtin module 所有、经其 closure 可达）；
//     enumPos 越界（≥ BIU_OP_POS_COUNT）/ builtin 未注册 → NULL 并置错。生成代码把它
//     作为 §6 的 biu_compare 的 op 实参（可重载运算符改用 type_sys 的 biu_call_op_at，
//     连符号量都不需要）。
//
// 错误纪律（与 §7 的差别）：本组函数**只置不清** ctx->exception——它们参与一段线性生成
// 代码，任一环节失败必须存活到函数返回（§4 的「入口清错」会让后续 push/pop 抹掉前一步
// 的错误）。generated code 不在每步之间检查错误，故跨语句的错误可见性为「最后一次
// 置错者」；错误/异常传播的完整语义留待后续轮次（docs/grammar/exp.md §9）。
// GC 纪律：本组函数自身零分配（enter 的建帧除外——经 biu_frame_create）；不 pin /
// 不恢复入参对象的 GC 状态（入参须由调用方在调用期间保持可达）。
//
// ── 9. 求值支撑原语（元组 / Self / 函数类型 / 调用分派 / 真值）──────────────────
// 消费方 = 表达式求值的 MLIR 降级（docs/grammar/exp.md §9）。上一轮的 §8 只给了
// 「求值栈 + 运算符符号」；本轮把剩下四类节点的落地原语补齐：
//   biu_tuple_new / biu_tuple_set —— 实参元组装配（FuncCall 的 args/kwargs、
//     TypeSpec 的类型实参、FuncType 的参数类型表）：位置实参与具名实参都先求值到
//     帧槽、再按记录槽号装填，故元组的创建紧跟 `biu_frame_push`（下一段分配前已可达）。
//   biu_self_type_var —— `Self` 占位符：不带名字的 type_var（type_sys.md §8.1）；
//     声明点 / 模块 init / 类预填充 / 默认值 thunk 使用。
//   biu_self_type_value —— 方法体内 `Self` 表达式：按 callee 的函数对象 Self 上下文
//     返回当前原始 class，无上下文回退 `biu_self_type_var`；代码生成仅在用户 def 函数体
//     （`resolveSelfExpr`）调用，嵌套 def / class / interface / enum 声明点求值临时关闭。
//   biu_func_type_new —— `FuncType`（`{ 参数 -> 返回 }`）：无实现的函数描述对象
//     （特化参数描述 / 函数指针为 NULL，参数名槽 NULL = 参数无名称）。
//   biu_invoke —— `FuncCall`：class / class 的 type_spec → biu_new，其余 → biu_call。
//   biu_bool_is_type / biu_bool_and / biu_bool_or / biu_bool_xor —— `is` / 逻辑三符：
//     一律产出 builtin.Bool.True / False 符号量（不经 C bool 返回 ABI）；逻辑运算
//     **严格真值化**（只认那两个字面量锚点）。
//   biu_bool_test / biu_bool_normalize —— `and` / `or` **短路**求值的两块底座：
//     生成代码先 biu_bool_test 取 i1 条件，再用 `scf.if` 只在需要时求值右操作数，
//     分支交出的值经 biu_bool_normalize 确认仍是 builtin.Bool。
// 类型特化复用既有 biu_type_spec（type_sys.h），本组不重复实现。
// 错误纪律与 §8 相同（只置不清）；GC 纪律：本组会分配，返回的新对象须在下一次分配前
// 挂到可达处（生成代码立即 push 进帧槽）。
#include "call.h"    // 完整 runtime_ctx 定义（含 biu_ptr / biu_bytes / BIU_FN / size_t）
#include "op_enum.h" // 运算符编号（biu_op_pos / biu_op_index，与前端共用）

#ifdef __cplusplus
extern "C"
{
#endif

    // 取成员（by-name）：返回 obj 名为 name 的成员（分派见上 §0/§1/§2/§3）——
    //   module → 子模块优先（已导入子模块实例）→ 模块变量（NULL = None 不置错）→
    //   未命中 error；biu_iface → 穿透 data 递归；其余 biu_object → §3 定位
    //   （class 对象含元表 + 自身 body[7] 双表；枚举对象元字段优先、未命中再查符号表）；
    //   type_spec 对象目标 → §0 分派（raw 为 class → 视同原始 class 对象；raw 非
    //   class → error）；非
    //   OBJECT/IFACE、NULL 入参、空名/非 bytes 名 → error。命中返回成员值
    //   （CONST/REF 可读）；失败返回 NULL 并置 ctx->exception。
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

    // 写成员（by-name，返回 void，失败仅置 ctx->exception）：
    //   分派同 biu_get（§0/§1/§2/§3）——
    //   biu_iface → 穿透写 data（§1）；module → 子模块只读 / 覆盖已存在变量 /
    //   不可新增（§2）；内部类型对象 → 只读 error；普通实例 → 定位 → 槽 tag
    //   CONST/REF → error → 约束校验（biu_obj_is_type）→ 通过则
    //   object_set_field(FIELD_TAG_COMMON)。value 可 NULL（= None，约束为 NULL
    //   或 Any 类时通过）。无分配；不 pin/不改 value 的 GC 状态。
    void biu_set(runtime_ctx *ctx, biu_ptr obj, biu_bytes *name, biu_ptr value);

    // 写成员（by-index，返回 void，失败仅置 ctx->exception）：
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
    // 成功返回被 import 的 module 对象（根 builtin 的 canonical 锚点 / 缓存命中 /
    // mod_init 构造 / 目录型空白构造；返回对象 GC 契约见 §4）；失败返回 NULL 并置
    // ctx->exception。
    biu_ptr biu_import(runtime_ctx *ctx, biu_ptr base_mod, biu_bytes *name, BIU_FN mod_init);

    // 比较：六个比较运算符（builtin.Operator 的 LT/LE/GT/GE/EQ/NEQ 符号量）经比较协议
    // Compare 求值并推导成布尔。语义见上 §6。
    //   op     六符之一的 operator 符号量（Compare 自身 / 其余符号 → error）
    //   left   左操作数；right 右操作数（均须非 NULL）
    // 成功返回 builtin.Bool.True / builtin.Bool.False 符号量对象（归 builtin module
    // 所有，见 §6 GC 契约）；失败返回 NULL 并置 ctx->exception。
    biu_ptr biu_compare(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right);

    // 新建 biu_bytes（§7，代码生成支撑）：data[0..len) 复制进新对象，pin 决定初始 pin
    // 状态（代码生成用 true，用毕由生成代码显式 unpinGCItem）。data 可为 NULL（len == 0）。
    // 成功返回新对象；失败（ctx/state 为 NULL、非法入参、OOM）返回 NULL 并置 ctx->exception。
    biu_bytes *biu_bytes_new(runtime_ctx *ctx, const char *data, size_t len, bool pin);

    // 预分配模块变量环境（§7，模块初始化入口使用）：
    //   module 须为 module 对象；slots 是需要的变量槽总数（不含父槽）。
    //   若 body[1] 为空：slots > 0 时创建 BIU_CLOSURE_VAR_BASE + slots 的 closure
    //   （父槽 NULL，槽位全空）；slots == 0 时保持 body[1] 为空（无模块变量的既有布局）。
    //   若已有合法 closure 但 size < 基准 + slots：创建更大的 closure 并保留父槽与全部已有
    //   变量槽；若容量足够：no-op。成功返回 true；失败置 ctx->exception 并返回 false。
    // 不创建 var_desc：空槽保持 NULL，未初始化访问仍由 biu_closure_var_at 报错。
    bool biu_scope_reserve(runtime_ctx *ctx, biu_ptr module, size_t slots);

    // 在 module 的变量环境（body[1] closure）中定义变量（§7，import 语句的落地原语）：
    //   module  须为 module 对象（extendType == BIU_MODULE_EXTEND_TYPE 且 size == 2）
    //   name    须为非空 biu_bytes（写入 var_desc 后与值相互保活）
    //   value   变量值（可为 NULL = builtin.None）
    //   isConst true → 值槽以 FIELD_TAG_CONST 标记（biu_get 读时归一化、biu_set 拒绝覆盖）
    // 同名已存在 → 失败。成功把 [name, Any, 带 tag 的 value] 作为 var_desc 写入第一个空
    // 变量槽（预分配 closure 保持同一指针）；没有空槽时才重建更长的 closure 元组并追加，
    // 旧元素原样保留。成功返回 true；失败返回 false 并置 ctx->exception。类型约束槽填
    // builtin.Any（import 绑定没有源码级约束语法，由本构造器自己声明该默认值——**不是**把
    // var_desc 类型槽的 NULL 重解释成 Any：NULL 恒为 builtin.None，见 layout.h）；builtin
    // 锚点不可用时留 NULL（降级，无人依赖该内容）。
    bool biu_scope_define(runtime_ctx *ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst);

    // 同上，但**带类型约束**的变量定义原语（docs/grammar/var.md §2/§6）：把模块级
    // `let` / `const` 的 var_desc 写入 module 的变量环境（优先填空槽，没有空槽时追加）。
    //   type  类型约束对象。`NULL` 保持本义 = builtin.None（「只允许 None」）；省略约束时
    //         由**生成代码**显式传 biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)（编译期义务）。
    //         本函数**不做** `type == NULL → Any` 的特判。
    //   value 变量值（可为 NULL = builtin.None）；**执行** biu_obj_is_type(ctx, value, type)
    //         约束检查，不满足 → 置错 + false（不写 closure）。
    // 其余（目标须为 module、name 须为非空 biu_bytes、同名已存在 → 失败、值槽按 isConst
    // 打 FIELD_TAG_CONST、无 pin 泄漏）与 biu_scope_define 完全一致。
    //
    // 与 biu_scope_define 的**唯一**差别 = 类型槽由调用方给出 + 执行约束检查：
    // import 绑定的值可为任意对象、且 builtin 锚点缺失时须能降级，故那条路径只填 Any
    // 且不检查（见上）。
    bool biu_scope_var_def(runtime_ctx *ctx, biu_ptr module, biu_ptr name,
                           biu_ptr type, biu_ptr value, bool isConst);

    // 变量按**编译期位置**直取（§7，docs/grammar/exp.md §9.8 词法作用域）：
    // 名字只用于编译期解析，运行期只认槽号——生成代码里没有任何运算符/变量名字符串。
    //
    //   biu_callee_closure(callee) —— callee 的 __closure 成员，即**上层作用域**的 closure：
    //     module 对象 → body[BIU_MODULE_VARS_FIELD]（模块作用域 closure；尚无变量时可为 NULL）
    //     函数对象（含其类型特化）→ 其描述对象的 body[BIU_FUNC_CLOSURE_FIELD]
    //       = **定义处** closure（定义点由 biu_func_new 写入，§13；NULL = 定义处无 closure
    //       = 链上一跳即模块 closure）
    //     class → body[BIU_CLASS_CLOSURE_FIELD]（类型参数默认 thunk 使用）
    //     函数描述对象 → body[BIU_FUNC_CLOSURE_FIELD]
    //     其余 callee 种类 → 无 __closure 布局 → NULL 并置错
    //     **每次调用都重新读取**：没有空槽的追加路径仍会替换 body[1]，调用方不得跨更新缓存；
    //     编译器生成的模块 init 入口已预分配模块 closure，函数/类定义点保存的引用保持有效。
    //   biu_closure_var_at(closure, index) —— closure[BIU_CLOSURE_VAR_BASE + index]
    //     → var_desc.value[BIU_VAR_VALUE_FIELD]（biu_slot_ptr 归一化 tag）。越界 /
    //     非 closure / 元素非 var_desc → NULL 并置错。
    //   biu_closure_parent(closure) —— closure[BIU_CLOSURE_PARENT_FIELD]（上层 closure；
    //     NULL = 链根，合法，不置错）。
    biu_ptr biu_callee_closure(runtime_ctx *ctx, biu_ptr callee);
    biu_ptr biu_closure_var_at(runtime_ctx *ctx, biu_ptr closure, size_t index);
    biu_ptr biu_closure_parent(runtime_ctx *ctx, biu_ptr closure);

    // ---- §7.2 变量定义与按槽读取（docs/grammar/var.md §5/§6）----
    //
    // 帧内局部变量的运行期形态：**帧变量槽放 var_desc**（`frame` 的
    // [BIU_FRAME_VAR_BASE + frameVarBase, …) 段），求值栈暂存槽放裸值——两段以编译期
    // 常量 frameVarBase 分界（layout.md §2.5）。名字 / 类型约束都随 var_desc 存放，但
    // 变量**查找**只按槽号，名字从不参与运行期查表。
    //
    //   biu_var_def(frame, slot, name, type, value, isConst) —— 变量定义：
    //     * frame 须为帧（biu_tuple，size >= BIU_FRAME_VAR_BASE）、slot 在其容量内；
    //     * name 须为非 NULL 的 biu_bytes（写入 var_desc 后与值相互保活）；
    //     * type 是**类型约束对象**；`NULL` 保持本义 = builtin.None（「只允许 None」），
    //       本函数**不**把 NULL 当 Any。省略约束时由**生成代码**显式传
    //       biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)（编译期义务，var.md §5）。
    //       约束检查一律 biu_obj_is_type(ctx, value, type)：
    //         - value == NULL（None）→ 真（type_sys.h §14）：`let x: Int` 合法；
    //         - type == NULL（None 约束）→ 仅 value == NULL 为真：`let x: None = 1` 置错；
    //         - type == builtin.Any → 恒真。
    //       检查失败 → 置错 + false（不写槽）。
    //     * isConst → 值槽打 FIELD_TAG_CONST（const 语义：**仅本次初始化可写**，此后
    //       biu_set 一律拒绝；赋值语句落地时直接生效，见 var.md §7）。
    //     * 重复定义同一槽 = 允许（覆盖原有 var_desc），供将来循环体复位使用。
    //     * 成功返回 true；ctx/frame/slot/name 非法、类型约束不满足、OOM → false + 置错。
    //
    //   biu_frame_var_value(frame, slot) —— 按槽读变量值：
    //     帧变量槽 → var_desc → value[BIU_VAR_VALUE_FIELD]（biu_slot_ptr 归一化 tag）。
    //     槽位越界 / 槽内不是 var_desc（GC_TYPE_TUPLE 且 size == BIU_VAR_SIZE）→ NULL
    //     并置错。返回值 NULL（builtin.None）是合法内容，不置错。
    bool biu_var_def(runtime_ctx *ctx, biu_ptr frame, size_t slot,
                     biu_ptr name, biu_ptr type, biu_ptr value, bool isConst);
    biu_ptr biu_frame_var_value(runtime_ctx *ctx, biu_ptr frame, size_t slot);

    // ---- §8：栈帧生命周期与求值栈（契约见上 §8）----

    // 当前帧（= ctx->callerFrame；纯查询）。ctx 为 NULL → NULL。
    biu_ptr biu_frame_current(runtime_ctx *ctx);

    // 建本帧（容量 BIU_FRAME_VAR_BASE + extraSlots）+ 挂链到当前帧 + 切换 ctx->callerFrame；
    // 返回本帧。失败返回 NULL 并置 ctx->exception（只置不清）。
    biu_ptr biu_frame_enter(runtime_ctx *ctx, size_t extraSlots);

    // 出口断链（callerFrame->value[0] = NULL）+ 还原 ctx->callerFrame；与 enter 严格配对。
    void biu_frame_leave(runtime_ctx *ctx, biu_ptr callerFrame);

    // 求值栈：把 value 写入帧内第 slot 个临时槽（偏移 BIU_FRAME_VAR_BASE）。
    void biu_frame_push(runtime_ctx *ctx, biu_ptr frame, size_t slot, biu_ptr value);

    // 求值栈：非破坏读取第 slot 个临时槽（NULL 内容 = builtin.None，不置错）。
    biu_ptr biu_frame_read(runtime_ctx *ctx, biu_ptr frame, size_t slot);

    // 求值栈：读取并清槽（抛出值后槽可复用，清掉的引用交 GC），返回原值。
    biu_ptr biu_frame_pop(runtime_ctx *ctx, biu_ptr frame, size_t slot);

    // 本函数作用域的 closure（frame[BIU_FRAME_CLOSURE]；NULL = 本函数没有自己的 closure，
    // 变量解析直接走上层 = callee.__closure）。纯查询，不置错。
    biu_ptr biu_frame_closure(runtime_ctx *ctx, biu_ptr frame);

    // 「按需创建当前作用域的 closure」（§8）：编译期判定本函数有任何变量需要分配在
    // closure 中才调用。分配 slots+1 项（[0] = parent，其余 NULL）、pin，
    // 写入 frame[BIU_FRAME_CLOSURE] 并返回（经帧可达，不会中途被回收）。
    // parent 传 callee.__closure（上层作用域 closure）；frame 非法 / OOM → NULL 并置错。
    biu_ptr biu_frame_open_closure(runtime_ctx *ctx, biu_ptr frame, biu_ptr parent, size_t slots);

    // 运算符符号量按**枚举位置**直取（builtin.Operator 的顺序是固定约定：
    //   Index 0 · Neg 1 · LogicNot 2 · BitNot 3 · Mul 4 · Div 5 · Mod 6 · Add 7 ·
    //   Sub 8 · ShiftLeft 9 · ShiftRight 10 · BitAnd 11 · BitXor 12 · BitOr 13 ·
    //   LT 14 · LE 15 · GT 16 · GE 17 · EQ 18 · NEQ 19 · Compare 20 · Hash 21）。
    // 符号表由 ctx->operatorSymbols 缓存（builtin init 填充，见 call.h），故本函数是
    // O(1) 索引 + 边界校验，**不做任何名字查找**。enumPos >= 22 / 锚点缺失 → NULL 并置错。
    biu_ptr biu_op_symbol_at(runtime_ctx *ctx, biu_op_pos enumPos);

    // ---- §9：求值支撑原语（元组 / Self / 函数类型 / 调用分派 / 真值）----
    //
    // 消费方 = 表达式求值的 MLIR 降级（docs/grammar/exp.md §9）：函数调用与类型特化
    // 需要把求值后的实参装成元组，`Self` / 函数类型表达式需要构造类型对象，
    // `is` / `and` / `xor` / `or` 需要产出 builtin.Bool 符号量。
    //
    // 错误纪律同 §8：**只置不清** ctx->exception（参与线性生成代码，失败必须存活到函数返回）。
    // GC 纪律：本组函数会分配（元组 / 类型对象），返回的新对象在**下一次分配前**须由
    // 调用方挂到可达处（生成代码立即 `biu_frame_push` 进帧槽，docs/runtime/layout.md §2.5）；
    // 本组函数不 pin 入参、也不改变入参的 GC 状态。

    // 新元组（size 个槽，槽位全 NULL，pin=false；size == 0 合法）。失败
    // （ctx / ctx->state 为 NULL、OOM）→ NULL 并置错。
    biu_tuple *biu_tuple_new(runtime_ctx *ctx, size_t size);

    // 元组按序填槽（value[index] = value）。tuple 非 biu_tuple / index 越界 → 置错且不写。
    void biu_tuple_set(runtime_ctx *ctx, biu_ptr tuple, size_t index, biu_ptr value);

    // `Self`（当前类型，docs/type_sys.md §8.1）：新建不带名字的 type_var——
    // type → builtin.TypeVar、extendType = BIU_TYPE_VAR_EXTEND_TYPE、名字槽 NULL
    //（故 biu_is_self_type 恒真）。builtin 未注册 / OOM → NULL 并置错。
    biu_ptr biu_self_type_var(runtime_ctx *ctx);

    // 方法体内 `Self` 的值：callee 是带 self / self_type 上下文的函数对象时，返回
    // biu_self_type_of 得到的当前原始 class；普通函数、非函数 callee 或上下文缺失时
    // 返回 biu_self_type_var 占位符（非函数 callee 不置错）。ctx->state 缺失 / OOM 置错。
    // 代码生成仅在用户 def 函数体（IrGenState::resolveSelfExpr）调用；声明点、模块 init、
    // 类预填充和默认值 thunk 仍调用 biu_self_type_var。
    biu_ptr biu_self_type_value(runtime_ctx *ctx, biu_ptr callee);

    // 命名 type_var 占位符（def / class 的类型参数声明点）：名字须为非空 biu_bytes。
    // type → builtin.TypeVar、extendType = BIU_TYPE_VAR_EXTEND_TYPE、body[0] = name。
    // pin=true 供声明点跨越约束求值期间保活；用毕由 biu_gc_unpin 解除。
    biu_ptr biu_named_type_var(runtime_ctx *ctx, biu_ptr name, bool pin);

    // 解除 pin（gc.h 的 unpinGCItem 是宏，不能直接进生成 IR）。value 可为 NULL。
    // 返回 value 本身，便于生成代码忽略返回值。
    biu_ptr biu_gc_unpin(runtime_ctx *ctx, biu_ptr value);

    // 当前函数的自身特化实参（函数体内读取类型参数值）：callee 的函数对象 type 必须
    // 是类型特化的函数描述对象；index 为其 spec_desc 中的类型参数位置。未特化 / 越界 /
    // 实参仍是占位符 → 置错 + NULL。
    biu_ptr biu_func_type_arg(runtime_ctx *ctx, biu_ptr callee, int64_t index);

    // 当前类的特化实参（类方法 / 实例方法 / 类预填充读取类型参数值）：context 可为
    // 实例 / type_spec 类 / class；从实例的 type 或 class 自身的 type_spec 取特化环境。
    // 未特化（raw class）/ 越界 / 实参仍是占位符 → 置错 + NULL。
    biu_ptr biu_class_type_arg(runtime_ctx *ctx, biu_ptr context, int64_t index);

    // 当前函数对象的 Self / 类上下文来源：self_type 槽优先（类方法 / @op），否则 self
    // 槽（实例方法 / __init__）。普通函数两槽为空 → NULL。不改上下文、不分配。
    biu_ptr biu_callee_self_context(runtime_ctx *ctx, biu_ptr callee);

    // 小写 `self` 值表达式：读取**当前函数对象自身**的 body[BIU_FUNC_OBJ_SELF_FIELD]。
    // 不读取 self_type 槽、不按 self_source 回退（类方法/普通函数得到 NULL = None）。
    // 非函数对象、缺少 self 槽 → 置错 + NULL；函数对象 self 槽为 NULL → 返回 NULL 不置错。
    biu_ptr biu_callee_self(runtime_ctx *ctx, biu_ptr callee);

    // 函数类型表达式（层 0 FuncType，docs/grammar/exp.md §3）：新建**无实现**函数描述
    // 对象——type → builtin.Func、extendType = BIU_FUNC_EXTEND_TYPE、特化参数描述与
    // 函数指针均为 NULL、返回值类型 = ret_type、参数描述由 param_types 展开（stride 3：
    // 名字槽 NULL = 参数无名称、类型槽 = 对应元素、默认值槽 NULL）。
    // param_types 须为 biu_tuple 且每个元素为类型对象（NULL 或 extendType != 0）；
    // 违规 / builtin 未注册 / OOM → NULL 并置错。注：该对象**不可调用**（无函数指针，
    // biu_call 报「函数指针缺失」）——函数类型 ≠ 函数实现。
    biu_ptr biu_func_type_new(runtime_ctx *ctx, biu_ptr param_types, biu_ptr ret_type);

    // 语言层调用入口（FuncCall 的求值）：callee 为 class 或 class 的 type_spec →
    // biu_new（实例化）；否则 → biu_call（函数对象 / 类型特化的函数描述对象）。
    // args / kwargs 约定同 biu_call（kwargs = 成对 (biu_bytes 名, 值) 的元组，NULL = 无）。
    // 失败返回 NULL（ctx->exception 由下游置位，本函数只置不清）。
    biu_ptr biu_invoke(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // `is`（左操作数这个对象是否实现右操作数这个类型，docs/grammar/exp.md §3 层 10）：
    // 经 biu_obj_is_type 判定后返回 builtin.Bool.True / False 符号量（不经 C bool
    // 返回 ABI）。builtin 未注册 → NULL 并置错。
    biu_ptr biu_bool_is_type(runtime_ctx *ctx, biu_ptr obj, biu_ptr type);

    // `and` / `or` / `xor`（层 11）：**严格真值化**——两个操作数须恰是
    // builtin.Bool.True / False 锚点（对象身份），其它值 → 置错返回 NULL（不做隐式
    // 真值化：`1 and 2` 是错误而非真）。`xor` **无短路语义**，恒由本函数求值；
    // `and` / `or` 的求值由生成代码以 `scf.if` 短路（见下），本函数保留为
    // 「非短路求值」的等价入口（公共 API + 测试）。结果同为 True / False 符号量。
    biu_ptr biu_bool_and(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_bool_or(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_bool_xor(runtime_ctx *ctx, biu_ptr left, biu_ptr right);

    // 短路求值支撑（`and` / `or` 的生成代码：docs/grammar/exp.md §9.3）：
    //
    //   biu_bool_test —— 严格真值化，**返回 C `bool`（LLVM `i1`）**：恰为
    //     builtin.Bool.True → true、恰为 .False → false、其它（含 NULL / 非符号量）
    //     → 置错并返回 false。它是本组唯一的非 `biu_ptr` 返回值——生成代码把它
    //     直接当作 `scf.if` 的条件。
    //   biu_bool_normalize —— 若 value 恰是 True / False 锚点则**原样返回**（槽位 tag
    //     已归一化），否则置错返回 NULL。短路分支把「右操作数」交出去前用它确认结果
    //     仍是 builtin.Bool（严格类型：`T and 1` 是错误）。
    bool biu_bool_test(runtime_ctx *ctx, biu_ptr value);
    biu_ptr biu_bool_normalize(runtime_ctx *ctx, biu_ptr value);

    // ---- §10：ref 对象（docs/grammar/ref.md）----
    //
    // ref = **值代理**：`biu_ref { getter, setter }`（GC_TYPE_REF，见 runtime.h）。
    // 语言层由组件 `refExp`（docs/grammar/ref.md §1）构造，语义见该文档 §2/§6。
    //
    // 「默认解 ref」的纪律（ref.md §6）：语言层的**取值**路径在不存在「保持 ref」条件
    // 时一律先解 ref —— 具体落在 `biu_call` / `biu_call_op`（经 biu_call）的返回值、
    // `biu_get`，以及生成代码里 `Var` 的槽读取（槽原语本身保持裸值）。
    // 「保持 ref」只由 §10 末尾的两个 `*_keep_ref` 变体表达（refExp 的单参数形式用），
    // **没有** `biu_get_keep_ref`——理由见该处注释。

    // 新建 ref。getter / setter 为可调用对象（setter 可为 NULL，表示暂不可写）。
    // pin=false —— 由调用方立即存进帧槽保活（与 biu_tuple_new 同一纪律）。
    // ctx / state 为空 → NULL（无法置错）。
    biu_ptr biu_ref_new(runtime_ctx *ctx, biu_ptr getter, biu_ptr setter);

    // 成员引用构造（ref(a.b) 的运行期入口）：捕获目标对象与成员名，构造普通 biu_ref。
    // getter 调 biu_get(ctx, obj, name) 读取成员当前值；setter 调 biu_set(ctx, obj, name,
    // value) 写回，因而 const / 类型约束 / module / 内部类型只读 / 接口视图规则全部沿用。
    // obj 原样捕获（biu_iface 不解包）；name 须为非空 biu_bytes。
    // 目标对象与成员名保存在 getter/setter 共享闭包中，ref 存活期间两者可达。
    // 返回 pin=false 的 ref（调用方立即存帧槽 / 变量槽保活）。
    biu_ptr biu_member_ref_new(runtime_ctx *ctx, biu_ptr obj, biu_ptr name);

    // 解 ref：value 不是 GC_TYPE_REF → **原样返回**（幂等）；是 → 以空实参调用其
    // getter 并返回结果。
    //   **不变量**：getter 的结果不得为 biu_ref —— 是则置错 + NULL
    //   （「ref 的 getter 不允许返回 ref 对象」，ref.md §6）。
    //   getter 为 NULL / 调用失败 → 置错 + NULL。结果为 NULL（builtin.None）合法。
    // 本函数**只解一层**，且内部用 `biu_call_keep_ref` 调用 getter——所以「got ref」
    // 能被显式检测，而不是被静默穿透。
    biu_ptr biu_ref_resolve(runtime_ctx *ctx, biu_ptr value);

    // 保持 ref：value 必须是 GC_TYPE_REF，否则置错 + NULL；命中则**原样返回**。
    // 用于 refExp 的单参数形式（ref.md §2）。
    biu_ptr biu_ref_check(runtime_ctx *ctx, biu_ptr value);

    // —— 「保持 ref」变体：与对应常规入口同语义，但**不**解 ref ——
    // （refExp 单参数形式的内层表达式用；常规入口见 ops.h §9 / call.h）。
    //   biu_call_keep_ref  —— 另一处必需消费者是 biu_ref_resolve 自己：它必须用「不解
    //     ref」的调用去取 getter 的结果，否则解 ref 内层会再解一次、且「got ref」无法检出。
    //   biu_invoke_keep_ref —— ref(...) 单参数形式里 FuncCall 的调用分派入口（class 分支
    //     仍走 biu_new，实例化产物不是 ref）。
    // **没有 `biu_get_keep_ref`（刻意）**：`biu_get` 的解 ref 不可撤销，而成员读的设计语义
    // 就是「取值」；且成员槽里不可能存在 ref —— 写成员槽的唯一入口 `biu_set` 对
    // FIELD_TAG_REF 槽保守拒绝（§0），全仓没有任何代码写入该标签。成员引用 `ref(a.b)` 不
    // 试图「保持成员读」，而是由 `biu_member_ref_new` 构造带闭包捕获的 getter/setter
    // （getter 仍走 `biu_get`，setter 走 `biu_set`），因此仍不需要 `biu_get_keep_ref`。
    biu_ptr biu_call_keep_ref(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);
    biu_ptr biu_invoke_keep_ref(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // ---- §11：赋值落地原语（docs/grammar/assign.md）----
    //
    // 赋值语句的三条通路各有落地原语（assign.md §3）：
    //   目标 = Var     → 按**槽号**直写变量：biu_frame_var_set / biu_closure_var_set
    //   目标 = Member  → 既有 biu_set（§0–§3，按名字写成员）
    //   其它形态       → 目标求值结果若为 biu_ref，则经其 setter 赋值：biu_ref_assign
    //
    // 共同语义（前两条一致）：定位 var_desc（三槽：名 / 类型约束 / 值）→
    //   * 值槽带 FIELD_TAG_CONST → 置错（const 变量只读）；
    //   * 类型约束槽非 NULL → biu_obj_is_type(ctx, value, type) 判定，不满足 → 置错；
    //   * 通过 → 值槽写**裸指针**（tag = FIELD_TAG_COMMON），与 biu_set 的 module 分支
    //     同款；写入即经 closure / 帧可达链保活，本组不 pin / 不改入参 GC 状态。
    // 错误纪律同 §8/§9：**只置不清** ctx->exception（参与线性生成代码，失败必须存活到
    // 函数返回）。返回 bool：true = 已写入，false = 未写入（错误已置）。
    // 注：编译期已按「const 变量 / builtin 导出变量」拦截过的目标不会走到这里；
    // 运行期这两道检查是**兜底**（嵌入宿主可能绕过前端直接喂 $IR 树）。

    // 帧变量按槽写：frame 须为帧（biu_tuple，size >= BIU_FRAME_VAR_BASE）、slot 在其
    // 容量内、槽内为合法 var_desc，否则置错 + false。
    bool biu_frame_var_set(runtime_ctx *ctx, biu_ptr frame, size_t slot, biu_ptr value);

    // closure 变量按槽写：closure 须为 closure 元组（size >= BIU_CLOSURE_VAR_BASE）、
    // index 在 `[0, size - BIU_CLOSURE_VAR_BASE)` 内、槽内为合法 var_desc，否则置错 + false。
    bool biu_closure_var_set(runtime_ctx *ctx, biu_ptr closure, size_t index, biu_ptr value);

    // 经 ref 赋值（赋值语句「其它」目标通路，assign.md §3.3）：
    //   target 必须是 biu_ref（GC_TYPE_REF），否则置错 + false（「赋值目标不是 ref」）；
    //   setter 为 NULL → 置错 + false（「ref 的 setter 无效」）；
    //   否则把 value 作为**唯一位置实参**调用 setter，结果丢弃，返回 true。
    // 调 setter 用 `biu_call_keep_ref`（**不解 ref**）：setter 的返回值不参与语义，
    // 若其恰为 ref 不应因此触发一次 getter 调用（ref.md §6 的同一纪律）。
    // 实参元组 pin=true 创建、调用结束即 unpin（与 biu_call_op 的实参装配同款）。
    bool biu_ref_assign(runtime_ctx *ctx, biu_ptr target, biu_ptr value);

    // 成员定义写入（docs/grammar/class.md §4）：与 biu_set 同一套成员定位，但**显式打 tag**
    // 并允许写 class 对象的类成员槽。生成代码在类定义点 / 成员预填充函数里调用它。
    //   定位：普通实例（extendType == 0）→ 实例成员索引（槽位 = 序数）；
    //         class 对象（BIU_CLASS_EXTEND_TYPE）→ 类成员索引 body[7]（槽位 = 8 + 序数）；
    //         其它内部类型对象 → 置错（不开放）。
    //   槽已有 FIELD_TAG_CONST / FIELD_TAG_REF → 置错（不可重定义）；
    //   约束槽非 NULL → biu_obj_is_type 校验（与 biu_set 同规则）；
    //   写入 tag = isConst ? FIELD_TAG_CONST : FIELD_TAG_COMMON。
    // 返回 bool：true = 已写入，false = 未写入（错误已置）。**运行期 const 只读**由此成立：
    // const 成员定义期打 CONST tag，此后用户的 biu_set 一律被拒（ops.c 的只读分支）。
    bool biu_member_def(runtime_ctx *ctx, biu_ptr obj, biu_ptr name, biu_ptr value, bool isConst);

    // 方法函数对象的 self 槽绑定（docs/grammar/class.md §6）：
    //   把 fn 的 body[BIU_FUNC_OBJ_SELF_FIELD] 置为 self（tag = FIELD_TAG_COMMON）。
    //   **只用于实例方法** —— 生成代码在成员预填充函数里、把 `def` 成员写进实例槽时调用；
    //   类方法（@classmethod）与 `let f = someFunc` 这类函数**值**成员不调用（保持 NULL）。
    // 与 biu_new 的关系：`biu_new` 在调用 `__init__` 前也会写同一个槽（同值、幂等），
    //   本原语让**所有**实例方法在填充阶段就带正确 self，而不只是 `__init__`。
    // 校验：ctx / state 缺失、fn 非 biu_object、容量 <= BIU_FUNC_OBJ_SELF_FIELD → 置错。
    // self 允许为 NULL（显式解绑）。无返回值（错误经 ctx->exception 反映）。
    void biu_func_obj_bind_self(runtime_ctx *ctx, biu_ptr fn, biu_ptr self);

    // 方法函数对象的 **Self 上下文槽**绑定（docs/grammar/class.md §6 / §7）：
    //   把 fn 的 body[BIU_FUNC_OBJ_SELF_TYPE_FIELD] 置为 self_source（tag = FIELD_TAG_COMMON）。
    //   用于**类方法**：生成代码在写类成员槽时传入所属 class；`Self` 约束据此解析
    //   （call.c 步骤 3.1 / biu_func_param）。self 槽（body[0]）不受影响，类方法仍为 NULL。
    // 与 biu_func_obj_bind_self 互相独立：本原语不读写 body[0]。
    // 校验：ctx / state 缺失、fn 非 biu_object、容量 <= BIU_FUNC_OBJ_SELF_TYPE_FIELD → 置错。
    // self_source 允许为 NULL（显式解绑；此后 Self 从 self 槽推导）。无返回值。
    void biu_func_obj_bind_self_type(runtime_ctx *ctx, biu_ptr fn, biu_ptr self_source);

    // 从**原型函数对象**派生一个函数对象（docs/grammar/class.md §7）：
    //   type **共享** proto->type（描述对象不复制）、body[0] = self、body[1] = NULL
    //   （Self 由 self 槽推导）。用于两处：
    //     ① 成员预填充为每个实例派生 `__init__` 副本（pin = false，写进实例槽即保活）；
    //     ② `super(type, …)` 以当前实例为 self 临时派生被调对象（pin = true，调用后 unpin）。
    // 校验：ctx / state 缺失、proto 非普通函数对象（extendType != 0）、其 type 不是函数
    //   描述对象（BIU_FUNC_EXTEND_TYPE / BIU_TYPE_SPEC_EXTEND_TYPE）、分配失败 → 置错 + NULL。
    // self 允许为 NULL。pin 语义同 createGCObject。
    biu_ptr biu_func_obj_derive(runtime_ctx *ctx, biu_ptr proto, biu_ptr self, bool pin);

    // 编译器特殊函数 `super(type, *initArgs)` 的运行期躯干（docs/grammar/class.md §7.1）：
    //   生成代码把**正在执行的函数对象**（BIU_FN 的 callee 参数）原样传入，因此本原语
    //   不需要任何「当前方法」运行期状态：
    //     1) self = biu_func_obj_self_source(callee)，须为**实例**（普通对象、其 type 是 class）；
    //     2) type 须为 class 或 raw 为 class 的 type_spec；
    //     3) 在 type 的**类成员索引表**（body[7]）按名 "__init__" 定位**原型**函数对象；
    //     4) biu_func_obj_derive(proto, self, pin=true) 临时派生 → biu_call(args)
    //        → unpin → 返回被调 `__init__` 的结果。
    // 不改写原型 / 实例槽 / 任何共享函数对象（因此 `Self` 约束按**当前实例**解析）。
    // 失败（ctx 缺失、callee 非函数对象、self 非实例、目标非 class、未定义 __init__、
    //   原型非函数对象）→ 置错 + NULL。入口清 ctx->exception（ops 惯例）。
    biu_ptr biu_super(runtime_ctx *ctx, biu_ptr callee, biu_ptr cls, biu_ptr args);

    // 运算符实现装饰器 `op(operator: Operator)` 的**运行期躯干**
    //（docs/grammar/class.md §6.3）：`op` 是 builtin 导出的**真实函数对象**
    //（type → 函数描述对象、extendType = BIU_FUNC_EXTEND_TYPE），编译器在**装饰器位置**
    // 识别 `@op(Operator.<名>)` 后把它从运行期装饰链里摘掉（槽位由实参在编译期定位），
    // 因此本函数只在 `op(...)` 被当作普通函数**直接调用**时执行：
    //   args 恰 1 个位置实参，且必须是 builtin.Operator 的成员符号、占 __op_table 槽位
    //   （六个比较运算符经 Compare 协议统一实现、不占槽位 → 置错）；成功**原样返回**
    //   该符号量（恒等）。
    // 校验：ctx / state 缺失、args 非 biu_tuple、实参个数 != 1、实参不是可重载运算符
    //   → 置错并返回 NULL。入口清 ctx->exception（ops 惯例）。
    biu_ptr biu_op_marker(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);

    // ---- §12：迭代协议原语（docs/grammar/iter.md）----
    //
    // 迭代协议由两个 builtin 接口描述（builtin.Iterable / builtin.Iterator，
    // builtin_var_enum.h 的 BIU_BUILTIN_ITERABLE / BIU_BUILTIN_ITERATOR）：
    //   Iterable  —— 成员 iter()  → builtin.Iterator
    //   Iterator  —— 成员 done()  → builtin.Bool（true = 已结束）
    //                成员 next()  → Any（取下一个元素）
    // 三者都是**零参数方法调用**，故协议原语按「对象 + 方法名」在 C 侧闭合，生成代码
    // 只发射三次固定调用（没有任何方法名字符串常量、没有成员查找）。
    //
    // 方法调用的 self 槽：**只读不写**。函数对象的 `BIU_FUNC_OBJ_SELF_FIELD` 在
    // **初始化**时填充（实例构造路径 biu_new 给 __init__ 挂实例，type_sys.c §7），
    // 调用过程（`biu_call`）只读它来解析 Self 约束、从不修改。因此本组原语直接调用
    // 成员取到的**那个**函数对象：既不复制函数对象，也不改写 self 槽。
    //
    // 错误纪律同 §8/§9/§10/§11：**只置不清** ctx->exception。

    // 取迭代器（`for` 循环进入前调用一次，iter.md §2）：
    //   obj 实现 builtin.Iterator → 原样返回（已经是迭代器）；
    //   否则 obj 实现 builtin.Iterable → 调其 iter() 取实际迭代器（结果不再校验）；
    //   两者都不满足 / 方法缺失 / 成员不是函数对象 → 置错 + NULL。
    // 判定用 biu_obj_is_type（type_sys.h §16.1，duck-typing）。
    biu_ptr biu_iter_new(runtime_ctx *ctx, biu_ptr obj);

    // 迭代是否已结束：调 it.done()，结果**严格真值化**——恰为 builtin.Bool.True →
    // true、恰为 .False → false，其余（含非符号量 / 非 Bool 返回值）→ 置错 + false
    //（与 biu_bool_test 同纪律，见 §9）。返回 C bool（LLVM i1），直接作 `cf.cond_br`
    // 的条件。
    // **it == NULL → 直接返回 true（「已结束」）且不置错**：biu_iter_new 失败时生成代码
    // 仍会进入条件块，若这里给 false 就会对着 NULL 反复调 next() 形成死循环；返回 true
    // 让循环立刻退出，错误由 biu_iter_new 保留（ops.h §8 的「只置不清」纪律）。
    bool biu_iter_done(runtime_ctx *ctx, biu_ptr it);

    // 取下一个元素：调 it.next()，返回其结果（Any，可 NULL = builtin.None）。
    // 缺方法 / 成员不是函数对象 / 调用失败 → 置错 + NULL。
    biu_ptr biu_iter_next(runtime_ctx *ctx, biu_ptr it);

    // ---- §13：函数定义与闭包定义槽（docs/grammar/def.md）----
    //
    // `def` 语句（docs/grammar/def.md）在定义点做两件事：把函数体（一个 module 级
    // `func.func`，签名 = BIU_FN）包装成**函数对象**，再把它定义成一个 const 变量。
    // 本组四原语负责第一步的前置构造 + 被调侧读取；变量定义沿用 §7.2 / §11 的槽原语。
    //
    // 对象形态（除注明外与既有约定一致）：
    //   函数描述对象（docs/type_sys.md §2）＝ biu_object，6 槽
    //     body[BIU_FUNC_NAME_FIELD]        biu_bytes 完整名
    //     body[BIU_FUNC_CLOSURE_FIELD]     **定义处** closure（NULL = 无）
    //     body[BIU_FUNC_SPEC_DESC_FIELD]   类型特化参数描述表（NULL = 非泛型）
    //     body[BIU_FUNC_PTR_FIELD]         biu_native → BIU_FN
    //     body[BIU_FUNC_RET_FIELD]         返回值约束
    //     body[BIU_FUNC_ARG_DESC_FIELD]    参数描述表（stride = BIU_PARAM_STRIDE）
    //   函数对象 ＝ biu_object，BIU_FUNC_OBJ_SIZE 槽、type → 上述描述对象；
    //     body[BIU_FUNC_OBJ_SELF_FIELD]      self（实例方法 = 实例；其余 NULL）
    //     body[BIU_FUNC_OBJ_SELF_TYPE_FIELD] Self 上下文来源（类方法 = 所属 class；其余 NULL）
    //
    // 错误纪律同 §8/§9/§10/§11/§12：**只置不清** ctx->exception。

    // 裸函数指针 → biu_native（供描述对象的函数指针槽与参数默认值工厂槽使用）。
    // fn_ptr 为 NULL → 置错 + NULL。
    biu_ptr biu_native_new(runtime_ctx *ctx, biu_ptr fn_ptr);

    // 构造函数对象（`def` 的落地入口）：
    //   name      biu_bytes（完整名，诊断用）；
    //   spec_desc NULL 或 长度整除 BIU_PARAM_STRIDE 的 biu_tuple（类型特化参数表）；
    //   arg_desc  NULL 或 同上（参数表；NULL = 无参数）；
    //   fn_native biu_native（BIU_FN 包装，必填）；
    //   ret_type  NULL 或类型对象（返回值约束；NULL = builtin.None 严格）；
    //   closure   NULL 或 closure 元组（**定义处** closure，由 biu_callee_closure 在
    //             被调侧读出）。
    // 任一入参非法 → 置错 + NULL。返回 pin=false 的函数对象（写入变量槽 / 帧 / closure
    // 后即经可达链保活）。
    biu_ptr biu_func_new(runtime_ctx *ctx, biu_ptr name, biu_ptr spec_desc, biu_ptr arg_desc,
                         biu_ptr fn_native, biu_ptr ret_type, biu_ptr closure);

    // 被调侧取第 index 个位置实参（= 函数体入口绑定参数用）：args 须为 biu_tuple，
    // index 在 [0, size) 内；元素可为 NULL（= builtin.None，合法，不置错）。
    biu_ptr biu_arg_at(runtime_ctx *ctx, biu_ptr args, int64_t index);

    // 被调侧取第 index 个参数的**声明约束**（函数体入口定义参数变量时用）：
    // 从 callee 的函数描述对象取（类型特化的函数对象 → 取原始描述对象），读参数表的
    // BIU_PARAM_TYPE_OFF 槽并经 biu_slot_ptr 归一。
    // 返回值约束槽的取值**恰为 NULL 时返回 NULL 且不置错**（NULL = builtin.None 严格约束，
    // 是合法值；调用方以 ctx->exception 区分「None 约束」与「失败」）。
    // callee 非函数对象 / 无参数表 / 越界 → 置错 + NULL。
    biu_ptr biu_func_param(runtime_ctx *ctx, biu_ptr callee, int64_t index);

    // 往 closure 的**已分配槽**写一个变量定义（var_desc：名 / 类型约束 / 带 tag 的值）：
    // biu_frame_open_closure 开的槽初始为 NULL，而 biu_closure_var_at 要求槽内是 3 槽
    // var_desc，故闭包变量必须经本函数定义。
    //   closure 须为 closure 元组，index 在 [0, size - BIU_CLOSURE_VAR_BASE) 内；
    //   槽已填充（非 NULL）→ 置错（一个槽只定义一个变量）；
    //   value 不满足 type → 置错（与 biu_var_def 同款；NULL = None 对任意约束恒真）；
    //   isConst → 值槽打 FIELD_TAG_CONST（后续 biu_closure_var_set 拒绝覆盖）。
    // 返回 bool：true = 已写入，false = 未写入（错误已置）。
    bool biu_closure_var_def(runtime_ctx *ctx, biu_ptr closure, size_t index, biu_ptr name,
                             biu_ptr type, biu_ptr value, bool isConst);

    // ================================================================
    // 14. enum 类型对象构造（docs/grammar/enum.md §5）
    // ================================================================
    //
    // `enum E: A B` → 在当前词法上下文中**创建一个类型对象**并绑定为 const 变量。
    // 对象形态与 builtin.Bool / builtin.Operator **完全同构**（builtin.c 是唯一范式）：
    //   枚举对象 ＝ biu_object，2 槽、type → builtin.Enum、
    //     extendType = BIU_ENUM_EXTEND_TYPE
    //     body[BIU_ENUM_NAME_FIELD]    biu_bytes 名
    //     body[BIU_ENUM_SYMBOLS_FIELD] biu_tuple 符号表（每项一个符号对象）
    //   符号对象 ＝ biu_object，2 槽、type → builtin.Symbol、
    //     extendType = BIU_SYMBOL_EXTEND_TYPE
    //     body[BIU_SYMBOL_NAME_FIELD]  biu_bytes 全名（"<enum>.<item>"）
    //     body[BIU_SYMBOL_ENUM_FIELD]  所属枚举对象
    //
    // 与 builtin.Enum 的关系是**实例 ↔ 元类型**：`biu_type_is_type` 步骤 5b
    //（`extendType != 0 && type == base`）因此成立 —— 类型判定全部沿用既有规则，
    // 本函数不引入任何新规则，也不改 type_sys.*。
    //
    //   name          biu_bytes（枚举名，非空）；
    //   symbol_names  biu_tuple（元素为**非空** biu_bytes；允许 size == 0 = 空枚举）。
    // 任一入参非法 / builtin 锚点缺失（Enum / Symbol）/ OOM → 置错 + NULL。
    // 返回 pin=false 的枚举对象（写入变量槽 / 帧 / closure 后即经可达链保活）。
    //
    // 错误纪律同 §8/§9/§10/§11/§12/§13：**只置不清** ctx->exception。
    biu_ptr biu_enum_new(runtime_ctx *ctx, biu_ptr name, biu_ptr symbol_names);

    // ================================================================
    // 15. interface 类型对象构造（docs/grammar/interface.md §5）
    // ================================================================
    //
    // `interface I: …` → 在当前词法上下文中**创建一个类型对象**并绑定为 const 变量。
    // 对象形态与 builtin 的接口对象**完全同构**（builtin.c 的 mkInterface / mkIfaceDesc
    // 是唯一范式）：
    //   接口对象 ＝ biu_object，3 槽、type → builtin.Interface、
    //     extendType = BIU_INTERFACE_EXTEND_TYPE
    //     body[BIU_INTERFACE_NAME_FIELD]        biu_bytes 名
    //     body[BIU_INTERFACE_DESC_FIELD]        biu_tuple 描述表
    //     body[BIU_INTERFACE_METHOD_SIGS_FIELD] biu_tuple 方法参数签名表
    //   描述表 ＝ biu_tuple，长度 2n：
    //     value[2i]   biu_bytes 成员名
    //     value[2i+1] biu_field(ptr = 类型约束, tag = 可读写性)
    //   方法参数签名表 ＝ biu_tuple，长度 n（按成员索引对齐）：
    //     属性成员槽 NULL；方法成员槽 = 参数描述表（BIU_PARAM_STRIDE 布局：
    //     参数名 / 类型约束 / 默认值槽恒 NULL）。
    //
    // duck-typing 判定（type_sys.c 的 biu_obj_interface_check）经 biu_slot_ptr 掩掉 tag，
    // 方法成员按签名表比较，属性成员仍按成员值与约束比较。
    //
    //   name       biu_bytes（接口名，非空）；
    //   desc       biu_tuple（长度**偶数**）：偶数槽 = 非空 biu_bytes 成员名、
    //              奇数槽 = 成员类型约束（**可为 NULL** = builtin.None 严格约束）；
    //   sigs       biu_tuple，长度 = desc 的成员数；每项 NULL（属性）或参数描述表；
    //   constMask  第 i 位 = 成员 i 是否只读（1 → FIELD_TAG_CONST / 0 → FIELD_TAG_COMMON）。
    // 任一入参非法 / builtin 锚点缺失（Interface）/ OOM → 置错 + NULL。
    // 返回 pin=false 的接口对象（写入变量槽 / 帧 / closure 后即经可达链保活）。
    //
    // 错误纪律同 §8–§14：**只置不清** ctx->exception。
    biu_ptr biu_interface_new(runtime_ctx *ctx, biu_ptr name, biu_ptr desc, biu_ptr sigs,
                              int64_t constMask);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_OPS_H
