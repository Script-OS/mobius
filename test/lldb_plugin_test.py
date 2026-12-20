#!/usr/bin/env python3
"""LLDB integration tests for tools/lldb/biu_lldb.py.

Usage: lldb_plugin_test.py <biu> <lldb> <source-dir>

The test builds temporary Mobius programs, drives lldb-20 in batch mode, and
asserts on the plugin's console output. It requires the plugin plus the LLDB
that provides the embedded Python API (`import lldb`).
"""

import json
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path


class TestFailure(AssertionError):
    pass


def check(condition, message):
    if not condition:
        raise TestFailure(message)


def run_tool(args, cwd, timeout=120):
    result = subprocess.run(
        args,
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    return result


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def build(biu, directory, entry, output="debug", debug=True):
    args = [str(biu), "build", str(entry), "-o", str(output)]
    if debug:
        args.append("-g")
    result = run_tool(args, directory)
    if result.returncode != 0:
        raise TestFailure(
            "biu build failed (%s):\n%s" % (" ".join(args), result.stdout)
        )


def select_frame_command(needle):
    return (
        "script thread=lldb.process.GetSelectedThread(); "
        "thread.SetSelectedFrame(next(i for i in range(thread.GetNumFrames()) "
        "if %r in (thread.GetFrameAtIndex(i).GetFunctionName() or '')))" % needle
    )


def run_lldb(lldb, plugin, directory, commands, timeout=120):
    args = [str(lldb), "-b"]
    for command in commands:
        args.extend(["-o", command])
    args.extend(["-o", "quit"])
    result = run_tool(args, directory, timeout=timeout)
    return result.stdout


def import_plugin(plugin):
    return "command script import %s" % shlex.quote(str(plugin))


def target(binary):
    return "target create %s" % shlex.quote(str(binary))


def json_line(output, marker):
    for line in output.splitlines():
        if line.startswith(marker):
            return json.loads(line[len(marker):].strip())
    raise TestFailure("missing output marker %r:\n%s" % (marker, output))


def line_containing(source, needle):
    for index, line in enumerate(source.splitlines(), 1):
        if needle in line:
            return index
    raise TestFailure("missing source marker %r" % needle)


def script_exec(code):
    return "script exec(%r, globals())" % code


def write_core_program(directory):
    write(
        directory / "demo.biu",
        "let g: Any = 1\n"
        "let big: Any = 123456789012345678901234567890\n"
        "let nothing: Any = None\n"
        "def outer(n: Any) -> Any:\n"
        "    let captured: Any = n\n"
        "    def inner() -> Any:\n"
        "        let local_text: Any = \"hi\"\n"
        "        return captured\n"
        "    return inner()\n"
        "outer(g)\n",
    )


def test_core_commands(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-core-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "help biu",
                "breakpoint set --file demo.biu --line 8",
                "run",
                "biu frames",
                "biu vars",
                "biu print local_text",
                "biu print captured",
                "biu print big",
                "biu print nothing",
                "biu print missing",
            ],
        )
        for command in ("frames", "print", "vars"):
            check(command in output, "plugin help does not mention %r" % command)
        check("biu_def$.demo$inner$0" in output, "inner frame missing from biu frames")
        check("biu_def$.demo$outer$0" in output, "outer frame missing from biu frames")
        check("biu_module$init$.demo" in output, "module init frame missing from biu frames")
        check("biu_call" not in output, "runtime C frame biu_call leaked into plugin output")
        check("run_module_impl" not in output, "runtime C frame run_module_impl leaked")
        check(
            'local_text: builtin.Any = "hi"' in output,
            "local string variable not formatted",
        )
        check('captured: builtin.Any = 1' in output, "closure variable not found")
        check(
            "big: builtin.Any = 123456789012345678901234567890" in output,
            "large integer not formatted",
        )
        check("nothing: builtin.Any = None" in output, "None not formatted")
        check("找不到" in output and "missing" in output, "missing variable error missing")
        check("Traceback (most recent call last)" not in output, "plugin leaked a traceback")


def test_module_variables(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-module-") as temp:
        directory = Path(temp)
        write(
            directory / "target.biu",
            "let a: Int = 1 + 2\n"
            "let b: Int = 3 + 4\n",
        )
        build(biu, directory, "target.biu", output="target")
        # 停在第二行：a 已通过模块 closure 追加，b 尚未初始化。模块 init 帧的
        # callee 是 module 对象，运行期必须从当前 module.body[1] 解析 closure，
        # 不能使用进入模块 init 时缓存的空 closure 快照。
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "target"),
                import_plugin(plugin),
                "breakpoint set --file target.biu --line 2",
                "run",
                "biu frames",
                "biu vars",
                "biu print a",
                "biu print b",
            ],
        )
        check("biu_module$init$.target" in output, "module init frame missing")
        check("a: builtin.Int = 3" in output, "module variable a not visible")
        check("b: builtin.Int" not in output, "uninitialized module variable b leaked")
        check("找不到" in output and "b" in output, "not-yet-defined module variable error missing")
        check("Traceback (most recent call last)" not in output, "plugin leaked a traceback")


def test_late_module_binding(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-late-module-") as temp:
        directory = Path(temp)
        write(
            directory / "late.biu",
            "def get() -> Any:\n"
            "    return a\n"
            "let a: Any = 42\n"
            "let result: Any = get()\n"
            "result\n",
        )
        build(biu, directory, "late.biu", output="late")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "late"),
                import_plugin(plugin),
                "breakpoint set --file late.biu --line 2",
                "run",
                "biu frames",
                "biu vars",
                "biu print a",
            ],
        )
        check("biu_def$.late$get$0" in output, "get frame missing")
        check("biu_module$init$.late" in output, "module init frame missing")
        # 函数定义早于 let a；调用发生在 a 初始化之后，函数帧的 closure 链应看到 a。
        check("a: builtin.Any = 42" in output, "late module binding not visible in get frame")
        check("result: builtin.Any" not in output, "uninitialized module binding leaked")
        check("Traceback (most recent call last)" not in output, "plugin leaked a traceback")


def test_selected_outer_frame(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-outer-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 8",
                "run",
                select_frame_command("outer"),
                "biu vars",
                "biu print captured",
                "biu print n",
            ],
        )
        check("n: builtin.Any = 1" in output, "outer frame parameter not shown")
        check("captured: builtin.Any = 1" in output, "outer frame local not shown")
        check(
            "local_text: builtin.Any" not in output,
            "inner frame local appeared while outer frame was selected",
        )
        check("biu_def$.demo$outer$0" in output, "outer frame selection failed")


def test_scope_filtering_and_shadowing(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-scope-") as temp:
        directory = Path(temp)
        write(
            directory / "demo.biu",
            "let g: Any = 1\n"
            "def f() -> Any:\n"
            "    let g: Any = 2\n"
            "    if True:\n"
            "        let inner: Any = 3\n"
            "        let y: Any = inner\n"
            "    let z: Any = g\n"
            "    return z\n"
            "f()\n",
        )
        build(biu, directory, "demo.biu")
        inside = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 6",
                "run",
                "biu vars",
                "biu print g",
                "biu print inner",
            ],
        )
        check("g: builtin.Any = 2" in inside, "inner scope shadowing g failed")
        check("g: builtin.Any = 1" not in inside, "module-level shadowed g leaked")
        check("inner: builtin.Any = 3" in inside, "nested scope variable missing")

        after = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 7",
                "run",
                "biu vars",
                "biu print inner",
            ],
        )
        check("g: builtin.Any = 2" in after, "local g missing after if scope")
        check("inner: builtin.Any" not in after, "inactive nested variable leaked")
        check("找不到" in after and "inner" in after, "missing inner variable error missing")


def test_no_process_and_non_mobius_frame(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-errors-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu")

        no_process = run_lldb(
            lldb,
            plugin,
            directory,
            [target(directory / "debug"), import_plugin(plugin), "biu frames"],
        )
        check("没有活动进程" in no_process, "no-process error missing")

        wrong_frame = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 8",
                "run",
                # 选择导出符号：静态 run_module_impl 在 Release（-O3）下会被内联，不再有独立帧。
                select_frame_command("biu_runtime_run_module_with_args"),
                "biu vars",
            ],
        )
        check("不是 Mobius 帧" in wrong_frame, "non-Mobius frame error missing")


def test_default_build_has_no_metadata(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-plain-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu", output="plain", debug=False)
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "plain"),
                import_plugin(plugin),
                "breakpoint set --name main",
                "run",
                "biu vars",
            ],
        )
        check("没有调试检查 metadata" in output, "default-build metadata error missing")
        check("biu build -g" in output, "default-build error should mention -g")


def test_class_members(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-members-") as temp:
        directory = Path(temp)
        write(
            directory / "member.biu",
            "def helper() -> Any:\n"
            "    return 7\n"
            "\n"
            "class Base:\n"
            "    let inherited: Int = 10\n"
            "\n"
            "class Point:\n"
            "    mixin(Base)\n"
            "    let x: Int = 1\n"
            "    let y: Int = 2\n"
            "    const nothing: None = None\n"
            "    let callback: Any = helper\n"
            "    def sum() -> Int:\n"
            "        return 0\n"
            "\n"
            "class Empty:\n"
            "    def unused() -> Any:\n"
            "        return 0\n"
            "\n"
            "let p: Point = Point()\n"
            "let e: Empty = Empty()\n"
            "let n: Int = 3\n"
            "p\n",
        )
        build(biu, directory, "member.biu", output="member")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "member"),
                import_plugin(plugin),
                "breakpoint set --file member.biu --line 23",
                "run",
                "biu frames",
                "biu vars",
                "biu print p",
                "biu members p",
                "biu members e",
                "biu print p.x",
                "biu print p.inherited",
                "biu print p.nothing",
                "biu print p.callback",
            ],
        )
        check("biu_module$init$.member" in output, "module init frame missing")
        check("p: Point = <Point @ 0x" in output, "class instance variable not shown")
        check("p.inherited: builtin.Int = 10" in output, "mixin field missing")
        check("p.x: builtin.Int = 1" in output, "x field missing")
        check("p.y: builtin.Int = 2" in output, "y field missing")
        check("p.nothing: None = None" in output, "None-typed field missing")
        check("p.callback: builtin.Any = <" in output, "function-valued field missing")
        check("p.sum:" not in output, "instance method was listed as a data member")
        check("p.__init__:" not in output, "implicit __init__ was listed as a field")
        check("(no visible members)" in output, "empty class did not report no members")
        check("p.x: builtin.Int = 1" in output, "biu print p.x failed")
        check("p.nothing: None = None" in output, "biu print p.nothing failed")
        # 成员顺序：mixin 字段在前，派生字段随后
        positions = [
            output.index("p.inherited:"),
            output.index("p.x:"),
            output.index("p.y:"),
            output.index("p.nothing:"),
            output.index("p.callback:"),
        ]
        check(positions == sorted(positions), "member order is not stable")
        check("Traceback (most recent call last)" not in output, "plugin leaked a traceback")

        error_cases = [
            ("biu print p.sum", "没有可见数据成员"),
            ("biu print p.missing", "没有可见数据成员"),
            ("biu print p.x.y", "只支持一级成员路径"),
            ("biu print n.x", "不是可查看成员的用户 class 实例"),
            ("biu members n", "不是可查看成员的用户 class 实例"),
            ("biu members p.x", "只支持词法变量名"),
        ]
        for command, expected in error_cases:
            error_output = run_lldb(
                lldb,
                plugin,
                directory,
                [
                    target(directory / "member"),
                    import_plugin(plugin),
                    "breakpoint set --file member.biu --line 23",
                    "run",
                    command,
                ],
            )
            check(expected in error_output, "missing error for %r" % command)
            check("Traceback (most recent call last)" not in error_output,
                  "plugin leaked a traceback for %r" % command)


def test_dependency_metadata(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-dep-") as temp:
        directory = Path(temp)
        write(directory / "package.yaml", "name: pkg\n")
        write(
            directory / "sub.biu",
            "def helper(x: Any) -> Any:\n"
            "    let y: Any = x\n"
            "    return y\n",
        )
        write(directory / "main.biu", "import ROOT.sub\nsub.helper(3)\n")
        build(biu, directory, "main.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file sub.biu --line 3",
                "run",
                "biu frames",
                "biu vars",
                "biu print x",
            ],
        )
        check("biu_def$pkg.sub$helper$0" in output, "dependency helper frame missing")
        check("biu_module$init$pkg.main" in output, "entry module frame missing")
        check("x: builtin.Any = 3" in output, "dependency function parameter missing")
        check("y: builtin.Any = 3" in output, "dependency function local missing")


def test_service_frames_scopes(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-service-frames-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 8",
                "run",
                "biu vars",
                "script import biu_lldb, json; "
                "fs=biu_lldb.debug_frames(); "
                "sel=[f for f in fs if f[\"selected\"]][0]; "
                "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
                "vs=[v for s in sc for v in biu_lldb.debug_variables(s[\"variablesReference\"])]; "
                "print(\"SERVICE_FRAMES \" + json.dumps(fs)); "
                "print(\"SERVICE_SCOPES \" + json.dumps(sc)); "
                "print(\"SERVICE_VARS \" + json.dumps(vs)); "
                "print(\"SERVICE_VERSION \" + json.dumps(biu_lldb.DEBUGGER_SERVICE_VERSION))",
            ],
        )
        frames = json_line(output, "SERVICE_FRAMES ")
        scopes = json_line(output, "SERVICE_SCOPES ")
        variables = json_line(output, "SERVICE_VARS ")
        version = json_line(output, "SERVICE_VERSION ")
        check(
            [frame["name"] for frame in frames] == [
                "biu_def$.demo$inner$0",
                "biu_def$.demo$outer$0",
                "biu_module$init$.demo",
            ],
            "service language frames missing or contain runtime C frames",
        )
        check("biu_call" not in output, "service output leaked biu_call")
        check("run_module_impl" not in output, "service output leaked run_module_impl")
        check(frames[0]["selected"] is True, "inner frame is not selected")
        check(frames[0]["source"]["name"] == "demo.biu", "frame source missing")
        check(frames[0]["line"] == 8, "frame line missing")
        check([scope["name"] for scope in scopes] == ["Locals", "Closure"],
              "service scopes are not Locals/Closure")
        check(all(scope["variablesReference"] > 0 for scope in scopes),
              "scope reference is missing")
        check(scopes[0]["frameId"] == frames[0]["id"], "scope frame id mismatch")
        check(
            [variable["name"] for variable in variables] == [
                "local_text", "captured", "g", "big", "nothing", "outer",
            ],
            "service variable set differs from biu vars",
        )
        for variable in variables:
            line = "%s: %s = %s" % (variable["name"], variable["type"], variable["value"])
            check(line in output, "service variable differs from biu vars: %r" % line)
        check(version == 1, "service version is not 1")
        check("Traceback (most recent call last)" not in output,
              "service query leaked a traceback")


def test_service_selected_outer_frame(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-service-outer-") as temp:
        directory = Path(temp)
        write_core_program(directory)
        build(biu, directory, "demo.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 8",
                "run",
                select_frame_command("outer"),
                "script import biu_lldb, json; "
                "fs=biu_lldb.debug_frames(); "
                "sel=[f for f in fs if f[\"selected\"]][0]; "
                "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
                "vs=[v for s in sc for v in biu_lldb.debug_variables(s[\"variablesReference\"])]; "
                "print(\"SERVICE_OUTER_FRAME \" + json.dumps(sel)); "
                "print(\"SERVICE_OUTER_VARS \" + json.dumps(vs))",
            ],
        )
        frame = json_line(output, "SERVICE_OUTER_FRAME ")
        variables = json_line(output, "SERVICE_OUTER_VARS ")
        check("outer" in frame["name"], "outer frame was not selected by service")
        names = [variable["name"] for variable in variables]
        check("n" in names and "captured" in names,
              "outer frame service variables missing")
        check("local_text" not in names,
              "inner frame local leaked into selected outer frame service")
        check("Traceback (most recent call last)" not in output,
              "selected outer frame service leaked a traceback")


def test_service_scope_shadowing(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-service-scope-") as temp:
        directory = Path(temp)
        write(
            directory / "demo.biu",
            "let g: Any = 1\n"
            "def f() -> Any:\n"
            "    let g: Any = 2\n"
            "    if True:\n"
            "        let inner: Any = 3\n"
            "        let y: Any = inner\n"
            "    let z: Any = g\n"
            "    return z\n"
            "f()\n",
        )
        build(biu, directory, "demo.biu")
        inside = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 6",
                "run",
                "script import biu_lldb, json; "
                "fs=biu_lldb.debug_frames(); "
                "sel=[f for f in fs if f[\"selected\"]][0]; "
                "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
                "det=[[s[\"name\"], biu_lldb.debug_variables(s[\"variablesReference\"])] for s in sc]; "
                "print(\"SERVICE_SCOPE \" + json.dumps(det))",
            ],
        )
        scopes = dict(json_line(inside, "SERVICE_SCOPE "))
        locals_by_name = {v["name"]: v for v in scopes["Locals"]}
        closure_by_name = {v["name"]: v for v in scopes["Closure"]}
        check(locals_by_name.get("g", {}).get("value") == "2",
              "service did not resolve shadowing local g")
        check(locals_by_name.get("inner", {}).get("value") == "3",
              "service omitted nested scope variable inner")
        check("g" not in closure_by_name and "inner" not in closure_by_name,
              "shadowed names leaked into service Closure scope")

        after = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file demo.biu --line 7",
                "run",
                "script import biu_lldb, json; "
                "fs=biu_lldb.debug_frames(); "
                "sel=[f for f in fs if f[\"selected\"]][0]; "
                "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
                "det=[[s[\"name\"], biu_lldb.debug_variables(s[\"variablesReference\"])] for s in sc]; "
                "print(\"SERVICE_SCOPE \" + json.dumps(det))",
            ],
        )
        scopes = dict(json_line(after, "SERVICE_SCOPE "))
        names = [v["name"] for v in scopes["Locals"]]
        check("g" in names, "local g missing after nested scope")
        check("inner" not in names, "inactive nested scope variable leaked into service")


def test_service_class_children(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-service-class-") as temp:
        directory = Path(temp)
        write(
            directory / "nested.biu",
            "class Inner:\n"
            "    let x: Int = 5\n"
            "    let none: None = None\n"
            "    def inner_method() -> Int:\n"
            "        return 0\n"
            "class Outer:\n"
            "    let inner: Inner = Inner()\n"
            "    let count: Int = 7\n"
            "    let text: Str = \"hi\"\n"
            "    def outer_method() -> Int:\n"
            "        return 0\n"
            "let o: Outer = Outer()\n"
            "let n: Int = 3\n"
            "o\n",
        )
        build(biu, directory, "nested.biu")
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file nested.biu --line 14",
                "run",
                "script import biu_lldb, json; "
                "fs=biu_lldb.debug_frames(); "
                "sel=[f for f in fs if f[\"selected\"]][0]; "
                "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
                "vs=[v for s in sc for v in biu_lldb.debug_variables(s[\"variablesReference\"])]; "
                "o=[v for v in vs if v[\"name\"]==\"o\"][0]; "
                "n=[v for v in vs if v[\"name\"]==\"n\"][0]; "
                "oc=biu_lldb.debug_children(o[\"variablesReference\"]); "
                "inner=[v for v in oc if v[\"name\"]==\"inner\"][0]; "
                "ic=biu_lldb.debug_children(inner[\"variablesReference\"]); "
                "print(\"SERVICE_CLASS_VARS \" + json.dumps(vs)); "
                "print(\"SERVICE_O \" + json.dumps(o)); "
                "print(\"SERVICE_O_CHILDREN \" + json.dumps(oc)); "
                "print(\"SERVICE_INNER \" + json.dumps(inner)); "
                "print(\"SERVICE_INNER_CHILDREN \" + json.dumps(ic)); "
                "print(\"SERVICE_N \" + json.dumps(n))",
            ],
        )
        variables = json_line(output, "SERVICE_CLASS_VARS ")
        outer = json_line(output, "SERVICE_O ")
        outer_children = json_line(output, "SERVICE_O_CHILDREN ")
        inner = json_line(output, "SERVICE_INNER ")
        inner_children = json_line(output, "SERVICE_INNER_CHILDREN ")
        number = json_line(output, "SERVICE_N ")
        check(any(variable["name"] == "o" for variable in variables),
              "class instance variable missing from service variables")
        check(outer["variablesReference"] > 0, "outer class value is not expandable")
        check("Outer" in outer["type"], "outer class type missing")
        check(
            [child["name"] for child in outer_children] == ["inner", "count", "text"],
            "outer class children do not match data fields",
        )
        outer_by_name = {child["name"]: child for child in outer_children}
        check(outer_by_name["inner"]["variablesReference"] > 0,
              "nested class field is not expandable")
        check(inner["variablesReference"] > 0, "nested class value reference missing")
        check("Inner" in inner["type"], "nested class type missing")
        check(
            [child["name"] for child in inner_children] == ["x", "none"],
            "nested class children do not match data fields",
        )
        check(
            all(child["variablesReference"] == 0 for child in inner_children),
            "scalar/None children should not be expandable",
        )
        check(
            not any(child["name"] in ("inner_method", "outer_method", "__init__")
                    for child in outer_children + inner_children),
            "methods or implicit __init__ leaked into children",
        )
        check(number["variablesReference"] == 0, "builtin.Int should not be expandable")
        check("Traceback (most recent call last)" not in output,
              "class child service query leaked a traceback")


def test_service_stale_references(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-service-stale-") as temp:
        directory = Path(temp)
        write(
            directory / "stale.biu",
            "class Box:\n"
            "    let value: Int = 1\n"
            "    def method() -> Int:\n"
            "        return 0\n"
            "def handle(b: Box) -> Any:\n"
            "    let x: Any = b\n"
            "    return x\n"
            "let box: Box = Box()\n"
            "handle(box)\n"
            "handle(box)\n",
        )
        build(biu, directory, "stale.biu")
        first_script = (
            "import biu_lldb, json; "
            "fs=biu_lldb.debug_frames(); "
            "sel=[f for f in fs if f[\"selected\"]][0]; "
            "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
            "vs=[v for s in sc for v in biu_lldb.debug_variables(s[\"variablesReference\"])]; "
            "b=[v for v in vs if v[\"name\"]==\"b\"][0]; "
            "old_frame=fs[0][\"id\"]; old_scope=sc[0][\"variablesReference\"]; "
            "old_ref=b[\"variablesReference\"]; "
            "c1=biu_lldb.debug_children(old_ref); "
            "c2=biu_lldb.debug_children(old_ref); "
            "print(\"SERVICE_B \" + json.dumps(b)); "
            "print(\"SERVICE_CHILDREN \" + json.dumps([c1, c2]))"
        )
        stale_code = (
            "import biu_lldb\n"
            "for label, call in (\n"
            "    ('frame', lambda: biu_lldb.debug_scopes(old_frame)),\n"
            "    ('scope', lambda: biu_lldb.debug_variables(old_scope)),\n"
            "    ('value', lambda: biu_lldb.debug_children(old_ref)),\n"
            "):\n"
            "    try:\n"
            "        call()\n"
            "        print('SERVICE_STALE_' + label + ' no-error')\n"
            "    except biu_lldb.BiuError as error:\n"
            "        print('SERVICE_STALE_' + label + ' ' + str(error))\n"
        )
        second_script = (
            "import biu_lldb, json; "
            "fs=biu_lldb.debug_frames(); "
            "sel=[f for f in fs if f[\"selected\"]][0]; "
            "sc=biu_lldb.debug_scopes(sel[\"id\"]); "
            "vs=[v for s in sc for v in biu_lldb.debug_variables(s[\"variablesReference\"])]; "
            "b=[v for v in vs if v[\"name\"]==\"b\"][0]; "
            "print(\"SERVICE_NEW_B \" + json.dumps(b)); "
            "print(\"SERVICE_NEW_CHILDREN \" + json.dumps("
            "biu_lldb.debug_children(b[\"variablesReference\"])))"
        )
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file stale.biu --line 6",
                "run",
                "script " + first_script,
                "continue",
                script_exec(stale_code),
                "script " + second_script,
            ],
        )
        variable = json_line(output, "SERVICE_B ")
        children = json_line(output, "SERVICE_CHILDREN ")
        check(variable["variablesReference"] > 0, "class child reference missing")
        check(children[0] == children[1],
              "same-stop repeated child expansion is not stable")
        for kind in ("frame", "scope", "value"):
            check("SERVICE_STALE_%s no-error" % kind not in output,
                  "stale %s reference was accepted" % kind)
            check("SERVICE_STALE_%s " % kind in output,
                  "missing stale %s reference diagnostic" % kind)
        check("失效" in output, "stale reference error is unclear")
        new_variable = json_line(output, "SERVICE_NEW_B ")
        new_children = json_line(output, "SERVICE_NEW_CHILDREN ")
        check(new_variable["variablesReference"] > 0,
              "new stop class reference missing")
        check([child["name"] for child in new_children] == ["value"],
              "new stop child expansion failed")
        check("Traceback (most recent call last)" not in output,
              "stale reference query leaked a traceback")


def test_service_value_tree(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-value-tree-") as temp:
        directory = Path(temp)
        source = (
            "class Base:\n"
            "    let baseValue: Int = 1\n"
            "class Box:\n"
            "    mixin(Base)\n"
            "    let value: Int = 2\n"
            "    def method() -> Int:\n"
            "        return 0\n"
            "let xs: Any = List{Int}()\n"
            "xs.push(1)\n"
            "xs.push(2)\n"
            "xs.push(3)\n"
            "let d: Any = Dict{Str, Int}()\n"
            "d.insert(\"b\", 2)\n"
            "d.insert(\"a\", 1)\n"
            "d.insert(\"c\", 3)\n"
            "let s: Any = Set{Int}()\n"
            "s.insert(9)\n"
            "s.insert(4)\n"
            "s.insert(7)\n"
            "let text: Str = \"A\u00e9\U0001F600\"\n"
            "let list_iter: Any = xs.iter()\n"
            "let dict_iter: Any = d.iter()\n"
            "let set_iter: Any = s.iter()\n"
            "let str_iter: Any = text.iter()\n"
            "let nested: Any = [xs, text]\n"
            "let cls_obj: Any = Box\n"
            "let type_obj: Any = List{Int}\n"
            "def inspect() -> Any:\n"
            "    let captured: Int = 42\n"
            "    def inner() -> Int:\n"
            "        return captured\n"
            "    let f: Any = inner\n"
            "    let box: Any = Box()\n"
            "    let bound: Any = box.method\n"
            "    return 123\n"
            "inspect()\n"
            "let after: Int = 1\n"
            "after\n"
        )
        write(directory / "tree.biu", source)
        build(biu, directory, "tree.biu")
        first_line = line_containing(source, "    return 123")
        second_line = line_containing(source, "let after: Int = 1")
        first_code = (
            "import biu_lldb, json\n"
            "fs=biu_lldb.debug_frames()\n"
            "sel=[f for f in fs if f['selected']][0]\n"
            "sc=biu_lldb.debug_scopes(sel['id'])\n"
            "vs=[v for s in sc for v in biu_lldb.debug_variables(s['variablesReference'])]\n"
            "by={v['name']:v for v in vs}\n"
            "def ch(v):\n"
            "    return biu_lldb.debug_children(v['variablesReference']) if v and v['variablesReference'] else []\n"
            "def child(v, name):\n"
            "    return next((c for c in ch(v) if c['name'] == name), None)\n"
            "names=['xs','d','s','text','list_iter','dict_iter','set_iter','str_iter','nested','cls_obj','type_obj','f','bound']\n"
            "data={'vars':{n:by.get(n) for n in names},'children':{}}\n"
            "data['children']['xs']=ch(by['xs'])\n"
            "data['children']['d']=ch(by['d'])\n"
            "data['children']['s']=ch(by['s'])\n"
            "data['children']['text']=ch(by['text'])\n"
            "li=ch(by['list_iter']); data['children']['list_iter']=li\n"
            "data['children']['list_iter_container']=ch(child(by['list_iter'],'container'))\n"
            "data['children']['dict_iter']=ch(by['dict_iter'])\n"
            "data['children']['set_iter']=ch(by['set_iter'])\n"
            "data['children']['str_iter']=ch(by['str_iter'])\n"
            "nested=ch(by['nested']); data['children']['nested']=nested\n"
            "nested0=next((c for c in nested if c['name']=='[0]'), None)\n"
            "data['children']['nested_0']=ch(nested0)\n"
            "data['children']['cls_obj']=ch(by['cls_obj'])\n"
            "data['children']['type_obj']=ch(by['type_obj'])\n"
            "f_kids=ch(by['f']); data['children']['f']=f_kids\n"
            "data['children']['f_closure']=ch(child(by['f'],'closure'))\n"
            "bound_kids=ch(by['bound']); data['children']['bound']=bound_kids\n"
            "data['children']['bound_self']=ch(child(by['bound'],'self'))\n"
            "data['repeat']={'xs':[ch(by['xs']),ch(by['xs'])],'f':[ch(by['f']),ch(by['f'])]}\n"
            "old_refs={n:by[n]['variablesReference'] for n in ['xs','d','f','bound','type_obj']}\n"
            "data['old_refs']=old_refs\n"
            "print('SERVICE_TREE ' + json.dumps(data))\n"
        )
        stale_code = (
            "import biu_lldb\n"
            "for label, ref in old_refs.items():\n"
            "    try:\n"
            "        biu_lldb.debug_children(ref)\n"
            "        print('SERVICE_STALE_' + label + ' no-error')\n"
            "    except biu_lldb.BiuError as error:\n"
            "        print('SERVICE_STALE_' + label + ' ' + str(error))\n"
        )
        output = run_lldb(
            lldb,
            plugin,
            directory,
            [
                target(directory / "debug"),
                import_plugin(plugin),
                "breakpoint set --file tree.biu --line %d" % first_line,
                "breakpoint set --file tree.biu --line %d" % second_line,
                "run",
                script_exec(first_code),
                "continue",
                script_exec(stale_code),
            ],
        )
        data = json_line(output, "SERVICE_TREE ")
        variables = data["vars"]
        children = data["children"]
        check(all(variables.get(name) is not None for name in variables),
              "service tree variable lookup failed")
        for name in ("xs", "d", "s", "text", "list_iter", "dict_iter",
                     "set_iter", "str_iter", "nested", "cls_obj", "type_obj",
                     "f", "bound"):
            check(variables[name]["variablesReference"] > 0,
                  "%s value reference missing" % name)
        check(variables["xs"]["value"].startswith("<builtin.List<builtin.Int> @"),
              "List generic type missing from value text")
        check(variables["d"]["value"].startswith(
                  "<builtin.Dict<builtin.Str, builtin.Int> @"),
              "Dict generic type missing from value text")
        check(variables["s"]["value"].startswith("<builtin.Set<builtin.Int> @"),
              "Set generic type missing from value text")
        check(variables["type_obj"]["value"].startswith("<builtin.List<builtin.Int> @"),
              "type_spec generic type missing from value text")
        check(variables["text"]["value"] == "\"A\u00e9\U0001F600\"",
              "Unicode string value text mismatch")
        check(variables["f"]["value"].startswith("<inner @ "),
              "function value summary missing")
        check(variables["bound"]["value"].startswith("<method @ "),
              "bound method value summary missing")

        xs = children["xs"]
        check([c["name"] for c in xs] == ["[0]", "[1]", "[2]"],
              "List child order mismatch")
        check([c["type"] for c in xs] == ["builtin.Int"] * 3,
              "List child types mismatch")
        check([c["value"] for c in xs] == ["1", "2", "3"],
              "List child values mismatch")

        d = children["d"]
        check([c["name"] for c in d] ==
              ["[0].key", "[0].value", "[1].key", "[1].value", "[2].key", "[2].value"],
              "Dict child order/names mismatch")
        check([c["value"] for c in d] == ["\"b\"", "2", "\"a\"", "1", "\"c\"", "3"],
              "Dict insertion order/key-value mismatch")
        check([c["type"] for c in d] ==
              ["builtin.Str", "builtin.Int", "builtin.Str", "builtin.Int",
               "builtin.Str", "builtin.Int"],
              "Dict child types mismatch")

        s = children["s"]
        check([c["name"] for c in s] == ["[0]", "[1]", "[2]"],
              "Set child names mismatch")
        check([c["value"] for c in s] == ["9", "4", "7"],
              "Set insertion order mismatch")

        text = children["text"]
        check([c["name"] for c in text] == ["[0]", "[1]", "[2]"],
              "Str child names mismatch")
        check([c["type"] for c in text] == ["builtin.Str"] * 3,
              "Str child types mismatch")
        check([c["value"] for c in text] ==
              ["\"A\"", "\"\u00e9\"", "\"\U0001F600\""],
              "Str Unicode child values mismatch")

        list_iter = children["list_iter"]
        check([c["name"] for c in list_iter] == ["container", "position"],
              "List iterator children mismatch")
        check(list_iter[0]["type"] == "builtin.List<builtin.Int>",
              "List iterator container type missing generic args")
        check(list_iter[1]["type"] == "builtin.Int" and
              list_iter[1]["value"] == "0",
              "List iterator position mismatch")
        check([c["value"] for c in children["list_iter_container"]] == ["1", "2", "3"],
              "List iterator container expansion failed")
        check([c["name"] for c in children["dict_iter"]] == ["container", "position"],
              "Dict iterator children mismatch")
        check(children["dict_iter"][0]["type"] ==
              "builtin.Dict<builtin.Str, builtin.Int>",
              "Dict iterator container type mismatch")
        check(children["dict_iter"][1]["value"] == "0",
              "Dict iterator position mismatch")
        check([c["name"] for c in children["set_iter"]] == ["container", "position"],
              "Set iterator children mismatch")
        check(children["set_iter"][0]["type"] == "builtin.Set<builtin.Int>",
              "Set iterator container type mismatch")
        check(children["set_iter"][1]["value"] == "0",
              "Set iterator position mismatch")
        check([c["name"] for c in children["str_iter"]] == ["container", "position"],
              "Str iterator children mismatch")
        check(children["str_iter"][0]["type"] == "builtin.Str",
              "Str iterator container type mismatch")
        check(children["str_iter"][1]["value"] == "0",
              "Str iterator position mismatch")

        nested = children["nested"]
        check([c["name"] for c in nested] == ["[0]", "[1]"],
              "nested List child names mismatch")
        check(nested[0]["type"] == "builtin.List<builtin.Int>",
              "nested List element type missing generic args")
        check(nested[1]["type"] == "builtin.Str",
              "nested Str element type mismatch")
        check([c["value"] for c in children["nested_0"]] == ["1", "2", "3"],
              "nested List child expansion failed")

        cls_obj = children["cls_obj"]
        check([c["name"] for c in cls_obj] == ["mixin[0]"],
              "class object children mismatch")
        check(cls_obj[0]["type"] == "type" and cls_obj[0]["value"] == "Base" and
              cls_obj[0]["variablesReference"] == 0,
              "class mixin child shape mismatch")
        type_obj = children["type_obj"]
        check([c["name"] for c in type_obj] == ["raw", "typeArg[0][0]"],
              "type_spec child names mismatch")
        check([c["value"] for c in type_obj] == ["builtin.List", "builtin.Int"],
              "type_spec raw/typeArg values mismatch")
        check(all(c["type"] == "type" and c["variablesReference"] == 0
                  for c in type_obj),
              "type_spec children should be synthetic leaves")

        f_children = children["f"]
        check([c["name"] for c in f_children] == ["closure"],
              "closure-only function children mismatch")
        f_closure = children["f_closure"]
        check([c["name"] for c in f_closure] == ["captured", "<parent>"],
              "closure capture/parent children mismatch")
        check(f_closure[0]["type"] == "builtin.Int" and
              f_closure[0]["value"] == "42",
              "closure captured binding mismatch")
        check(f_closure[1]["type"] == "closure",
              "closure parent type mismatch")
        bound_children = children["bound"]
        check([c["name"] for c in bound_children] == ["closure", "self"],
              "bound method children mismatch")
        check(bound_children[1]["type"] == "Box",
              "bound method self type mismatch")
        check([c["name"] for c in children["bound_self"]] == ["baseValue", "value"],
              "bound method self fields mismatch")
        check([c["value"] for c in children["bound_self"]] == ["1", "2"],
              "bound method self field values mismatch")

        check(data["repeat"]["xs"][0] == data["repeat"]["xs"][1],
              "same-stop List expansion is not stable")
        check(data["repeat"]["f"][0] == data["repeat"]["f"][1],
              "same-stop function expansion is not stable")
        check(all(ref > 0 for ref in data["old_refs"].values()),
              "old value reference missing")
        for label in data["old_refs"]:
            check("SERVICE_STALE_%s no-error" % label not in output,
                  "stale %s reference was accepted" % label)
            check("SERVICE_STALE_%s " % label in output,
                  "missing stale %s reference diagnostic" % label)
        check("值引用已失效" in output, "stale value reference error is unclear")
        check("Traceback (most recent call last)" not in output,
              "value tree query leaked a traceback")


def test_service_value_tree_commands(biu, lldb, plugin):
    with tempfile.TemporaryDirectory(prefix="biu-lldb-value-tree-commands-") as temp:
        directory = Path(temp)
        source = (
            "class Box:\n"
            "    let value: Int = 2\n"
            "    def method() -> Int:\n"
            "        return 0\n"
            "let xs: Any = List{Int}()\n"
            "xs.push(1)\n"
            "let type_obj: Any = List{Int}\n"
            "let text: Str = \"module\"\n"
            "let box: Any = Box()\n"
            "let cls_obj: Any = Box\n"
            "def inspect() -> Any:\n"
            "    let text: Str = \"local\"\n"
            "    let box: Any = Box()\n"
            "    return 789\n"
            "inspect()\n"
            "let after: Int = 1\n"
            "after\n"
        )
        write(directory / "commands.biu", source)
        build(biu, directory, "commands.biu")
        break_line = line_containing(source, "    return 789")
        base_commands = [
            target(directory / "debug"),
            import_plugin(plugin),
            "breakpoint set --file commands.biu --line %d" % break_line,
            "run",
        ]
        success_output = run_lldb(
            lldb,
            plugin,
            directory,
            base_commands + [
                "biu vars",
                "biu print xs",
                "biu print type_obj",
                "biu print text",
                "biu print box.value",
                "biu members box",
            ],
        )
        member_error_output = run_lldb(
            lldb, plugin, directory, base_commands + ["biu print box.missing"])
        class_only_output = run_lldb(
            lldb, plugin, directory, base_commands + ["biu members xs"])
        type_error_output = run_lldb(
            lldb, plugin, directory, base_commands + ["biu members type_obj"])
        missing_var_output = run_lldb(
            lldb, plugin, directory, base_commands + ["biu print missing"])
        check(success_output.count("xs: builtin.Any = <builtin.List<builtin.Int> @") >= 2,
              "generic List type text missing from vars/print")
        check(success_output.count(
                  "type_obj: builtin.Any = <builtin.List<builtin.Int> @") >= 2,
              "generic type_spec text missing from vars/print")
        check('text: builtin.Str = "local"' in success_output,
              "local shadowing value missing from commands")
        check('text: builtin.Str = "module"' not in success_output,
              "shadowed module variable leaked into commands")
        check("box.value: builtin.Int = 2" in success_output,
              "class member command output missing")
        check("box.method" not in success_output and
              "box.__init__" not in success_output,
              "method or implicit __init__ leaked into members")
        check("对象「box」中没有可见数据成员「missing」" in member_error_output,
              "missing class member error text changed")
        check("找不到" in missing_var_output and "missing" in missing_var_output,
              "missing variable error text changed")
        check("不是可查看成员的用户 class 实例" in class_only_output and
              "xs" in class_only_output,
              "class-only member command boundary changed for List")
        check("不是可查看成员的用户 class 实例" in type_error_output and
              "type_obj" in type_error_output,
              "class-only member command boundary changed for type_spec")
        for output in (success_output, member_error_output, class_only_output,
                       type_error_output, missing_var_output):
            check("Traceback (most recent call last)" not in output,
                  "value tree command query leaked a traceback")


def main(argv):
    if len(argv) != 4:
        print("usage: lldb_plugin_test.py <biu> <lldb> <source-dir>", file=sys.stderr)
        return 2
    biu = Path(argv[1]).resolve()
    lldb = Path(argv[2]).resolve()
    source_dir = Path(argv[3]).resolve()
    plugin = source_dir / "tools" / "lldb" / "biu_lldb.py"
    check(plugin.is_file(), "plugin not found: %s" % plugin)
    check(biu.is_file(), "compiler not found: %s" % biu)
    check(lldb.is_file(), "lldb not found: %s" % lldb)

    tests = [
        ("core commands", test_core_commands),
        ("module variables", test_module_variables),
        ("class members", test_class_members),
        ("late module binding", test_late_module_binding),
        ("selected outer frame", test_selected_outer_frame),
        ("scope filtering and shadowing", test_scope_filtering_and_shadowing),
        ("no process / non-Mobius frame", test_no_process_and_non_mobius_frame),
        ("default build error", test_default_build_has_no_metadata),
        ("dependency metadata", test_dependency_metadata),
        ("service frames and scopes", test_service_frames_scopes),
        ("service selected outer frame", test_service_selected_outer_frame),
        ("service scope shadowing", test_service_scope_shadowing),
        ("service class children", test_service_class_children),
        ("service stale references", test_service_stale_references),
        ("service value tree", test_service_value_tree),
        ("service value tree commands", test_service_value_tree_commands),
    ]
    for name, test in tests:
        print("== %s ==" % name, flush=True)
        test(biu, lldb, plugin)
        print("   PASS", flush=True)
    print("all LLDB plugin tests passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except TestFailure as error:
        print("FAIL: %s" % error, file=sys.stderr)
        sys.exit(1)
