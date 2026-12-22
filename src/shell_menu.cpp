#include "shell_menu.hpp"

#include <format>
#include <utility>
#include <vector>

namespace fw {
    namespace {

        struct key_guard {
            HKEY key = nullptr;
            explicit key_guard(HKEY h = nullptr) : key(h) {}
            ~key_guard() {
                if (key != nullptr) ::RegCloseKey(key);
            }
            key_guard(const key_guard &) = delete;
            key_guard &operator=(const key_guard &) = delete;
        };

        bool is_missing(LONG rc) {
            return rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND;
        }

        std::wstring win32_error_text(LONG code) {
            wchar_t *buf = nullptr;
            const DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                                 FORMAT_MESSAGE_FROM_SYSTEM |
                                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, static_cast<DWORD>(code), 0,
                reinterpret_cast<wchar_t *>(&buf), 0, nullptr);
            std::wstring s;
            if (n != 0 && buf != nullptr) {
                s.assign(buf, n);
                while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' ||
                                         s.back() == L' '))
                    s.pop_back();
            }
            if (buf != nullptr) ::LocalFree(buf);
            return s;
        }

        std::wstring reg_failure(
            const wchar_t *what, const std::wstring &key, LONG rc) {
            const std::wstring msg = win32_error_text(rc);
            if (msg.empty())
                return std::format(L"{} 失败: key={} err={}", what, key, rc);
            return std::format(
                L"{} 失败: key={} err={} —— {}", what, key, rc, msg);
        }

        std::wstring current_exe_path() {
            std::wstring buf(MAX_PATH, L'\0');
            for (;;) {
                const DWORD n = ::GetModuleFileNameW(
                    nullptr, buf.data(), static_cast<DWORD>(buf.size()));
                if (n == 0) return {};
                if (n < buf.size() - 1) {
                    buf.resize(n);
                    return buf;
                }
                if (buf.size() >= 32768) return {};
                buf.resize(buf.size() * 2);
            }
        }

        bool read_string(HKEY key, const wchar_t *name, std::wstring &out) {
            DWORD type = 0;
            DWORD bytes = 0;
            LONG rc =
                ::RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes);
            if (rc != ERROR_SUCCESS) return false;
            if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
            std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
            DWORD actual = bytes;
            rc = ::RegQueryValueExW(key, name, nullptr, &type,
                reinterpret_cast<BYTE *>(buf.data()), &actual);
            if (rc != ERROR_SUCCESS) return false;
            if (actual % sizeof(wchar_t) != 0) return false;
            buf.resize(actual / sizeof(wchar_t));
            while (!buf.empty() && buf.back() == L'\0')
                buf.pop_back();
            out = std::move(buf);
            return true;
        }

        bool value_exists(HKEY key, const wchar_t *name) {
            return ::RegQueryValueExW(key, name, nullptr, nullptr, nullptr,
                       nullptr) == ERROR_SUCCESS;
        }

        LONG write_string(
            HKEY key, const wchar_t *name, const std::wstring &v) {
            const DWORD bytes =
                static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t));
            return ::RegSetValueExW(key, name, 0, REG_SZ,
                reinterpret_cast<const BYTE *>(v.c_str()), bytes);
        }

        const wchar_t *target_name(const std::wstring &cls) {
            if (cls == L"*") return L"file";
            if (cls == L"Directory") return L"directory";
            if (cls == L"Drive") return L"drive";
            if (cls == L"exefile") return L"executable";
            if (cls == L"lnkfile") return L"shortcut";
            return cls.c_str();
        }

        shell_menu_entry inspect_entry(const shell_menu_options &opts,
            const std::wstring &target, const shell_menu_item &item,
            const std::wstring &key_path, const std::wstring &desired) {
            shell_menu_entry e;
            e.target = target;
            e.verb = item.verb;
            e.label = item.label;
            e.key = key_path;
            HKEY key = nullptr;
            const LONG rc =
                ::RegOpenKeyExW(opts.root, key_path.c_str(), 0, KEY_READ, &key);
            if (is_missing(rc)) {
                e.state = shell_menu_state::absent;
                return e;
            }
            if (rc != ERROR_SUCCESS) {
                e.state = shell_menu_state::broken;
                e.issue = reg_failure(L"RegOpenKeyExW", key_path, rc);
                return e;
            }
            key_guard entry_key{key};

            std::vector<std::wstring> issues;
            std::wstring mui;
            std::wstring def;
            const bool has_mui = read_string(entry_key.key, L"MUIVerb", mui);
            const bool has_def = read_string(entry_key.key, nullptr, def);
            if (!has_mui && !has_def) {
                issues.push_back(L"缺少显示名（默认值 / MUIVerb）");
            }
            else {
                const std::wstring &shown = has_mui ? mui : def;
                if (shown != item.label)
                    issues.push_back(
                        std::format(L"显示名不一致（当前为「{}」）", shown));
            }

            HKEY cmd = nullptr;
            const LONG cmd_rc =
                ::RegOpenKeyExW(entry_key.key, L"command", 0, KEY_READ, &cmd);
            if (cmd_rc != ERROR_SUCCESS) {
                issues.push_back(L"缺少 command 子键");
            }
            else {
                key_guard cmd_key{cmd};
                std::wstring command;
                if (read_string(cmd_key.key, nullptr, command)) {
                    e.command = command;
                    if (command != desired)
                        issues.push_back(L"命令与当前程序不一致");
                }
                else {
                    issues.push_back(L"command 子键缺少默认值");
                }
                if (value_exists(cmd_key.key, L"DelegateExecute"))
                    issues.push_back(L"command 子键含 DelegateExecute");
            }
            if (value_exists(entry_key.key, L"LegacyDisable"))
                issues.push_back(L"存在 LegacyDisable");
            if (value_exists(entry_key.key, L"ProgrammaticAccessOnly"))
                issues.push_back(L"存在 ProgrammaticAccessOnly");

            if (issues.empty()) {
                e.state = shell_menu_state::ok;
            }
            else {
                e.state = shell_menu_state::broken;
                for (size_t i = 0; i < issues.size(); ++i) {
                    if (i != 0) e.issue += L"；";
                    e.issue += issues[i];
                }
            }
            return e;
        }

        std::expected<void, std::wstring> write_entry(
            const shell_menu_options &opts, const shell_menu_item &item,
            const std::wstring &key_path, const std::wstring &desired) {
            HKEY key = nullptr;
            LONG rc = ::RegCreateKeyExW(opts.root, key_path.c_str(), 0, nullptr,
                REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &key,
                nullptr);
            if (rc != ERROR_SUCCESS)
                return std::unexpected(
                    reg_failure(L"RegCreateKeyExW", key_path, rc));
            key_guard entry_key{key};

            rc = write_string(entry_key.key, nullptr, item.label);
            if (rc == ERROR_SUCCESS)
                rc = write_string(entry_key.key, L"MUIVerb", item.label);
            if (rc != ERROR_SUCCESS)
                return std::unexpected(
                    reg_failure(L"RegSetValueExW", key_path, rc));
            // 禁用值会让资源管理器隐藏该菜单项，修复时一并清掉。
            ::RegDeleteValueW(entry_key.key, L"LegacyDisable");
            ::RegDeleteValueW(entry_key.key, L"ProgrammaticAccessOnly");

            HKEY cmd = nullptr;
            const std::wstring cmd_path = key_path + L"\\command";
            rc = ::RegCreateKeyExW(entry_key.key, L"command", 0, nullptr,
                REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &cmd,
                nullptr);
            if (rc != ERROR_SUCCESS)
                return std::unexpected(
                    reg_failure(L"RegCreateKeyExW", cmd_path, rc));
            key_guard cmd_key{cmd};
            rc = write_string(cmd_key.key, nullptr, desired);
            if (rc != ERROR_SUCCESS)
                return std::unexpected(
                    reg_failure(L"RegSetValueExW", cmd_path, rc));
            // 存在 DelegateExecute 时系统不会执行默认命令行。
            ::RegDeleteValueW(cmd_key.key, L"DelegateExecute");
            return {};
        }

        std::expected<std::wstring, std::wstring> delete_entry(
            const shell_menu_options &opts, const std::wstring &key_path) {
            HKEY probe = nullptr;
            LONG rc = ::RegOpenKeyExW(
                opts.root, key_path.c_str(), 0, KEY_READ, &probe);
            if (is_missing(rc)) return std::wstring(L"absent");
            if (rc != ERROR_SUCCESS)
                return std::unexpected(
                    reg_failure(L"RegOpenKeyExW", key_path, rc));
            ::RegCloseKey(probe);

            rc = ::RegDeleteTreeW(opts.root, key_path.c_str());
            if (rc != ERROR_SUCCESS && !is_missing(rc))
                return std::unexpected(
                    reg_failure(L"RegDeleteTreeW", key_path, rc));
            // RegDeleteTreeW 是否连同自身键一起删除因版本而异，再删一次兜底。
            rc = ::RegDeleteKeyW(opts.root, key_path.c_str());
            if (rc != ERROR_SUCCESS && !is_missing(rc))
                return std::unexpected(
                    reg_failure(L"RegDeleteKeyW", key_path, rc));
            return std::wstring(L"removed");
        }

    } // namespace

    std::vector<shell_menu_item> default_shell_menu_items() {
        return {
            {L"FileWatcherUsers", L"查看占用",
                {L"*", L"Directory", L"Drive"}, L"users \"%1\" --interface",
                // 盘符根展开出的 %1 形如 "D:\"，带引号时结尾反斜杠会转义
                // 右引号（CommandLineToArgvW 实测：--path "D:\" --interface
                // 解析成单个坏参数），盘符又不可能含空格，故用不带引号的 %1。
                L"users %1 --interface"},
            {L"FileWatcherMonitor", L"监控文件访问",
                {L"*", L"Directory", L"Drive"},
                L"monitor --path \"%1\" --interface",
                L"monitor --path %1 --interface"},
            // 后两项只挂 exefile/lnkfile，没有 Drive 类，
            // drive_args 省略，取头文件里的默认空串。
            {L"FileWatcherLaunchMonitor", L"启动并监视文件访问",
                {L"exefile", L"lnkfile"},
                L"monitor --launch \"%1\" --interface"},
            {L"FileWatcherExistingMonitor", L"监视现有进程文件访问",
                {L"exefile", L"lnkfile"},
                L"monitor --existing \"%1\" --interface"},
        };
    }

    namespace {

        // 「Drive」类用专用模板（占位符不带引号），其余类用 args。
        const std::wstring &args_for_class(
            const shell_menu_item &item, const std::wstring &cls) {
            if (cls == L"Drive" && !item.drive_args.empty())
                return item.drive_args;
            return item.args;
        }

    } // namespace

    std::expected<shell_menu_report, std::wstring> apply_shell_menu(
        shell_menu_action action, const shell_menu_options &options) {
        shell_menu_options opts = options;
        if (opts.exe_path.empty()) opts.exe_path = current_exe_path();
        if (opts.exe_path.empty())
            return std::unexpected(std::wstring(L"无法获取当前可执行文件路径"));
        if (opts.base.empty())
            return std::unexpected(std::wstring(L"菜单项配置不能为空"));
        if (opts.items.empty()) opts.items = default_shell_menu_items();
        for (const auto &item : opts.items) {
            if (item.verb.empty() || item.label.empty() ||
                item.classes.empty() || item.args.empty())
                return std::unexpected(std::wstring(L"菜单项配置不能为空"));
        }

        shell_menu_report report;
        for (const auto &item : opts.items) {
            for (const auto &cls : item.classes) {
                const std::wstring desired = std::format(
                    L"\"{}\" {}", opts.exe_path, args_for_class(item, cls));
                const std::wstring key_path =
                    opts.base + L"\\" + cls + L"\\shell\\" + item.verb;
                const std::wstring target = target_name(cls);
                if (action == shell_menu_action::query) {
                    report.entries.push_back(
                        inspect_entry(opts, target, item, key_path, desired));
                    continue;
                }
                if (action == shell_menu_action::add) {
                    shell_menu_entry before =
                        inspect_entry(opts, target, item, key_path, desired);
                    if (before.state == shell_menu_state::ok) {
                        before.action = L"unchanged";
                        report.entries.push_back(std::move(before));
                        continue;
                    }
                    auto written = write_entry(opts, item, key_path, desired);
                    if (!written) return std::unexpected(written.error());
                    shell_menu_entry after =
                        inspect_entry(opts, target, item, key_path, desired);
                    if (after.state != shell_menu_state::ok)
                        return std::unexpected(
                            std::format(L"写入后校验失败: key={} issue={}",
                                key_path, after.issue));
                    after.action = before.state == shell_menu_state::absent
                                       ? L"created"
                                       : L"repaired";
                    report.changed = true;
                    report.entries.push_back(std::move(after));
                    continue;
                }
                auto removed = delete_entry(opts, key_path);
                if (!removed) return std::unexpected(removed.error());
                shell_menu_entry entry;
                entry.target = target;
                entry.verb = item.verb;
                entry.label = item.label;
                entry.key = key_path;
                entry.state = shell_menu_state::absent;
                entry.action = *removed;
                if (*removed == L"removed") report.changed = true;
                report.entries.push_back(std::move(entry));
            }
        }
        return report;
    }

    namespace {

        std::wstring target_zh(const std::wstring &cls) {
            if (cls == L"file") return L"文件";
            if (cls == L"directory") return L"文件夹";
            if (cls == L"drive") return L"盘符";
            if (cls == L"executable") return L"可执行文件";
            if (cls == L"shortcut") return L"快捷方式";
            return cls;
        }

        std::wstring targets_zh(const shell_menu_item &item) {
            std::wstring out;
            for (size_t i = 0; i < item.classes.size(); ++i) {
                if (i != 0) out += L"、";
                const std::wstring &c = item.classes[i];
                if (c == L"*")
                    out += L"文件";
                else if (c == L"Directory")
                    out += L"文件夹";
                else if (c == L"Drive")
                    out += L"盘符";
                else if (c == L"exefile")
                    out += L"可执行文件";
                else if (c == L"lnkfile")
                    out += L"快捷方式";
                else
                    out += c;
            }
            return out;
        }

    } // namespace

    std::vector<shell_menu_summary> summarize_shell_menu(
        const shell_menu_report &report,
        const std::vector<shell_menu_item> &items) {
        std::vector<shell_menu_item> config =
            items.empty() ? default_shell_menu_items() : items;
        std::vector<shell_menu_summary> out;
        out.reserve(config.size());
        for (const auto &item : config) {
            shell_menu_summary s;
            s.verb = item.verb;
            s.label = item.label;
            s.targets = targets_zh(item);
            std::wstring detail;
            std::wstring first_command;
            for (const auto &e : report.entries) {
                if (e.verb != item.verb) continue;
                ++s.total;
                std::wstring line;
                switch (e.state) {
                case shell_menu_state::ok:
                    ++s.ok;
                    if (first_command.empty()) first_command = e.command;
                    line = target_zh(e.target) + L"：" + e.command;
                    break;
                case shell_menu_state::broken:
                    ++s.broken;
                    line =
                        target_zh(e.target) + L"：" +
                        (e.issue.empty() ? std::wstring(L"需要修复") : e.issue);
                    break;
                case shell_menu_state::absent:
                    ++s.absent;
                    break;
                }
                if (!line.empty()) {
                    if (!detail.empty()) detail += L"\n";
                    detail += line;
                }
            }
            const bool all_healthy = s.total > 0 && s.ok == s.total;
            detail = all_healthy ? first_command : detail;
            if (all_healthy) {
                s.status = L"已安装";
            }
            else if (s.broken > 0) {
                s.status = std::format(L"已损坏（{} 项需修复）", s.broken);
            }
            else if (s.ok == 0 && s.absent == s.total) {
                s.status = L"未安装";
            }
            else if (s.ok + s.absent == s.total) {
                s.status = std::format(L"部分安装（{}/{}）", s.ok, s.total);
            }
            else {
                s.status = std::format(L"已安装 {}/{}", s.ok, s.total);
            }
            s.detail = detail;
            out.push_back(std::move(s));
        }
        return out;
    }

} // namespace fw
