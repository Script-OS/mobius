// 单元测试：运行期启动参数 API（src/biu_rt/startup.c / call.h）
#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <string>
#include <vector>

#include "../src/biu_rt/call.h"
#include "../src/biu_rt/startup.h"

namespace
{
    int gArgc = -1;
    std::vector<std::string> gArgs;
    bool gArgvNull = false;

    biu_ptr captureEntry(runtime_ctx *ctx, biu_ptr callee, biu_ptr /*args*/)
    {
        gArgc = static_cast<int>(ctx->programArgc);
        gArgvNull = ctx->programArgv == nullptr;
        gArgs.clear();
        for (int i = 0; i < gArgc; ++i)
            gArgs.emplace_back(ctx->programArgv[i] ? ctx->programArgv[i] : "");
        return callee;
    }
} // namespace

TEST_CASE("Startup.ArgsReachRuntimeContext", "[startup]")
{
    gArgc = -1;
    gArgs.clear();
    gArgvNull = true;
    const char *args[] = {"alpha", "--help", ""};
    const int rc = biu_runtime_run_module_with_args(captureEntry, "startup.test", 3, args);
    CHECK(rc == 0);
    CHECK(gArgc == 3);
    CHECK_FALSE(gArgvNull);
    REQUIRE(gArgs.size() == 3);
    CHECK(gArgs[0] == "alpha");
    CHECK(gArgs[1] == "--help");
    CHECK(gArgs[2].empty());
}

TEST_CASE("Startup.DefaultRunHasEmptyArgs", "[startup]")
{
    gArgc = -1;
    gArgs.clear();
    gArgvNull = false;
    const int rc = biu_runtime_run_module(captureEntry, "startup.test");
    CHECK(rc == 0);
    CHECK(gArgc == 0);
    CHECK(gArgvNull);
    CHECK(gArgs.empty());
}
