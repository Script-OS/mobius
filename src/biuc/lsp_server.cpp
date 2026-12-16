// `biu ls` language server 实现（stdio LSP；docs/cli.md §9）
#include "lsp_server.hpp"

#include "config.h"

#include "compile_manager.hpp"
#include "entry_resolution.hpp"
#include "format.hpp"
#include "lsp_support.hpp"

#include <lsp/error.h>
#include <lsp/io/standard_io.h>
#include <lsp/messages.h>
#include <lsp/server_endpoint.h>

#include <atomic>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <unistd.h>

namespace biuc
{
namespace
{
    constexpr const char *SERVER_NAME = "biu ls";
    constexpr const char *COMPILER_SOURCE = "biu";

    // 单次诊断编译的临时目录（RAII：成功/失败/异常都清理；位置在系统临时目录）。
    class DiagnosticTempDir
    {
    public:
        DiagnosticTempDir()
        {
            static std::atomic<unsigned long long> sequence{0};
            const auto id = sequence.fetch_add(1, std::memory_order_relaxed);
            const auto name = "biuc_ls_" + std::to_string(static_cast<long>(::getpid())) + "_" +
                              std::to_string(id);
            path_ = std::filesystem::temp_directory_path() / name;
            std::error_code ec;
            std::filesystem::create_directories(path_, ec);
            if (ec)
                throw std::runtime_error("无法创建 LSP 临时目录 " + path_.string() + "：" + ec.message());
        }

        ~DiagnosticTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }

        DiagnosticTempDir(const DiagnosticTempDir &) = delete;
        DiagnosticTempDir &operator=(const DiagnosticTempDir &) = delete;

        const std::filesystem::path &path() const { return path_; }

    private:
        std::filesystem::path path_;
    };

    struct Document
    {
        lsp::DocumentUri uri;
        std::string text;
        int version = 0;
    };

    // 诊断编译和格式化共用的文档/编译服务。所有回调均在 lsp-framework 的消息循环线程执行。
    class LanguageServer
    {
    public:
        explicit LanguageServer(lsp::io::Stream &io) : endpoint_(io) { registerHandlers(); }

        int run()
        {
            try
            {
                endpoint_.runMessageLoop();
            }
            catch (const std::exception &e)
            {
                std::cerr << "biu ls: " << e.what() << "\n";
                return 1;
            }
            return shutdownRequested_ && exitReceived_ ? 0 : 1;
        }

    private:
        lsp::ServerEndpoint endpoint_;
        std::map<std::filesystem::path, Document> documents_;
        std::optional<std::filesystem::path> libraryRoot_;
        bool shutdownRequested_ = false;
        bool exitReceived_ = false;

        static std::optional<std::filesystem::path> filePathOf(const lsp::DocumentUri &uri)
        {
            if (!uri.isFileUri())
                return std::nullopt;
            try
            {
                return lsp_support::normalizePath(std::filesystem::path(uri.fsPath()));
            }
            catch (...)
            {
                return std::nullopt;
            }
        }

        static bool isBiuFile(const std::filesystem::path &path)
        {
            return path.extension() == ".biu";
        }

        void registerHandlers()
        {
            endpoint_.onInitialize([this](lsp::InitializeParams &&params) -> lsp::InitializeResult {
                        rememberRoot(params);
                        return lsp::InitializeResult{
                            .capabilities = lsp::ServerCapabilities{
                                .positionEncoding = lsp::PositionEncodingKind::UTF16,
                                .textDocumentSync = lsp::TextDocumentSyncOptions{
                                    .openClose = true,
                                    .change = lsp::TextDocumentSyncKind::Full,
                                },
                                .documentFormattingProvider = true,
                            },
                            .serverInfo = lsp::ServerInfo{
                                .name = SERVER_NAME,
                                .version = VERISON_STRING,
                            },
                        };
                    })
                .onInitialized([](lsp::InitializedParams &&) {})
                .onShutdown([this]() -> lsp::ShutdownResult {
                    shutdownRequested_ = true;
                    return {};
                })
                .onExit([this]() { exitReceived_ = true; })
                .onTextDocumentDidOpen([this](lsp::DidOpenTextDocumentParams &&params) {
                    didOpen(std::move(params));
                })
                .onTextDocumentDidChange([this](lsp::DidChangeTextDocumentParams &&params) {
                    didChange(std::move(params));
                })
                .onTextDocumentDidClose([this](lsp::DidCloseTextDocumentParams &&params) {
                    didClose(std::move(params));
                })
                .onTextDocumentFormatting([this](lsp::DocumentFormattingParams &&params)
                                              -> lsp::TextDocumentFormattingResult { return format(std::move(params)); });
        }

        void rememberRoot(const lsp::InitializeParams &params)
        {
            std::filesystem::path root;
            if (params.workspaceFolders && !params.workspaceFolders->isNull() &&
                !params.workspaceFolders->value().empty())
            {
                const auto &folder = params.workspaceFolders->value().front();
                if (const auto path = filePathOf(folder.uri))
                    root = *path;
            }
            if (root.empty() && !params.rootUri.isNull())
            {
                if (const auto path = filePathOf(params.rootUri.value()))
                    root = *path;
            }
            if (!root.empty())
                libraryRoot_ = root;
        }

        std::filesystem::path resolverRoot(const std::filesystem::path &documentPath) const
        {
            if (libraryRoot_ && std::filesystem::is_directory(*libraryRoot_))
                return *libraryRoot_;
            return documentPath.parent_path();
        }

        std::shared_ptr<const CompileManager::SourceOverlay> makeOverlay() const
        {
            CompileManager::SourceOverlay overlay;
            for (const auto &[path, document] : documents_)
                overlay.emplace(path, document.text);
            return std::make_shared<const CompileManager::SourceOverlay>(std::move(overlay));
        }

        void publish(const lsp::DocumentUri &uri, std::vector<lsp::Diagnostic> diagnostics,
                     int version)
        {
            endpoint_.textDocumentPublishDiagnostics({
                .uri = uri,
                .diagnostics = std::move(diagnostics),
                .version = version,
            });
        }

        std::vector<lsp::Diagnostic> computeDiagnostics(const std::filesystem::path &documentPath,
                                                         const Document &document) const
        {
            try
            {
                std::string resolveError;
                auto entry = resolveBuildEntry(documentPath, resolveError);
                if (!entry)
                    return {makeFallbackDiagnostic(resolveError)};

                auto resolver = std::make_shared<package::ModuleResolver>(resolverRoot(documentPath));
                auto modulePath = resolveEntryModulePath(entry->implPath, entry->isDir, resolver, resolveError);
                if (!modulePath)
                    return {makeFallbackDiagnostic(resolveError.empty() ? "入口模块解析失败" : resolveError)};

                try
                {
                    DiagnosticTempDir temp;
                    auto overlay = makeOverlay();
                    CompileManager manager(temp.path(), std::move(resolver), std::move(overlay));
                    manager.clean();
                    manager.emit(*modulePath).wait();
                    return {};
                }
                catch (const std::exception &e)
                {
                    return {makeCompilerDiagnostic(documentPath, document.text, e.what())};
                }
            }
            catch (const std::exception &e)
            {
                return {makeFallbackDiagnostic(e.what())};
            }
        }

        static lsp::Diagnostic makeFallbackDiagnostic(const std::string &message)
        {
            return lsp::Diagnostic{
                .range = lsp::Range{
                    .start = lsp::Position{.line = 0, .character = 0},
                    .end = lsp::Position{.line = 0, .character = 0},
                },
                .message = message.empty() ? std::string("biu: 编译诊断失败") : std::string("biu: ") + message,
                .severity = lsp::DiagnosticSeverity::Error,
                .source = COMPILER_SOURCE,
            };
        }

        static lsp::Diagnostic makeCompilerDiagnostic(const std::filesystem::path &documentPath,
                                                       const std::string &documentText,
                                                       const std::string &rawError)
        {
            lsp::Range range{.start = {.line = 0, .character = 0}, .end = {.line = 0, .character = 0}};
            if (auto parsed = lsp_support::parseCompilerError(rawError))
            {
                const auto errorPath = lsp_support::normalizePath(parsed->file);
                if (errorPath == documentPath)
                {
                    if (auto diagnosticRange = lsp_support::diagnosticRange(documentText, parsed->line, parsed->column))
                        range = *diagnosticRange;
                }
            }
            return lsp::Diagnostic{
                .range = range,
                .message = rawError,
                .severity = lsp::DiagnosticSeverity::Error,
                .source = COMPILER_SOURCE,
            };
        }

        void didOpen(lsp::DidOpenTextDocumentParams &&params)
        {
            auto path = filePathOf(params.textDocument.uri);
            if (!path || !isBiuFile(*path))
                return;
            Document document{
                .uri = params.textDocument.uri,
                .text = std::move(params.textDocument.text),
                .version = params.textDocument.version,
            };
            documents_[*path] = std::move(document);
            publish(documents_[*path].uri, computeDiagnostics(*path, documents_[*path]),
                    documents_[*path].version);
        }

        void didChange(lsp::DidChangeTextDocumentParams &&params)
        {
            auto path = filePathOf(params.textDocument.uri);
            if (!path || !isBiuFile(*path))
                return;
            auto it = documents_.find(*path);
            if (it == documents_.end())
                return;
            // 服务声明 full sync；取最后一个全文变化（组合式客户端仍会给出完整文本）。
            for (const auto &change : params.contentChanges)
            {
                if (const auto *whole = std::get_if<lsp::TextDocumentContentChangeWholeDocument>(&change))
                    it->second.text = whole->text;
            }
            it->second.version = params.textDocument.version;
            publish(it->second.uri, computeDiagnostics(*path, it->second), it->second.version);
        }

        void didClose(lsp::DidCloseTextDocumentParams &&params)
        {
            auto path = filePathOf(params.textDocument.uri);
            if (!path || !isBiuFile(*path))
                return;
            auto it = documents_.find(*path);
            if (it == documents_.end())
                return;
            const auto uri = it->second.uri;
            documents_.erase(it);
            publish(uri, {}, 0);
        }

        lsp::TextDocumentFormattingResult format(const lsp::DocumentFormattingParams &params)
        {
            auto path = filePathOf(params.textDocument.uri);
            if (!path || !isBiuFile(*path))
                throw lsp::RequestError(lsp::MessageError::InvalidParams, "文档不是已打开的 .biu 文档");
            auto it = documents_.find(*path);
            if (it == documents_.end())
                throw lsp::RequestError(lsp::MessageError::InvalidParams, "文档未打开");

            std::string formatted;
            try
            {
                formatted = formatSource(path->string(), it->second.text);
            }
            catch (const std::exception &e)
            {
                throw lsp::RequestError(lsp::MessageError::RequestFailed, e.what());
            }

            lsp::TextDocumentFormattingResult result;
            if (formatted == it->second.text)
            {
                result = std::vector<lsp::TextEdit>{};
                return result;
            }
            result = std::vector<lsp::TextEdit>{lsp::TextEdit{
                .range = lsp_support::fullDocumentRange(it->second.text),
                .newText = std::move(formatted),
            }};
            return result;
        }
    };
} // namespace

int runLanguageServer()
{
    try
    {
        LanguageServer server(lsp::io::standardIO());
        return server.run();
    }
    catch (const std::exception &e)
    {
        std::cerr << "biu: " << e.what() << "\n";
        return 1;
    }
}
} // namespace biuc
