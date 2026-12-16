// 单元测试：biu ls stdio LSP（协议生命周期、诊断、格式化、未保存覆盖）
//
// 测试基准：docs/cli.md §9、openspec/changes/add-ls-command/specs/ls-command/spec.md。
// 测试框架：Catch2 v3；使用编译好的 biu 可执行文件 + lsp-framework ClientEndpoint/Process。

#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"

#include <lsp/client_endpoint.h>
#include <lsp/connection.h>
#include <lsp/error.h>
#include <lsp/io/stream.h>
#include <lsp/messages.h>
#include <lsp/process.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    struct TempDir
    {
        std::filesystem::path path;

        TempDir() : path(biuc::uniqueTempDir("biuc_lsp_test"))
        {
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

    std::string readFile(const std::filesystem::path &file)
    {
        std::ifstream in(file);
        REQUIRE(in.good());
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    lsp::Uri fileUri(const std::filesystem::path &path)
    {
        return lsp::Uri::fileUriFromPath(path.string());
    }

    // 与服务器建立 stdio 连接、运行客户端消息循环，并维护收到的诊断通知。
    class LspSession
    {
    public:
        explicit LspSession(const std::filesystem::path &root)
            : process_(lsp::Process::start(BIU_COMPILER_PATH, {"ls"})),
              client_(process_.stdIO()),
              root_(root)
        {
            client_.onTextDocumentPublishDiagnostics(
                [this](lsp::PublishDiagnosticsParams &&params) {
                    const auto key = params.uri.toString();
                    {
                        std::lock_guard lock(mutex_);
                        diagnostics_.insert_or_assign(key, std::move(params));
                    }
                    cv_.notify_all();
                });
            loop_ = std::thread([this] {
                try
                {
                    client_.runMessageLoop();
                }
                catch (const lsp::ConnectionError &e)
                {
                    // 服务端正常退出时管道关闭（Connection lost）是预期；协议非法则记录失败。
                    if (std::string_view(e.what()) != "Connection lost")
                    {
                        std::lock_guard lock(mutex_);
                        loopError_ = std::current_exception();
                    }
                }
                catch (...)
                {
                    std::lock_guard lock(mutex_);
                    loopError_ = std::current_exception();
                }
            });
        }

        ~LspSession()
        {
            if (finished_)
                return;
            if (process_.isRunning())
            {
                try
                {
                    process_.terminate();
                }
                catch (...)
                {
                }
            }
            if (loop_.joinable())
                loop_.join();
            if (process_.isRunning())
            {
                try
                {
                    (void)process_.wait();
                }
                catch (...)
                {
                }
            }
        }

        lsp::InitializeResult initialize()
        {
            lsp::InitializeParams params;
            params.rootUri = fileUri(root_);
            auto request = client_.initialize(params);
            if (!request.wait(15000))
                throw std::runtime_error("LSP initialize timed out");
            auto result = request.get();
            client_.initialized({});
            return result;
        }

        lsp::Uri openDocument(const std::filesystem::path &file, const std::string &text, int version = 1)
        {
            const auto uri = fileUri(file);
            lsp::DidOpenTextDocumentParams params;
            params.textDocument.uri = uri;
            params.textDocument.languageId = "mobius";
            params.textDocument.version = version;
            params.textDocument.text = text;
            client_.textDocumentDidOpen(params);
            return uri;
        }

        void changeDocument(const lsp::Uri &uri, const std::string &text, int version)
        {
            lsp::DidChangeTextDocumentParams params;
            params.textDocument.uri = uri;
            params.textDocument.version = version;
            params.contentChanges.push_back(lsp::TextDocumentContentChangeWholeDocument{.text = text});
            client_.textDocumentDidChange(params);
        }

        void closeDocument(const lsp::Uri &uri)
        {
            client_.textDocumentDidClose({.textDocument = {.uri = uri}});
        }

        lsp::DocumentFormattingParams formattingParams(const lsp::Uri &uri) const
        {
            return lsp::DocumentFormattingParams{
                .textDocument = {.uri = uri},
                .options = {.tabSize = 2, .insertSpaces = false},
            };
        }

        std::optional<lsp::PublishDiagnosticsParams> waitForDiagnostics(const lsp::Uri &uri, int version,
                                                                        int timeoutMs = 15000)
        {
            std::unique_lock lock(mutex_);
            const auto key = uri.toString();
            const bool ready = cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
                auto it = diagnostics_.find(key);
                return it != diagnostics_.end() && it->second.version.has_value() &&
                       *it->second.version == version;
            });
            if (!ready)
                return std::nullopt;
            return diagnostics_.at(key);
        }

        std::vector<lsp::Diagnostic> currentDiagnostics(const lsp::Uri &uri)
        {
            std::lock_guard lock(mutex_);
            auto it = diagnostics_.find(uri.toString());
            return it == diagnostics_.end() ? std::vector<lsp::Diagnostic>{} : it->second.diagnostics;
        }

        lsp::ClientEndpoint &client() { return client_; }
        int serverPid() { return process_.id(); }

        int finishGracefully()
        {
            if (finished_)
                return exitCode_;
            auto request = client_.shutdown();
            if (!request.wait(15000))
                throw std::runtime_error("LSP shutdown timed out");
            (void)request.get();
            client_.exit();
            exitCode_ = process_.wait();
            if (loop_.joinable())
                loop_.join();
            finished_ = true;
            if (loopError_)
                std::rethrow_exception(loopError_);
            return exitCode_;
        }

        int exitWithoutShutdown()
        {
            if (finished_)
                return exitCode_;
            client_.exit();
            exitCode_ = process_.wait();
            if (loop_.joinable())
                loop_.join();
            finished_ = true;
            if (loopError_)
                std::rethrow_exception(loopError_);
            return exitCode_;
        }

    private:
        lsp::Process process_;
        lsp::ClientEndpoint client_;
        std::thread loop_;
        std::exception_ptr loopError_;
        std::mutex mutex_;
        std::condition_variable cv_;
        std::map<std::string, lsp::PublishDiagnosticsParams> diagnostics_;
        std::filesystem::path root_;
        bool finished_ = false;
        int exitCode_ = -1;
    };

    std::string diagnosticMessage(const lsp::Diagnostic &diagnostic)
    {
        if (const auto *text = std::get_if<lsp::String>(&diagnostic.message))
            return *text;
        return {};
    }

    void writeFrame(lsp::io::Stream &stream, std::string_view body)
    {
        const auto frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
        stream.write(frame.data(), frame.size());
    }

    std::string readFrame(lsp::io::Stream &stream)
    {
        std::string header;
        char c = 0;
        while (header.find("\r\n\r\n") == std::string::npos)
        {
            stream.read(&c, 1);
            header.push_back(c);
        }
        const auto lengthPos = header.find("Content-Length: ");
        REQUIRE(lengthPos != std::string::npos);
        const auto lineEnd = header.find("\r\n", lengthPos);
        const auto length = std::stoul(header.substr(lengthPos + 16, lineEnd - lengthPos - 16));
        std::string body(length, '\0');
        stream.read(body.data(), body.size());
        return body;
    }

    std::set<std::filesystem::path> tempDirsForPid(int pid)
    {
        std::set<std::filesystem::path> result;
        const auto prefix = "biuc_ls_" + std::to_string(pid) + "_";
        std::error_code ec;
        for (const auto &entry : std::filesystem::directory_iterator(std::filesystem::temp_directory_path(), ec))
        {
            if (ec)
                break;
            if (entry.path().filename().string().rfind(prefix, 0) == 0)
                result.insert(entry.path());
        }
        return result;
    }

    std::filesystem::path makePackageRoot(TempDir &temp, const std::string &name = "app")
    {
        const auto root = temp.path / name;
        writeFile(root / "package.yaml", "name: lsp\n");
        return root;
    }
} // namespace

TEST_CASE("Lsp.InitializeCapabilities", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    LspSession session(root);
    const auto result = session.initialize();

    REQUIRE(result.capabilities.textDocumentSync.has_value());
    const auto *sync = std::get_if<lsp::TextDocumentSyncOptions>(&*result.capabilities.textDocumentSync);
    REQUIRE(sync != nullptr);
    CHECK(sync->openClose.value_or(false));
    REQUIRE(sync->change.has_value());
    CHECK(*sync->change == lsp::TextDocumentSyncKind::Full);
    REQUIRE(result.capabilities.documentFormattingProvider.has_value());
    const auto *formatting = std::get_if<lsp::Bool>(&*result.capabilities.documentFormattingProvider);
    REQUIRE(formatting != nullptr);
    CHECK(*formatting);
    CHECK(result.capabilities.positionEncoding.has_value());
    CHECK(*result.capabilities.positionEncoding == lsp::PositionEncodingKind::UTF16);
    CHECK_FALSE(result.capabilities.completionProvider.has_value());
    CHECK_FALSE(result.capabilities.hoverProvider.has_value());
    CHECK_FALSE(result.capabilities.definitionProvider.has_value());

    CHECK(session.finishGracefully() == 0);
}

TEST_CASE("Lsp.ExitCodes", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    {
        LspSession session(root);
        (void)session.initialize();
        CHECK(session.finishGracefully() == 0);
    }
    {
        LspSession session(root);
        (void)session.initialize();
        CHECK(session.exitWithoutShutdown() == 1);
    }
}

TEST_CASE("Lsp.RejectsRequestBeforeInitialize", "[lsp]")
{
    // 初始化前请求返回 ServerNotInitialized；随后 initialize/shutdown/exit 仍可正常完成。
    lsp::Process process = lsp::Process::start(BIU_COMPILER_PATH, {"ls"});
    auto &io = process.stdIO();
    const std::string formatting =
        R"({"jsonrpc":"2.0","id":1,"method":"textDocument/formatting","params":{"textDocument":{"uri":"file:///tmp/none.biu"},"options":{"tabSize":4,"insertSpaces":true}}})";
    writeFrame(io, formatting);
    writeFrame(io, R"({"jsonrpc":"2.0","id":2,"method":"initialize","params":{"processId":null,"rootUri":null,"capabilities":{}}})");
    writeFrame(io, R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
    writeFrame(io, R"({"jsonrpc":"2.0","id":3,"method":"shutdown","params":{}})");
    writeFrame(io, R"({"jsonrpc":"2.0","method":"exit","params":{}})");

    const auto errorResponse = readFrame(io);
    const auto initializeResponse = readFrame(io);
    const auto shutdownResponse = readFrame(io);
    CHECK(errorResponse.find("-32002") != std::string::npos);
    CHECK(initializeResponse.find("\"capabilities\"") != std::string::npos);
    CHECK(shutdownResponse.find("\"result\":null") != std::string::npos);
    CHECK(process.wait() == 0);
}

TEST_CASE("Lsp.DiagnosticsAndUnsavedContent", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    const auto file = root / "demo.biu";
    writeFile(file, "pass\n");

    LspSession session(root);
    (void)session.initialize();
    const auto tempDirsBefore = tempDirsForPid(session.serverPid());
    const auto uri = session.openDocument(file, "@\n", 1);
    auto diagnostics = session.waitForDiagnostics(uri, 1);
    REQUIRE(diagnostics.has_value());
    REQUIRE(diagnostics->diagnostics.size() == 1);
    CHECK(diagnostics->diagnostics.front().severity.has_value());
    CHECK(*diagnostics->diagnostics.front().severity == lsp::DiagnosticSeverity::Error);
    CHECK(diagnosticMessage(diagnostics->diagnostics.front()).find("block parse failed.") != std::string::npos);
    CHECK(diagnostics->diagnostics.front().range.start.line == 0);
    CHECK(diagnostics->diagnostics.front().range.start.character == 0);

    session.changeDocument(uri, "pass\n", 2);
    diagnostics = session.waitForDiagnostics(uri, 2);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());

    session.changeDocument(uri, "return\n", 3);
    diagnostics = session.waitForDiagnostics(uri, 3);
    REQUIRE(diagnostics.has_value());
    REQUIRE(diagnostics->diagnostics.size() == 1);
    CHECK(diagnosticMessage(diagnostics->diagnostics.front()).find("return 语句只能出现在 def 函数体内") !=
          std::string::npos);

    session.changeDocument(uri, "pass\n", 4);
    diagnostics = session.waitForDiagnostics(uri, 4);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());

    session.closeDocument(uri);
    diagnostics = session.waitForDiagnostics(uri, 0);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());
    CHECK(readFile(file) == "pass\n");
    CHECK_FALSE(std::filesystem::exists(root / ".biu_cache"));
    CHECK(tempDirsForPid(session.serverPid()) == tempDirsBefore);
    CHECK(session.finishGracefully() == 0);
}

TEST_CASE("Lsp.UnsavedDependencyOverlay", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    const auto b = root / "b.biu";
    const auto a = root / "a.biu";
    writeFile(b, "@\n"); // 磁盘内容非法
    writeFile(a, "import b\npass\n");

    LspSession session(root);
    (void)session.initialize();
    const auto bUri = session.openDocument(b, "pass\n", 1);
    auto diagnostics = session.waitForDiagnostics(bUri, 1);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());

    const auto aUri = session.openDocument(a, "import b\npass\n", 1);
    diagnostics = session.waitForDiagnostics(aUri, 1);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty()); // 使用了 b 的未保存合法文本
    CHECK(readFile(b) == "@\n");
    CHECK_FALSE(std::filesystem::exists(root / ".biu_cache"));
    CHECK(session.finishGracefully() == 0);
}

TEST_CASE("Lsp.DependencyErrorFallsBackToTriggeringUri", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    const auto b = root / "b.biu";
    const auto a = root / "a.biu";
    writeFile(b, "pass\n");
    writeFile(a, "import b\npass\n");

    LspSession session(root);
    (void)session.initialize();
    const auto bUri = session.openDocument(b, "@\n", 1);
    auto diagnostics = session.waitForDiagnostics(bUri, 1);
    REQUIRE(diagnostics.has_value());
    REQUIRE(diagnostics->diagnostics.size() == 1);

    const auto aUri = session.openDocument(a, "import b\npass\n", 1);
    diagnostics = session.waitForDiagnostics(aUri, 1);
    REQUIRE(diagnostics.has_value());
    REQUIRE(diagnostics->diagnostics.size() == 1);
    CHECK(diagnostics->diagnostics.front().range.start.line == 0);
    CHECK(diagnostics->diagnostics.front().range.start.character == 0);
    CHECK(diagnosticMessage(diagnostics->diagnostics.front()).find("b.biu:1:1") != std::string::npos);
    CHECK(session.finishGracefully() == 0);
}

TEST_CASE("Lsp.FormattingAndErrorRecovery", "[lsp]")
{
    TempDir temp;
    const auto root = makePackageRoot(temp);
    const auto file = root / "demo.biu";
    writeFile(file, "pass\n");

    LspSession session(root);
    (void)session.initialize();
    const auto uri = session.openDocument(file, "  pass\n", 1);
    auto diagnostics = session.waitForDiagnostics(uri, 1);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());

    auto request = session.client().textDocumentFormatting(session.formattingParams(uri));
    REQUIRE(request.wait(15000));
    const auto formatResult = request.get();
    REQUIRE_FALSE(formatResult.isNull());
    REQUIRE(formatResult->size() == 1);
    CHECK(formatResult->front().newText == "    pass\n");
    CHECK(readFile(file) == "pass\n");

    session.changeDocument(uri, "    pass\n", 2);
    diagnostics = session.waitForDiagnostics(uri, 2);
    REQUIRE(diagnostics.has_value());
    request = session.client().textDocumentFormatting(session.formattingParams(uri));
    REQUIRE(request.wait(15000));
    const auto noChange = request.get();
    REQUIRE_FALSE(noChange.isNull());
    CHECK(noChange->empty());

    session.changeDocument(uri, "@\n", 3);
    diagnostics = session.waitForDiagnostics(uri, 3);
    REQUIRE(diagnostics.has_value());
    request = session.client().textDocumentFormatting(session.formattingParams(uri));
    REQUIRE(request.wait(15000));
    CHECK_THROWS_AS(request.get(), lsp::ResponseError);

    session.changeDocument(uri, "  pass\n", 4);
    diagnostics = session.waitForDiagnostics(uri, 4);
    REQUIRE(diagnostics.has_value());
    request = session.client().textDocumentFormatting(session.formattingParams(uri));
    REQUIRE(request.wait(15000));
    const auto recovered = request.get();
    REQUIRE_FALSE(recovered.isNull());
    REQUIRE(recovered->size() == 1);
    CHECK(recovered->front().newText == "    pass\n");
    CHECK(session.finishGracefully() == 0);
}

TEST_CASE("Lsp.UriWithSpaces", "[lsp]")
{
    TempDir temp;
    const auto root = temp.path / "workspace with spaces";
    writeFile(root / "package.yaml", "name: app\n");
    const auto file = root / "demo.biu";
    writeFile(file, "pass\n");

    LspSession session(root);
    (void)session.initialize();
    const auto uri = session.openDocument(file, "pass\n", 1);
    auto diagnostics = session.waitForDiagnostics(uri, 1);
    REQUIRE(diagnostics.has_value());
    CHECK(diagnostics->diagnostics.empty());
    CHECK(uri.toString().find("%20") != std::string::npos);
    CHECK(session.finishGracefully() == 0);
}
