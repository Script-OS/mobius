# module-public-imports Specification

## Purpose

定义包根或无实现文件目录 module 的公开名边界，并保证 `from ... import` 在编译期依据公开名集合完成校验，而不是延迟到运行期失败。

## Requirements

### Requirement: 从无实现文件 module 导入变量必须在编译期失败

当 `from` 导入目标为没有实现文件的目录 module（包括未提供实现的包根 module）时，该目标 MUST 具有空公开名集合。对这类目标执行 `from <target> import <name>` MUST 在编译期失败并指出目标 module 与变量名；编译失败时 MUST NOT 生成可执行文件，MUST NOT 延迟为运行期异常。

#### Scenario: 从包根 module 导入变量

- **WHEN** 另一 package 的代码对未提供 `<package name>.biu` 的包根 module 执行 `from LIBS.<package> import value`
- **THEN** 编译失败并报告导入变量不存在或不可导入，不产生可执行产物

#### Scenario: 从无实现文件的子目录 module 导入变量

- **WHEN** 目录 `subpkg` 没有同名实现文件，代码编译 `from ROOT.subpkg import value`
- **THEN** 编译失败并报告目标 module 没有可用的公开名，不产生可执行产物

### Requirement: 普通 module 与 builtin 的公开名导入保持有效

有实现文件的普通 module MUST 继续用其公开名集合校验 `from ... import`；`builtin` MUST 继续使用固定公开名表。导入名不存在或不是公开名时 MUST 在编译期失败；合法的 `from` 导入与不带变量的 `import` 形式 MUST 保持原有绑定和初始化语义。

#### Scenario: 合法导入继续工作

- **WHEN** 目标普通 module 导入了名字 `v`，代码书写 `from <module> import v`
- **THEN** 编译成功，`v` 按只读导入绑定建立，目标 module 初始化顺序不变

#### Scenario: 导入不存在的名字

- **WHEN** 代码从有实现文件的 module 或 `builtin` 导入一个不在其公开名表中的名字
- **THEN** 编译失败并报告导入变量不存在

#### Scenario: 不带变量的 import 不受影响

- **WHEN** 代码使用 `import <package>.<module>` 形式导入一个目录或普通 module
- **THEN** 该形式继续按既有模块解析与初始化规则工作，不因本次公开名校验改变

### Requirement: 包根 module 保持容器边界

包根 module MUST 始终作为其子 module 的容器，MUST NOT 自动把子 module 暴露为公开名。包根 module MAY 提供可选的自身实现文件；未提供实现文件时 MUST 保持空公开名且不能作为程序入口，提供实现文件时仍 MUST 保持子 module 容器语义。

#### Scenario: 包根不能作为入口

- **WHEN** 将只有 `package.yaml`、没有 `<package name>.biu` 的包根目录交给 `biu build` 或 `biu run`
- **THEN** 按入口规则失败，不执行任何模块初始化

#### Scenario: 包根不自动导出子 module

- **WHEN** 包根目录包含子目录 module `subpkg`，代码书写 `from ROOT import subpkg`
- **THEN** 编译失败；包根不会自动把子 module 暴露为公开名

### Requirement: 模块成员按命名约定成为公开名

模块中所有不以 `_` 开头的模块级成员 MUST 自动成为公开名，包括 `let` / `const` 变量、`def`、`class`、`interface`、`enum` 和导入绑定；以下划线开头的模块级名字 MUST 保持非公开。`from ... import` 的编译期校验 MUST 使用该公开名集合，未声明的名字和以下划线开头的名字 MUST 继续在编译期失败。

#### Scenario: 顶层定义可直接导入

- **WHEN** 模块声明模块级 `let value`、`def compute`、`class Box`、`interface Shape`、`enum Color`，另一模块执行 `from <module> import ...`
- **THEN** 这些不以 `_` 开头的名字都在公开名表中并可正常导入

#### Scenario: 导入绑定继续公开

- **WHEN** 模块通过 `import` 或 `from ... import` 绑定了不以 `_` 开头的名字
- **THEN** 该绑定也在该模块的公开名集合中，可被后续的 `from` 导入

#### Scenario: 下划线开头名字保持非公开

- **WHEN** 模块定义 `let _hidden`，另一模块尝试 `from <module> import _hidden`
- **THEN** 编译期失败并报告该名字不是公开名

### Requirement: 包根 module 可选实现文件

包根 module MAY 在包根目录拥有实现文件 `<package.yaml 的 name>.biu`。该文件存在时，包根 module MUST 成为有实现的模块：可初始化、可提供公开名、可被导入，并可作为 `biu build` / `biu run` 的目录入口；其初始化 MUST 在导入链进入子 module 前完成。实现文件不存在时，包根 module MUST 保持空公开名且不能作为入口。包根 module 的规范 module 名 MUST 仍为 package 的 `name`。

#### Scenario: 有实现的包根作为入口

- **WHEN** 目录 `app/` 的 `package.yaml` 声明 `name: app`，并存在 `app/app.biu`
- **THEN** `biu build app` 和 `biu run app` 将 `app/app.biu` 作为包根 module 的实现并执行其初始化

#### Scenario: 有实现的包根提供公开名和初始化

- **WHEN** 有实现的包根 module 声明公共成员，另一 package 执行 `from LIBS.<package> import <name>` 并导入其子 module
- **THEN** 导入成功，包根 module 的初始化在子 module 初始化前完成

#### Scenario: 包根实现文件按 package 名而非目录名

- **WHEN** 包根目录名为 `widgets`，`package.yaml` 的 `name` 为 `ui`，实现文件为 `widgets/ui.biu`
- **THEN** 该文件被识别为规范名 `ui` 的包根 module 实现，`widgets/widgets.biu` 不会被当作其实现
