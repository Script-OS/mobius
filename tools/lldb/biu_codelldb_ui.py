"""CodeLLDB language debug view for Mobius.

The module is loaded by CodeLLDB (through the VSCode extension) after
``biu_lldb.py`` and registers the ``biu ui`` command.  It creates a CodeLLDB
webview and shows the read-only language frames, scopes, variables and value
tree returned by the structured ``biu_lldb`` service.

The bridge and host logic in this file are deliberately independent of the
``lldb`` and ``codelldb`` modules.  Those imports live only in the runtime
adapter classes, so the data/lifecycle logic can be tested with plain Python
and fake services/webviews.
"""

from __future__ import annotations

import sys
from pathlib import Path

EXPECTED_SERVICE_VERSION = 1
WEBVIEW_TITLE = "Mobius"
UI_HTML_NAME = "biu_codelldb_ui.html"
UI_JS_NAME = "biu_codelldb_ui.js"
UI_SCRIPT_PLACEHOLDER = "/*__BIU_UI_SCRIPT__*/"

_HOSTS = {}


def _text(value, fallback=""):
    if isinstance(value, str):
        return value
    if value is None:
        return fallback
    return str(value)


def _reference(value):
    if isinstance(value, bool):
        return 0
    if isinstance(value, int):
        return value if value > 0 else 0
    if isinstance(value, str):
        try:
            parsed = int(value)
        except ValueError:
            return 0
        return parsed if parsed > 0 else 0
    return 0


def _source(value):
    if not isinstance(value, dict):
        return {"name": "", "path": ""}
    return {
        "name": _text(value.get("name")),
        "path": _text(value.get("path")),
    }


class DebugUiBridge:
    """Convert the read-only LLDB service into webview state.

    The bridge never imports lldb or codelldb.  It talks to the injected
    runtime (process state / stop key / service provider) and the service
    object returned by ``service_provider``.  The service is expected to
    expose ``DEBUGGER_SERVICE_VERSION`` and the four ``debug_*`` methods.
    """

    def __init__(self, service_provider, runtime,
                 expected_version=EXPECTED_SERVICE_VERSION):
        self._service_provider = service_provider
        self._runtime = runtime
        self._expected_version = expected_version
        self._frames = []
        self._selected_frame_id = None
        self._scopes = []
        self._known_references = set()
        self._expanded_by_frame = {}
        self._children_cache_by_frame = {}
        self._stop_key = None
        self._last_state = self._make_state("loading", "正在加载 Mobius 调试视图。")

    # ---- public message API -------------------------------------------------

    def handle_message(self, message):
        try:
            if not isinstance(message, dict):
                return self._finish(self._error_state(
                    "调试面板消息格式无效。", clear_data=True))
            message_type = message.get("type")
            if message_type in ("ready", "refresh"):
                return self.refresh()
            if message_type == "selectFrame":
                return self.select_frame(message.get("frameId"))
            if message_type == "expand":
                return self.expand(message.get("valueReference"))
            if message_type == "collapse":
                return self.collapse(message.get("valueReference"))
            return self._last_state
        except Exception as error:  # keep the webview alive on unexpected data
            self._reset_all()
            return self._finish(self._error_state(
                "处理 Mobius 调试面板消息失败：%s" % error, clear_data=True))

    def refresh(self):
        try:
            service, fatal = self._check_service()
            if fatal is not None:
                self._reset_all()
                return self._finish(self._error_state(fatal, clear_data=True,
                                                       fatal=True))
            terminal = self._sync_stop(service)
            if terminal is not None:
                return terminal
            return self._load_scopes(service)
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "刷新 Mobius 调试视图失败：%s" % error, clear_data=True))

    def select_frame(self, frame_id):
        try:
            service, fatal = self._check_service()
            if fatal is not None:
                self._reset_all()
                return self._finish(self._error_state(fatal, clear_data=True,
                                                       fatal=True))
            terminal = self._sync_stop(service)
            if terminal is not None:
                return terminal
            requested = _reference(frame_id)
            current_ids = {frame["id"] for frame in self._frames}
            if requested <= 0 or requested not in current_ids:
                return self._load_scopes(service)
            if requested != self._selected_frame_id:
                self._selected_frame_id = requested
                self._scopes = []
                self._known_references = set()
            return self._load_scopes(service)
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "切换 Mobius 语言帧失败：%s" % error, clear_data=True))

    def expand(self, value_reference):
        try:
            service, fatal = self._check_service()
            if fatal is not None:
                self._reset_all()
                return self._finish(self._error_state(fatal, clear_data=True,
                                                       fatal=True))
            terminal = self._sync_stop(service)
            if terminal is not None:
                return terminal
            # Load the current top level first so a stale reference from an
            # older stop/frame is never written into the new tree.
            current = self._load_scopes(service)
            if current["status"] != "stopped":
                return current
            reference = _reference(value_reference)
            frame_id = self._selected_frame_id
            if reference <= 0 or frame_id is None:
                return current
            if reference not in self._known_references:
                return current
            expanded = self._expanded_by_frame.setdefault(frame_id, set())
            if reference in expanded:
                return current
            expanded.add(reference)
            return self._load_scopes(service)
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "展开 Mobius 变量失败：%s" % error, clear_data=True))

    def collapse(self, value_reference):
        try:
            service, fatal = self._check_service()
            if fatal is not None:
                self._reset_all()
                return self._finish(self._error_state(fatal, clear_data=True,
                                                       fatal=True))
            terminal = self._sync_stop(service)
            if terminal is not None:
                return terminal
            reference = _reference(value_reference)
            frame_id = self._selected_frame_id
            if reference > 0 and frame_id is not None:
                expanded = self._expanded_by_frame.get(frame_id)
                if expanded is not None:
                    expanded.discard(reference)
            return self._load_scopes(service)
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "折叠 Mobius 变量失败：%s" % error, clear_data=True))

    # ---- stop and service state -------------------------------------------

    def _check_service(self):
        try:
            service = self._service_provider()
        except Exception as error:
            return None, (
                "无法加载 Mobius 调试服务（biu_lldb）：%s。"
                "请确认已加载 biu_lldb.py 后重新启动调试会话，或在调试控制台重新执行 command script import。"
                % error
            )
        if service is None:
            return None, (
                "无法加载 Mobius 调试服务（biu_lldb）。"
                "请确认已加载 biu_lldb.py 后重新启动调试会话。"
            )
        version = getattr(service, "DEBUGGER_SERVICE_VERSION", None)
        if version is None:
            return None, (
                "Mobius 调试服务未提供版本信息。"
                "请更新扩展/插件后重新启动调试会话。"
            )
        if version != self._expected_version:
            return None, (
                "Mobius 调试服务版本不匹配（需要 %s，实际 %s）。"
                "请更新扩展/插件后重新启动调试会话。"
                % (self._expected_version, version)
            )
        return service, None

    def _sync_stop(self, service):
        try:
            process_state = self._runtime.process_state()
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "读取目标状态失败：%s" % error, clear_data=True))
        if process_state != "stopped":
            self._reset_all()
            status, message = self._non_stopped_status(process_state)
            return self._finish(self._make_state(status, message))
        try:
            stop_key = self._runtime.stop_key()
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "读取停点信息失败：%s" % error, clear_data=True))
        if stop_key is None:
            self._reset_all()
            return self._finish(self._error_state(
                "无法确定当前停点。", clear_data=True))
        if self._stop_key != stop_key:
            self._reset_stop_state()
            self._stop_key = stop_key
        try:
            frames = self._normalize_frames(service.debug_frames())
        except Exception as error:
            self._reset_all()
            return self._finish(self._error_state(
                "读取 Mobius 语言帧失败：%s" % error, clear_data=True))
        if not frames:
            self._frames = []
            self._selected_frame_id = None
            self._scopes = []
            self._known_references = set()
            self._expanded_by_frame = {}
            self._children_cache_by_frame = {}
            return self._finish(self._make_state(
                "no-frames", "当前停点没有 Mobius 语言帧。"))
        frame_ids = {frame["id"] for frame in frames}
        self._frames = frames
        self._expanded_by_frame = {
            frame_id: refs
            for frame_id, refs in self._expanded_by_frame.items()
            if frame_id in frame_ids
        }
        self._children_cache_by_frame = {
            frame_id: cache
            for frame_id, cache in self._children_cache_by_frame.items()
            if frame_id in frame_ids
        }
        if self._selected_frame_id not in frame_ids:
            self._selected_frame_id = next(
                (frame["id"] for frame in frames if frame["serviceSelected"]),
                frames[0]["id"])
            self._scopes = []
            self._known_references = set()
        return None

    @staticmethod
    def _non_stopped_status(process_state):
        if process_state == "running":
            return "running", "目标正在运行，等待暂停。"
        if process_state == "no-target":
            return "no-target", "没有活动的调试目标。"
        if process_state == "no-process":
            return "no-process", "目标进程尚未启动或已退出。"
        return "not-stopped", "目标未暂停（%s）。" % _text(process_state, "未知")

    def _normalize_frames(self, raw_frames):
        if not isinstance(raw_frames, list):
            raise ValueError("debug_frames 未返回列表")
        frames = []
        for raw in raw_frames:
            if not isinstance(raw, dict):
                raise ValueError("debug_frames 返回了非对象条目")
            frame_id = raw.get("id")
            if frame_id is None:
                raise ValueError("语言帧缺少 id")
            line = raw.get("line")
            frames.append({
                "id": frame_id,
                "name": _text(raw.get("name")),
                "source": _source(raw.get("source")),
                "line": line if isinstance(line, int) and not isinstance(line, bool) else 0,
                "serviceSelected": bool(raw.get("selected")),
            })
        return frames

    # ---- scopes, variables and value tree ----------------------------------

    def _load_scopes(self, service):
        frame_id = self._selected_frame_id
        if frame_id is None:
            self._scopes = []
            self._known_references = set()
            return self._finish(self._make_state(
                "no-frames", "当前停点没有 Mobius 语言帧。"))
        expanded = self._expanded_by_frame.setdefault(frame_id, set())
        children_cache = self._children_cache_by_frame.setdefault(frame_id, {})
        known = set()
        scopes = []
        try:
            raw_scopes = service.debug_scopes(frame_id)
            if not isinstance(raw_scopes, list):
                raise ValueError("debug_scopes 未返回列表")
            for raw_scope in raw_scopes:
                if not isinstance(raw_scope, dict):
                    raise ValueError("debug_scopes 返回了非对象条目")
                scope_reference = _reference(raw_scope.get("variablesReference"))
                raw_variables = (service.debug_variables(scope_reference)
                                 if scope_reference > 0 else [])
                if not isinstance(raw_variables, list):
                    raise ValueError("debug_variables 未返回列表")
                variables = []
                for raw_variable in raw_variables:
                    if not isinstance(raw_variable, dict):
                        raise ValueError("debug_variables 返回了非对象条目")
                    variables.append(self._build_node(
                        service, raw_variable, expanded, known, children_cache,
                        frozenset()))
                scopes.append({
                    "name": _text(raw_scope.get("name")),
                    "variablesReference": scope_reference,
                    "frameId": raw_scope.get("frameId"),
                    "variables": variables,
                })
        except Exception as error:
            self._scopes = []
            self._known_references = set()
            self._expanded_by_frame = {}
            self._children_cache_by_frame = {}
            return self._finish(self._error_state(
                "读取 Mobius 作用域/变量失败：%s" % error, clear_data=False))
        self._scopes = scopes
        self._known_references = known
        return self._finish(self._make_state("stopped"))

    def _build_node(self, service, raw, expanded, known, children_cache,
                    visiting):
        reference = _reference(raw.get("variablesReference"))
        node = {
            "name": _text(raw.get("name")),
            "type": _text(raw.get("type")),
            "value": _text(raw.get("value")),
            "variablesReference": reference,
            "expandable": reference > 0,
            "expanded": bool(reference > 0 and reference in expanded),
        }
        if reference > 0:
            known.add(reference)
        if not node["expanded"]:
            return node
        if reference in visiting:
            node["children"] = []
            node["cycle"] = True
            return node
        raw_children = children_cache.get(reference)
        if raw_children is None:
            raw_children = service.debug_children(reference)
            if not isinstance(raw_children, list):
                raise ValueError("debug_children 未返回列表")
            children_cache[reference] = raw_children
        children = []
        for raw_child in raw_children:
            if not isinstance(raw_child, dict):
                raise ValueError("debug_children 返回了非对象条目")
            children.append(self._build_node(
                service, raw_child, expanded, known, children_cache,
                visiting | {reference}))
        node["children"] = children
        return node

    # ---- state helpers ------------------------------------------------------

    def _make_state(self, status, message="", fatal=False):
        return {
            "status": status,
            "message": message,
            "fatal": bool(fatal),
            "frames": [
                {
                    "id": frame["id"],
                    "name": frame["name"],
                    "source": dict(frame["source"]),
                    "line": frame["line"],
                    "selected": frame["id"] == self._selected_frame_id,
                }
                for frame in self._frames
            ],
            "selectedFrameId": self._selected_frame_id,
            "scopes": self._scopes,
        }

    def _error_state(self, message, clear_data, fatal=False):
        if clear_data:
            self._reset_stop_state()
        else:
            self._scopes = []
            self._known_references = set()
            self._expanded_by_frame = {}
            self._children_cache_by_frame = {}
        return self._make_state("error", message, fatal=fatal)

    def _finish(self, state):
        self._last_state = state
        return state

    def _reset_stop_state(self):
        self._frames = []
        self._selected_frame_id = None
        self._scopes = []
        self._known_references = set()
        self._expanded_by_frame = {}
        self._children_cache_by_frame = {}
        self._stop_key = None

    def _reset_all(self):
        self._reset_stop_state()


class UiHost:
    """Own one CodeLLDB webview and its bridge.

    Creating the host does not create a webview.  ``open`` creates the webview
    on first use, focuses/reuses it afterwards, and ``close`` releases it.  A
    user closing the panel clears the host's webview reference through the
    dispose event, allowing a later ``biu ui`` to create a fresh one.
    """

    def __init__(self, runtime, html, title=WEBVIEW_TITLE):
        self._runtime = runtime
        self._html = html
        self._title = title
        self._webview = None
        self._bridge = None

    @property
    def is_open(self):
        return self._webview is not None

    def open(self):
        if self._webview is not None:
            self._webview.reveal()
            self._post_refresh()
            return
        webview = self._runtime.create_webview(self._html, self._title)
        self._webview = webview
        self._bridge = DebugUiBridge(self._runtime.service, self._runtime)
        webview.on_did_receive_message.add(
            lambda message, target=webview: self._on_message(target, message))
        webview.on_did_dispose.add(
            lambda message=None, target=webview: self._on_dispose(target, message))
        self._post_refresh()

    def close(self):
        webview = self._webview
        self._webview = None
        self._bridge = None
        if webview is not None:
            webview.dispose()

    def _on_message(self, webview, message):
        if self._webview is not webview or self._bridge is None:
            return
        try:
            state = self._bridge.handle_message(message)
        except Exception as error:  # defensive: a webview must never crash LLDB
            state = self._fallback_error(
                "处理 Mobius 调试面板消息失败：%s" % error)
        webview.post_message(state)

    def _on_dispose(self, webview, _message=None):
        if self._webview is webview:
            self._webview = None
            self._bridge = None

    def _post_refresh(self):
        if self._webview is None or self._bridge is None:
            return
        try:
            state = self._bridge.refresh()
        except Exception as error:
            state = self._fallback_error(
                "刷新 Mobius 调试视图失败：%s" % error)
        self._webview.post_message(state)

    @staticmethod
    def _fallback_error(message):
        return {
            "status": "error",
            "message": message,
            "fatal": False,
            "frames": [],
            "selectedFrameId": None,
            "scopes": [],
        }


def run_ui_command(host, result):
    """Run ``biu ui`` against a host and report failures through LLDB."""
    try:
        host.open()
    except Exception as error:
        result.SetError("biu: %s" % error)
        return False
    return True


def load_webview_html(base_directory=None):
    """Read the static HTML/JS assets and inline the script.

    CodeLLDB's webview API has no resource-root/URI helper, so the small JS
    resource is inlined into the HTML document at load time.  No network or
    external script resources are used.
    """
    directory = Path(base_directory) if base_directory is not None else \
        Path(__file__).resolve().parent
    html = (directory / UI_HTML_NAME).read_text(encoding="utf-8")
    script = (directory / UI_JS_NAME).read_text(encoding="utf-8")
    script = script.replace("</script", "<\\/script")
    if UI_SCRIPT_PLACEHOLDER in html:
        html = html.replace(UI_SCRIPT_PLACEHOLDER, script)
    else:
        html = html.replace("</body>", "<script>\n%s\n</script>\n</body>" % script)
    return html


# ---- CodeLLDB / LLDB runtime adapters ---------------------------------------


class CodeLldbRuntime:
    """Runtime adapter for a CodeLLDB debugger instance.

    Only this class touches lldb and codelldb.  The bridge/host logic above
    can be imported and tested without either module.
    """

    def __init__(self, debugger):
        self._debugger = debugger

    def create_webview(self, html, title):
        import codelldb

        return codelldb.create_webview(
            html=html,
            title=title,
            enable_scripts=True,
            retain_context_when_hidden=True,
            enable_find_widget=False,
            preserve_focus=False,
            preserve_orphaned=False,
        )

    def service(self):
        module = sys.modules.get("biu_lldb")
        if module is None:
            import biu_lldb as module
        return _LldbServiceAdapter(module, self._debugger)

    def process_state(self):
        import lldb

        target = self._debugger.GetSelectedTarget()
        if target is None or not target.IsValid():
            return "no-target"
        process = target.GetProcess()
        if process is None or not process.IsValid():
            return "no-process"
        state = process.GetState()
        if state == lldb.eStateStopped:
            return "stopped"
        if state in (lldb.eStateRunning, lldb.eStateStepping):
            return "running"
        return "not-stopped"

    def stop_key(self):
        target = self._debugger.GetSelectedTarget()
        if target is None or not target.IsValid():
            return None
        process = target.GetProcess()
        if process is None or not process.IsValid():
            return None
        thread = process.GetSelectedThread()
        thread_id = thread.GetThreadID() if thread is not None and thread.IsValid() else 0
        return (process.GetProcessID(), process.GetStopID(), thread_id)


class _LldbServiceAdapter:
    """Bind the module-level read-only service to one debugger."""

    def __init__(self, module, debugger):
        self._module = module
        self._debugger = debugger
        self.DEBUGGER_SERVICE_VERSION = getattr(
            module, "DEBUGGER_SERVICE_VERSION", None)

    def debug_frames(self):
        return self._module.debug_frames(self._debugger)

    def debug_scopes(self, frame_id):
        return self._module.debug_scopes(frame_id, self._debugger)

    def debug_variables(self, scope_reference):
        return self._module.debug_variables(scope_reference, self._debugger)

    def debug_children(self, value_reference):
        return self._module.debug_children(value_reference, self._debugger)


# ---- LLDB command entry points ---------------------------------------------


def _debugger_key(debugger):
    get_id = getattr(debugger, "GetID", None)
    if callable(get_id):
        try:
            return get_id()
        except Exception:
            pass
    return id(debugger)


def _host_for(debugger):
    key = _debugger_key(debugger)
    host = _HOSTS.get(key)
    if host is None:
        host = UiHost(CodeLldbRuntime(debugger), load_webview_html())
        _HOSTS[key] = host
    return host


def cmd_ui(debugger, command, result, internal_dict):
    if command.strip():
        result.SetError("biu: 用法：biu ui")
        return
    try:
        host = _host_for(debugger)
    except Exception as error:
        result.SetError("biu: %s" % error)
        return
    run_ui_command(host, result)


def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand(
        "command script add -o -f %s.cmd_ui -h 'Show the Mobius language debug view' biu ui"
        % __name__
    )
