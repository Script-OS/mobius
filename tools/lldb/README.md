# Mobius LLDB Python 插件

`biu_lldb.py` 给 LLDB 增加 Mobius 语言层变量/调用栈查看命令。它把 `biu build -g` 嵌入的调试检查 metadata（见 [docs/compile.md](../../docs/compile.md) §11.7）和运行期只读 ABI（见 [docs/runtime/debug.md](../../docs/runtime/debug.md)）组合起来；不生成 DWARF 变量 DIE，也不调用表达式求值。

## 要求

- 使用 `biu build -g`（或 `--debug-info`）构建原生可执行文件；
- 使用可加载 Python 插件的 LLDB（当前验证环境为 `lldb-20`）；
- 插件通过 `libbiu_rt` 导出的 `biu_debug_*` 符号读取运行期帧；运行时库需由同一工程构建。

## 加载

```text
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
```

插件注册 `biu` 命令容器及四个子命令：

```text
(lldb) help biu
(lldb) biu frames
(lldb) biu vars
(lldb) biu print <name>
(lldb) biu print <obj>.<member>
(lldb) biu members <name>
```

加载不会自动修改目标、断点或 LLDB 配置；也可以把 `command script import` 放到自己的 `.lldbinit`。

## 使用

```text
$ biu build demo.biu -g -o demo
$ lldb-20 ./demo
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
(lldb) breakpoint set --file demo.biu --line 8
(lldb) run
(lldb) biu frames
(lldb) biu vars
(lldb) biu print captured
```

命令作用于**当前选中的 LLDB 栈帧**。要查看外层 Mobius 帧，先选中它（例如 `frame select 5` 或 LLDB 的栈帧选择命令），再执行 `biu vars` / `biu print`。

- `biu frames`：按由内向外顺序列出当前线程中带调试 metadata 的 Mobius 函数帧及源码位置；运行期 C 帧不显示。
- `biu vars`：列出当前选中 Mobius 帧在暂停源码位置可见的帧变量，以及当前 closure 链上可读的用户绑定；同名变量按 Mobius 词法遮蔽规则只显示最内层的一个。
- `biu print <name>`：按词法顺序（激活帧作用域由内向外，再 closure 链由内向外）查找并显示一个词法变量；也支持 `p.x` 形式读取用户 class 实例的一个数据成员。
- `biu members <name>`：枚举当前帧中某个用户 class 实例变量的数据成员，逐行输出 `基变量.字段: 类型 = 值`；方法、隐式 `__init__` 和内建 class 实例的内部槽不列出。

编译器生成的 module init 入口会按预扫描槽位总数预分配模块 closure，后续 `let` / `const` / `import` 优先填入空槽；插件读取当前 `module.body[1]`，停在 module init 的后续源码行时能看到已初始化模块变量，也跳过尚未填值的空槽。提前定义的函数/类保存的模块 closure 保持稳定，因此在其函数帧中也能观察后置模块变量；无预分配/槽满的直接运行期追加仍可能替换 `body[1]`，插件不缓存 closure 快照。

假设当前选中帧中有 `let p: Point = Point()`（`Point` 含 `x` / `y` 字段和一个实例方法）：

```text
(lldb) biu members p
p.x: builtin.Int = 1
p.y: builtin.Int = 2

(lldb) biu print p.x
p.x: builtin.Int = 1
```

输出格式为：

```text
name: type = value
```

当前基础值格式：`None`、`builtin.Int` 的十进制（任意精度）和带引号的 `builtin.Str`（引号/反斜杠/控制字符转义）；其他值显示为 `<类型名 @ 地址>`。不专门解析 builtin 默认导出变量，也不支持完整表达式求值。用户 class 实例的字段通过 `biu members` / `biu print p.x` 查看；不支持实例方法、class 对象类成员、module 成员或多级路径（如 `p.child.x`），内建 class 实例的内部槽不开放。

## 示例输出

```text
* #0 biu_def$.demo$inner$0 at demo.biu:8
  #5 biu_def$.demo$outer$0 at demo.biu:9
  #10 biu_module$init$.demo at demo.biu:10

local_text: builtin.Any = "hi"
copy: builtin.Any = 1
captured: builtin.Any = 1
g: builtin.Any = 1
big: builtin.Any = 123456789012345678901234567890
```

## 常见错误

- `没有调试检查 metadata（请用 biu build -g 构建）`：目标不是用 `-g` 构建的，或 ELF 中缺少 `biu_debug_metadata` 符号。
- `当前选中的帧不是 Mobius 帧`：请先用 `biu frames` 确认并选中目标帧。
- `目标进程未暂停` / `没有活动进程`：先运行到断点或暂停目标。
- `无法把选中的 Mobius 帧映射到运行时帧`：目标不是当前 `-g` 构建、运行期帧尚未登记，或 LLDB 栈与生成的帧链不一致。
- `变量「p」的值不是可查看成员的用户 class 实例`：基变量不是普通用户 class 实例（例如内建 Int / Str、class 对象、module 或 `None`）。
- `对象「p」中没有可见数据成员「x」`：成员不存在，或它是实例方法 / 非数据成员。
- `biu print 只支持一级成员路径（形如 p.x）`：成员路径只能有一级。

## 测试

`test/lldb_plugin_test.py` 在临时目录构建调试/默认程序，驱动 `lldb-20` 验证：

- 命令加载、`biu frames` / `vars` / `print` / `members`；
- 局部变量、闭包变量、模块变量（含预分配 module closure、初始化前空槽隐藏与函数帧中的后置模块绑定）、大小整数、字符串、`None`、缺失变量；
- 用户 class 实例数据成员：字段、mixin/继承合并、`None` 字段、函数值字段、方法与隐式 `__init__` 排除、空实例、非实例/成员缺失/多级路径错误；
- 同名声遮蔽、嵌套作用域非活动变量被过滤；
- 选中的外层 Mobius 帧；
- 无活动进程、非 Mobius 帧、默认构建无 metadata；
- 入口 + 依赖 module 的 metadata 聚合。

CTest 仅在配置时找到 Python 3 与 `lldb-20`/`lldb` 才注册 `lldb_plugin_test`。
