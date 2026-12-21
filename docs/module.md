# Mobius module/package 系统参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biuc/package.hpp` / `package.cpp`（`biuc::package` 命名空间）。
> 词法部分（tokenizer：token 类型、子类型、终结符正则 `IdentifierRE` 等）见 [tokenizer.md](grammar/tokenizer.md)。
> 解析框架与表达式规则见 [parser.md](grammar/parser.md)；宏语法与 macro_exp 格式约定见 [macro.md](grammar/macro.md)。

---

## 1. module 名的定义

- module 名形如 `foo.bar.xxx`，以 `.` 分隔，**每段**须满足：
  - 是合法的 identifier——即 `IdentifierRE`（`_*\p{L}[\p{L}\d_]*`，见 [tokenizer.md](grammar/tokenizer.md) §4）**全匹配**整段。
  - **关键字不构成限制**：`ModuleResolver` 无关键字列表（§6），关键字名段（如 `macro`、`pass`、`import`——见 [tokenizer.md](grammar/tokenizer.md) §3.1）与普通标识符同样可作为包名/模块名段。
- module 名的**第一段**如果是 `ROOT` 或 `LIBS` 具有特殊含义：
  - `ROOT`：表示项目根 module；
  - `LIBS`：表示依赖库根 module。
- `ROOT` / `LIBS` 本身**不是关键字**，只是首段的特殊取值；仅**首段**特殊，其余位置（如 `foo.ROOT.bar`）按普通 identifier 处理。

module 名文法（EBNF 定义，不使用 macro_exp 格式表述；每段须满足上文 §1 的 identifier 约束）：

```
module_name := identifier ( "." identifier )*
```

代码中的 module 引用（引用形式）除普通 module 名外，还允许 `ROOT` / `LIBS` 首段前缀：

**EBNF 格式的定义**：

```
module_ref := module_name
            / "ROOT" [ "." module_name ]
            / "LIBS" "." module_name
```

- `ROOT` 单独出现（不带 `.module_name`）引用当前 package 的根 module；
- `LIBS` 必须带 `.module_name`（依赖库根本身不是 module，见 §3）。

示例：

| 引用 | 含义 |
|---|---|
| `foo.bar` | 普通 module 名（解析语义见 §5：优先当前 package 内，失败转依赖库） |
| `ROOT` | 当前 package 根 module |
| `ROOT.foo.bar` | 当前 package 内的 module `foo.bar` |
| `LIBS.vec.mod` | 依赖库中名为 `vec` 的 package 内的 module `mod` |

---

## 2. module 实现的定义

module 对应**文件（`*.biu`）**或**目录**：

- **文件**：`foo/bar.biu` 的 module 名是 `foo.bar`——文件路径去掉 `.biu` 后缀后，各目录层与文件名即 module 名各段。
- **目录**：目录本身作为一个 module；若目录下存在**与目录名同名的 biu 文件**，该文件是目录 module 的实际实现，因此 `foo/foo.biu` 的 module 名是 `foo`。
- **包根 module**：含有 `package.yaml` 的目录是 package 根 module；其 module 名是 package 名，可选实现文件是 **`<package 名>.biu`**（不是目录名同名文件）。存在该文件时包根有实现，可作为入口、提供公开名并在导入链中初始化；不存在时包根仍是目录 module，但只作为容器、公开名为空。
- **目录无同名 biu 文件仍合法**：若目录下无同名 biu 文件，该目录 module 依然成立（作为其子 module 的容器）。
- **文件名不是合法的 identifier，不构成合法 module**：`foo/my-file.biu`、`foo/123.biu` 等（文件名段不满足 `IdentifierRE`）不作为 module 存在。

**同名文件/目录冲突（file-wins）**：不允许在同一个 module 下同时存在**文件格式**与**目录格式**的同名子 module；若二者并存，只认为**文件格式的是合法的子 module**，目录格式整体非法——其下所有子 module 一律不可解析（严格解释：目录格式的子树整体不可达）。例如 `foo.biu` 与 `foo/` 并存时，`foo` 是文件 module（**文件 module 没有子 module**），`foo.bar` 解析失败；只有 `foo/` 单独存在时 `foo` 才是目录 module（可含子 module）。

**module 形态判定**（解析时使用，见 §5）：对 module 名各段 `p1 ... pn`（`n ≥ 1`），在基准目录 `base` 下自前缀 `p1..pi`（`i = 0 .. n-1`）逐级判定：

```
对前缀 p1..pi：
  <base>/p1/.../pi.biu 是文件 → 若 i == n-1：文件形态（isDir = false，sourceFile = 该文件）
                            否则：文件 module 无子 module → 解析失败（严格级联）
  <base>/p1/.../pi 是目录     → 目录形态，继续检查下一级
  二者皆非                   → 解析失败
全路径均为目录               → 目录形态（isDir = true；sourceFile = <base>/p1/.../pn/pn.biu 若存在，否则 nullopt）
```

解析结果以 `ModulePath.sourceFile` / `ModulePath.isDir` 描述实现形态（§6）：文件形态 `isDir = false`、`sourceFile` 为对应的 `*.biu`；目录形态 `isDir = true`、`sourceFile` 为目录内同名 biu（无则 `nullopt`）；包根 module 为目录形态，`sourceFile` 为该 package 的可选 `<package name>.biu`（无则 `nullopt`）。

示例目录树（package 根 `P`）：

```
P/
├── package.yaml
├── foo.biu              # module foo（文件形态，合法）
├── foo/                 # 与 foo.biu 同名并存 → 目录格式非法，整棵子树不可解析
│   └── foo.biu          #   （foo.foo、foo.bar 等均解析失败）
├── bar/                 # module bar（目录形态，无同名 biu，仍合法）
│   └── baz.biu          # module bar.baz
└── qux/
    └── qux.biu          # module qux（目录形态；qux/qux.biu 为其实际实现）
```

若 `P/package.yaml` 的 `name` 是 `ui`，则包根的实现文件是 `P/ui.biu`，而不是 `P/P.biu`；只有 `P/ui.biu` 存在时包根才成为有实现的 module。

---

## 3. package 定义

- **package 是 Mobius 代码分发的基本单位**：一个 package 包含若干 module 及子 module，要求 package 根目录下存在 `package.yaml` 描述 package 基本信息（见 §4）。
- **任何项目都应该是一个 package**：项目根目录即 package 根目录。
- **package 不支持嵌套**：依赖库根（`LIBS`）下的直接子目录才被视为 package；嵌套 package 属定义错误，当前实现不递归检测（见 §6 限制）。
- **package 根目录本身作为一个 module 存在**：其 module 名即 package 名（`package.yaml` 的 `name` 字段，见 §4）；可选实现文件为包根目录下的 `<package name>.biu`。
- **ROOT 索引**：对于 package 中任意子 module，其代码中索引 `ROOT` module 时，会索引到这个 package 的根 module（§5：ROOT 空 parts 分支）。
- **LIBS 布局**：依赖库根目录下存储若干目录，每个目录应当是一个 package；索引某个 package 时**使用 package 的实际名字（`package.yaml` 的 `name`）而不是目录名**作为 module 名（见 §4、§5）。

---

## 4. `package.yaml` 定义

package 根目录下要求存在 `package.yaml`。`package.yaml` 是**标准 YAML 文件**，由 **libyaml-cpp** 解析（`find_package(yaml-cpp 0.7 REQUIRED)` 链接 `yaml-cpp`，见 [PROJECT_OVERVIEW](PROJECT_OVERVIEW.md) §2）。当前实现**仅读取 `name` 字段**，其他字段忽略：

| 字段 | 类型 | 说明 |
|---|---|---|
| `name` | identifier | package 名；当在其他 package 中索引这个 package（`LIBS.<name>...`）时，使用该名字而不是 package 存储的目录名作为 module 名；本身须为合法 identifier（§1），否则该 package 不可被索引 |

解析行为（当前实现，libyaml-cpp）：

- 用 `YAML::LoadFile` 加载整个文件；文件缺失 / YAML 语法错误（缩进错误、未闭合的序列或映射等）→ 该目录不构成可索引的 package；
- 根节点须为映射（map）；`name` 须为标量（scalar）且取值非空——`name` 缺失、无值、为序列/嵌套映射等非标量 → 该 package 不可被索引（`LIBS` 扫描时跳过；`ROOT` 根 module 解析失败）；
- 引号、注释、前导空白按 YAML 标准语义处理（引号自动去除、`#` 注释、合法缩进即可）；其余字段与结构一律忽略，不影响 `name` 读取。

示例：

```yaml
# package.yaml
name: vec
```

---

## 5. 解析语义（`resolveModule`）

`ModuleResolver::resolveModule(current, prefix, query)`（API 见 §6）把代码中的 module 引用解析为实际的 `ModulePath`。

### 5.1 参数与前置校验

- `current`：当前正在编译的 module（其 `package` 为解析基准）。
- `prefix`：引用首段的解析方式——`ROOT` / `LIBS` / `UNKNOWN`（§1 的引用形式中，首段为 `ROOT` 则 `ROOT`，首段为 `LIBS` 则 `LIBS`，其余普通名则 `UNKNOWN`）。
- `query`：引用中除去 `ROOT` / `LIBS` 前缀后的各段（`query.parts`）。
- **前置校验**：`query.parts` 每一段须满足 §1（`IdentifierRE` 全匹配；关键字不构成限制），任一不满足 → `nullopt`。

### 5.2 各分支算法

**`ROOT`**（相对当前 package 根解析）：

1. `query.parts` 为空 → 引用当前 package 根 module：若 `current.package.path/package.yaml` 存在 → `ModulePath{current.package, {}, sourceFile = <package name>.biu（若存在）, isDir = true}`；否则 → `nullopt`。
2. 否则按 §2 形态判定，在 `base = current.package.path` 下检查 `parts` → 成功则返回 `ModulePath{current.package, parts, form.sourceFile, form.isDir}`（文件形态 `{isDir = false, sourceFile = <*.biu>}`；目录形态 `{isDir = true, sourceFile = <目录内同名 biu 或 nullopt>}`）；判定失败（含 file-wins 严格级联，§2）→ `nullopt`。

**`LIBS`**（相对依赖库根解析）：

1. `query.parts` 为空 → `nullopt`（依赖库根本身不是 module）。
2. `pkgName = parts[0]`：在 `libraryPath`（构造时指定）下，对其直接子目录按**文件名排序**逐个扫描：目录下存在 `package.yaml` 且其 `name` 字段等于 `pkgName` → 命中该 package（取排序首个；重名 package 属定义错误）。
3. 未命中 → `nullopt`；命中 → `pkg = Package{该目录, pkgName}`，`rest = parts[1:]`：
   - `rest` 为空 → 该 package 根 module：`ModulePath{pkg, {}, sourceFile = <package name>.biu（若存在）, isDir = true}`（`package.yaml` 已确认存在）；
   - 否则按 §2 形态判定，在 `base = pkg.path` 下检查 `rest` → 成功则返回 `ModulePath{pkg, rest, form.sourceFile, form.isDir}`；判定失败 → `nullopt`。

**`UNKNOWN`**（普通 module 名引用，按优先级尝试）：

1. `query.parts` 为空 → `nullopt`。
2. **先按 `ROOT` 尝试**：按 §5.2 ROOT 分支第 2 步形态判定（相对 `current.package`）。成功 → 返回结果。
3. **失败则按 `LIBS` 尝试**：按 §5.2 LIBS 分支解析（`parts[0]` 视为 package 名）。成功 → 返回结果。
4. **全部失败 → `nullopt`**。

### 5.3 失败情形汇总（均返回 `nullopt`）

- `query.parts` 含非法段（非 identifier）；
- `UNKNOWN` / `LIBS` 的 `query.parts` 为空；
- `ROOT` 空 parts 但当前 package 无 `package.yaml`；
- 目标 module 不存在（§2 形态判定失败：前缀处文件、目录皆无）；
- **file-wins 严格级联**：同名文件/目录并存时，在文件 module 之下再寻子 module（如 `foo.biu` 与 `foo/` 并存时解析 `foo.bar`）；
- `LIBS` 下无 name 匹配的 package（含：目录无 `package.yaml`、`name` 缺失/无值/非标量、YAML 解析失败、`name` 非合法 identifier）。

### 5.4 规范 module 名

解析结果的规范 module 名 = `package.name + "." + parts.join(".")`（`parts` 为空即 package 根 module，规范名 = `package.name`）。`ModulePath.parts` **不含** package 名段——package 名由 `ModulePath.package.name` 承载。

**规范名即运行期模块全名**——以下三处**恒为同一字符串**（由 `compile_manager.cpp` 的 `moduleFullName` 与 `import.hpp` 的 `$IR/import_pkg` + 规范段共同保证）：

| 用途 | 位置 |
|---|---|
| 模块对象全名 | `body[0]`（`BIU_MODULE_NAME_FIELD`，`biu_import` 逐段拼接得到） |
| 入口符号后缀 | `biu_module$init$` / `biu_module$macro$` + mangle(规范名)（[runtime/layout.md](runtime/layout.md) §6.2） |
| `moduleCache` 路径 | 按 `.` 分段的 trie，**首层 = package 名**（[runtime/call.md](runtime/call.md) §3.1） |

因此跨 package 的同名 module（`pkgA.mod` 与 `pkgB.mod`）在符号名、模块对象名与缓存条目三处均**互不冲突**。

---

## 6. API

`src/biuc/package.hpp` / `package.cpp` 实现 package 相关 API；命名空间 `biuc::package`。

```cpp
enum class Prefix {
    UNKNOWN,   // 普通 module 名引用：优先按 ROOT 解析，失败转 LIBS（§5.2）
    ROOT,      // 相对当前 package 根解析
    LIBS,      // 相对依赖库根解析
};
```

```cpp
struct Package {
    std::filesystem::path path;   // package 根目录（实际存储路径）
    std::string name;             // package 名（package.yaml 的 name 字段）
};
```

```cpp
struct ModulePath {
    Package package;                       // 目标 module 所属 package
    std::vector<std::u8string> parts;      // module 名各段（不含 package 名段；空 = 包根 module）
    std::optional<std::filesystem::path> sourceFile;  // 实际实现文件（*.biu）；包根可选 <package name>.biu；目录形态无同名 biu → nullopt
    bool isDir;                            // true = 目录形态 module（包根 / 纯目录 / 目录 + 同名 biu）；false = 文件形态
};
```

```cpp
class ModuleResolver {
public:
    // libraryPath = 依赖库根（LIBS 分支在其直接子目录中按 package.yaml 的 name 查找）
    ModuleResolver(const std::filesystem::path &libraryPath);
    std::optional<ModulePath> resolveModule(const ModulePath &current, Prefix prefix, const ModulePath &query);
    // 读取 dir/package.yaml 的 name 字段（libyaml-cpp）；根须为映射、name 须为非空标量，
    // 缺失 / 解析失败 / 类型不符 → nullopt（§4）
    static std::optional<std::string> readPackageName(const std::filesystem::path &dir);
    // 段校验：IdentifierRE 全匹配；package 名与 module 段共用（§1/§5/§6）
    static bool isValidSegment(const std::u8string &segment);
};
```

- `ModuleResolver` 构造时记录 `libraryPath`；解析时在 `libraryPath` 直接子目录（每个应为一个 package）中查找。**无关键字列表**——段校验仅 `IdentifierRE` 全匹配（§1/§5）。
- `resolveModule` 的完整语义见 §5；失败（结构非法 / module 或 package 不存在）返回 `std::nullopt`。查询侧（`current` / `query`）的 `sourceFile` / `isDir` 字段被忽略，返回结果中的值由解析器按 §2/§5 填充。
- 段校验（§1）：每段须 `IdentifierRE` 全匹配；**无关键字限制**（关键字词表仅用于 tokenizer 子类型判定，不参与 module 名解析，见 [tokenizer.md](grammar/tokenizer.md) §3.1）。

### 当前限制

- `package.yaml` 由 libyaml-cpp 解析，但**仅读取 `name` 字段**，其余字段忽略（§4）；
- 不检测嵌套 package（§3 的"不支持嵌套"为约定，解析时只扫描依赖库根的**直接**子目录）；
- `LIBS` 下重名 package 属定义错误，取按文件名排序后的首个；
- 同名文件/目录并存时目录格式整体非法，按严格解释执行（§2 file-wins）；
- `ModuleResolver` 自身解析无缓存（每次 `resolveModule` 重新读 `package.yaml` 与目录）；编译期结果缓存由 `CompileManager`（`src/biuc/compile_manager.hpp/.cpp`，内存缓存，见 [compile.md](compile.md) §6.1）提供；`.biu_cache` 保存原生对象与启动文件，编译结果尚未落盘复用。

---

## 7. 实现参考索引

| 内容 | 位置 |
|---|---|
| package/module 解析 API（`biuc::package`：`Prefix` / `Package` / `ModulePath` / `ModuleResolver`） | `src/biuc/package.hpp`、`src/biuc/package.cpp` |
| 标识符判定正则 `IdentifierRE`（`_*\p{L}[\p{L}\d_]*`） | `src/biuc/constants.cpp`（见 [tokenizer.md](grammar/tokenizer.md) §4） |
| 正则匹配封装 `biuc::regexp` | `src/biuc/utils/regexp.hpp` |
| 关键字词表（当前 35 词；完整列表与注册来源见 [tokenizer.md](grammar/tokenizer.md) §3 与 [语言参考](../language-reference/src/appendix/keywords-and-operators.md)） | `src/biuc/compile.hpp` 与各文法装配器（见 [tokenizer.md](grammar/tokenizer.md) §3.1）；仅用于 tokenizer 子类型判定，不参与 `ModuleResolver` 段校验 |
| module 名文法（EBNF 单表述，段约束同 identifier） | 本文 §1 |
| 解析语义（`resolveModule` 三分支 + UNKNOWN 兜底 + file-wins 严格级联） | 本文 §5 |
| `package.yaml` 解析（libyaml-cpp，公开静态 `readPackageName`） | `src/biuc/package.cpp` |
| 单元测试 | `test/package_test.cpp` |
