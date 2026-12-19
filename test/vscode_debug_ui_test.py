#!/usr/bin/env python3
"""Pure-Python tests for tools/lldb/biu_codelldb_ui.py.

The tests deliberately do not import lldb or codelldb.  They use fake debugger
services and fake webviews to exercise the frame/scope/value-tree bridge, the
webview lifecycle, the ``biu ui`` command wrapper and all state transitions.
"""

import copy
import sys
from pathlib import Path

sys.dont_write_bytecode = True


class TestFailure(AssertionError):
    pass


def check(condition, message):
    if not condition:
        raise TestFailure(message)


def is_state(value, status):
    return isinstance(value, dict) and value.get("status") == status


def node(name, type_name, value, reference=0):
    return {
        "name": name,
        "type": type_name,
        "value": value,
        "variablesReference": reference,
    }


def make_fixture_service():
    service = FakeService()
    service.frames = [
        {
            "id": 1,
            "name": "biu_def$.demo$inner$0",
            "source": {"name": "demo.biu", "path": "/work/demo.biu"},
            "line": 8,
            "selected": True,
        },
        {
            "id": 2,
            "name": "biu_def$.demo$outer$0",
            "source": {"name": "demo.biu", "path": "/work/demo.biu"},
            "line": 9,
            "selected": False,
        },
        {
            "id": 3,
            "name": "biu_module$init$.demo",
            "source": {"name": "demo.biu", "path": "/work/demo.biu"},
            "line": 10,
            "selected": False,
        },
    ]
    service.scopes = {
        1: [
            {"name": "Locals", "variablesReference": 101, "frameId": 1},
            {"name": "Closure", "variablesReference": 102, "frameId": 1},
        ],
        2: [
            {"name": "Locals", "variablesReference": 201, "frameId": 2},
            {"name": "Closure", "variablesReference": 202, "frameId": 2},
        ],
        3: [
            {"name": "Locals", "variablesReference": 301, "frameId": 3},
        ],
    }
    service.variables = {
        101: [
            node("local_text", "builtin.Any", '"hi"'),
            node("xs", "builtin.List<builtin.Int>",
                 "<builtin.List<builtin.Int> @ 0x100>", 1001),
            node("d", "builtin.Dict<builtin.Str, builtin.Int>",
                 "<builtin.Dict<builtin.Str, builtin.Int> @ 0x200>", 1002),
            node("s", "builtin.Set<builtin.Int>",
                 "<builtin.Set<builtin.Int> @ 0x300>", 1003),
            node("text", "builtin.Str", '"A\u00e9\U0001F600"', 1004),
            node("list_iter", "builtin.List<builtin.Int> iterator",
                 "<iterator @ 0x400>", 1005),
            node("dict_iter", "builtin.Dict<builtin.Str, builtin.Int> iterator",
                 "<iterator @ 0x500>", 1006),
            node("set_iter", "builtin.Set<builtin.Int> iterator",
                 "<iterator @ 0x600>", 1007),
            node("str_iter", "builtin.Str iterator", "<iterator @ 0x700>", 1008),
            node("f", "function", "<function @ 0x800>", 1009),
            node("cls_obj", "builtin.Type", "<Box @ 0x900>", 1010),
            node("type_obj", "type_spec", "<builtin.List<builtin.Int>>", 1011),
            node("nested", "builtin.List<builtin.Any>",
                 "<builtin.List<builtin.Any> @ 0xa00>", 1012),
            node("bound", "function", "<bound method @ 0xb00>", 1013),
        ],
        102: [
            node("captured", "builtin.Int", "1"),
            node("g", "builtin.Any", "1"),
        ],
        201: [
            node("n", "builtin.Any", "1"),
            node("box", "Box", "<Box @ 0xc00>", 1014),
        ],
        202: [
            node("g", "builtin.Any", "1"),
        ],
        301: [
            node("g", "builtin.Any", "1"),
            node("big", "builtin.Any", "123456789012345678901234567890"),
            node("nothing", "builtin.Any", "None"),
        ],
    }
    service.children = {
        1001: [
            node("[0]", "builtin.Int", "1"),
            node("[1]", "builtin.Int", "2"),
            node("[2]", "builtin.Int", "3"),
        ],
        1002: [
            node("[0].key", "builtin.Str", '"b"'),
            node("[0].value", "builtin.Int", "2"),
            node("[1].key", "builtin.Str", '"a"'),
            node("[1].value", "builtin.Int", "1"),
            node("[2].key", "builtin.Str", '"c"'),
            node("[2].value", "builtin.Int", "3"),
        ],
        1003: [
            node("[0]", "builtin.Int", "9"),
            node("[1]", "builtin.Int", "4"),
            node("[2]", "builtin.Int", "7"),
        ],
        1004: [
            node("[0]", "builtin.Str", '"A"'),
            node("[1]", "builtin.Str", '"\u00e9"'),
            node("[2]", "builtin.Str", '"\U0001F600"'),
        ],
        1005: [
            node("container", "builtin.List<builtin.Int>",
                 "<builtin.List<builtin.Int> @ 0x100>", 1101),
            node("position", "builtin.Int", "0"),
        ],
        1101: [
            node("[0]", "builtin.Int", "1"),
            node("[1]", "builtin.Int", "2"),
            node("[2]", "builtin.Int", "3"),
        ],
        1006: [
            node("container", "builtin.Dict<builtin.Str, builtin.Int>",
                 "<builtin.Dict<builtin.Str, builtin.Int> @ 0x200>", 1102),
            node("position", "builtin.Int", "0"),
        ],
        1102: [
            node("[0].key", "builtin.Str", '"b"'),
            node("[0].value", "builtin.Int", "2"),
            node("[1].key", "builtin.Str", '"a"'),
            node("[1].value", "builtin.Int", "1"),
            node("[2].key", "builtin.Str", '"c"'),
            node("[2].value", "builtin.Int", "3"),
        ],
        1007: [
            node("container", "builtin.Set<builtin.Int>",
                 "<builtin.Set<builtin.Int> @ 0x300>", 1103),
            node("position", "builtin.Int", "0"),
        ],
        1103: [
            node("[0]", "builtin.Int", "9"),
            node("[1]", "builtin.Int", "4"),
            node("[2]", "builtin.Int", "7"),
        ],
        1008: [
            node("container", "builtin.Str", '"A\u00e9\U0001F600"', 1104),
            node("position", "builtin.Int", "0"),
        ],
        1104: [
            node("[0]", "builtin.Str", '"A"'),
            node("[1]", "builtin.Str", '"\u00e9"'),
            node("[2]", "builtin.Str", '"\U0001F600"'),
        ],
        1009: [
            node("closure", "closure", "<closure @ 0x120>", 1201),
        ],
        1201: [
            node("captured", "builtin.Int", "42"),
            node("<parent>", "closure", "<closure @ 0x121>", 1202),
        ],
        1202: [
            node("g", "builtin.Int", "1"),
        ],
        1010: [
            node("mixin[0]", "class", "<Base @ 0x130>"),
        ],
        1011: [
            node("raw", "builtin.Type", "<builtin.Int>"),
            node("typeArg[0][0]", "type_spec", "<builtin.Int>"),
        ],
        1012: [
            node("[0]", "builtin.List<builtin.Int>",
                 "<builtin.List<builtin.Int> @ 0x100>", 1001),
            node("[1]", "builtin.Str", '"A\u00e9\U0001F600"', 1004),
        ],
        1013: [
            node("closure", "closure", "<closure @ 0x120>", 1201),
            node("self", "Box", "<Box @ 0xc00>", 1014),
        ],
        1014: [
            node("x", "builtin.Int", "1"),
            node("y", "builtin.Int", "2"),
        ],
    }
    return service


def make_new_stop_service():
    service = FakeService()
    service.frames = [
        {
            "id": 10,
            "name": "biu_def$.demo$second$0",
            "source": {"name": "demo.biu", "path": "/work/demo.biu"},
            "line": 20,
            "selected": True,
        },
    ]
    service.scopes = {
        10: [
            {"name": "Locals", "variablesReference": 310, "frameId": 10},
        ],
    }
    service.variables = {
        310: [
            node("second_value", "builtin.Int", "2"),
        ],
    }
    service.children = {}
    return service


class FakeEvent:
    def __init__(self):
        self.handlers = []

    def add(self, handler):
        self.handlers.append(handler)

    def emit(self, *args):
        for handler in list(self.handlers):
            handler(*args)


class FakeWebview:
    def __init__(self, html, title):
        self.html = html
        self.title = title
        self.on_did_receive_message = FakeEvent()
        self.on_did_dispose = FakeEvent()
        self.messages = []
        self.reveal_count = 0
        self.dispose_count = 0

    def reveal(self, *args, **kwargs):
        self.reveal_count += 1

    def post_message(self, message):
        self.messages.append(message)

    def dispose(self):
        self.dispose_count += 1


class FakeResult:
    def __init__(self):
        self.errors = []

    def SetError(self, message):
        self.errors.append(message)


class FakeDebugger:
    def __init__(self, debugger_id=7):
        self._id = debugger_id
        self.commands = []

    def GetID(self):
        return self._id

    def HandleCommand(self, command):
        self.commands.append(command)


class FakeRuntime:
    def __init__(self, service=None, state="stopped", key=("pid", 1, 1)):
        self.service_value = service
        self.service_error = None
        self.service_calls = 0
        self.state_value = state
        self.key_value = key
        self.process_state_calls = 0
        self.stop_key_calls = 0
        self.create_error = None
        self.webviews = []

    def service(self):
        self.service_calls += 1
        if self.service_error is not None:
            raise self.service_error
        return self.service_value

    def process_state(self):
        self.process_state_calls += 1
        return self.state_value

    def stop_key(self):
        self.stop_key_calls += 1
        return self.key_value

    def create_webview(self, html, title):
        if self.create_error is not None:
            raise self.create_error
        webview = FakeWebview(html, title)
        self.webviews.append(webview)
        return webview


class FakeService:
    def __init__(self):
        self.DEBUGGER_SERVICE_VERSION = 1
        self.frames = []
        self.scopes = {}
        self.variables = {}
        self.children = {}
        self.frames_calls = 0
        self.scopes_calls = []
        self.variables_calls = []
        self.children_calls = []
        self.errors = {}
        self.children_errors = set()

    def _maybe_raise(self, name):
        error = self.errors.get(name)
        if error is not None:
            raise error

    def debug_frames(self):
        self.frames_calls += 1
        self._maybe_raise("frames")
        return copy.deepcopy(self.frames)

    def debug_scopes(self, frame_id):
        self.scopes_calls.append(frame_id)
        self._maybe_raise("scopes")
        return copy.deepcopy(self.scopes.get(frame_id, []))

    def debug_variables(self, scope_reference):
        self.variables_calls.append(scope_reference)
        self._maybe_raise("variables")
        return copy.deepcopy(self.variables.get(scope_reference, []))

    def debug_children(self, value_reference):
        self.children_calls.append(value_reference)
        self._maybe_raise("children")
        if value_reference in self.children_errors:
            raise RuntimeError("children query failed")
        return copy.deepcopy(self.children.get(value_reference, []))


def scope_named(state, name):
    for scope in state.get("scopes", []):
        if scope.get("name") == name:
            return scope
    raise TestFailure("missing scope %r in %r" % (name, [s.get("name") for s in state.get("scopes", [])]))


def variable_named(scope, name):
    for item in scope.get("variables", []):
        if item.get("name") == name:
            return item
    raise TestFailure("missing variable %r in %r" % (name, [v.get("name") for v in scope.get("variables", [])]))


def child_named(item, name):
    for child in item.get("children", []):
        if child.get("name") == name:
            return child
    raise TestFailure("missing child %r in %r" % (name, [c.get("name") for c in item.get("children", [])]))


def test_module_does_not_require_debugger_modules(ui):
    check("lldb" not in sys.modules, "importing the UI module imported lldb")
    check("codelldb" not in sys.modules, "importing the UI module imported codelldb")


def test_webview_assets_are_self_contained(ui):
    html = ui.load_webview_html()
    check(ui.UI_SCRIPT_PLACEHOLDER not in html, "script placeholder was not removed")
    check("acquireVsCodeApi" in html, "webview script was not inlined")
    check("id=\"frames\"" in html and "id=\"scopes\"" in html,
          "webview panels are missing")
    check("<title>Mobius</title>" in html, "webview title is missing")
    check("default-src 'none'" in html, "webview CSP is missing")
    for forbidden in ("http://", "https://", "<link", "src=\""):
        check(forbidden not in html, "webview contains external resource marker %r" % forbidden)
    script = (Path(ui.__file__).resolve().parent / ui.UI_JS_NAME).read_text(encoding="utf-8")
    check("fetch(" not in script and "XMLHttpRequest" not in script,
          "webview script uses network APIs")


def test_command_registration_and_error_paths(ui):
    debugger = FakeDebugger(42)
    ui.__lldb_init_module(debugger, {})
    check(any("biu ui" in command and "cmd_ui" in command
              for command in debugger.commands),
          "biu ui command was not registered: %r" % debugger.commands)

    result = FakeResult()
    ui.cmd_ui(debugger, "unexpected", result, {})
    check(result.errors and "用法" in result.errors[-1],
          "biu ui accepted unexpected command arguments")

    class RaisingHost:
        def open(self):
            raise RuntimeError("webview factory failed")

    result = FakeResult()
    check(ui.run_ui_command(RaisingHost(), result) is False,
          "run_ui_command did not report a failure")
    check(result.errors and result.errors[-1].startswith("biu: "),
          "run_ui_command did not set an LLDB error")


def test_host_lifecycle_and_message_flow(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    host = ui.UiHost(runtime, "<html><body>Mobius</body></html>", title="Mobius")
    result = FakeResult()
    check(ui.run_ui_command(host, result) is True, "biu ui command failed")
    check(len(runtime.webviews) == 1, "webview was not created")
    webview = runtime.webviews[0]
    check(webview.title == "Mobius", "webview title mismatch")
    check("Mobius" in webview.html, "webview HTML mismatch")
    check(host.is_open, "host is not open after biu ui")
    check(webview.messages and webview.messages[-1]["status"] == "stopped",
          "initial webview state was not posted")

    host.open()
    check(len(runtime.webviews) == 1, "biu ui created a duplicate webview")
    check(webview.reveal_count == 1, "existing webview was not revealed")

    previous_messages = len(webview.messages)
    webview.on_did_receive_message.emit({"type": "refresh"})
    check(len(webview.messages) > previous_messages,
          "refresh message did not post a state")
    check(webview.messages[-1]["status"] == "stopped",
          "refresh state is not stopped")

    webview.on_did_receive_message.emit({"type": "expand", "valueReference": 1001})
    variables = scope_named(webview.messages[-1], "Locals")["variables"]
    xs = next(variable for variable in variables if variable["name"] == "xs")
    check(xs.get("expanded") is True, "expand message did not expand xs")
    check([child["name"] for child in xs.get("children", [])] == ["[0]", "[1]", "[2]"],
          "expand message returned wrong children")
    webview.on_did_receive_message.emit({"type": "collapse", "valueReference": 1001})
    variables = scope_named(webview.messages[-1], "Locals")["variables"]
    xs = next(variable for variable in variables if variable["name"] == "xs")
    check(xs.get("expanded") is False, "collapse message did not collapse xs")

    webview.on_did_dispose.emit(None)
    check(not host.is_open, "dispose callback did not clear the host")

    host.open()
    check(len(runtime.webviews) == 2, "reopening did not create a new webview")
    new_webview = runtime.webviews[1]
    new_messages = len(new_webview.messages)
    webview.on_did_receive_message.emit({"type": "refresh"})
    check(len(new_webview.messages) == new_messages,
          "message from a disposed webview reached the new webview")

    host.close()
    check(new_webview.dispose_count == 1, "close did not dispose the webview")
    check(not host.is_open, "host remained open after close")


def test_command_uses_registered_host(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    host = ui.UiHost(runtime, "<html></html>")
    debugger = FakeDebugger(99)
    ui._HOSTS[99] = host
    try:
        result = FakeResult()
        ui.cmd_ui(debugger, "", result, {})
        check(not result.errors, "cmd_ui reported an error: %r" % result.errors)
        check(len(runtime.webviews) == 1, "cmd_ui did not open the webview")
    finally:
        ui._HOSTS.pop(99, None)


def test_bridge_frames_scopes_and_outer_selection(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)

    state = bridge.refresh()
    check(state["status"] == "stopped", "initial state is not stopped")
    check([frame["name"] for frame in state["frames"]] == [
        "biu_def$.demo$inner$0",
        "biu_def$.demo$outer$0",
        "biu_module$init$.demo",
    ], "language frames are not in service order")
    check([frame["selected"] for frame in state["frames"]] == [True, False, False],
          "initial frame selection marker is wrong")
    check(state["selectedFrameId"] == 1, "initial selected frame is wrong")
    check([scope["name"] for scope in state["scopes"]] == ["Locals", "Closure"],
          "inner scopes mismatch")
    inner = scope_named(state, "Locals")
    check(variable_named(inner, "xs")["variablesReference"] == 1001,
          "inner variable reference mismatch")
    check(variable_named(scope_named(state, "Closure"), "captured")["value"] == "1",
          "closure variable mismatch")
    check(service.frames[0]["selected"] is True,
          "bridge mutated the service frame marker")

    outer = bridge.select_frame(2)
    check(outer["selectedFrameId"] == 2, "outer frame selection failed")
    check([frame["selected"] for frame in outer["frames"]] == [False, True, False],
          "selected marker did not move to outer frame")
    check(scope_named(outer, "Locals")["variables"][0]["name"] == "n",
          "outer Locals variables were not loaded")
    check(scope_named(outer, "Closure")["variables"][0]["name"] == "g",
          "outer Closure variables were not loaded")

    missing = bridge.select_frame(999)
    check(missing["status"] == "stopped" and missing["selectedFrameId"] == 2,
          "invalid frame selection changed the current frame")

    back = bridge.select_frame(1)
    check(back["selectedFrameId"] == 1, "selecting inner frame again failed")
    check(variable_named(scope_named(back, "Locals"), "xs")["name"] == "xs",
          "inner variables were not restored")


def test_bridge_value_tree_containers_and_iterators(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)

    state = bridge.refresh()
    check(service.children_calls == [], "unexpanded value tree was prefetched")
    locals_scope = scope_named(state, "Locals")
    for name, expected_type in (
        ("xs", "builtin.List<builtin.Int>"),
        ("d", "builtin.Dict<builtin.Str, builtin.Int>"),
        ("s", "builtin.Set<builtin.Int>"),
        ("text", "builtin.Str"),
        ("list_iter", "builtin.List<builtin.Int> iterator"),
        ("f", "function"),
        ("cls_obj", "builtin.Type"),
        ("type_obj", "type_spec"),
    ):
        check(variable_named(locals_scope, name)["type"] == expected_type,
              "variable type was not preserved for %s" % name)

    state = bridge.expand(1001)
    xs = variable_named(scope_named(state, "Locals"), "xs")
    check(xs["expanded"] is True, "List did not expand")
    check([child["name"] for child in xs["children"]] == ["[0]", "[1]", "[2]"],
          "List child order mismatch")
    check([child["value"] for child in xs["children"]] == ["1", "2", "3"],
          "List values mismatch")
    check(all(child["type"] == "builtin.Int" for child in xs["children"]),
          "List child types mismatch")

    state = bridge.expand(1002)
    dictionary = variable_named(scope_named(state, "Locals"), "d")
    check([child["name"] for child in dictionary["children"]] == [
        "[0].key", "[0].value", "[1].key", "[1].value", "[2].key", "[2].value",
    ], "Dict child order mismatch")
    check([child["value"] for child in dictionary["children"]] == [
        '"b"', "2", '"a"', "1", '"c"', "3",
    ], "Dict values mismatch")

    state = bridge.expand(1003)
    values = variable_named(scope_named(state, "Locals"), "s")
    check([child["value"] for child in values["children"]] == ["9", "4", "7"],
          "Set insertion order mismatch")

    state = bridge.expand(1004)
    text = variable_named(scope_named(state, "Locals"), "text")
    check([child["name"] for child in text["children"]] == ["[0]", "[1]", "[2]"],
          "Str child order mismatch")
    check([child["value"] for child in text["children"]] == ['"A"', '"\u00e9"', '"\U0001F600"'],
          "Str Unicode values mismatch")
    check(all(child["variablesReference"] == 0 for child in text["children"]),
          "Str characters should be synthetic leaves")

    state = bridge.expand(1005)
    iterator = variable_named(scope_named(state, "Locals"), "list_iter")
    check([child["name"] for child in iterator["children"]] == ["container", "position"],
          "List iterator child order mismatch")
    check(iterator["children"][0]["variablesReference"] == 1101,
          "List iterator container reference missing")
    state = bridge.expand(1101)
    iterator = variable_named(scope_named(state, "Locals"), "list_iter")
    check([child["value"] for child in iterator["children"][0]["children"]] == ["1", "2", "3"],
          "List iterator container expansion mismatch")

    for reference, type_name in (
        (1006, "builtin.Dict<builtin.Str, builtin.Int> iterator"),
        (1007, "builtin.Set<builtin.Int> iterator"),
        (1008, "builtin.Str iterator"),
    ):
        state = bridge.expand(reference)
        item = next(v for v in scope_named(state, "Locals")["variables"]
                    if v["variablesReference"] == reference)
        check(item["type"] == type_name, "iterator type mismatch for %d" % reference)
        check([child["name"] for child in item["children"]] == ["container", "position"],
              "iterator child order mismatch for %d" % reference)


def test_bridge_value_tree_functions_class_and_type_spec(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)
    bridge.refresh()

    state = bridge.expand(1009)
    function = variable_named(scope_named(state, "Locals"), "f")
    check([child["name"] for child in function["children"]] == ["closure"],
          "function closure child missing")
    state = bridge.expand(1201)
    function = variable_named(scope_named(state, "Locals"), "f")
    closure = function["children"][0]
    check([child["name"] for child in closure["children"]] == ["captured", "<parent>"],
          "closure child order mismatch")
    check(closure["children"][0]["value"] == "42", "closure capture value mismatch")
    check(closure["children"][1]["variablesReference"] == 1202,
          "closure parent reference missing")

    state = bridge.expand(1013)
    bound = variable_named(scope_named(state, "Locals"), "bound")
    check([child["name"] for child in bound["children"]] == ["closure", "self"],
          "bound function child order mismatch")
    check(bound["children"][1]["variablesReference"] == 1014,
          "bound function self reference missing")

    state = bridge.expand(1010)
    class_object = variable_named(scope_named(state, "Locals"), "cls_obj")
    check([child["name"] for child in class_object["children"]] == ["mixin[0]"],
          "class object mixin child missing")
    check(class_object["children"][0]["variablesReference"] == 0,
          "class mixin should be a synthetic leaf")
    check(class_object["children"][0]["expandable"] is False,
          "class mixin should not be expandable")

    state = bridge.expand(1011)
    type_object = variable_named(scope_named(state, "Locals"), "type_obj")
    check([child["name"] for child in type_object["children"]] == [
        "raw", "typeArg[0][0]",
    ], "type_spec child order mismatch")
    check(all(child["variablesReference"] == 0 for child in type_object["children"]),
          "type_spec raw/typeArg should be synthetic leaves")
    check(all(child["expandable"] is False for child in type_object["children"]),
          "type_spec raw/typeArg should not be expandable")

    state = bridge.expand(1012)
    nested = variable_named(scope_named(state, "Locals"), "nested")
    check([child["name"] for child in nested["children"]] == ["[0]", "[1]"],
          "nested List direct child order mismatch")


def test_bridge_value_tree_nested_on_demand(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)
    bridge.refresh()
    check(service.children_calls == [], "initial tree prefetched children")

    state = bridge.expand(1012)
    nested = variable_named(scope_named(state, "Locals"), "nested")
    check([child["name"] for child in nested["children"]] == ["[0]", "[1]"],
          "nested child order mismatch")
    check([child["variablesReference"] for child in nested["children"]] == [1001, 1004],
          "nested child references mismatch")
    check(all(not child.get("expanded") for child in nested["children"]),
          "nested children were expanded before request")
    check(service.children_calls == [1012],
          "expanding nested requested unrelated descendants")

    state = bridge.expand(1001)
    nested = variable_named(scope_named(state, "Locals"), "nested")
    list_child = nested["children"][0]
    check(list_child["expanded"] is True, "nested list child did not expand")
    check([child["value"] for child in list_child["children"]] == ["1", "2", "3"],
          "nested list expansion mismatch")
    check(service.children_calls == [1012, 1001],
          "on-demand expansion requested unexpected references")

    state = bridge.expand(0)
    check(service.children_calls == [1012, 1001],
          "expanding a synthetic leaf triggered a service query")
    check(state["status"] == "stopped", "synthetic leaf expand broke state")


def test_bridge_stop_lifecycle_and_stale_references(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)

    bridge.refresh()
    state = bridge.expand(1001)
    check(service.children_calls == [1001], "xs did not expand on demand")
    state = bridge.refresh()
    check(service.children_calls == [1001],
          "same-stop refresh queried cached children again")
    xs = variable_named(scope_named(state, "Locals"), "xs")
    check(xs["expanded"] is True, "same-stop refresh cleared expansion")
    check([child["value"] for child in xs["children"]] == ["1", "2", "3"],
          "same-stop refresh lost child data")

    runtime.state_value = "running"
    state = bridge.refresh()
    check(state["status"] == "running", "running state was not reported")
    check(state["frames"] == [] and state["scopes"] == [],
          "running state kept old frames or values")
    check(state["selectedFrameId"] is None, "running state kept a selected frame")

    runtime.state_value = "no-target"
    check(bridge.refresh()["status"] == "no-target", "no-target state missing")
    runtime.state_value = "no-process"
    check(bridge.refresh()["status"] == "no-process", "no-process state missing")

    runtime.state_value = "stopped"
    runtime.key_value = ("pid", 2, 1)
    runtime.service_value = make_new_stop_service()
    state = bridge.refresh()
    check(state["status"] == "stopped", "new stop did not load")
    check([frame["name"] for frame in state["frames"]] == ["biu_def$.demo$second$0"],
          "new stop kept old frames")
    check(state["selectedFrameId"] == 10, "new stop selected frame mismatch")
    check([var["name"] for var in scope_named(state, "Locals")["variables"]] == ["second_value"],
          "new stop kept old variables")
    check("xs" not in [var["name"] for var in scope_named(state, "Locals")["variables"]],
          "old stop values are still visible")

    previous_children = list(runtime.service_value.children_calls)
    state = bridge.expand(1001)
    check(state["status"] == "stopped", "stale expand failed current stop")
    check([var["name"] for var in scope_named(state, "Locals")["variables"]] == ["second_value"],
          "stale expand overwrote current stop values")
    check(runtime.service_value.children_calls == previous_children,
          "stale expand queried the old service")


def test_bridge_no_frames_and_query_errors(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)
    bridge.refresh()

    service.frames = []
    state = bridge.refresh()
    check(state["status"] == "no-frames", "empty frame list did not report no-frames")
    check(state["frames"] == [] and state["scopes"] == [],
          "no-frames state kept old data")

    service = make_fixture_service()
    runtime.service_value = service
    runtime.key_value = ("pid", 3, 1)
    bridge.refresh()

    service.errors["frames"] = RuntimeError("frames query failed")
    state = bridge.refresh()
    check(state["status"] == "error" and not state["fatal"],
          "frame query error did not report a non-fatal error")
    check(state["frames"] == [] and state["scopes"] == [],
          "frame query error kept stale data")
    del service.errors["frames"]
    state = bridge.refresh()
    check(state["status"] == "stopped" and state["frames"],
          "manual refresh did not recover from frame query error")

    service.errors["scopes"] = RuntimeError("scopes query failed")
    state = bridge.refresh()
    check(state["status"] == "error" and not state["fatal"],
          "scope query error did not report a non-fatal error")
    check(len(state["frames"]) == 3, "scope query error discarded current frames")
    check(state["scopes"] == [], "scope query error kept stale scopes")
    del service.errors["scopes"]
    state = bridge.refresh()
    check(state["status"] == "stopped" and state["scopes"],
          "manual refresh did not recover from scope query error")

    service.children_errors.add(1001)
    state = bridge.expand(1001)
    check(state["status"] == "error" and not state["fatal"],
          "child query error did not report a non-fatal error")
    check(state["scopes"] == [], "child query error kept stale scopes")
    check(len(state["frames"]) == 3, "child query error discarded current frames")
    service.children_errors.remove(1001)
    state = bridge.refresh()
    check(state["status"] == "stopped" and state["scopes"],
          "manual refresh did not recover from child query error")


def test_bridge_service_version_and_availability(ui):
    service = make_fixture_service()
    runtime = FakeRuntime(service)
    bridge = ui.DebugUiBridge(runtime.service, runtime)

    service.DEBUGGER_SERVICE_VERSION = 2
    state = bridge.refresh()
    check(state["status"] == "error" and state["fatal"] is True,
          "service version mismatch was not fatal")
    check(state["frames"] == [] and state["scopes"] == [],
          "version mismatch state kept data")
    check(service.frames_calls == 0,
          "version mismatch queried debug_frames")
    service.DEBUGGER_SERVICE_VERSION = 1
    state = bridge.refresh()
    check(state["status"] == "stopped" and state["frames"],
          "manual refresh did not recover after service version changed")

    runtime.service_error = RuntimeError("import failed")
    state = bridge.refresh()
    check(state["status"] == "error" and state["fatal"] is True,
          "service import failure was not fatal")
    check("import failed" in state["message"], "service import failure lost detail")
    runtime.service_error = None
    check(bridge.refresh()["status"] == "stopped",
          "manual refresh did not recover after service appeared")


def run_tests(module):
    tests = [
        ("module imports need no debugger modules",
         lambda: test_module_does_not_require_debugger_modules(module)),
        ("static webview assets are self-contained",
         lambda: test_webview_assets_are_self_contained(module)),
        ("biu ui command registration and error paths",
         lambda: test_command_registration_and_error_paths(module)),
        ("webview lifecycle and message flow",
         lambda: test_host_lifecycle_and_message_flow(module)),
        ("biu ui uses the registered host",
         lambda: test_command_uses_registered_host(module)),
        ("language frames, scopes and outer-frame selection",
         lambda: test_bridge_frames_scopes_and_outer_selection(module)),
        ("value tree containers and iterators",
         lambda: test_bridge_value_tree_containers_and_iterators(module)),
        ("value tree functions, class objects and type_spec",
         lambda: test_bridge_value_tree_functions_class_and_type_spec(module)),
        ("value tree nested on-demand expansion",
         lambda: test_bridge_value_tree_nested_on_demand(module)),
        ("stop lifecycle and stale references",
         lambda: test_bridge_stop_lifecycle_and_stale_references(module)),
        ("no frames, query errors and recovery",
         lambda: test_bridge_no_frames_and_query_errors(module)),
        ("service version and availability errors",
         lambda: test_bridge_service_version_and_availability(module)),
    ]
    failures = []
    for index, (name, test) in enumerate(tests, 1):
        try:
            test()
            print("ok %d/%d %s" % (index, len(tests), name))
        except Exception as error:
            failures.append((index, name, error))
            print("not ok %d/%d %s: %s" % (index, len(tests), name, error))
    if failures:
        raise TestFailure("%d UI test(s) failed" % len(failures))


def main():
    import importlib.util

    repository_root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else \
        Path(__file__).resolve().parents[1]
    plugin_path = repository_root / "tools" / "lldb" / "biu_codelldb_ui.py"
    spec = importlib.util.spec_from_file_location("biu_codelldb_ui", plugin_path)
    if spec is None or spec.loader is None:
        raise TestFailure("cannot load %s" % plugin_path)
    module = importlib.util.module_from_spec(spec)
    sys.modules["biu_codelldb_ui"] = module
    spec.loader.exec_module(module)
    run_tests(module)
    print("vscode_debug_ui_test: all tests passed")


if __name__ == "__main__":
    main()
