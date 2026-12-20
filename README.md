# filewatcher

监听文件系统变化并作出响应。

> 状态：仓库为空，只有 Claude Code 的配置层；源码语言与技术栈尚未选定。

## Claude Code 配置

| 路径 | 作用 | 是否入库 |
|---|---|---|
| `CLAUDE.md` | 每次会话自动加载的项目约定 | 是 |
| `.claude/settings.json` | 团队共享的权限规则（allow / ask / deny） | 是 |
| `.claude/settings.local.json` | 个人覆盖，优先级高于上面那个 | 否（已 gitignore） |
| `.claude/commands/check.md` | `/check` 跑检查 | 是 |
| `.claude/commands/review.md` | `/review` 审查未提交改动 | 是 |
| `.claude/agents/reviewer.md` | 只读审查子智能体 | 是 |

需要个人权限覆盖时，新建 `.claude/settings.local.json`，格式与 `settings.json` 相同，
只写你要覆盖的那几项。
