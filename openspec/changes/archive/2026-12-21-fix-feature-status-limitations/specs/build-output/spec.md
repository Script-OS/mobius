# Spec Delta

## MODIFIED Requirements

### Requirement: package 目录默认命名

目录入口自身包含 `package.yaml` 时，未给 `-o` 的默认输出名 MUST 取该 `package.yaml` 中 package 的合法 `name`；`package.yaml` 无法读取、缺少 `name` 或名字不满足合法 package 名规则时，构建 MUST 失败且不产生默认输出。非 package 目录入口仍 MUST 取目录名。包根入口的实现文件 MUST 为 `<dir>/<package name>.biu`，缺少该文件时 MUST 构建失败；非 package 目录入口的实现文件 MUST 为 `<dir>/<dir>.biu`。本规则只影响默认输出命名和入口实现文件识别，不改变入口 module 的 package/module 解析与规范符号名。

#### Scenario: package 目录默认输出

- **WHEN** 目录 `pkgdir/` 自身含 `package.yaml`（`name: mypkg`）与实现 `pkgdir/mypkg.biu`，执行 `biu build pkgdir`
- **THEN** 当前目录生成 `mypkg`（不是 `pkgdir`），入口目录与源文件不被修改

#### Scenario: package 名不合法

- **WHEN** package 目录的 `package.yaml` 缺少合法 `name`（例如 `bad-name`）
- **THEN** 构建失败、退出码非零，且不产生默认输出

#### Scenario: package 目录缺少实现

- **WHEN** 入口目录自身含 `package.yaml`（`name: mypkg`）但没有 `pkgdir/mypkg.biu`
- **THEN** 构建失败，按既有规则报告目录 module 缺少实现文件

#### Scenario: 非 package 目录仍按目录名识别

- **WHEN** 目录 `lib/vec` 没有 `package.yaml`，实现文件为 `lib/vec/vec.biu`，执行 `biu build lib/vec`
- **THEN** 构建成功，默认输出名为 `vec`
