# Design

## Context

当前 `biu ls`（见 `src/biuc/lsp_server.cpp`）只声明 UTF-16 位置编码、full text sync 和 `documentFormattingProvider`；它维护打开文档的内存文本，并在 `didOpen` / `didChange` 时用 `CompileManager` 做一次编译诊断。`CompileManager` 的 `SourceOverlay` 已让 import 依赖也使用未保存内容，诊断编译运行在临时目录且不写工作区。

compiler 侧的变量解析目前集中在 MLIR 生成路径：`LexicalScope` 保存名字到帧/closure/builtin 槽的映射，`VarBinding` 只有位置、槽号、深度和 `isConst`；声明种类由 `$IR` 节点（`var_def`、`def`、`class`、`enum`、`interface`、`import` 等）和代码生成上下文决定。compiler 错误和 token 都带有行列位置。Tokenizer 已把关键字、字符串、整数/浮点、符号和注释（作为 EOL token）保留在 TokenStream 中。

`lsp-framework` 2.0.0 已提供 `SemanticTokens`、`SemanticTokensLegend`、`SemanticTokensOptions` 及 `textDocument/semanticTokens/full` 的处理入口；不需要引入新的 JSON 或 LSP 库。设计目标是把 compiler 已有的解析结果变成稳定的 token 列表，再在 LSP 层做协议编码和按文档版本缓存。

## Goals / Non-Goals

**Goals:**

- 以一次现有诊断编译为基础生成 semantic tokens，避免为 full 请求再编译第二个完整 compiler 实例。
- 所有语义标识符的分类来自 compiler 的声明/作用域信息，不在 LSP 层重新解析语法。
- 词法类别来自 compiler 的 TokenStream，语义标识符与词法 token 不重复、不重叠。
- 输出的 legend、位置映射、排序和 token type/modifier 编码可被直接测试。
- 可选收集开关默认关闭，`build` / `run` / 既有 compiler 行为不变。

**Non-Goals:**

- 不实现 `textDocument/semanticTokens/range`、`full/delta` 或增量缓存。
- 不为 `typeParameter`、`macro`、`decorator`、`label` 新增独立 token 类型；首版 legend 精确包含需求中列出的类型。
- 不引入跨 module 的 public 声明类别传播；from-import 绑定按 `variable` 着色，模块导入路径和模块绑定按 `namespace` 着色。
- 不做类型推导来精确判定成员调用的接收者类型；成员引用按调用上下文区分 `method`（作为调用目标）与 `property`。
- 不改变 MLIR 生成结果、运行期 ABI、语言文法、诊断文本或格式化输出。

## Decisions

### 1. 复用 compiler 的声明/引用解析，而不是在 LSP 中做轻量解析

新增一个 compiler 侧 highlight-token 模型（token type、modifier 位、源码 span）。在 `LexicalScope` 的绑定/解析记录中携带语义类别、是否只读和是否 builtin；在代码生成访问声明和引用时，通过可选 collector 记录 token。与直接在 LSP 里按正则或 AST 重扫相比，这条路径复用现有 scope/shadowing/import/builtin 解析，避免第二套语义规则随语言演化漂移。

实现上，`generateIR` 接受可选 collector；`IrGenState` 持有该指针并向嵌套函数传播。声明站点记录 `declaration` token，值读取站点记录引用 token；成员声明、enum 项、类/接口成员在对应对象生成路径记录；成员读取在 member 访问路径记录。token 只记录语义标识符，`typeParameter`、宏名、装饰器名等不在首版图例中的标识符不生成 token，无法解析的标识符也不猜测类别。

备选方案是为 semantic highlighting 写一个独立 AST 遍历器。它需要复制块作用域、closure 捕获、import 和 builtin 解析规则，既容易与代码生成分歧，又无法利用代码生成现有的错误/作用域判定，因此不采用。

### 2. 词法 token 与语义标识符由 compiler 统一产出

在成功编译的 module 内，从现有 TokenStream 读取词法 token：关键字按 keyword subtype 判定；字符串、整数/浮点、符号分别映射为 `string`、`number`、`operator`；注释来自 EOL 中 `#` 开头的 token。标识符（非关键字的 Word token）不进入词法扫描结果，不能与 semantic identifier 重复。

compiler 将词法 token 与代码生成收集的语义标识符合并、按 `(row, col)` 排序并去重，作为可选的高亮结果放进 `CompileResult`。LSP 只负责把源码坐标转换到 UTF-16 的相对 LSP 编码，不再维护一份关键字集合或重新实现 Tokenizer。若某个标识符不在首版语义类别中，它不会以“猜测变量”或词法 token 的形式出现。

### 3. 语义类别由声明上下文和现有 scope 元数据决定

- `let` / `const` 及其他值绑定为 `variable`；`def` 的值参数为 `parameter`；顶层 `def` 为 `function`；类/接口内的 `def` 成员为 `method`；类/枚举/接口名为 `class` / `enum` / `interface`。
- 类/接口的 `let` / `const` 成员为 `property`；enum 项为 `enumMember`。
- import 路径段和模块导入绑定为 `namespace`；from-import 绑定为 `variable`。
- 成员引用`Base.name`：若 `Base.name` 是函数调用目标，则 token 为 `method`，否则为 `property`。这是在不做 receiver 类型推导前提下对首版规格的确定性实现。
- builtin 绑定通过 `VarPlace::Builtin` 识别，使用一张与 `builtin_var_enum.h` 对齐的小型静态映射表给出 token type（如 class、enum、interface、function、enumMember、variable）；所有 builtin 出现都带 `defaultLibrary` 和 `readonly`。
- `declaration` 只加在声明名上；const、import 绑定和 builtin 的每次出现带 `readonly`。多个条件可同时置位。

类型参数不属于首版 legend；当前 compiler 对类型参数在使用位置的数值解析尚不完整，硬做引用分类会与真实编译诊断不一致。后续增加 type parameter 支持时再扩展 legend 与 scope 元数据。

### 4. LSP 侧用可选开关和文档版本缓存复用诊断编译

给 `CompileManager` 增加默认关闭的 highlight-token 收集开关，并在开启时把结果写入 `CompileResult`。`biu ls` 在 `didOpen` / `didChange` 触发的诊断编译中开启它；成功时把 token 列表和“编译成功”标志存入对应 `Document`，失败时清空 token 并标记未编译成功。由于诊断编译已经完整执行，`semanticTokens/full` 请求直接使用缓存，不重新启动编译，也不改变临时目录/清理流程。

文档缓存包含 compiler 的源码 span；`didChange` 按新版本重新编译并替换缓存，`didClose` 删除缓存。请求到达时若文档未打开、不是 `.biu` 或编译未成功，直接返回 `{"data":[]}`；请求不因编译失败返回 LSP 错误。这样可以覆盖“客户端正在编辑不可编译文档”的常见情况，同时不制造不完整的猜测着色。

备选方案是在每次请求时重新编译。它会放大 full 请求的成本，而且无法保证与刚发布的诊断使用同一个源码版本；缓存方案与现有 full-sync 生命周期一致，因此采用缓存。

### 5. 协议编码与能力声明

`initialize` 结果增加 `semanticTokensProvider`：

- tokenTypes 固定按 `namespace, class, enum, interface, parameter, variable, property, enumMember, function, method, keyword, comment, string, number, operator` 排列；
- tokenModifiers 固定为 `declaration, readonly, defaultLibrary`；
- 只设置 `full=true`，不设置 `range` 或 full delta。

服务注册 `textDocument/semanticTokens/full` 处理器但不注册 range/delta。处理器把缓存中的源码 span 转为 LSP 的 5 整数相对编码：先按行过滤/定位，再由 `lsp_support` 的 UTF-16 映射得到 0-based `line` / `character`，长度按 UTF-16 code unit 计算；`deltaLine`、`deltaStart` 相对前一个 token 计算。编码前校验顺序与不重叠，空缓存直接返回空数组。

`lsp_support` 增加 token 跨度/UTF-16 长度辅助（或复用并扩展现有行内列映射），位置转换集中在同一模块，避免 LSP 层复制错误的 code point → UTF-16 逻辑。

### 6. 不新增依赖，保持可选收集的边界

JSON/LSP 实现继续使用已固定的 `lsp-framework` 2.0.0；compiler 不依赖任何新的第三方库。高亮收集默认关闭，因此 `build` / `run` 不会为每个模块分配或保留 token 列表；只有 `biu ls` 的诊断编译开启它。收集器只读取已解析的 AST/token，不写回 compiler 状态，不改变 MLIR 指令或符号表布局。

## Risks / Trade-offs

- **[代码生成路径回归]** 扩展 `LexicalScope` 和插入 collector 可能影响现有 MLIR 输出或闭包解析。
  - 缓解：collector 与 token 元数据默认可缺失；为现有 `build`/`run`/MLIR 测试保持开关关闭并增加输出不变的回归测试；collector 只做旁路记录。
- **[编译失败时没有高亮]** 语义信息依赖代码生成，任何 parse/semantic/codegen 失败都会让 token 列表为空。
  - 缓解：这是规格定义的失败行为；诊断仍显示错误。后续若要为不可编译文档提供词法级高亮，需作为单独行为扩展。
- **[成员调用的 method/property 规则有限]** 不推导 receiver 类型，字段调用可能被标成 `method`，方法值引用可能被标成 `property`。
  - 缓解：规则在规格中明确；后续有类型信息后再升级，不改变首版协议字段。
- **[import/builtin 类别不完全精确]** from-import 绑定统一为 `variable`，builtin 只靠固定表分类。
  - 缓解：图例和测试锁定当前行为；内置表与 `builtin_var_enum.h` 同步维护，迁移到更完整符号表时不改变 LSP 接口。
- **[UTF-16 长度/行内偏移错误]** 非 ASCII 标识符、字符串或注释可能让 token 长度错位。
  - 缓解：统一使用 `lsp_support` 映射；增加 BMP 外字符、CJK 和 emoji 的编码/协议测试。
- **[缓存过期或与诊断不同步]** 若 didChange 的编译失败仍保留旧 token，会返回过期颜色。
  - 缓解：每个 document version 重新计算；失败清空；请求只读缓存；didClose 删除；测试覆盖失败后再次成功。
- **[token 重叠/重复]** 词法扫描和语义收集若同时包含标识符，会破坏 LSP 的排序约束或造成重复着色。
  - 缓解：词法扫描明确跳过非关键字标识符；compiler 合并时排序去重；编码器再校验并测试。
- **[大文档的 full 响应开销]** 每次请求都要编码全量 token。
  - 缓解：compiler 收集复用诊断编译，请求阶段只做线性编码；首版不支持增量，后续可评估 delta。
- **[类型参数/宏/装饰器无专用类别]** 首版不覆盖这些声明形式。
  - 缓解：在规格与设计中明确；不返回猜测 token，图例保持稳定，后续扩展。

## Migration Plan

不涉及持久化数据或用户迁移。`CompileManager` 的收集开关默认关闭；`biu ls` 显式开启。升级后客户端重新 `initialize` 即可看到新的 `semanticTokensProvider` 能力。若需要回滚，移除请求处理器与能力声明、让 LSP 不再开启收集即可；MLIR、运行期产物和 source overlay 的既有行为不依赖新收集结果。

## Open Questions

无。首版排除项（range/delta、类型参数/宏/装饰器类别、跨 module 的 import 声明类别传播）已由规格和上述决定限定，不影响后续实现任务拆分。
