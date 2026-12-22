#pragma once

#include <expected>
#include <string>
#include <vector>
#include <windows.h>

namespace fw {

    // 一项右键菜单的配置：显示名、挂在哪些文件类上、以及传给 fwcli 的参数。
    struct shell_menu_item {
        std::wstring verb;  // shell 动词键名，如 FileWatcherUsers
        std::wstring label; // 菜单显示名
        std::vector<std::wstring>
            classes;       // "*" / "Directory" / "Drive" / "exefile" / "lnkfile"
        std::wstring args; // 命令参数模板，含 "%1" 占位符
        // "Drive" 类专用模板；为空时 Drive 沿用 args。盘符根展开出的 %1
        // 形如 "D:\"，结尾反斜杠会转义右引号（CommandLineToArgvW 规则），
        // 所以 Drive 的占位符不能带引号（盘符根不可能含空格）。
        // 带默认值初始化：不挂 Drive 的项（exefile/lnkfile）可少写一格，
        // 也不会触发 clangd 的 -Wmissing-field-initializers。
        std::wstring drive_args = L"";
    };

    // 内置的四个菜单项：
    //   文件/文件夹/盘符「查看占用」：*\Users、Directory\Users、Drive\Users
    //   文件/文件夹/盘符「监控文件访问」：*\Monitor、Directory\Monitor、Drive\Monitor
    //   可执行文件/快捷方式「启动并监视文件访问」：exefile/lnkfile\LaunchMonitor
    //   可执行文件/快捷方式「监视现有进程文件访问」：exefile/lnkfile\ExistingMonitor
    [[nodiscard]] std::vector<shell_menu_item> default_shell_menu_items();

    // 资源管理器右键菜单项的注册表管理（HKCU，写入本身无需管理员）：
    //   每个菜单项按 classes 写到 <base>\<class>\shell\<verb>，
    //   显示名写在键默认值与 MUIVerb，命令写在 command 子键默认值。
    struct shell_menu_options {
        HKEY root = HKEY_CURRENT_USER;
        std::wstring base = L"Software\\Classes";
        std::wstring exe_path; // 为空时取当前进程的可执行文件全路径
        // 为空时使用 default_shell_menu_items()；测试可传自定义项。
        std::vector<shell_menu_item> items;
    };

    enum class shell_menu_action {
        add,    // 添加；已存在但损坏或指向旧程序时重写修复
        remove, // 移除全部菜单项
        query,  // 只查询状态
    };

    enum class shell_menu_state {
        absent,
        ok,
        broken,
    };

    struct shell_menu_entry {
        std::wstring target; // "file" / "directory" / "executable" / "shortcut"
        std::wstring verb;
        std::wstring label;
        std::wstring key; // 相对于 root 的注册表路径
        shell_menu_state state = shell_menu_state::absent;
        std::wstring command; // 当前 command 值（不存在时为空）
        std::wstring issue;   // broken 的原因
        std::wstring
            action; // add: created/repaired/unchanged；remove: removed/absent
    };

    struct shell_menu_report {
        std::vector<shell_menu_entry> entries;
        bool changed = false;
    };

    [[nodiscard]] std::expected<shell_menu_report, std::wstring>
    apply_shell_menu(
        shell_menu_action action, const shell_menu_options &options = {});

    // 把 apply_shell_menu 的报告按「菜单项」（verb）汇总，供界面展示分项
    // 状态与执行分项管理：一项菜单对应 2~3 条注册表键（文件+文件夹+盘符，
    // 或可执行文件+快捷方式）。
    struct shell_menu_summary {
        std::wstring verb;
        std::wstring label;
        std::wstring targets; // 中文对象名，如「文件、文件夹」
        std::size_t total = 0;
        std::size_t ok = 0;
        std::size_t broken = 0;
        std::size_t absent = 0;
        std::wstring
            status; // 未安装 / 已安装 / 已损坏（N 项需修复）/ 部分安装（N/M）
        std::wstring detail; // 命令或问题说明（多行）
        [[nodiscard]] bool healthy() const {
            return total > 0 && ok == total;
        }
        [[nodiscard]] bool installed() const {
            return ok + broken > 0;
        }
    };

    // items 为空时按 default_shell_menu_items() 的顺序汇总。
    [[nodiscard]] std::vector<shell_menu_summary> summarize_shell_menu(
        const shell_menu_report &report,
        const std::vector<shell_menu_item> &items = {});

} // namespace fw
