# filewatcher

监听文件系统变化并作出响应。

> 状态：技术栈已定 —— C++23 / MSVC / CMake，只做 Windows。已有两个功能：
> 查询某个文件或文件夹正被哪些进程使用（`fwcli users <文件|目录>`，支持文本 / JSON /
> `--interface` Win32 图形界面并终止占用进程），通过 `fwcli manage add|remove|status`
> 在资源管理器右键菜单中添加（含修复）或移除四项菜单：文件、文件夹和盘符的「查看占用」「监控文件访问」
> （`--path`），可执行文件和快捷方式的「启动并监视文件访问」（`--launch`）「监视现有进程文件访问」
> （`--existing`），不带参数运行打开主界面（快捷调用各界面、右键菜单分项管理、提示与帮助），以及按进程树监控文件操作
> （`fwcli monitor --pid <pid>` / `--path` / `--launch` / `--existing`，支持 `--interface` Win32 图形界面，ETW 需要管理员权限，`fwcli` 以管理员清单构建，启动会弹 UAC）。`watcher.*` 仍是占位实现。
> 构建与测试命令见 `CLAUDE.md` 的「常用命令」。

## Claude Code 配置

| 路径 | 作用 | 是否入库 |
|---|---|---|
| `CLAUDE.md` | 每次会话自动加载的项目约定 | 是 |
| `.claude/settings.json` | 团队共享的权限规则（当前 `defaultMode: bypassPermissions`，只有 allow / deny 两层，无 ask） | 是 |
| `.claude/settings.local.json` | 个人覆盖，优先级高于上面那个 | 否（已 gitignore） |
| `.claude/commands/check.md` | `/check` 跑检查 | 是 |
| `.claude/commands/review.md` | `/review` 审查未提交改动 | 是 |
| `.claude/agents/reviewer.md` | 只读审查子智能体 | 是 |
| `.gitattributes` | 统一换行符（`*.bat` 钉成 CRLF，其余 LF） | 是 |

需要个人权限覆盖时，新建 `.claude/settings.local.json`，格式与 `settings.json` 相同，
只写你要覆盖的那几项。

## 文档

- [用户使用说明](docs/usage.md) —— `fwcli` 的构建、权限、`users` / `manage` / `monitor` 子命令用法与输出说明
- [环境与工具链结论](docs/environment.md) —— MSVC 工具链实测、vcvars64 的五个坑、clangd/IntelliSense；
  `CLAUDE.md` 只留硬结论摘要，细节在这里
