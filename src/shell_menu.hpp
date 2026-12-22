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
            classes;       // "*" / "Directory" / "exefile" / "lnkfile"
        std::wstring args; // 命令参数模板，含 "%1" 占位符
    };

    // 内置的四个菜单项：
    //   文件/文件夹「查看占用」：*\Users、Directory\Users
    //   文件/文件夹「监控文件访问」：*\Monitor、Directory\Monitor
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

} // namespace fw
