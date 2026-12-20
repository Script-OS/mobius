// 生成 mdBook 站点并用 Pagefind 建立中文搜索索引。
// mdBook 还会生成 index.html、print.html、404.html 等导航性页面；它们与章节正文重复，
// 仅在 Pagefind 索引阶段临时移出，构建结束后立即恢复，避免搜索结果重复。
// 索引范围限定为 #content 正文，避免把 mdBook 页眉的站点标题当作所有页面的标题。

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

function run(command, args) {
    const result = spawnSync(command, args, { cwd: root, stdio: "inherit" });
    if (result.error) throw result.error;
    if (result.status !== 0) {
        const error = new Error(`${command} 退出码 ${result.status ?? 1}`);
        error.exitCode = result.status ?? 1;
        throw error;
    }
}

const siteDir = path.join(root, "book");
const excluded = ["index.html", "print.html", "404.html"];
const moved = [];

try {
    run("mdbook", ["build"]);

    for (const name of excluded) {
        const source = path.join(siteDir, name);
        if (!fs.existsSync(source)) continue;
        const target = path.join(siteDir, `.${name}.pagefind-skip`);
        fs.renameSync(source, target);
        moved.push({ source, target });
    }

    run("pagefind", ["--site", "book", "--root-selector", "#content"]);
} catch (error) {
    console.error(`文档构建失败：${error.message}`);
    process.exitCode = error.exitCode ?? 1;
} finally {
    for (const { source, target } of moved) {
        if (fs.existsSync(target)) fs.renameSync(target, source);
    }
}
