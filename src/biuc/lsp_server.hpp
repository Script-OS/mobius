// `biu ls` language server（stdio LSP；docs/cli.md §9）
#ifndef BIUC_LSP_SERVER_HPP
#define BIUC_LSP_SERVER_HPP

namespace biuc
{
    // 启动 stdio LSP 服务并运行消息循环；正常 shutdown+exit 返回 0，其他退出/错误返回非零。
    int runLanguageServer();
} // namespace biuc

#endif // BIUC_LSP_SERVER_HPP
