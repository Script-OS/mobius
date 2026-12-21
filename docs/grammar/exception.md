# 异常处理语句（raise / try / except / finally）

> 状态：**已实现**。文法 / 分组 / `$IR` / 代码生成 / 入口兜底。
> 运行期状态见 [runtime/exception.md](../runtime/exception.md)。

---

## 1. 文法

```text
macro stmt raiseStmt   None        Keyword("raise") + commonExp
macro stmt tryStmt     commonBlock Keyword("try")
macro stmt exceptStmt  commonBlock Keyword("except") + (commonExp + (Keyword("as") + Identifier())?)?
macro stmt finallyStmt commonBlock Keyword("finally")
```

`as` 是保留关键字。`except` 的表达式与别名均可省略；别名只能出现在表达式之后：

```text
except:              # Any
except E:            # 类型约束 E
except E as e:       # 类型约束 + 别名
```

分组属性：

| 规则 | category | head | next | tail | tailable |
|---|---|---|---|---|---|
| `raiseStmt` | 0 | true | true | false | true |
| `tryStmt` | 4 | true | false | false | false |
| `exceptStmt` | 4 | false | true | false | true |
| `finallyStmt` | 4 | false | false | true | true |

一组为 `try (except)* (finally)?`，至少一个 except 或 finally。`finally` 按规格 `next=false`，分组实现对其单独放行（它只能作为 try/except 的收尾）；`try.tailable=false` 强制后续 handler，`finally.tail=true` 封口。

## 2. 语义

### 2.1 raise

- `raise expr` 先求值 expr；求值本身失败时保留该失败异常，不再覆盖。
- 值为 None → 空操作。
- 非 None → 保存到 `ctx->exception`，记录 raise 点（文件 / 行 / 列 / 帧深度）；跳转最近的 try 或函数异常出口。

### 2.2 try / except

- try 体的表达式求值在每个可能失败的运行期操作后检查 `biu_exception_pending`；存在异常立即进入 handler 分派（语句边界检查保留作兜底）。失败点之后的子表达式、实参和语句不再执行。
- except 依次匹配：`biu_obj_is_type(currentException, typeExpr)`；无类型 = Any。
- 匹配成功先 `biu_exception_take` 清空异常，再绑定别名、执行分支体；因此分支体新异常可由**后续** except 处理。
- 全部不匹配 → 执行 finally（若有）→ 重抛。
- 类型表达式求值期间挂起原异常；若求值本身失败，丢弃新异常、恢复原异常并继续后续 except / finally。

### 2.3 finally

- 正常完成、异常传播、`return`、`break`、`continue` 都会执行。
- 嵌套 try 按内向外执行经过的 finally。
- 由异常传播进入时，先保存当前异常及 trace；finally 以无活动异常状态完整执行，正常结束后恢复原异常并继续向外传播。
- finally 自身产生新异常、`return`、`break`、`continue` 覆盖原异常或原退出路径。
- finally 正常完成后恢复原退出路径。

### 2.4 传播与入口

- 无 try 的 raise 或表达式求值失败 → 函数异常出口；`$IR/def` 重新置待处理异常并返回 None，失败点之后的代码不再执行。
- 程序入口（生成的 init）调用 `biu_exception_entry_boundary`：未捕获异常按类型 / message / trace 打印到 stderr，清空并正常返回。
- `biu_import` 维护 `ctx->entryDepth`；导入模块的 init 不执行入口兜底，异常交给导入方。

## 3. AST / `$IR`

```text
$IR/raise
└─ <expr>

$IR/try
├─ $IR/try_body{语句…}
├─ $IR/except{
│    $IR/except_type{expr}?,
│    $IR/except_name{Identifier}?,
│    $IR/try_body{语句…}
│  }*
└─ $IR/finally{ $IR/try_body{语句…} }?
```

`irGenTable` 共 59 项：新增 `raise` / `try` 两个生成器与 `try_body` / `except` / `except_type` / `except_name` / `finally` 五个 no-op 载荷。

## 4. 代码生成

- raise：求值 → `biu_exception_raise` → `biu_exception_pending` → `cf.cond_br` 到 try dispatch / 异常出口；None 自然落入 continuation。
- 表达式检查：表达式 lowering 在每个可能设置待处理异常的运行期操作后生成 `biu_exception_pending` + `cf.cond_br`；失败路径跳到当前异常目标，成功路径进入 continuation 块并继续后续 lowering。目标依次取当前 `exceptionTargetOverride`、最近 try dispatch、函数异常出口；finally 内的失败走外层目标。
- try：dispatch 块 + 每 except 一个 handler / match 块；try/except 体表达式由上面的检查点直接转入 dispatch，语句边界另保留 `cf.cond_br pending` 兜底；正常/无匹配经 finally，再 `biu_exception_rethrow`。带类型表达式的 except 先用 `biu_exception_suspend` 挂起原异常，求值成功恢复后再匹配；求值失败清掉新异常、恢复原异常并进入后续 handler。
- finally abrupt exit：`IrGenState.cleanups` 保存 `(finallyBody, tryDepth)`；`irEmitCleanups` 从内向外内联 finally 体，最后执行原 return / break / continue。`IrLoopContext.cleanupDepth` 记录进入循环时的 cleanup 深度。
- 死块递推剪除（`irFinishFunctionBody`）保证 cleanup / 异常链产生的不可达块不残留 `func.return`。
- 短路 `and` / `or` 使用显式 CFG 分支，使右操作数内部的失败检查能直接跳到函数级异常目标；条件表达式与真值化失败也在进入分支前检查。

## 5. 限制

- 检查点是运行期调用返回后的生成代码分支，不做 C++ 式栈展开或事务回滚：失败前已完成的副作用保留，失败点之后的子表达式 / 实参 / 语句不再执行。
- trace 记录 raise 站点 + 帧深度；完整符号化调用栈留待帧元数据扩展。
- 任一对象均可 raise；非 Exception 对象没有 message/trace 成员，入口以类名显示，trace 仅存于 ctx。
