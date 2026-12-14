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

- try 体每条语句后检查 `biu_exception_pending`；存在异常立即进入 handler 分派。
- except 依次匹配：`biu_obj_is_type(currentException, typeExpr)`；无类型 = Any。
- 匹配成功先 `biu_exception_take` 清空异常，再绑定别名、执行分支体；因此分支体新异常可由**后续** except 处理。
- 全部不匹配 → 执行 finally（若有）→ 重抛。
- 类型表达式求值失败 → 保留原异常，继续后续 except。

### 2.3 finally

- 正常完成、异常传播、`return`、`break`、`continue` 都会执行。
- 嵌套 try 按内向外执行经过的 finally。
- finally 正常完成后恢复原退出路径；finally 自身抛异常 / return / break 覆盖原路径。
- finally 正常完成后若原异常仍 pending，继续重抛。

### 2.4 传播与入口

- 无 try 的 raise → 函数异常出口；`$IR/def` 重新置 error 并返回 None。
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
- try：dispatch 块 + 每 except 一个 handler / match 块；try/except 体每条语句后 `cf.cond_br pending`；正常/无匹配经 finally，再 `biu_exception_rethrow`。
- finally abrupt exit：`IrGenState.cleanups` 保存 `(finallyBody, tryDepth)`；`irEmitCleanups` 从内向外内联 finally 体，最后执行原 return / break / continue。`IrLoopContext.cleanupDepth` 记录进入循环时的 cleanup 深度。
- 死块递推剪除（`irFinishFunctionBody`）保证 cleanup / 异常链产生的不可达块不残留 `func.return`。

## 5. 限制

- 语句边界检查，不是 C++ 式栈展开：表达式中途失败可能已产生部分副作用。
- trace 记录 raise 站点 + 帧深度；完整符号化调用栈留待帧元数据扩展。
- 任一对象均可 raise；非 Exception 对象没有 message/trace 成员，入口以类名显示，trace 仅存于 ctx。
