#ifndef BIU_RT_STARTUP_H
#define BIU_RT_STARTUP_H

// 生成可执行文件的运行期启动入口（docs/compile.md §7）。
// 启动 API 声明在 runtime.h 中（biu_runtime_run_module）；本头供生成代码稳定 include，
// 不依赖编译环境 / JIT。

#include "runtime.h"

#endif // BIU_RT_STARTUP_H
