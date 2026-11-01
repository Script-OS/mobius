# grammar_test：语句示例程序目录

**约定**：每新增一种语句（语句层语法），必须在 `grammar_test/<类别>/` 下提供配套的
**示例程序**（`.biu` 源码），并在 `test/<类别>_test.cpp` 中提供**对应测试用例**，用示例
程序本身作为测试输入——验证它既能被**正确解析**，也能被**正确执行**（编译全流程 +
`$IR` 转换 + MLIR 生成；有运行期语义的语句还要经 MLIR JIT 真实执行并检查结果）。

示例程序是**规格的可执行副本**：它们是测试的 oracle，不是玩具文件——不要为了测试通过
而修改示例语义；反之示例语义变更必须同步更新测试与 `docs/`。

## 现行类别

| 目录 | 语句 | 规格 | 测试 |
|---|---|---|---|
| `import/` | `import` 语句四种形式（`import m`、`import m as x`、`from m import v…`、`from m import v as x`） | [docs/grammar/import.md](../docs/grammar/import.md) | `test/import_test.cpp`（`[import]`） |

## `import/` 的目录结构

```
import/
  package.yaml                 # name: import_demo（本包名）
  demo_import_mod.biu          # import builtin
  demo_import_mod_alias.biu    # import builtin as B
  demo_import_var.biu          # from builtin import Int
  demo_import_var_alias.biu    # from builtin import Int as MyInt
  demo_all.biu                 # 四种形式各一条（+ pass）
  sub_module.biu               # import builtin（供 demo_root 依赖）
  demo_root.biu                # import ROOT.sub_module / from ROOT.sub_module import builtin
  demo_libs.biu                # import LIBS.grammarlib.mod
  demo_cross_pkg.biu           # import LIBS.grammarlib.mod as A / import LIBS.other_lib.mod as B
  libs/grammarlib/package.yaml # name: grammarlib（依赖库根 = import/libs）
  libs/grammarlib/mod.biu      # import builtin
  libs/other_lib/package.yaml  # name: other_lib（第二个依赖包，与 grammarlib 有同名 module）
  libs/other_lib/mod.biu       # import builtin
```

- 仅依赖 `builtin` 的示例（`demo_import_*` / `demo_all` / `sub_module`）是**自包含**的，
  可经 MLIR JIT 真实执行（`test/import_test.cpp` 的 JIT 用例）。
- `demo_root.biu` / `demo_libs.biu` 覆盖 `ROOT` / `LIBS` 头与依赖编译链（`ModuleResolver`）。
- `demo_cross_pkg.biu` 覆盖**跨 package 同名 module**：`grammarlib.mod` 与 `other_lib.mod`
  叶段同名，规范 module 名（含 package 首段）不同 → 符号名与 `moduleCache` 条目互不共享
  （`docs/module.md` §5.4、`test/import_test.cpp` 的 `Import.CrossPackageSymbols`）。
