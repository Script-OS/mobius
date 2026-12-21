// 单元测试：module/package 系统解析（biuc::package::ModuleResolver）
//
// 测试基准（oracle）：
//   docs/module.md
//     §2    module 实现的定义（文件 *.biu / 目录两种形态；同名冲突 file-wins 严格级联；sourceFile/isDir）
//     §4    package.yaml 解析（libyaml-cpp，name 字段）
//     §5    解析语义（ROOT / LIBS / UNKNOWN 分支与优先级）
//     §6    API 参考（Prefix / Package / ModulePath / ModuleResolver）
//
// 约定：
//   - 每个用例使用 RAII 临时目录（TempDir，析构递归删除），互不污染。
//   - 段校验仅依赖 IdentifierRE 全匹配（ModuleResolver 已移除关键字列表，
//     关键字名段与普通标识符同样解析，module.md §1/§5）。
//   - UNKNOWN = ROOT 优先 → LIBS 兜底 → 全部失败 nullopt（module.md §5.2）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"
#include "temp_dir_util.hpp"  // 并行安全的临时目录命名（pid + 序号，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../src/biuc/package.hpp"

using namespace biuc::package;

namespace
{

    // RAII 临时目录：**进程 + 序号唯一**（ctest 并行安全——每个用例是独立进程，故名字带
    // pid，见 test/temp_dir_util.hpp），析构递归删除
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_pkg_test");
            std::filesystem::create_directories(path);
        }

        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    // 写文件（自动创建父目录）
    void writeFile(const std::filesystem::path &file, const std::string &content)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        REQUIRE(out.good());
        out << content;
    }

    // 建 package 目录并写 package.yaml（仅 name 字段）
    void writePackage(const std::filesystem::path &dir, const std::string &name)
    {
        writeFile(dir / "package.yaml", "name: " + name + "\n");
    }

    bool operator==(const Package &a, const Package &b)
    {
        return a.path == b.path && a.name == b.name;
    }

    bool operator==(const ModulePath &a, const ModulePath &b)
    {
        return a.package == b.package && a.parts == b.parts && a.sourceFile == b.sourceFile && a.isDir == b.isDir;
    }

    // current 上下文 = 包根 module（空 parts；sourceFile/isDir 为查询侧值，解析器忽略并覆盖）
    ModulePath atRoot(const Package &pkg)
    {
        return ModulePath{pkg, {}};
    }

    // 断言解析结果：package 路径 / 名 + module 各段 + 实现形态（sourceFile / isDir）
    void checkModule(const std::optional<ModulePath> &res, const std::filesystem::path &pkgPath,
                     const std::string &pkgName, const std::vector<std::u8string> &parts,
                     const std::optional<std::filesystem::path> &sourceFile, bool isDir)
    {
        REQUIRE(res.has_value());
        CHECK(res->package.path == pkgPath);
        CHECK(res->package.name == pkgName);
        CHECK(res->parts == parts);
        CHECK(res->sourceFile == sourceFile);
        CHECK(res->isDir == isDir);
    }

    const char *prefixName(Prefix prefix)
    {
        switch (prefix)
        {
        case Prefix::ROOT:
            return "ROOT";
        case Prefix::LIBS:
            return "LIBS";
        case Prefix::UNKNOWN:
            return "UNKNOWN";
        }
        return "?";
    }

    // module 名各段以点连接（用于失败信息）
    std::string partsToDot(const std::vector<std::u8string> &parts)
    {
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i)
        {
            if (i != 0)
                out += ".";
            out += std::string(reinterpret_cast<const char *>(parts[i].data()), parts[i].size());
        }
        return out;
    }

} // namespace

namespace Catch
{
    // 失败信息打印（辅助断言定位）
    template<>
    struct StringMaker<ModulePath>
    {
        static std::string convert(const ModulePath &mp)
        {
            std::string out = "ModulePath{package:" + mp.package.name + "@" + mp.package.path.string() + ", parts:{";
            for (size_t i = 0; i < mp.parts.size(); ++i)
            {
                if (i != 0)
                    out += ".";
                out += StringMaker<std::u8string>::convert(mp.parts[i]);
            }
            out += "}, isDir:" + std::to_string(mp.isDir) + ", sourceFile:";
            if (mp.sourceFile)
                out += mp.sourceFile->string();
            else
                out += "nullopt";
            return out + "}";
        }
    };
} // namespace Catch

// ---------------------------------------------------------------------------
// 段校验：非法段（数字开头 / 连字符 / 空段）在任一 prefix 下 → nullopt
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.InvalidSegments", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    Package current{appDir, "app"};
    ModuleResolver resolver(tmp.path / "libs"); // 库目录不存在亦可

    const std::vector<std::u8string> invalid[] = {
        {u8"1abc"}, // 数字开头
        {u8"a-b"},  // 连字符
        {u8""},     // 空段
    };
    for (const auto &parts : invalid)
    {
        for (Prefix prefix : {Prefix::ROOT, Prefix::LIBS, Prefix::UNKNOWN})
        {
            INFO("prefix=" << prefixName(prefix) << " parts=" << partsToDot(parts));
            CHECK_FALSE(resolver.resolveModule(atRoot(current), prefix, ModulePath{current, parts}).has_value());
        }
    }
}

// ---------------------------------------------------------------------------
// 段校验：关键字不再是拒绝条件（ModuleResolver 已移除关键字列表，module.md §1/§5）——
// 关键字名段与普通标识符同样解析：存在的关键字名 module 可正常解析（ROOT / LIBS），
// 不存在的关键字名 → nullopt（模块缺失，非关键字拒绝）。
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.KeywordSegmentIsValidIdentifier", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    writeFile(appDir / "import.biu", "");
    Package current{appDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    // ROOT：关键字名段（import）为合法标识符，import.biu 存在 → 可解析（文件形态）
    auto res = resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"import"}});
    checkModule(res, appDir, "app", {u8"import"}, appDir / "import.biu", false);

    // LIBS：关键字名 package（pass）存在 → 可解析
    auto libs = tmp.path / "libs";
    writePackage(libs / "pass", "pass");
    writeFile(libs / "pass" / "vec.biu", "");
    auto res2 = resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"pass", u8"vec"}});
    checkModule(res2, libs / "pass", "pass", {u8"vec"}, libs / "pass" / "vec.biu", false);

    // UNKNOWN 下同样可解析（ROOT 无匹配 → LIBS 命中）
    auto res3 = resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"pass", u8"vec"}});
    checkModule(res3, libs / "pass", "pass", {u8"vec"}, libs / "pass" / "vec.biu", false);

    // 不存在的关键字名（macro 包 / macro module）→ nullopt（模块缺失，非关键字拒绝）
    auto res4 = resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"macro"}});
    CHECK_FALSE(res4.has_value());
    auto res5 = resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"pass"}});
    CHECK_FALSE(res5.has_value());
}

// ---------------------------------------------------------------------------
// ROOT：空 parts = 当前 package 根 module（需 package.yaml）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootEmptyParts", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    ModuleResolver resolver(tmp.path / "libs");

    Package current{pkgDir, "app"};
    auto res = resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {}});
    REQUIRE(res.has_value());
    CHECK(res->package.path == pkgDir);
    CHECK(res->package.name == "app");
    CHECK(res->parts.empty());
    CHECK_FALSE(res->sourceFile.has_value()); // 可选实现文件缺失

    writeFile(pkgDir / "app.biu", "");
    auto resImpl = resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {}});
    REQUIRE(resImpl.has_value());
    CHECK(resImpl->sourceFile == pkgDir / "app.biu");

    // 无 package.yaml 的目录 → nullopt
    auto plainDir = tmp.path / "plain";
    std::filesystem::create_directories(plainDir);
    Package current2{plainDir, "plain"};
    CHECK_FALSE(resolver.resolveModule(atRoot(current2), Prefix::ROOT, ModulePath{current2, {}}).has_value());
}

// ---------------------------------------------------------------------------
// ROOT：文件 module foo.biu → foo
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootFileModule", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    writeFile(pkgDir / "foo.biu", "");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    checkModule(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo"}}),
                pkgDir, "app", {u8"foo"}, pkgDir / "foo.biu", false);
}

// ---------------------------------------------------------------------------
// ROOT：嵌套文件 module foo/bar.biu → foo.bar
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootNestedFile", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    writeFile(pkgDir / "foo/bar.biu", "");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    checkModule(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo", u8"bar"}}),
                pkgDir, "app", {u8"foo", u8"bar"}, pkgDir / "foo/bar.biu", false);
}

// ---------------------------------------------------------------------------
// ROOT：纯目录 module（无同名 .biu 文件仍合法）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootDirModule", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    std::filesystem::create_directories(pkgDir / "baz");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    checkModule(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"baz"}}),
                pkgDir, "app", {u8"baz"}, std::nullopt, true);
}

// ---------------------------------------------------------------------------
// ROOT：目录形态 module 的实际实现 = 目录内同名 biu
//       （module 名位置无 .biu 文件，与目录不构成 file-wins 冲突）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootDirWithSameNameBiu", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    std::filesystem::create_directories(pkgDir / "qux");
    writeFile(pkgDir / "qux/qux.biu", "");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    checkModule(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"qux"}}),
                pkgDir, "app", {u8"qux"}, pkgDir / "qux/qux.biu", true);
}

// ---------------------------------------------------------------------------
// ROOT：同名文件/目录并存 → 文件格式优先（file-wins）
//       严格级联：文件 module 无子 module；被淘汰目录格式的子树整体不可解析
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootFileWinsOverDir", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    writeFile(pkgDir / "foo.biu", "");
    writeFile(pkgDir / "foo/foo.biu", "");
    writeFile(pkgDir / "foo/bar.biu", "");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    // foo → 文件形态（file-wins，sourceFile = foo.biu）
    checkModule(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo"}}),
                pkgDir, "app", {u8"foo"}, pkgDir / "foo.biu", false);
    // 严格：文件 module 无子 module；foo/ 目录格式非法，子树不可解析
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo", u8"bar"}}).has_value());
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo", u8"foo"}}).has_value());
    // UNKNOWN 同样遵守 file-wins（ROOT 尝试失败后也不落到目录格式）
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"foo", u8"bar"}}).has_value());
}

// ---------------------------------------------------------------------------
// ROOT：module 不存在 → nullopt（含嵌套中间目录存在、末端缺失）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.RootNotFound", "[Package_Resolver]")
{
    TempDir tmp;
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "app");
    Package current{pkgDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"missing"}}).has_value());

    std::filesystem::create_directories(pkgDir / "foo");
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::ROOT, ModulePath{current, {u8"foo", u8"bar"}}).has_value());
}

// ---------------------------------------------------------------------------
// LIBS：按 package.yaml 的 name 索引（与目录名无关）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.LibsByName", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p1 = libDir / "p1"; // 目录名 p1
    writePackage(p1, "vec"); // yaml name = vec
    writeFile(p1 / "mod.biu", "");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    // LIBS.vec.mod → 目录 p1（按 yaml name 索引）
    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec", u8"mod"}}),
                p1, "vec", {u8"mod"}, p1 / "mod.biu", false);
    // 按目录名 p1 查 → nullopt（yaml name 是 vec）
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"p1", u8"mod"}}).has_value());
    // package 命中但 module 不存在 → nullopt
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec", u8"nope"}}).has_value());
}

// ---------------------------------------------------------------------------
// LIBS：余段空 = 包根 module
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.LibsRootModule", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p1 = libDir / "p1";
    writePackage(p1, "vec");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec"}}),
                p1, "vec", {}, std::nullopt, true);

    writeFile(p1 / "vec.biu", "");
    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec"}}),
                p1, "vec", {}, p1 / "vec.biu", true);
}

TEST_CASE("Package_Resolver.PackageRootUsesPackageNameFile", "[Package_Resolver]")
{
    // 包根实现文件名为 package.yaml 的 name，而非目录名；ROOT / LIBS 都按此解析。
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p1 = libDir / "widgets";
    writePackage(p1, "ui"); // 目录名 widgets，包名 ui
    writeFile(p1 / "ui.biu", "");       // 正确的包根实现
    writeFile(p1 / "widgets.biu", "");  // 目录名同名文件，不应成为包根实现
    auto current = atRoot(Package{appDir, "app"});
    ModuleResolver resolver(libDir);

    checkModule(resolver.resolveModule(current, Prefix::LIBS, ModulePath{current.package, {u8"ui"}}),
                p1, "ui", {}, p1 / "ui.biu", true);
    Package uiPkg{p1, "ui"};
    checkModule(resolver.resolveModule(atRoot(uiPkg), Prefix::ROOT, ModulePath{uiPkg, {}}),
                p1, "ui", {}, p1 / "ui.biu", true);
}

// ---------------------------------------------------------------------------
// LIBS：无 package.yaml 的目录不算 package → nullopt
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.LibsNoYaml", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p2 = libDir / "p2";
    std::filesystem::create_directories(p2);
    writeFile(p2 / "m.biu", "");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"p2"}}).has_value());
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"p2", u8"m"}}).has_value());
}

// ---------------------------------------------------------------------------
// LIBS：无匹配 package / 库目录不存在 → nullopt
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.LibsNotFound", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    Package current{appDir, "app"};

    // 空库目录
    auto emptyLib = tmp.path / "empty_libs";
    std::filesystem::create_directories(emptyLib);
    ModuleResolver emptyResolver(emptyLib);
    CHECK_FALSE(emptyResolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec"}}).has_value());

    // 库目录不存在
    ModuleResolver noLibResolver(tmp.path / "no_such_libs");
    CHECK_FALSE(noLibResolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec"}}).has_value());
}

// ---------------------------------------------------------------------------
// LIBS：空 parts → nullopt（依赖库根本身不是 module）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.LibsEmptyParts", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    Package current{appDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {}}).has_value());
}

// ---------------------------------------------------------------------------
// UNKNOWN：ROOT 优先（当前 package 有同名 module 时命中本包）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.UnknownRootPriority", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    // 当前 package 有 foo.biu；库中也有 package foo（yaml name foo）
    writeFile(appDir / "foo.biu", "");
    auto lp = libDir / "lp";
    writePackage(lp, "foo");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    checkModule(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"foo"}}),
                appDir, "app", {u8"foo"}, appDir / "foo.biu", false);
}

// ---------------------------------------------------------------------------
// UNKNOWN：ROOT 失败 → LIBS 兜底
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.UnknownFallbackToLibs", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p1 = libDir / "p1";
    writePackage(p1, "vec");
    writeFile(p1 / "mod.biu", "");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    // 当前 package 无 vec.biu / vec 目录 → 转 LIBS
    checkModule(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"vec", u8"mod"}}),
                p1, "vec", {u8"mod"}, p1 / "mod.biu", false);
    // 单段 vec → LIBS 包根 module
    checkModule(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"vec"}}),
                p1, "vec", {}, std::nullopt, true);
}

// ---------------------------------------------------------------------------
// UNKNOWN：ROOT / LIBS 皆失败 → nullopt
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.UnknownBothFail", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    std::filesystem::create_directories(libDir);
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"xyz"}}).has_value());

    // 库目录不存在时同样 nullopt
    ModuleResolver noLibResolver(tmp.path / "no_such_libs");
    CHECK_FALSE(noLibResolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {u8"xyz"}}).has_value());
}

// ---------------------------------------------------------------------------
// UNKNOWN：空 parts → nullopt（即便当前 package 有 yaml）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.UnknownEmptyParts", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    Package current{appDir, "app"};
    ModuleResolver resolver(tmp.path / "libs");

    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::UNKNOWN, ModulePath{current, {}}).has_value());
}

// ---------------------------------------------------------------------------
// package.yaml：name 非 identifier → 不可索引
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.YamlNameNotIdentifier", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    auto p1 = libDir / "p1";
    writeFile(p1 / "package.yaml", "name: my-pkg\n"); // 连字符非法
    writeFile(p1 / "m.biu", "");
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    // 段校验：my-pkg 非法 identifier → nullopt
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"my-pkg", u8"m"}}).has_value());
    // yaml name 与目录名 p1 不匹配 → 不可索引
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"p1", u8"m"}}).has_value());
}

// ---------------------------------------------------------------------------
// package.yaml：yaml-cpp 解析变体（前导空格 / 引号 / 行内注释 / 未知字段 / 缺 name / 非标量 / 畸形 YAML）
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.YamlParsingVariants", "[Package_Resolver]")
{
    TempDir tmp;
    auto appDir = tmp.path / "app";
    writePackage(appDir, "app");
    auto libDir = tmp.path / "libs";
    Package current{appDir, "app"};
    ModuleResolver resolver(libDir);

    // 前导空格（统一缩进）+ 双引号 + 行内注释 + 前面有未知字段（标准 YAML）
    auto q1 = libDir / "q1";
    writeFile(q1 / "package.yaml", "  version: 1\n  name: \"vec2\"  # 引号与行内注释\n");
    writeFile(q1 / "m.biu", "");
    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec2", u8"m"}}),
                q1, "vec2", {u8"m"}, q1 / "m.biu", false);

    // 单引号
    auto q2 = libDir / "q2";
    writeFile(q2 / "package.yaml", "name: 'vec3'\n");
    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"vec3"}}),
                q2, "vec3", {}, std::nullopt, true);

    // 无 name 字段（仅注释与未知字段）→ 不可索引
    auto q3 = libDir / "q3";
    writeFile(q3 / "package.yaml", "# 只有注释\nversion: 1\n");
    writeFile(q3 / "m.biu", "");
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"q3", u8"m"}}).has_value());

    // name 无值 → 不可索引
    auto q4 = libDir / "q4";
    writeFile(q4 / "package.yaml", "name:\n");
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"q4"}}).has_value());

    // name 为关键字（macro）→ 关键字不构成限制：合法 identifier，可索引
    auto q5 = libDir / "q5";
    writeFile(q5 / "package.yaml", "name: macro\n");
    writeFile(q5 / "m.biu", "");
    checkModule(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"macro", u8"m"}}),
                q5, "macro", {u8"m"}, q5 / "m.biu", false);

    // name 为序列（非标量）→ 不可索引
    auto q6 = libDir / "q6";
    writeFile(q6 / "package.yaml", "name: [a, b]\n");
    writeFile(q6 / "m.biu", "");
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"q6"}}).has_value());
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"a", u8"m"}}).has_value());

    // YAML 语法错误（未闭合的流序列）→ 解析失败，不可索引
    auto q7 = libDir / "q7";
    writeFile(q7 / "package.yaml", "name: [a, b\n");
    writeFile(q7 / "m.biu", "");
    CHECK_FALSE(resolver.resolveModule(atRoot(current), Prefix::LIBS, ModulePath{current, {u8"q7"}}).has_value());
}

// ---------------------------------------------------------------------------
// ModuleResolver::readPackageName（module.md §4/§6）：公开静态解析 package.yaml 的 name
// ---------------------------------------------------------------------------
TEST_CASE("Package_Resolver.ReadPackageName", "[Package_Resolver]")
{
    TempDir tmp;

    // 合法 yaml → name
    auto pkgDir = tmp.path / "app";
    writePackage(pkgDir, "vec");
    CHECK(ModuleResolver::readPackageName(pkgDir) == std::optional<std::string>("vec"));

    // 缺 package.yaml → nullopt
    auto noYaml = tmp.path / "noyaml";
    std::filesystem::create_directories(noYaml);
    CHECK_FALSE(ModuleResolver::readPackageName(noYaml).has_value());

    // 有 yaml 但无 name 字段 → nullopt
    auto noName = tmp.path / "noname";
    writeFile(noName / "package.yaml", "version: 1\n");
    CHECK_FALSE(ModuleResolver::readPackageName(noName).has_value());

    // name 非标量（序列）→ nullopt
    auto notScalar = tmp.path / "notscalar";
    writeFile(notScalar / "package.yaml", "name:\n  - a\n");
    CHECK_FALSE(ModuleResolver::readPackageName(notScalar).has_value());
}
