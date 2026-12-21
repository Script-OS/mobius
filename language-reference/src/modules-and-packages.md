# 模块与包

Mobius 程序由 module 组成，module 可以组织为 package。module 对应一个 `.biu` 源文件或目录，package 根目录由 `package.yaml` 描述。`import` 语句把其他 module 或其中的公开名绑定到当前 module。本章说明 Mobius 0.1.0 的模块命名、解析、导入、公开名、初始化和入口选择规则。

## 包与模块的命名

- 文件 `foo/bar.biu` 的 module 名是 `foo.bar`：去掉 `.biu` 后缀后的相对路径各段就是 module 名的各段。
- 目录本身也是一个 module。若目录内有与目录同名的 `.biu` 文件，该文件是这个目录 module 的实现；没有同名文件时，目录 module 仍成立，但只是其子 module 的容器。
- 包根目录也是一个 module，module 名是 `package.yaml` 的 `name`。包根的可选实现文件是包根目录下的 `<package name>.biu`（不是目录名同名文件）；存在时包根可以初始化、提供公开名并作为入口，不存在时只作为 package 内其他 module 的容器。包根目录没有实现文件时不能直接写模块代码。
- 文件名或目录名中的每一段都必须是合法标识符；不满足的名字不构成 module。
- 同一父目录下同时存在 `foo.biu` 和 `foo/` 时，文件形式生效，目录形式整体不可用，`foo/` 下的子 module 也不能再被解析。这一规则是严格的，不会回退到目录形式。
- package 不支持嵌套。依赖库根下的直接子目录才被视为 package；package 内的目录只是该 package 的子 module 目录，不会成为子 package。

package 根目录下应当存在 `package.yaml`。`package.yaml` 是 YAML 文件，当前实现只读取 `name` 字段；`name` 必须是非空标量且必须是合法标识符，否则该目录不能通过 `LIBS` 被索引。`package.yaml` 的其他字段会被忽略，YAML 语法错误、缺少 `name` 或 `name` 类型不对都会使该目录不能作为可索引的 package。package 的目录名不要求与 `name` 相同；通过 `LIBS` 引用 package 时使用 `name`。可以用 `biu pkg init <name>` 在当前目录创建只含 `name` 的 `package.yaml`。

## 模块解析

模块路径以 `.` 分隔，每段是合法标识符。`ROOT` 和 `LIBS` 只有作为路径首段时才有特殊含义：

- `ROOT` 表示当前 package 的根；`ROOT.foo.bar` 表示当前 package 内的 module `foo.bar`。
- `LIBS` 表示依赖库根；`LIBS.<package>.<module...>` 先在依赖库根的直接子目录中按 `package.yaml` 的 `name` 查找 package，再在该 package 内按 module 路径解析。
- 不含 `ROOT` 或 `LIBS` 前缀的普通 module 名先在当前 package 内解析，找不到时再按依赖库解析；依赖库解析时首段被视为 package 名。
- `ROOT` 或 `LIBS` 不是关键字，只作为首段时有特殊含义；它们在后续段中按普通名字处理。

使用 `biu run` 或 `biu build` 时，依赖库根是命令启动时的当前工作目录。也就是说，工作目录下的直接子目录中，带合法 `package.yaml` 且 `name` 匹配的目录才会被 `LIBS` 找到。依赖库根并不自动指向入口所在的 package 目录，也不会递归搜索子目录中的 package。

在一个 `import` 或 `from` 语句中，模块名不能只有 `ROOT` 或 `LIBS`：`ROOT` 或 `LIBS` 之后必须还有至少一段。模块路径中的每段都必须能解析到当前 package 或依赖库中的实际 module；任一段解析失败都会报编译期错误。逐段解析还必须始终落在同一个 package 内，不能在中途从一个 package 跳到另一个 package。

## 导入语句

导入只能写在源文件顶层，不能写在函数、类体或 `if` 等语句块内。每条导入语句必须在一行内写完，不支持多行续写、条件导入、嵌套导入或 `import *`。导入支持以下四种形式：

| 形式 | 绑定结果 |
|---|---|
| `import a.b` | 把去掉 `ROOT`/`LIBS` 前缀后的首段名字 `a` 绑定到首段 module |
| `import a.b as x` | 把别名 `x` 绑定到完整的末段 module |
| `from a.b import v1, v2` | 把目标 module 的公开名 `v1`、`v2` 分别以同名绑定到当前 module |
| `from a.b import v as x` | 把目标 module 的公开名 `v` 以别名 `x` 绑定到当前 module |

不带别名的 `import` 绑定的是路径的起始 module，而不是末尾 module；需要直接使用完整目标 module 时应写 `as` 别名。`from ... import` 的变量名必须在目标 module 的公开名集合中；目标不存在、名字不存在或名字不是公开名都会报编译期错误。有可选实现文件 `<package name>.biu` 的包根 module 和普通实现 module 一样提供公开名；没有实现文件的包根与目录 module 的公开名集合为空，因此从这类目标取变量会在编译期失败。`from ... import v1, v2` 可以一次引入多个名字；带 `as` 的写法一次只引入一个名字。内建模块 `builtin` 是特殊模块名，不需要按普通文件解析；它的公开名集合是固定的内建名字表。

所有导入绑定都是只读的，给导入绑定赋值会失败。绑定名还必须与当前模块根作用域中已有的名字不冲突；与已有的导入绑定、模块顶层变量或定义重名都会报编译期错误。导入绑定可以使用别名，别名同样受命名和只读规则约束。

## 模块公开名

模块中所有不以 `_` 开头的模块级名字都是公开名。这包括模块顶层 `let`、`const`、`def`、`class`、`enum`、`interface` 声明，以及通过 `import` 或 `from ... import` 得到的绑定（含 `as` 别名）。也就是说：

- 另一模块可以用 `from <模块> import <名字>` 引入这些非下划线开头的模块级名字。
- 以下划线 `_` 开头或为空的名字不是公开名；`from` 引入非公开名会报错。
- 当前没有 `export`、`public` 或显式导出声明；公开与非公开由下划线命名约定决定。
- 内建模块的公开名是固定的内建名字表。`Int`、`Bool`、`True`、`Operator` 等内建导出名默认可见，不必写 `import builtin`；写 `import builtin` 仍然合法，并会得到一个只读的模块绑定。

## 完整示例

下面的多文件程序把 `work/` 作为工作目录：`work/app/package.yaml` 的内容是 `name: app`，`work/dep/package.yaml` 的内容是 `name: dep`。`work/app/lib.biu` 和 `work/dep/mod.biu` 的内容都是 `import builtin as B`，因此 `B` 是两个模块各自唯一可被下游导入的公开名。入口文件 `work/app/main.biu` 的内容如下：

```biu
import ROOT.lib
import LIBS.dep.mod as D
from ROOT.lib import B
from LIBS.dep.mod import B as DB

let a: Any = D.B.Int()
let b: Any = B.Int()
let c: Any = DB.Int()
```

这个示例同时使用了四种导入形式。`ROOT` 解析到 `work/app`，`LIBS` 解析到工作目录 `work` 下的 `dep` package；因为 `B` 是 `lib.biu` 和 `dep/mod.biu` 导入得到的公开绑定，所以 `from` 可以继续引入它。可以在 `work/` 目录执行 `biu run app/main.biu`，或执行 `biu build app/main.biu -o app/main` 生成可执行文件。

## 入口与编译

`biu run` 和 `biu build` 接受一个入口 module：入口可以是 `.biu` 文件，也可以是带有实现文件的目录 module。普通目录的实现文件是 `<目录名>.biu`；含 `package.yaml` 的包根目录的实现文件是 `<package name>.biu`。包根目录没有 `<package name>.biu` 时不能作为入口；普通目录缺少 `<目录名>.biu` 时也不能作为入口。

入口 module 的包根确定方式：目录入口自身含 `package.yaml` 时，该目录就是包根（不是其父目录）；否则从入口路径的父目录向上查找最近的包含 `package.yaml` 的目录。若找不到 `package.yaml`，以入口路径的父目录为包根。入口相对包根的路径决定入口 module 名；直接传入包根实现文件 `<package name>.biu` 时，它也被规范化为包根 module（空相对路径）。入口及其可达的 `import` 依赖参与本次编译；没有从入口导入到的 module 不参与本次程序。入口 module 是模块图的根，`biu run` 会执行入口的初始化，`biu build` 生成的可执行文件启动时也会执行同一入口初始化。用户不需要编写 `main` 函数。

包名与目录名可以不同。例如目录 `widgets` 含 `package.yaml`（`name: ui`）时，包根实现文件是 `widgets/ui.biu`；`biu build widgets` 使用该文件，默认输出名为 `ui`。直接构建 `widgets/ui.biu` 也会得到同一个包根 module。

`ROOT` 始终指入口或当前 module 所属 package 的根。`LIBS` 始终以启动 `biu` 时的当前工作目录为依赖库根，因此从不同工作目录启动同一个入口可能得到不同的 `LIBS` 解析结果。命令行的完整选项不属于本章范围。

## 模块初始化与错误

模块的顶层语句在第一次初始化该模块时按源码顺序执行。执行到 `import` 语句时，如果目标 module 尚未初始化，会先初始化目标 module，然后才把绑定写入当前模块。导入目标位于有实现文件的包根时，链根先初始化包根 module，再进入子 module；包根初始化失败会阻止子 module 继续初始化。同一个 module 在一个程序运行中只初始化一次；多个 module 导入同一个 module、或对同一个目标使用不同别名，都会取得同一个已初始化的模块对象，不会重复执行顶层语句。模块身份由包含 package 的完整名称区分，不同 package 中同名的 module 不会互相混用。

编译期会检查并拒绝以下情况：导入目标不存在或路径无法解析；`from` 引入的名字不存在或不是公开名；导入语句不在文件顶层；导入绑定与当前模块根作用域名字冲突；模块名只有 `ROOT` 或 `LIBS`；导入依赖成环；模块路径跨越 package 边界。导入循环会在编译期报错，不会在运行期留下半初始化模块。

被导入模块初始化时产生的异常不会被导入语句吞掉，而会传回导入方；如果异常最终没有被捕获，程序的入口会将其报告到标准错误并以非零状态结束。导入失败时不要依赖当前模块后续语句的执行结果。

## 当前限制

- 没有显式导出语法；公开与非公开只能通过模块级名字是否以下划线 `_` 开头控制。
- 模块只能从文件顶层导入；不支持条件导入、嵌套导入、`import *` 或多行续写。
- 不支持嵌套 package；依赖库只扫描工作目录的直接子目录；`LIBS` 没有单独的搜索路径配置。
- 包根没有 `<package name>.biu` 实现文件时不能作为入口，只作为子模块容器，公开名集合为空；从这类目标用 `from ... import` 取变量会在编译期报错，不会延迟到运行期。
- 同名文件和目录并存时文件形式优先，被淘汰的目录子树不可解析。
- `package.yaml` 目前只读取 `name` 字段；package 名必须是合法标识符才能被 `LIBS` 按 name 索引。
