"""LLDB Python plugin for Mobius debug inspection.

Load with:

    command script import /path/to/tools/lldb/biu_lldb.py

Commands:
    biu frames          list Mobius function frames in the selected thread
    biu vars            list variables visible in the selected Mobius frame
    biu print <name>    print one variable resolved by Mobius lexical order
    biu print <obj>.<m> print one data member of a class instance variable
    biu members <name>  list data members of a class instance variable

Structured Python service (loaded with the plugin; callable from LLDB, CodeLLDB
Python expressions, or a future DAP adapter):
    DEBUGGER_SERVICE_VERSION
    debug_frames() -> list[dict]
    debug_scopes(frame_id) -> list[dict]
    debug_variables(scope_reference) -> list[dict]
    debug_children(value_reference) -> list[dict]

The plugin combines the executable's embedded debug-inspection metadata with
the read-only `biu_debug_*` runtime ABI. It does not install breakpoints or
modify the target program.
"""

import json
import lldb


class BiuError(Exception):
    """User-facing plugin error."""


class VariableInfo:
    __slots__ = ("name", "type", "value")

    def __init__(self, name, type_name, value):
        self.name = name
        self.type = type_name
        self.value = value


class _FrameRecord:
    __slots__ = (
        "id",
        "frame",
        "index",
        "symbol",
        "language_index",
        "line",
        "source_name",
        "source_path",
        "runtime_frame",
        "scopes",
        "selected",
    )

    def __init__(self, frame_id, frame, index, symbol, language_index, line_entry):
        self.id = frame_id
        self.frame = frame
        self.index = index
        self.symbol = symbol
        self.language_index = language_index
        self.line = line_entry.GetLine()
        file_spec = line_entry.GetFileSpec()
        self.source_name = file_spec.GetFilename() or ""
        directory = file_spec.GetDirectory() or ""
        if directory and self.source_name:
            self.source_path = "%s/%s" % (directory, self.source_name)
        else:
            self.source_path = self.source_name
        self.runtime_frame = None
        self.scopes = None
        self.selected = False

    def to_dict(self):
        return {
            "id": self.id,
            "name": self.symbol,
            "source": {"name": self.source_name, "path": self.source_path},
            "line": self.line,
            "selected": self.selected,
        }


class _ScopeRecord:
    __slots__ = ("id", "frame", "kind", "descriptors", "variables", "by_name")

    def __init__(self, scope_id, frame, kind, descriptors):
        self.id = scope_id
        self.frame = frame
        self.kind = kind
        self.descriptors = descriptors
        self.variables = None
        self.by_name = {}

    def display_name(self):
        return "Locals" if self.kind == "locals" else "Closure"

    def to_dict(self):
        return {
            "name": self.display_name(),
            "variablesReference": self.id,
            "frameId": self.frame.id,
        }


class _VariableRecord:
    __slots__ = ("name", "type", "value", "value_ptr", "value_reference", "desc")

    def __init__(self, name, type_name, value, value_ptr, value_reference, desc=0):
        self.name = name
        self.type = type_name
        self.value = value
        self.value_ptr = value_ptr
        self.value_reference = value_reference
        self.desc = desc

    def to_dict(self):
        return {
            "name": self.name,
            "type": self.type,
            "value": self.value,
            "variablesReference": self.value_reference,
        }


class _ValueRecord:
    __slots__ = ("id", "value_ptr", "children", "member_children", "by_name")

    def __init__(self, value_id, value_ptr):
        self.id = value_id
        self.value_ptr = value_ptr
        self.children = None
        self.member_children = None
        self.by_name = {}


_METADATA_VERSION = 1
DEBUGGER_SERVICE_VERSION = 1
_METADATA_CACHE = {}
_METADATA_MAX_BYTES = 64 * 1024 * 1024
_PLUGIN_DEBUGGER = None
_SERVICE = None


def _is_valid(obj):
    return obj is not None and obj.IsValid()


def _metadata_cache_key(target):
    # SBTarget 没有 UUID 访问器；可执行路径在当前会话里稳定标识目标。
    return target.GetExecutable().fullpath


def _read_cstring(process, address):
    if address == 0:
        return ""
    data = bytearray()
    while len(data) < _METADATA_MAX_BYTES:
        error = lldb.SBError()
        chunk = process.ReadMemory(address + len(data), 4096, error)
        if error.Fail() or not chunk:
            raise BiuError("无法读取目标进程调试字符串（地址 0x%x）" % (address + len(data)))
        nul = chunk.find(b"\0")
        if nul >= 0:
            data.extend(chunk[:nul])
            return data.decode("utf-8")
        data.extend(chunk)
    raise BiuError("调试字符串过长")


def _load_metadata(target, process):
    key = _metadata_cache_key(target)
    if key in _METADATA_CACHE:
        return _METADATA_CACHE[key]

    symbols = target.FindSymbols("biu_debug_metadata")
    if symbols.GetSize() == 0:
        raise BiuError("目标没有调试检查 metadata（请用 `biu build -g` 构建）")
    symbol = symbols.GetContextAtIndex(0).GetSymbol()
    address = symbol.GetStartAddress().GetLoadAddress(target)
    if address == lldb.LLDB_INVALID_ADDRESS or address == 0:
        raise BiuError("无法定位 biu_debug_metadata 符号")
    text = _read_cstring(process, address)
    try:
        document = json.loads(text)
    except ValueError as error:
        raise BiuError("调试检查 metadata 不是合法 JSON：%s" % error)
    if not isinstance(document, dict):
        raise BiuError("调试检查 metadata 顶层不是 JSON 对象")
    version = document.get("version")
    if version != _METADATA_VERSION:
        raise BiuError("不支持的调试检查 metadata 版本：%r" % (version,))
    raw_functions = document.get("functions")
    if not isinstance(raw_functions, list):
        raise BiuError("调试检查 metadata 缺少 functions 数组")
    functions = {}
    for raw in raw_functions:
        if not isinstance(raw, dict):
            raise BiuError("调试检查 metadata 的 functions 元素不是对象")
        symbol_name = raw.get("symbol")
        if not isinstance(symbol_name, str) or not symbol_name:
            raise BiuError("调试检查 metadata 的函数缺少 symbol")
        scopes = raw.get("scopes")
        if not isinstance(scopes, list):
            raise BiuError("调试检查 metadata 的函数 %s 缺少 scopes" % symbol_name)
        for scope in scopes:
            if not isinstance(scope, dict):
                raise BiuError("调试检查 metadata 的 scope 不是对象")
            if not isinstance(scope.get("startLine"), int) or not isinstance(scope.get("endLine"), int):
                raise BiuError("调试检查 metadata 的 scope 缺少行范围")
            if not isinstance(scope.get("parent"), int):
                raise BiuError("调试检查 metadata 的 scope 缺少 parent")
            slots = scope.get("frameSlots")
            if not isinstance(slots, list) or any(not isinstance(slot, int) for slot in slots):
                raise BiuError("调试检查 metadata 的 scope 缺少 frameSlots")
        if not isinstance(raw.get("frameVarBase"), int) or not isinstance(raw.get("debugClosureSlot"), int):
            raise BiuError("调试检查 metadata 的函数 %s 缺少槽位字段" % symbol_name)
        functions[symbol_name] = raw
    _METADATA_CACHE[key] = functions
    return functions


class BiuContext:
    def __init__(self, debugger):
        self.target = debugger.GetSelectedTarget()
        if not _is_valid(self.target):
            raise BiuError("没有活动目标")
        self.process = self.target.GetProcess()
        if not _is_valid(self.process):
            raise BiuError("没有活动进程（请先运行/附加并暂停目标）")
        if self.process.GetState() != lldb.eStateStopped:
            raise BiuError("目标进程未暂停（请先在断点或暂停处停止）")
        self.thread = self.process.GetSelectedThread()
        if not _is_valid(self.thread):
            raise BiuError("没有选中的线程")
        self.frame = self.thread.GetSelectedFrame()
        if not _is_valid(self.frame):
            raise BiuError("没有选中的栈帧")
        self.functions = _load_metadata(self.target, self.process)

    def stop_key(self):
        """Identify a stopped target/thread state for service references."""
        return (self.process.GetProcessID(), self.process.GetStopID(),
                self.thread.GetThreadID())

    # ---- 表达式调用（通过函数指针 cast 避免依赖运行库源码调试信息）----
    def _evaluate(self, expression):
        value = self.frame.EvaluateExpression(expression)
        error = value.GetError()
        if not error.Success():
            message = error.GetCString()
            raise BiuError("运行时调试调用失败：%s" % (message or expression))
        return value.GetValueAsUnsigned()

    def _runtime_noargs(self, name):
        return self._evaluate("((unsigned long long (*)(void))%s)()" % name)

    def _runtime_ptr(self, name, argument):
        return self._evaluate("((unsigned long long (*)(void *))%s)((void *)0x%x)" %
                              (name, argument))

    def _runtime_ptr_u64(self, name, pointer, argument):
        return self._evaluate(
            "((unsigned long long (*)(void *, unsigned long long))%s)((void *)0x%x, %dULL)" %
            (name, pointer, argument))

    def _runtime_ptr_int(self, name, argument):
        return self._evaluate("((int (*)(void *))%s)((void *)0x%x)" %
                              (name, argument))

    def _runtime_text(self, name, pointer):
        address = self._runtime_ptr(name, pointer)
        return _read_cstring(self.process, address)

    def _runtime_text_u64(self, name, pointer, argument):
        address = self._runtime_ptr_u64(name, pointer, argument)
        return _read_cstring(self.process, address)

    # ---- metadata / 栈帧识别 ----
    def metadata_symbol_for_frame(self, frame):
        if not _is_valid(frame):
            return None
        candidates = []
        try:
            candidates.append(frame.GetFunctionName())
        except Exception:
            pass
        try:
            symbol = frame.GetSymbol()
            if _is_valid(symbol):
                candidates.append(symbol.GetName())
        except Exception:
            pass
        try:
            candidates.append(frame.GetDisplayFunctionName())
        except Exception:
            pass
        for name in candidates:
            if name and name in self.functions:
                return name
        return None

    def _selected_symbol_and_count(self):
        selected_id = self.frame.GetFrameID()
        count = 0
        selected_symbol = None
        for index in range(self.thread.GetNumFrames()):
            frame = self.thread.GetFrameAtIndex(index)
            symbol = self.metadata_symbol_for_frame(frame)
            if symbol is not None:
                count += 1
            if frame.GetFrameID() == selected_id:
                selected_symbol = symbol
                break
        if selected_symbol is None:
            raise BiuError("当前选中的帧不是 Mobius 帧（可用 `biu frames` 查看）")
        return selected_symbol, count

    def language_frames(self):
        """Return Mobius frames in the selected thread, innermost first."""
        result = []
        for index in range(self.thread.GetNumFrames()):
            frame = self.thread.GetFrameAtIndex(index)
            symbol = self.metadata_symbol_for_frame(frame)
            if symbol is None:
                continue
            result.append((index, frame, symbol, frame.GetLineEntry()))
        return result

    def selected_runtime_frame(self):
        symbol, count = self._selected_symbol_and_count()
        current = self._runtime_noargs("biu_debug_current_frame")
        if current == 0:
            raise BiuError("目标当前没有活动的 Mobius 运行时帧")
        for _ in range(count - 1):
            current = self._runtime_ptr("biu_debug_parent_frame", current)
            if current == 0:
                raise BiuError("无法把选中的 Mobius 帧映射到运行时帧（调试帧未登记或栈帧不匹配）")
        return symbol, current

    def current_line(self):
        line_entry = self.frame.GetLineEntry()
        line = line_entry.GetLine()
        if line <= 0:
            raise BiuError("当前 Mobius 帧没有源码行信息")
        return line

    # ---- 作用域 / 变量读取 ----
    def _active_scopes(self, function, line):
        scopes = function.get("scopes", [])
        depths = {}
        for index in range(len(scopes)):
            depth = 0
            parent = scopes[index].get("parent", -1)
            seen = set()
            while isinstance(parent, int) and parent >= 0 and parent < len(scopes) and parent not in seen:
                seen.add(parent)
                depth += 1
                parent = scopes[parent].get("parent", -1)
            depths[index] = depth
        active = []
        for index, scope in enumerate(scopes):
            if scope["startLine"] <= line <= scope["endLine"]:
                active.append((depths[index], index, scope))
        active.sort(key=lambda item: (-item[0], item[1]))
        return [item[2] for item in active]

    def _variable_info(self, variable_desc):
        if variable_desc == 0:
            return None
        name = self._runtime_text("biu_debug_var_name", variable_desc)
        if not name:
            return None
        type_name = self._runtime_text("biu_debug_var_type", variable_desc)
        value = self._runtime_text("biu_debug_var_value", variable_desc)
        return VariableInfo(name, type_name or "?", value)

    def _closure_descriptors(self, function, runtime_frame):
        own_closure = self._runtime_ptr("biu_debug_frame_closure", runtime_frame)
        definition_closure = self._runtime_ptr_u64(
            "biu_debug_frame_definition_closure", runtime_frame,
            function.get("debugClosureSlot", 0))
        closure = own_closure if own_closure != 0 else definition_closure
        descriptors = []
        guard = 0
        while closure != 0 and guard < 1024:
            count = self._runtime_ptr("biu_debug_closure_var_count", closure)
            for index in range(count):
                desc = self._runtime_ptr_u64("biu_debug_closure_var_desc", closure, index)
                if desc != 0:
                    descriptors.append(desc)
            closure = self._runtime_ptr("biu_debug_closure_parent", closure)
            guard += 1
        return descriptors

    def _closure_variables(self, function, runtime_frame):
        variables = []
        for desc in self._closure_descriptors(function, runtime_frame):
            info = self._variable_info(desc)
            if info is not None:
                variables.append(info)
        return variables

    def local_variable_descriptors(self, function, line, runtime_frame):
        result = []
        seen = set()
        for scope in self._active_scopes(function, line):
            for slot in scope.get("frameSlots", []):
                desc = self._runtime_ptr_u64("biu_debug_frame_var_desc", runtime_frame, slot)
                info = self._variable_info(desc)
                if info is not None and info.name not in seen:
                    seen.add(info.name)
                    result.append((desc, info))
        return result

    def closure_variable_descriptors(self, function, runtime_frame, excluded_names=None):
        result = []
        seen = set(excluded_names or ())
        for desc in self._closure_descriptors(function, runtime_frame):
            info = self._variable_info(desc)
            if info is not None and info.name not in seen:
                seen.add(info.name)
                result.append((desc, info))
        return result

    def visible_variables(self, function, line, runtime_frame):
        locals = self.local_variable_descriptors(function, line, runtime_frame)
        closure = self.closure_variable_descriptors(
            function, runtime_frame, {info.name for _, info in locals})
        return [info for _, info in locals] + [info for _, info in closure]

    def _find_variable(self, function, line, runtime_frame, name):
        for scope in self._active_scopes(function, line):
            for slot in scope.get("frameSlots", []):
                desc = self._runtime_ptr_u64("biu_debug_frame_var_desc", runtime_frame, slot)
                info = self._variable_info(desc)
                if info is not None and info.name == name:
                    return desc, info
        for desc in self._closure_descriptors(function, runtime_frame):
            info = self._variable_info(desc)
            if info is not None and info.name == name:
                return desc, info
        return 0, None

    def find_variable(self, function, line, runtime_frame, name):
        return self._find_variable(function, line, runtime_frame, name)[1]

    def find_variable_desc(self, function, line, runtime_frame, name):
        return self._find_variable(function, line, runtime_frame, name)[0]

    # ---- class 实例数据成员 ----
    def variable_value_ptr(self, variable_desc):
        return self._runtime_ptr("biu_debug_var_value_ptr", variable_desc)

    def member_variables(self, base_name, value):
        if self._runtime_ptr_int("biu_debug_member_supported", value) == 0:
            raise BiuError("变量「%s」的值不是可查看成员的用户 class 实例" % base_name)
        count = self._runtime_ptr("biu_debug_member_count", value)
        result = []
        for index in range(count):
            name = self._runtime_text_u64("biu_debug_member_name", value, index)
            if not name:
                continue
            type_name = self._runtime_text_u64("biu_debug_member_type", value, index)
            member_value = self._runtime_text_u64("biu_debug_member_value", value, index)
            result.append(VariableInfo("%s.%s" % (base_name, name),
                                       type_name or "?", member_value))
        return result

    def mobius_frames(self):
        selected_id = self.frame.GetFrameID()
        lines = []
        for index in range(self.thread.GetNumFrames()):
            frame = self.thread.GetFrameAtIndex(index)
            symbol = self.metadata_symbol_for_frame(frame)
            if symbol is None:
                continue
            marker = "*" if frame.GetFrameID() == selected_id else " "
            location = ""
            line_entry = frame.GetLineEntry()
            filename = line_entry.GetFileSpec().GetFilename()
            line = line_entry.GetLine()
            if filename and line > 0:
                location = " at %s:%d" % (filename, line)
            lines.append("%s #%d %s%s" % (marker, index, symbol, location))
        return lines


class _DebuggerService:
    """Structured Mobius debugger service shared by commands and Python callers."""

    def __init__(self):
        self._stop_key = None
        self._next_id = 1
        self._references = {}
        self._value_references = {}
        self._frames_by_lldb_id = {}

    def _reset(self, key):
        self._stop_key = key
        self._references.clear()
        self._value_references.clear()
        self._frames_by_lldb_id.clear()

    def _new_id(self):
        result = self._next_id
        self._next_id += 1
        return result

    def _context(self, debugger):
        context = BiuContext(debugger)
        key = context.stop_key()
        if key != self._stop_key:
            self._reset(key)
        return context

    def _collect_frames(self, context):
        selected_id = context.frame.GetFrameID()
        records = []
        for language_index, (index, frame, symbol, line_entry) in enumerate(
                context.language_frames()):
            lldb_frame_id = frame.GetFrameID()
            record = self._frames_by_lldb_id.get(lldb_frame_id)
            if record is None:
                record = _FrameRecord(self._new_id(), frame, index, symbol,
                                      language_index, line_entry)
                self._frames_by_lldb_id[lldb_frame_id] = record
                self._references[record.id] = record
            else:
                record.index = index
                record.language_index = language_index
            record.selected = lldb_frame_id == selected_id
            records.append(record)
        return records

    def frame_records(self, debugger):
        return self._collect_frames(self._context(debugger))

    def public_frames(self, debugger):
        return [record.to_dict() for record in self.frame_records(debugger)]

    def _selected_frame_record(self, debugger):
        context = self._context(debugger)
        records = self._collect_frames(context)
        for record in records:
            if record.selected:
                return context, record
        raise BiuError("当前选中的帧不是 Mobius 帧（可用 `biu frames` 查看）")

    def selected_scopes(self, debugger):
        context, record = self._selected_frame_record(debugger)
        return self._build_scopes(context, record)

    def _runtime_frame_for(self, context, record):
        if record.runtime_frame is not None:
            return record.runtime_frame
        current = context._runtime_noargs("biu_debug_current_frame")
        if current == 0:
            raise BiuError("目标当前没有活动的 Mobius 运行时帧")
        for _ in range(record.language_index):
            current = context._runtime_ptr("biu_debug_parent_frame", current)
            if current == 0:
                raise BiuError("无法把选中的 Mobius 帧映射到运行时帧（调试帧未登记或栈帧不匹配）")
        record.runtime_frame = current
        return current

    def _build_scopes(self, context, record):
        if record.scopes is not None:
            return list(record.scopes)
        if record.line <= 0:
            raise BiuError("当前 Mobius 帧没有源码行信息")
        function = context.functions[record.symbol]
        runtime_frame = self._runtime_frame_for(context, record)
        locals_descriptors = context.local_variable_descriptors(
            function, record.line, runtime_frame)
        excluded = {info.name for _, info in locals_descriptors}
        closure_descriptors = context.closure_variable_descriptors(
            function, runtime_frame, excluded)
        scopes = []
        locals_scope = _ScopeRecord(self._new_id(), record, "locals", locals_descriptors)
        self._references[locals_scope.id] = locals_scope
        scopes.append(locals_scope)
        if closure_descriptors:
            closure_scope = _ScopeRecord(self._new_id(), record, "closure",
                                         closure_descriptors)
            self._references[closure_scope.id] = closure_scope
            scopes.append(closure_scope)
        record.scopes = scopes
        return list(scopes)

    def scopes(self, debugger, frame_id):
        context = self._context(debugger)
        record = self._references.get(frame_id)
        if not isinstance(record, _FrameRecord):
            raise BiuError("帧引用已失效或不存在（请重新查询 debug_frames）")
        return self._build_scopes(context, record)

    def _has_children(self, context, value_ptr):
        if value_ptr == 0:
            return False
        return context._runtime_ptr("biu_debug_value_has_children", value_ptr) > 0

    def _ensure_value_record(self, value_ptr):
        record = self._value_references.get(value_ptr)
        if record is None:
            record = _ValueRecord(self._new_id(), value_ptr)
            self._value_references[value_ptr] = record
            self._references[record.id] = record
        return record

    def _value_reference(self, value_ptr):
        if value_ptr == 0:
            return 0
        return self._ensure_value_record(value_ptr).id

    def _variables(self, context, scope):
        if scope.variables is not None:
            return scope.variables
        variables = []
        for desc, info in scope.descriptors:
            value_ptr = context.variable_value_ptr(desc)
            value_ref = (self._value_reference(value_ptr)
                         if self._has_children(context, value_ptr) else 0)
            variables.append(_VariableRecord(info.name, info.type, info.value,
                                              value_ptr, value_ref, desc))
        scope.variables = variables
        scope.by_name = {variable.name: variable for variable in variables}
        return variables

    def variables(self, debugger, scope):
        return self._variables(self._context(debugger), scope)

    def variables_by_reference(self, debugger, scope_reference):
        context = self._context(debugger)
        scope = self._references.get(scope_reference)
        if not isinstance(scope, _ScopeRecord):
            raise BiuError("作用域引用已失效或不存在（目标可能已继续运行或线程已切换）")
        return self._variables(context, scope)

    def _children(self, context, value_record):
        if value_record.children is not None:
            return value_record.children
        value = value_record.value_ptr
        count = context._runtime_ptr("biu_debug_value_child_count", value)
        children = []
        for index in range(count):
            name = context._runtime_text_u64("biu_debug_value_child_name", value, index)
            if not name:
                continue
            type_name = (context._runtime_text_u64("biu_debug_value_child_type", value, index)
                         or "?")
            child_value = context._runtime_text_u64(
                "biu_debug_value_child_value", value, index)
            child_ptr = context._runtime_ptr_u64(
                "biu_debug_value_child_value_ptr", value, index)
            value_ref = (self._value_reference(child_ptr)
                         if self._has_children(context, child_ptr) else 0)
            children.append(_VariableRecord(name, type_name, child_value,
                                            child_ptr, value_ref))
        value_record.children = children
        value_record.by_name = {child.name: child for child in children}
        return children

    def _member_children(self, context, value_record):
        """Class-only member command path; commands must not see generic container children."""
        if value_record.member_children is not None:
            return value_record.member_children
        value = value_record.value_ptr
        count = context._runtime_ptr("biu_debug_member_count", value)
        children = []
        for index in range(count):
            name = context._runtime_text_u64("biu_debug_member_name", value, index)
            if not name:
                continue
            type_name = (context._runtime_text_u64("biu_debug_member_type", value, index)
                         or "?")
            member_value = context._runtime_text_u64(
                "biu_debug_member_value", value, index)
            child_ptr = context._runtime_ptr_u64(
                "biu_debug_member_value_ptr", value, index)
            value_ref = (self._value_reference(child_ptr)
                         if self._has_children(context, child_ptr) else 0)
            children.append(_VariableRecord(name, type_name, member_value,
                                            child_ptr, value_ref))
        value_record.member_children = children
        return children

    def children_by_reference(self, debugger, value_reference):
        context = self._context(debugger)
        record = self._references.get(value_reference)
        if not isinstance(record, _ValueRecord):
            raise BiuError("值引用已失效或不存在（目标可能已继续运行或线程已切换）")
        return self._children(context, record)

    def member_children(self, debugger, variable, base_name):
        context = self._context(debugger)
        value = variable.value_ptr
        if context._runtime_ptr_int("biu_debug_member_supported", value) == 0:
            raise BiuError("变量「%s」的值不是可查看成员的用户 class 实例" % base_name)
        if context._runtime_ptr("biu_debug_member_count", value) == 0:
            return []
        record = self._ensure_value_record(value)
        return self._member_children(context, record)

    def find_variable(self, debugger, name):
        context, record = self._selected_frame_record(debugger)
        for scope in self._build_scopes(context, record):
            for variable in self._variables(context, scope):
                if variable.name == name:
                    return variable
        raise BiuError("当前帧中找不到可见变量「%s」" % name)


def _api_debugger(debugger=None):
    if debugger is not None:
        return debugger
    if _PLUGIN_DEBUGGER is None:
        raise BiuError("没有活动调试器（请先通过 command script import 加载插件）")
    return _PLUGIN_DEBUGGER


def current_debugger(debugger=None):
    """Return the debugger bound to this plugin for read-only queries."""
    return _api_debugger(debugger)


def _get_service():
    global _SERVICE
    if _SERVICE is None:
        _SERVICE = _DebuggerService()
    return _SERVICE


def debug_frames(debugger=None):
    return _get_service().public_frames(_api_debugger(debugger))


def debug_scopes(frame_id, debugger=None):
    scopes = _get_service().scopes(_api_debugger(debugger), frame_id)
    return [scope.to_dict() for scope in scopes]


def debug_variables(scope_reference, debugger=None):
    variables = _get_service().variables_by_reference(
        _api_debugger(debugger), scope_reference)
    return [variable.to_dict() for variable in variables]


def debug_children(value_reference, debugger=None):
    children = _get_service().children_by_reference(
        _api_debugger(debugger), value_reference)
    return [child.to_dict() for child in children]


def _run_command(debugger, result, body):
    try:
        global _PLUGIN_DEBUGGER
        _PLUGIN_DEBUGGER = debugger
        body(_get_service(), debugger)
    except BiuError as error:
        result.SetError("biu: %s" % error)
    except Exception as error:  # keep LLDB console free of Python tracebacks
        result.SetError("biu: 内部错误：%s" % error)


def cmd_vars(debugger, command, result, internal_dict):
    def body(service, debugger):
        variables = []
        for scope in service.selected_scopes(debugger):
            variables.extend(service.variables(debugger, scope))
        if not variables:
            print("(no visible variables)")
            return
        for info in variables:
            print("%s: %s = %s" % (info.name, info.type, info.value))

    _run_command(debugger, result, body)


def cmd_print(debugger, command, result, internal_dict):
    name = command.strip()
    if not name:
        result.SetError("biu: 用法：biu print <name> 或 biu print <obj>.<member>")
        return
    if any(character.isspace() for character in name):
        result.SetError("biu: 变量名不能包含空白字符")
        return
    parts = name.split(".")
    if len(parts) > 2:
        result.SetError("biu: biu print 只支持一级成员路径（形如 p.x）")
        return
    if len(parts) == 2 and (not parts[0] or not parts[1]):
        result.SetError("biu: 成员路径不能为空（形如 p.x）")
        return

    def body(service, debugger):
        if len(parts) == 1:
            info = service.find_variable(debugger, name)
            print("%s: %s = %s" % (info.name, info.type, info.value))
            return

        base_name, member_name = parts
        base = service.find_variable(debugger, base_name)
        members = service.member_children(debugger, base, base_name)
        for info in members:
            if info.name == member_name:
                print("%s.%s: %s = %s" % (base_name, info.name, info.type, info.value))
                return
        raise BiuError("对象「%s」中没有可见数据成员「%s」" % (base_name, member_name))

    _run_command(debugger, result, body)


def cmd_members(debugger, command, result, internal_dict):
    name = command.strip()
    if not name:
        result.SetError("biu: 用法：biu members <name>")
        return
    if any(character.isspace() for character in name):
        result.SetError("biu: 变量名不能包含空白字符")
        return
    if "." in name:
        result.SetError("biu: biu members 只支持词法变量名，不接受成员路径")
        return

    def body(service, debugger):
        variable = service.find_variable(debugger, name)
        members = service.member_children(debugger, variable, name)
        if not members:
            print("(no visible members)")
            return
        for info in members:
            print("%s.%s: %s = %s" % (name, info.name, info.type, info.value))

    _run_command(debugger, result, body)


def cmd_frames(debugger, command, result, internal_dict):
    def body(service, debugger):
        records = service.frame_records(debugger)
        if not records:
            print("(no Mobius frames)")
            return
        for record in records:
            marker = "*" if record.selected else " "
            location = ""
            if record.source_name and record.line > 0:
                location = " at %s:%d" % (record.source_name, record.line)
            print("%s #%d %s%s" % (marker, record.index, record.symbol, location))

    _run_command(debugger, result, body)


def __lldb_init_module(debugger, internal_dict):
    global _PLUGIN_DEBUGGER
    _PLUGIN_DEBUGGER = debugger
    module = __name__
    debugger.HandleCommand("command container add -o biu -h 'Mobius debugger commands'")
    debugger.HandleCommand("command script add -o -f %s.cmd_vars -h 'Show variables in the selected Mobius frame' biu vars" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_print -h 'Print a Mobius variable or class data member (p.x)' biu print" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_members -h 'Show data members of a class instance variable' biu members" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_frames -h 'Show Mobius function frames' biu frames" % module)
