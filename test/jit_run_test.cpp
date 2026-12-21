// 单元测试：生产 JIT 运行后端（src/biuc/jit_backend.cpp）
#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/compile_manager.hpp"
#include "../src/biuc/jit_backend.hpp"

using biuc::CompileManager;
using biuc::package::ModulePath;
using biuc::package::ModuleResolver;
using biuc::package::Package;

namespace
{
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_jit_test");
            std::filesystem::create_directories(path);
        }

        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    void writeFile(const std::filesystem::path &file, const std::string &content)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        REQUIRE(out.good());
        out << content;
    }

    ModulePath fileModule(const std::filesystem::path &dir, const std::u8string &name)
    {
        return ModulePath{Package{dir, "test"}, {name}, dir / (name + u8".biu"), false};
    }

    std::shared_ptr<ModuleResolver> makeResolver(const std::filesystem::path &dir)
    {
        return std::make_shared<ModuleResolver>(dir);
    }

    int compileAndRun(CompileManager &mgr, const ModulePath &entry,
                      const std::vector<std::string> &args = {})
    {
        REQUIRE_NOTHROW(mgr.emit(entry).wait());
        const auto reachable = mgr.collectReachableModules(entry);
        return biuc::runJitModules(reachable.modules, reachable.entryName, args);
    }
} // namespace

TEST_CASE("JitRun.SingleModule", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x: Any = 1\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.ImportUserModule", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "from builtin import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.PackageRootImport", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "libs/widgets/package.yaml", "name: ui\n");
    writeFile(dir.path / "libs/widgets/ui.biu", "let root_value: Any = 41\n");
    writeFile(dir.path / "libs/widgets/sub.biu", "let sub_value: Any = 7\n");
    writeFile(dir.path / "libs/empty/package.yaml", "name: empty\n");
    writeFile(dir.path / "main.biu", R"BIU(from LIBS.ui import root_value
from LIBS.ui.sub import sub_value
import LIBS.ui as u1
import LIBS.ui as u2
import LIBS.ui.sub as s1
import LIBS.ui.sub as s2
if root_value == 41:
    pass
else:
    raise 1
if sub_value == 7:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path / "libs"));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"main")) == 0);

    // 无实现文件的包根没有公开名，from 导入必须在编译期失败。
    writeFile(dir.path / "bad.biu", "from LIBS.empty import value\n");
    CompileManager bad(dir.path / ".biu_cache_bad", makeResolver(dir.path / "libs"));
    bad.clean();
    CHECK_THROWS_WITH(bad.emit(fileModule(dir.path, u8"bad")).wait(),
                      Catch::Matchers::ContainsSubstring("import 变量不存在"));
}

TEST_CASE("JitRun.PackageRootEntryImportsSub", "[jit-run]")
{
    // 包根自身作为入口并导入同包 sub：链根复用当前 module，不形成自依赖/自初始化。
    TempDir dir;
    writeFile(dir.path / "app/package.yaml", "name: app\n");
    writeFile(dir.path / "app/app.biu",
              "from ROOT.sub import x\nif x == 1:\n    pass\nelse:\n    raise 1\n");
    writeFile(dir.path / "app/sub.biu", "let x: Any = 1\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    ModulePath entry{Package{dir.path / "app", "app"}, {}, dir.path / "app/app.biu", true};
    CHECK(compileAndRun(mgr, entry) == 0);
}

TEST_CASE("JitRun.TransitiveImport", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "c.biu", "from builtin import Int\n");
    writeFile(dir.path / "b.biu", "from c import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.ImportInitExecutes", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "raise 1\n");
    writeFile(dir.path / "a.biu", "import b\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
}

TEST_CASE("JitRun.BuiltinImport", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "import builtin\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.RuntimeError", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "raise 1\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
}

TEST_CASE("JitRun.MissingModuleSymbol", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "from builtin import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    auto reachable = mgr.collectReachableModules(a);
    REQUIRE(reachable.modules.size() >= 2);
    // 去掉依赖 module 的引擎，模拟导入目标 JIT init 符号无法解析/注册。
    reachable.modules.erase(reachable.modules.begin());
    CHECK_THROWS_AS(biuc::runJitModules(reachable.modules, reachable.entryName, {}), std::runtime_error);
}

TEST_CASE("JitRun.DuplicateImportUsesModuleCache", "[jit-run]")
{
    // B 的 init 在“第二次执行”时会看到 builtin.None 已被改成 builtin.Int，
    // 于是 `1 is builtin.None` 为真并 raise；
    // 入口两次 import B。若模块实例缓存生效，B 的 init 只执行一次，运行成功。
    TempDir dir;
    writeFile(dir.path / "b.biu",
              "import builtin\n"
              "if 1 is builtin.None:\n"
              "    raise 1\n"
              "builtin.None = builtin.Int\n");
    writeFile(dir.path / "a.biu",
              "import b as B1\n"
              "import b as B2\n"
              "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.SelfReceiverSemantics", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
interface I:
    def get() -> Int

def plain() -> Any:
    return self

class C:
    let v: Int = 5
    def __init__() -> Any:
        self.v = 9
    def get() -> Int:
        return self.v
    def me() -> Any:
        return self
    def nested() -> Any:
        def inner() -> Any:
            return self
        return inner()
    @classmethod
    def cls_self() -> Any:
        return self

class Op:
    @op(Operator.Add)
    def add(a: Self, b: Self) -> Self:
        if self is None:
            pass
        else:
            raise 1
        return a

let c: Any = C()
if c.get() == 9:
    pass
else:
    raise 2
if c.me() is C:
    pass
else:
    raise 3
if c is I:
    pass
else:
    raise 4
if c.nested() is None:
    pass
else:
    raise 5
if plain() is None:
    pass
else:
    raise 6
if C.cls_self() is None:
    pass
else:
    raise 7
let o: Any = Op()
let p: Any = o + o
pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.SelfUnresolvedContexts", "[jit-run]")
{
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
def plain() -> Any:
    return Self

class C:
    @classmethod
    def nested() -> Any:
        def inner() -> Any:
            return Self
        return inner()

    @classmethod
    def makeD() -> Any:
        class D:
            def check(x: Self) -> Any:
                return x
        return D

class F:
    let f: Any = Self

let moduleSelf: Any = Self

if plain() is TypeVar:
    pass
else:
    raise 1
if C.nested() is TypeVar:
    pass
else:
    raise 2
if moduleSelf is TypeVar:
    pass
else:
    raise 3
if F().f is TypeVar:
    pass
else:
    raise 4

let DType: Any = C.makeD()
let d: Any = DType()
if d.check(d) is DType:
    pass
else:
    raise 5
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    {
        // 嵌套函数的参数约束不能继承外层方法的 Self 上下文；调用应按未解析的
        // Self 占位符失败，而不是按外层类 C 通过。
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
class C:
    @classmethod
    def bad() -> Any:
        def inner(x: Self) -> Any:
            return x
        return inner(C())

let r: Any = C.bad()
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) != 0);
    }
}

TEST_CASE("JitRun.SelfMethodBodyResolution", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class C:
    def kind() -> Any:
        return Self
    @classmethod
    def class_kind() -> Any:
        return Self
    def local() -> Any:
        let x: Self = self
        if x is Self:
            pass
        else:
            raise 1
        return x
    @classmethod
    def class_local() -> Any:
        let x: Self = C()
        if x is Self:
            pass
        else:
            raise 2
        return x

class D:
    mixin(C)

class Box{T: Any}:
    @classmethod
    def kind() -> Any:
        return Self

class Init:
    def __init__() -> Any:
        let x: Self = self
        if x is Self:
            pass
        else:
            raise 3

class OpC:
    @op(Operator.LogicNot)
    def lnot(o: Self) -> Any:
        return Self

let c: Any = C()
if c.kind() is C:
    pass
else:
    raise 4
if C.class_kind() is C:
    pass
else:
    raise 5
if c.local() is C:
    pass
else:
    raise 6
if C.class_local() is C:
    pass
else:
    raise 7

let d: Any = D()
if d.kind() is D:
    pass
else:
    raise 8

if Box{Int}.kind() is Box:
    pass
else:
    raise 9

let init: Any = Init()
if init is Init:
    pass
else:
    raise 10

let op: Any = OpC()
if (not op) is OpC:
    pass
else:
    raise 11
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.EqualityIdentityFallback", "[jit-run]")
{
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
if True == True:
    pass
else:
    raise 1
if True == False:
    raise 2
if True != False:
    pass
else:
    raise 3

if None == None:
    pass
else:
    raise 4
if None == 1:
    raise 5
if None != 1:
    pass
else:
    raise 6

let l1: Any = [1]
let l2: Any = [1]
let l3: Any = l1
if l1 == l3:
    pass
else:
    raise 7
if l1 == l2:
    raise 8

class Plain:
    pass

let p1: Any = Plain()
let p2: Any = Plain()
let p3: Any = p1
if p1 == p3:
    pass
else:
    raise 9
if p1 == p2:
    raise 10
if p1 != p2:
    pass
else:
    raise 11

class Same:
    @op(Operator.Compare)
    def compare(other: Self, rhs: Self) -> Int:
        return 0

let s1: Any = Same()
let s2: Any = Same()
if s1 == s2:
    pass
else:
    raise 12
if s1 != s2:
    raise 13
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    {
        // 可匹配的 Compare 实现自身置错时，不得回退为对象身份。
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
class BadCompare:
    @op(Operator.Compare)
    def compare(other: Self, rhs: Self) -> Int:
        raise 1

let b: Any = BadCompare()
if b == b:
    pass
else:
    raise 2
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) != 0);
    }
}

TEST_CASE("JitRun.FunctionTypeCompatibility", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
def f(x: Int) -> Int:
    return x

def g() -> Int:
    return 1

let h: {Int -> Int} = f
let z: { -> Int} = g

if f is {Int -> Int}:
    pass
else:
    raise 1
if g is { -> Int}:
    pass
else:
    raise 2
if f is {Str -> Int}:
    raise 3
if f is {Int -> Str}:
    raise 4
if g is {Int -> Int}:
    raise 5
if h is {Int -> Int}:
    pass
else:
    raise 6
if z is { -> Int}:
    pass
else:
    raise 7
if h(5) == 5 and z() == 1:
    pass
else:
    raise 8

interface I:
    def m(x: Int) -> Int

class C:
    def m(y: Int) -> Int:
        return y

if C() is I:
    raise 9

interface J:
    def n(x: Int) -> Int

class D:
    def n(x: Int) -> Int:
        return x

if D() is J:
    pass
else:
    raise 10
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.DictKeyTypeChecks", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
def insert_bad(d: Any) -> Any:
    try:
        d.insert("x", "v")
    except Any:
        return True
    return False

def has_bad(d: Any) -> Any:
    try:
        d.has("x")
    except Any:
        return True
    return False

def remove_bad(d: Any) -> Any:
    try:
        d.remove("x")
    except Any:
        return True
    return False

def index_get_bad(d: Any) -> Any:
    try:
        let v: Any = d["x"]
    except Any:
        return True
    return False

def index_set_bad(d: Any) -> Any:
    try:
        d["x"] = "v"
    except Any:
        return True
    return False

let d: Any = Dict{Int, Str}()
if insert_bad(d):
    pass
else:
    raise 1
if has_bad(d):
    pass
else:
    raise 2
if remove_bad(d):
    pass
else:
    raise 3
if index_get_bad(d):
    pass
else:
    raise 4
if index_set_bad(d):
    pass
else:
    raise 5
if d.size() == 0:
    pass
else:
    raise 6
d.insert(1, "ok")
if d.has(1) and d.size() == 1:
    pass
else:
    raise 7

let a: Any = Dict{Any, Str}()
a.insert("x", "v")
if a.has("x") and a.size() == 1:
    pass
else:
    raise 8
let v: Any = a["x"]
if v == "v":
    pass
else:
    raise 9
a["x"] = "w"
let w: Any = a["x"]
if w == "w":
    pass
else:
    raise 10
let removed: Any = a.remove("x")
if removed == "w" and a.size() == 0 and not a.has("x"):
    pass
else:
    raise 11
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.BoolLogicNot", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class C:
    pass

if not True:
    raise 1
if not False:
    pass
else:
    raise 2

let x: Any = C()
if not (x is C):
    raise 3
else:
    pass

class K:
    @op(Operator.LogicNot)
    def lnot(o: Self) -> Self:
        return o

let k: Any = K()
let n: Any = not k
if n is K:
    pass
else:
    raise 4
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);

    // 其它类型（这里是 builtin.Int 值）仍没有 LogicNot 实现 → 运行期失败。
    writeFile(dir.path / "b.biu", "let x: Any = not 1\n");
    CompileManager bad(dir.path / ".biu_cache", makeResolver(dir.path));
    bad.clean();
    CHECK(compileAndRun(bad, fileModule(dir.path, u8"b")) != 0);
}

TEST_CASE("JitRun.EnumItemAccess", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
enum Color:
    Red
    Green

let r: Any = Color.Red
if r is Color:
    pass
else:
    raise 1

let g: Any = Color.Green
if g is Color:
    pass
else:
    raise 2

let bt: Any = Bool.True
if bt is Bool:
    pass
else:
    raise 3

let op: Any = Operator.Add
if op is Operator:
    pass
else:
    raise 4

let n: Any = Color.__name
let s: Any = Color.__symbols
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);

    // 未知项和写入都必须在运行期失败（编译本身成功）。
    writeFile(dir.path / "b.biu", "enum Color:\n    Red\nColor.Blue\n");
    CompileManager unknown(dir.path / ".biu_cache", makeResolver(dir.path));
    unknown.clean();
    CHECK(compileAndRun(unknown, fileModule(dir.path, u8"b")) != 0);

    writeFile(dir.path / "c.biu", "enum Color:\n    Red\nColor.Red = 1\n");
    CompileManager write(dir.path / ".biu_cache", makeResolver(dir.path));
    write.clean();
    CHECK(compileAndRun(write, fileModule(dir.path, u8"c")) != 0);
}

TEST_CASE("JitRun.MemberRef", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class C:
    let x: Int = 1

let c: Any = C()
let count: Int = 0

def target() -> Any:
    count = count + 1
    return c

let r: Any = ref(target().x)
if count != 1:
    raise 1

let v: Int = r
if v != 1:
    raise 2
if count != 1:
    raise 3

c.x = 2
let w: Int = r
if w != 2:
    raise 4

def get_ref() -> Any:
    return ref(target().x)

get_ref() = 5
if c.x == 5:
    pass
else:
    raise 5
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyNestedAndArithmetic", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
try:
    try:
        try:
            raise 1
        finally:
            log = log + 1
    finally:
        log = 2 + log
except Any:
    if log == 3:
        pass
    else:
        raise 9
pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyNewExceptionOverrides", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
try:
    try:
        raise 1
    finally:
        raise 2
except Any as e:
    if e == 2:
        pass
    else:
        raise 3
pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyReturnOverrides", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
def f() -> Any:
    try:
        try:
            raise 1
        finally:
            return 40
    except Any:
        return 41

let v: Int = f()
if v == 40:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyContinueOverrides", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
let count: Any = 0
for i in [1, 2]:
    try:
        try:
            raise 1
        finally:
            continue
    except Any:
        count = count + 1
if count == 0:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyBreakOverrides", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
let count: Any = 0
for i in [1, 2]:
    try:
        try:
            raise 1
        finally:
            break
    except Any:
        count = count + 1
if count == 0:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyUncaughtEntry", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
try:
    raise 1
finally:
    pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
}

TEST_CASE("JitRun.FinallyIrShape", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
def f() -> Any:
    let log: Any = 0
    try:
        raise 1
    finally:
        log = 2
        log = 3
    return log

let v: Any = f()
pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    auto entry = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(entry).wait());
    auto result = mgr.tryResult(entry);
    REQUIRE(result.has_value());
    REQUIRE(result->mlir.has_value());
    const std::string &mlir = *result->mlir;
    CHECK(mlir.find("biu_exception_suspend") != std::string::npos);
    CHECK(mlir.find("biu_exception_resume") != std::string::npos);
    CHECK(mlir.find("biu_exception_pending") != std::string::npos);
}

TEST_CASE("JitRun.FinallyReturnPath", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0

def f() -> Any:
    try:
        return 5
    finally:
        log = log + 10

let v: Any = f()
if v == 5:
    if log == 10:
        pass
    else:
        raise 2
else:
    raise 1
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.FinallyLoopBreakContinue", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
for i in [1, 2, 3]:
    try:
        if i == 2:
            continue
        if i == 3:
            break
    finally:
        log = log + 1

if log == 3:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TypeSpecStructuralConstraints", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
def make(x: List{Int}) -> List{Int}:
    return List{Int}()

class Holder:
    let items: List{Int} = List{Int}()

let l: List{Int} = List{Int}()
let p: List{Int} = make(List{Int}())
let h: Any = Holder()
let raw: List = l
let ok: Any = l is List{Int}
let ok_raw: Any = l is List
let nested: List{List{Int}} = List{List{Int}}()
let nested_ok: Any = nested is List{List{Int}}
let type_eq: Any = List{Int} is List{Int}
let type_ne: Any = List{Int} is List{Str}
let nested_type_eq: Any = List{List{Int}} is List{List{Int}}
let raw_type_eq: Any = List{Int} is List

if ok:
    pass
else:
    raise 2
if ok_raw:
    pass
else:
    raise 3
if nested_ok:
    pass
else:
    raise 4
if type_eq:
    pass
else:
    raise 5
if type_ne:
    raise 6
else:
    pass
if nested_type_eq:
    pass
else:
    raise 7
if raw_type_eq:
    pass
else:
    raise 8
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TypeSpecStructuralConstraintRejects", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class BadHolder:
    let items: List{Str} = List{Int}()

def take(x: List{Int}) -> Any:
    return 1

def bad_return() -> List{Int}:
    return List{Str}()

def check_var() -> Any:
    try:
        let bad: List{Str} = List{Int}()
    except Any:
        return True
    return False

def check_param() -> Any:
    try:
        let v: Any = take(List{Str}())
    except Any:
        return True
    return False

def check_return() -> Any:
    try:
        let v: Any = bad_return()
    except Any:
        return True
    return False

def check_member() -> Any:
    try:
        let h: Any = BadHolder()
    except Any:
        return True
    return False

let a: Any = check_var()
let b: Any = check_param()
let c: Any = check_return()
let d: Any = check_member()

if a:
    pass
else:
    raise 2
if b:
    pass
else:
    raise 3
if c:
    pass
else:
    raise 4
if d:
    pass
else:
    raise 5
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TypeSpecStructuralConvertTarget", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class Box{T: Any}:
    let value: Any = 0
class A:
    let x: Int = 0
    @op(Operator.Convert)
    def to_box(o: Self) -> Box{Int}:
        return Box{Int}()
let a: Any = A()
let b: Any = convert(a, Box{Int})
let ok: Any = b is Box{Int}
if ok:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TypeSpecStructuralConvertTargetRejects", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class Box{T: Any}:
    let value: Any = 0
class A:
    let x: Int = 0
    @op(Operator.Convert)
    def to_box(o: Self) -> Box{Int}:
        return Box{Int}()
let a: Any = A()
def attempt() -> Any:
    try:
        let b: Any = convert(a, Box{Str})
    except Any:
        return True
    return False
let ok: Any = attempt()
if ok:
    pass
else:
    raise 2
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TypeSpecStructuralRawClassIdentity", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
class Box{T: Any}:
    let value: Any = 0
class OtherBox{T: Any}:
    let value: Any = 0
let same: Any = Box{Int} is Box{Int}
let different: Any = Box{Int} is OtherBox{Int}
if same:
    pass
else:
    raise 2
if different:
    raise 3
else:
    pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.ExpressionExceptionChecks", "[jit-run]")
{
    // 表达式求值中的检查点：失败操作后的实参/子表达式/语句不再执行，且异常目标
    // 按 try dispatch / except 类型表达式 / finally / 函数出口正确选择。
    SECTION("失败点之后的子表达式与实参不再执行")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
def fail() -> Any:
    raise 99
try:
    mark(1) + mark(fail()) + mark(2)
except:
    pass
if log == 1:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("callee 失败时不求值后续实参")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
try:
    mark(1).missing(mark(2))
except:
    pass
if log == 1:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("条件真值化失败时不进入分支体")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
try:
    if mark(1):
        mark(2)
except:
    pass
if log == 1:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("无 try 的函数在表达式失败点立即退出")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
def fail() -> Any:
    raise 99
def f() -> Any:
    mark(1) + mark(fail()) + mark(2)
    mark(3)
try:
    f()
except:
    pass
if log == 1:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("默认值 thunk 的表达式失败向调用方传播")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
def fail() -> Any:
    raise 99
def g(x: Any = fail()) -> Any:
    mark(7)
try:
    g()
except:
    pass
if log == 0:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("类预填充的表达式失败不执行后续成员初始化")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
def fail() -> Any:
    raise 99
class C:
    let x: Any = fail()
    let y: Any = mark(7)
try:
    C()
except:
    pass
if log == 0:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("except 类型表达式失败保留原异常并进入后续 handler")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
let log: Any = 0
def mark(x: Any) -> Any:
    log = x
    return 0
try:
    raise 1
except (1).missing:
    mark(1)
except Int:
    mark(2)
except:
    mark(3)
if log == 2:
    pass
else:
    raise 1
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("模块初始化中的表达式失败向外传播")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", "let x: Any = 1 + 'bad'\n");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
    }
}

TEST_CASE("JitRun.InterfaceViews", "[jit-run]")
{
    // 接口约束值保留接口上下文；变量 / 参数 / 字段 / 返回值贯通，非接口位置移除视图。
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(
interface I:
    const v: Int
class C:
    let v: Int = 1
let i: I = C()
if i.v == 1:
    pass
else:
    raise 1
if i is I:
    pass
else:
    raise 2
if i is C:
    pass
else:
    raise 3
try:
    i.v = 2
except:
    pass
if i.v == 1:
    pass
else:
    raise 4
let c: C = C()
c.v = 2
if c.v == 2:
    pass
else:
    raise 5

interface J:
    let w: Int
class D:
    const w: Int = 1
let j: J = D()
try:
    j.w = 2
except:
    pass
if j.w == 1:
    pass
else:
    raise 6

interface K:
    let z: Int
class E:
    let z: Int = 1
let k: K = E()
k.z = 2
if k.z == 2:
    pass
else:
    raise 7

def write(i: I) -> Any:
    try:
        i.v = 3
    except:
        pass
    return i.v
if write(C()) == 1:
    pass
else:
    raise 8

class Holder:
    let item: I = C()
let h: Holder = Holder()
try:
    h.item.v = 4
except:
    pass
if h.item.v == 1:
    pass
else:
    raise 9

def make() -> I:
    return C()
let r: I = make()
try:
    r.v = 5
except:
    pass
if r.v == 1:
    pass
else:
    raise 10

let ii: I = C()
ii = C()
try:
    ii.v = 6
except:
    pass
if ii.v == 1:
    pass
else:
    raise 12

let cc: C = C()
cc = ii
cc.v = 2
if cc.v == 2:
    pass
else:
    raise 13

let hh: Holder = Holder()
hh.item = C()
try:
    hh.item.v = 7
except:
    pass
if hh.item.v == 1:
    pass
else:
    raise 14

def local() -> Any:
    let local_i: I = C()
    try:
        local_i.v = 8
    except:
        pass
    return local_i.v
if local() == 1:
    pass
else:
    raise 15

let iterable: Iterable = [1, 2]
let sum: Any = 0
for x in iterable:
    sum = sum + x
if sum == 3:
    pass
else:
    raise 16

interface M:
    def get() -> Int
class CM:
    def get() -> Int:
        return 3
let m: M = CM()
if m.get() == 3:
    pass
else:
    raise 11
pass
)BIU");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.GenericTypeParams", "[jit-run]")
{
    SECTION("泛型函数与类")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
def same{T: Any}(x: T) -> T:
    return x
def type_of{T: Any}(x: T) -> Any:
    return T
class Box{T: Any = Int}:
    let value: T
    def __init__(v: T) -> Any:
        self.value = v
    def get() -> T:
        return self.value
let a: Any = same{Int}(1)
let t: Any = type_of{Str}("x")
let b: Any = Box{}(2)
let c: Any = Box{Int}(3)
def reject() -> Any:
    try:
        let bad: Any = same{Str}(1)
    except Any:
        return True
    return False
if a == 1 and t is Str and b.value == 2 and b.get() == 2 and c.value == 3 and reject():
    pass
else:
    raise 1
pass
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("泛型方法、类方法、运算符与嵌套函数")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
class Box{T: Any}:
    let value: T
    def __init__(v: T) -> Any:
        self.value = v
    def get() -> T:
        return self.value
    def nested() -> Any:
        def inner() -> Any:
            return T
        return inner()
    @classmethod
    def echo(v: T) -> T:
        return v
    @classmethod
    def kind() -> Any:
        return T
    @op(Operator.Add)
    def add(o: Self, other: Self) -> Self:
        return Box{T}(o.value)
let b: Any = Box{Int}(1)
let sum: Any = b + Box{Int}(2)
if b.get() == 1 and b.nested() is Int and Box{Int}.echo(4) == 4 and Box{Int}.kind() is Int and sum.value == 1:
    pass
else:
    raise 2
pass
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }

    SECTION("泛型约束解析为接口与嵌套捕获")
    {
        TempDir dir;
        writeFile(dir.path / "a.biu", R"BIU(
interface I:
    const v: Int
class C:
    let v: Int = 1
def id{T: Any}(x: T) -> T:
    return x
try:
    id{I}(C()).v = 2
except:
    pass
if id{I}(C()).v == 1:
    pass
else:
    raise 3
let saved: Any = None
def outer{T: Any}() -> Any:
    def inner() -> Any:
        return T
    saved = inner
let o: Any = outer{Int}()
if o is None and saved() is Int:
    pass
else:
    raise 4
pass
)BIU");
        CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
        mgr.clean();
        CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
    }
}
