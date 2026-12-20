# Mobius 语言参考

本目录是 Mobius 语言参考的独立文档源。它面向 Mobius 语言使用者，按词法、类型、表达式、语句、声明、模块、执行与内建类型组织；`docs/` 中的编译器实现、调试、LSP、LLDB 和 VSCode 资料不属于本参考。

## 前置条件

- mdBook（当前构建已在 **v0.4.18** 上验证）；
- Node.js 与 npm（用于 Pagefind 构建依赖；Pagefind 版本由 `package-lock.json` 固定）；
- Python 3（仅用于构建后通过静态 HTTP 服务器预览站点，可用任意静态 HTTP 服务器替代）。

## 构建与预览

在仓库根目录执行：

```bash
npm --prefix language-reference ci
npm --prefix language-reference run build
```

也可以进入本目录后执行同样的命令。`build` 脚本先运行 `mdbook build` 生成 `book/`，再运行 Pagefind 为生成站点建立中文搜索索引。构建过程会临时从搜索索引中排除 mdBook 生成的导航性重复页面（`index.html`、`print.html`、`404.html`），随后恢复这些页面，避免搜索结果重复；Pagefind 只索引页面的 `#content` 正文区域，因此搜索结果标题使用章节标题而不是站点页眉标题。

Pagefind 通过 HTTP 读取搜索索引，请构建后启动静态 HTTP 服务器预览，不要直接用 `file://` 打开页面：

```bash
python3 -m http.server 8000 --directory language-reference/book
```

然后打开 `http://127.0.0.1:8000/`。`mdbook serve` 只用于内容预览；需要在构建后重新运行 Pagefind 才能验证搜索。

生成的 `language-reference/book/` 和 `language-reference/node_modules/` 已被版本控制忽略。语言参考的构建独立于 CMake，也不会进入 CMake 安装树或 Debian 包。

## 写作约定

- 标题、说明性正文、章节导航、状态说明和术语解释使用简体中文。
- 代码块、关键字、类型名、命令、错误原文和必要英文术语保留源码原文；不要用整段英文替代中文说明。
- 规范用语使用“必须”“不得”“应当”“可以”，其含义见 [引言](src/introduction.md)。
- 完整可执行示例必须能用当前 `biu` 编译并运行；不能完整运行的片段需要明确说明它不是完整程序。
- 只记录当前实现支持的语言行为；未实现、实验性或有已知限制的构造集中列在“实现状态与未覆盖特性”附录中。
- 语言行为变更时，同步修改对应章节、关键字/运算符附录和状态附录，并重新验证示例和站点构建。
