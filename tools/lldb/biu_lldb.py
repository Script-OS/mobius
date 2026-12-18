"""LLDB Python plugin for Mobius debug inspection.

Load with:

    command script import /path/to/tools/lldb/biu_lldb.py

Commands:
    biu frames          list Mobius function frames in the selected thread
    biu vars            list variables visible in the selected Mobius frame
    biu print <name>    print one variable resolved by Mobius lexical order
    biu print <obj>.<m> print one data member of a class instance variable
    biu members <name>  list data members of a class instance variable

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


_METADATA_VERSION = 1
_METADATA_CACHE = {}
_METADATA_MAX_BYTES = 64 * 1024 * 1024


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

    def visible_variables(self, function, line, runtime_frame):
        result = []
        seen = set()
        for scope in self._active_scopes(function, line):
            for slot in scope.get("frameSlots", []):
                desc = self._runtime_ptr_u64("biu_debug_frame_var_desc", runtime_frame, slot)
                info = self._variable_info(desc)
                if info is not None and info.name not in seen:
                    seen.add(info.name)
                    result.append(info)
        for info in self._closure_variables(function, runtime_frame):
            if info.name not in seen:
                seen.add(info.name)
                result.append(info)
        return result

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


def _run_command(debugger, result, body):
    try:
        context = BiuContext(debugger)
        body(context)
    except BiuError as error:
        result.SetError("biu: %s" % error)
    except Exception as error:  # keep LLDB console free of Python tracebacks
        result.SetError("biu: 内部错误：%s" % error)


def cmd_vars(debugger, command, result, internal_dict):
    def body(context):
        function_symbol, runtime_frame = context.selected_runtime_frame()
        function = context.functions[function_symbol]
        line = context.current_line()
        variables = context.visible_variables(function, line, runtime_frame)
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

    def body(context):
        function_symbol, runtime_frame = context.selected_runtime_frame()
        function = context.functions[function_symbol]
        line = context.current_line()
        if len(parts) == 1:
            info = context.find_variable(function, line, runtime_frame, name)
            if info is None:
                raise BiuError("当前帧中找不到可见变量「%s」" % name)
            print("%s: %s = %s" % (info.name, info.type, info.value))
            return

        base_name, member_name = parts
        desc = context.find_variable_desc(function, line, runtime_frame, base_name)
        if desc == 0:
            raise BiuError("当前帧中找不到可见变量「%s」" % base_name)
        members = context.member_variables(base_name, context.variable_value_ptr(desc))
        full_name = "%s.%s" % (base_name, member_name)
        for info in members:
            if info.name == full_name:
                print("%s: %s = %s" % (info.name, info.type, info.value))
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

    def body(context):
        function_symbol, runtime_frame = context.selected_runtime_frame()
        function = context.functions[function_symbol]
        line = context.current_line()
        desc = context.find_variable_desc(function, line, runtime_frame, name)
        if desc == 0:
            raise BiuError("当前帧中找不到可见变量「%s」" % name)
        members = context.member_variables(name, context.variable_value_ptr(desc))
        if not members:
            print("(no visible members)")
            return
        for info in members:
            print("%s: %s = %s" % (info.name, info.type, info.value))

    _run_command(debugger, result, body)


def cmd_frames(debugger, command, result, internal_dict):
    def body(context):
        lines = context.mobius_frames()
        if not lines:
            print("(no Mobius frames)")
            return
        for line in lines:
            print(line)

    _run_command(debugger, result, body)


def __lldb_init_module(debugger, internal_dict):
    module = __name__
    debugger.HandleCommand("command container add -o biu -h 'Mobius debugger commands'")
    debugger.HandleCommand("command script add -o -f %s.cmd_vars -h 'Show variables in the selected Mobius frame' biu vars" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_print -h 'Print a Mobius variable or class data member (p.x)' biu print" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_members -h 'Show data members of a class instance variable' biu members" % module)
    debugger.HandleCommand("command script add -o -f %s.cmd_frames -h 'Show Mobius function frames' biu frames" % module)
