# Spec Delta

## Purpose

定义包根或无实现文件目录 module 的公开名边界，并保证 `from ... import` 在编译期依据公开名集合完成校验，而不是延迟到运行期失败。

## ADDED Requirements

### Requirement: 从无实现文件 module 导入变量必须在编译期失败

当 `from` 导入目标为包根 module 或没有实现文件的目录 module 时，该目标 MUST 具有空公开名集合。对这类目标执行 `from <target> import <name>` MUST 在编译期失败并指出目标 module 与变量名；编译失败时 MUST NOT 生成可执行文件，MUST NOT 延迟为运行期异常。

#### Scenario: 从包根 module 导入变量

- **WHEN** 编译 `from ROOT import value`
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

包根 module MUST 保持没有实现文件、不能作为程序入口、只作为 package 内子 module 容器的语义。本能力 MUST NOT 为包根 module 新增实现文件、隐式变量导出或把子 module 当作公开变量的语法。

#### Scenario: 包根不能作为入口

- **WHEN** 将只有 `package.yaml` 的包根目录交给 `biu build` 或 `biu run`
- **THEN** 按既有入口规则失败，不执行任何模块初始化

#### Scenario: 包根不自动导出子 module

- **WHEN** 包根目录包含子目录 module `subpkg`，代码书写 `from ROOT import subpkg`
- **THEN** 编译失败；包根不会自动把子 module 暴露为公开名
