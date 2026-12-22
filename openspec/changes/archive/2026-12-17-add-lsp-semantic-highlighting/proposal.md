# Proposal

## Why

`biu ls` 已能为打开/修改的 `.biu` 文档发布编译诊断并提供整文档格式化，但尚未向编辑器提供 semantic tokens。没有语法高亮扩展的客户端只能看到普通文本，无法区分变量、参数、函数、类型、成员和内置符号，也无法从服务获得关键词、字符串、数字、注释和运算符的着色数据。

项目的 compiler 已有词法位置、作用域解析、声明分类和 UTF-16/行列映射基础，`lsp-framework` 2.0.0 也已内含 semantic tokens 协议类型。本次应复用这些能力，在不增加新依赖、不改变语言或运行期语义的前提下，把完整文档的 semantic highlighting 接入 `biu ls`。

## What Changes

- 扩展 `biu ls` 的 `initialize` 能力声明，增加 `semanticTokensProvider`：提供稳定的 token type/modifier legend，并声明 `full=true`；不提供 range 或 full/delta 请求。
- 为打开且已同步的 `.biu` 文档实现 `textDocument/semanticTokens/full`：基于当前未保存文本返回 full semantic tokens；客户端无需保存文件。令牌覆盖：
  - 语义标识符：变量、参数、函数/方法、类/枚举/接口、类/接口成员、enum 成员、import/namespace 以及 builtin 符号；
  - 词法类别：`keyword`、`comment`、`string`、`number`、`operator`；
  - 修饰符：`declaration`（声明位置）、`readonly`（const/import/builtin 等只读绑定）、`defaultLibrary`（内置库符号）。
- 令牌按 UTF-16 行/列和长度编码为 LSP 的 5 整数相对格式；必须按文档位置排序、互不重叠，且与现有诊断/格式化使用同一套未保存文档覆盖。
- 文档无法通过编译（解析、语义检查或代码生成失败）时，semantic tokens 请求返回空 token 列表而不是 LSP 错误；服务继续运行。未打开或非 `.biu` 文档同样不产生 token。
- 在 compiler 侧增加可选 highlighting token 收集：复用 `LexicalScope` 的解析结果和代码生成时的声明/引用访问，给符号绑定补充语义类别与只读/内置元数据；`build` / `run` / 既有测试不启用该收集，不改变 MLIR 输出、语言语义或运行期 ABI。
- 词法 token 使用现有 Tokenizer/TokenStream 词法信息（关键词、注释、字符串、数字、符号），与语义标识符在 compiler 侧汇总为同一结果后由 LSP 编码；不引入新的 JSON 或 LSP 依赖（继续使用已引入的 `lsp-framework` 2.0.0）。
- 补充语义分类、token 编码、能力声明、未保存内容更新、失败返回空、生命周期后继续服务等测试；更新 CLI/LSP 文档和 roadmap。

## Capabilities

### New Capabilities

（无。）

### Modified Capabilities

- `ls-command`: 扩展 language server 能力与行为：声明并提供 full semantic tokens，支持语义标识符与词法类别的完整文档着色，并保持既有的诊断、格式化、未保存文档和错误隔离契约。

## Impact

- **修改**：`src/biuc/lsp_server.cpp`（semanticTokensProvider 能力、请求处理、文档版本缓存与 token 编码）、`src/biuc/lsp_support.*`（绝对位置/UTF-16 转换与 token 长度辅助）、compiler 的 `LexicalScope` / `IrGenState` / `generateIR` / `CompileManager` / `CompileResult`（可选语义 token 收集与绑定元数据）、测试与文档。
- **新增**：compiler semantic-token 数据结构/收集器与词法 token 扫描模块、相关单元/协议测试。
- **依赖**：无新增依赖；使用已接入的 `lsp-framework` 2.0.0 的 semantic-token 消息与类型。
- **不变**：Mobius 语言文法/语义、运行期 ABI、`build` 输出、`run` 行为、既有 CLI 子命令与格式化结果；本次不提供 semanticTokens range、full delta、补全/悬停/跳转/代码操作，语义高亮仅对可成功编译的文档返回 token。
