#include "shell_menu.hpp"

#include <format>
#include <print>
#include <string>
#include <windows.h>

// shell_menu 测试：全部写在本进程独有的 HKCU\Software 临时键下，结束后清理，
// 不读写真实的 Classes 右键菜单项。所有操作都是同步注册表调用，有界。
namespace {

    int failures = 0;

    void check(const bool cond, const std::string &what) {
        std::println("{} {}", cond ? "  ok  " : "  FAIL", what);
        if (!cond) ++failures;
    }

    void remove_tree(HKEY root, const std::wstring &path) {
        ::RegDeleteTreeW(root, path.c_str());
        ::RegDeleteKeyW(root, path.c_str());
    }

    bool set_reg_sz(HKEY root, const std::wstring &path, const wchar_t *name,
        const std::wstring &value) {
        HKEY key = nullptr;
        if (::RegCreateKeyExW(root, path.c_str(), 0, nullptr,
                REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key,
                nullptr) != ERROR_SUCCESS)
            return false;
        const DWORD bytes =
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
        const LONG rc = ::RegSetValueExW(key, name, 0, REG_SZ,
            reinterpret_cast<const BYTE *>(value.c_str()), bytes);
        ::RegCloseKey(key);
        return rc == ERROR_SUCCESS;
    }

    bool value_absent(
        HKEY root, const std::wstring &path, const wchar_t *name) {
        HKEY key = nullptr;
        if (::RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &key) !=
            ERROR_SUCCESS)
            return true;
        const LONG rc =
            ::RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr);
        ::RegCloseKey(key);
        return rc == ERROR_FILE_NOT_FOUND;
    }

    const fw::shell_menu_entry *find_entry(const fw::shell_menu_report &r,
        const std::wstring &verb, const std::wstring &target) {
        for (const auto &e : r.entries) {
            if (e.verb == verb && e.target == target) return &e;
        }
        return nullptr;
    }

    void test_default_items() {
        const auto items = fw::default_shell_menu_items();
        check(items.size() == 4, "four default menu items");
        auto has_item = [&](const std::wstring &verb, const std::wstring &label,
                            const std::vector<std::wstring> &classes,
                            const std::wstring &args) {
            for (const auto &it : items) {
                if (it.verb == verb && it.label == label &&
                    it.classes == classes && it.args == args)
                    return true;
            }
            return false;
        };
        auto drive_args_of = [&](const std::wstring &verb) {
            for (const auto &it : items)
                if (it.verb == verb) return it.drive_args;
            return std::wstring{};
        };
        check(has_item(L"FileWatcherUsers", L"查看占用",
                  {L"*", L"Directory", L"Drive"}, L"users \"%1\" --interface"),
            "users menu item for files, directories and drives");
        check(has_item(L"FileWatcherMonitor", L"监控文件访问",
                  {L"*", L"Directory", L"Drive"},
                  L"monitor --path \"%1\" --interface"),
            "monitor-path menu item for files, directories and drives");
        check(has_item(L"FileWatcherLaunchMonitor", L"启动并监视文件访问",
                  {L"exefile", L"lnkfile"},
                  L"monitor --launch \"%1\" --interface"),
            "launch-and-monitor menu item for executables and shortcuts");
        check(has_item(L"FileWatcherExistingMonitor", L"监视现有进程文件访问",
                  {L"exefile", L"lnkfile"},
                  L"monitor --existing \"%1\" --interface"),
            "existing-process menu item for executables and shortcuts");
        // 盘符根目录 %1 展开成 "D:\"，结尾反斜杠会转义右引号，
        // 所以 Drive 类模板必须用不带引号的 %1。
        check(drive_args_of(L"FileWatcherUsers") == L"users %1 --interface",
            "drive users command keeps the placeholder unquoted");
        check(drive_args_of(L"FileWatcherMonitor") ==
                  L"monitor --path %1 --interface",
            "drive monitor-path command keeps the placeholder unquoted");
    }

    void test_shell_menu_lifecycle() {
        const std::wstring base = std::format(
            L"Software\\fw_shell_menu_test_{}", ::GetCurrentProcessId());
        struct cleanup {
            std::wstring base;
            ~cleanup() {
                remove_tree(HKEY_CURRENT_USER, base);
            }
        } guard{base};
        remove_tree(HKEY_CURRENT_USER, base);

        fw::shell_menu_options opts;
        opts.root = HKEY_CURRENT_USER;
        opts.base = base;
        opts.exe_path = L"C:\\Tools\\fwcli.exe";

        auto q0 = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        check(q0.has_value() && q0->entries.size() == 10 && !q0->changed,
            "query reports ten entries, unchanged");
        if (q0) {
            bool all_absent = true;
            for (const auto &e : q0->entries) {
                if (e.state != fw::shell_menu_state::absent ||
                    e.label.empty() || e.verb.empty())
                    all_absent = false;
            }
            check(all_absent, "all entries initially absent");
            const auto *users_file =
                find_entry(*q0, L"FileWatcherUsers", L"file");
            const auto *users_dir =
                find_entry(*q0, L"FileWatcherUsers", L"directory");
            const auto *launch_exe =
                find_entry(*q0, L"FileWatcherLaunchMonitor", L"executable");
            const auto *launch_lnk =
                find_entry(*q0, L"FileWatcherLaunchMonitor", L"shortcut");
            check(
                users_file &&
                    users_file->key == base + L"\\*\\shell\\FileWatcherUsers" &&
                    users_dir &&
                    users_dir->key ==
                        base + L"\\Directory\\shell\\FileWatcherUsers",
                "users entries target file and directory classes");
            check(
                launch_exe &&
                    launch_exe->key ==
                        base + L"\\exefile\\shell\\FileWatcherLaunchMonitor" &&
                    launch_lnk &&
                    launch_lnk->key ==
                        base + L"\\lnkfile\\shell\\FileWatcherLaunchMonitor",
                "launch entries target exefile and lnkfile classes");
            const auto *users_drive =
                find_entry(*q0, L"FileWatcherUsers", L"drive");
            check(users_drive && users_drive->key ==
                      base + L"\\Drive\\shell\\FileWatcherUsers",
                "users entry also targets the drive class");
        }

        auto a1 = fw::apply_shell_menu(fw::shell_menu_action::add, opts);
        check(a1.has_value() && a1->changed, "first add changes registry");
        if (a1) {
            for (const auto &e : a1->entries) {
                check(e.state == fw::shell_menu_state::ok &&
                          e.action == L"created",
                    std::string("add created valid entry for ") +
                        (e.target == L"file"            ? "file"
                            : e.target == L"directory"  ? "directory"
                            : e.target == L"drive"      ? "drive"
                            : e.target == L"executable" ? "executable"
                                                        : "shortcut"));
            }
            const auto *users_file =
                find_entry(*a1, L"FileWatcherUsers", L"file");
            const auto *monitor_dir =
                find_entry(*a1, L"FileWatcherMonitor", L"directory");
            const auto *launch_exe =
                find_entry(*a1, L"FileWatcherLaunchMonitor", L"executable");
            const auto *existing_lnk =
                find_entry(*a1, L"FileWatcherExistingMonitor", L"shortcut");
            check(users_file &&
                      users_file->command ==
                          L"\"C:\\Tools\\fwcli.exe\" users \"%1\" --interface",
                "users command");
            check(monitor_dir && monitor_dir->label == L"监控文件访问" &&
                      monitor_dir->command ==
                          L"\"C:\\Tools\\fwcli.exe\" monitor --path \"%1\" "
                          L"--interface",
                "monitor-path command on directory");
            check(launch_exe && launch_exe->label == L"启动并监视文件访问" &&
                      launch_exe->command ==
                          L"\"C:\\Tools\\fwcli.exe\" monitor --launch \"%1\" "
                          L"--interface",
                "launch-and-monitor command on exefile");
            check(existing_lnk &&
                      existing_lnk->label == L"监视现有进程文件访问" &&
                      existing_lnk->command ==
                          L"\"C:\\Tools\\fwcli.exe\" monitor --existing \"%1\" "
                          L"--interface",
                "existing-process command on lnkfile");
            // 盘符根展开出的 %1 以反斜杠结尾，引号模板会被命令行解析吞掉，
            // 所以 Drive 键写的是不带引号的 %1。
            const auto *users_drive =
                find_entry(*a1, L"FileWatcherUsers", L"drive");
            const auto *monitor_drive =
                find_entry(*a1, L"FileWatcherMonitor", L"drive");
            check(users_drive && users_drive->command ==
                          L"\"C:\\Tools\\fwcli.exe\" users %1 --interface",
                "drive users command is unquoted");
            check(monitor_drive && monitor_drive->command ==
                          L"\"C:\\Tools\\fwcli.exe\" monitor --path %1 "
                          L"--interface",
                "drive monitor-path command is unquoted");
        }

        auto a2 = fw::apply_shell_menu(fw::shell_menu_action::add, opts);
        check(a2.has_value() && !a2->changed, "second add is idempotent");
        if (a2) {
            for (const auto &e : a2->entries)
                check(e.state == fw::shell_menu_state::ok &&
                          e.action == L"unchanged",
                    "second add leaves entry unchanged");
        }

        // 破坏文件「查看占用」项：改显示名、改旧命令、加禁用值与
        // DelegateExecute
        const std::wstring file_key = base + L"\\*\\shell\\FileWatcherUsers";
        check(set_reg_sz(HKEY_CURRENT_USER, file_key, L"MUIVerb", L"旧名字"),
            "corrupt MUIVerb");
        check(set_reg_sz(HKEY_CURRENT_USER, file_key + L"\\command", nullptr,
                  L"\"C:\\Old\\fwcli.exe\" users \"%1\" --interface"),
            "corrupt command");
        check(set_reg_sz(HKEY_CURRENT_USER, file_key, L"LegacyDisable", L""),
            "set LegacyDisable");
        check(
            set_reg_sz(HKEY_CURRENT_USER, file_key + L"\\command",
                L"DelegateExecute", L"{00000000-0000-0000-0000-000000000000}"),
            "set DelegateExecute");

        auto q1 = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        check(
            q1.has_value() && q1->entries.size() == 10, "query after corrupt");
        if (q1) {
            const auto *f = find_entry(*q1, L"FileWatcherUsers", L"file");
            const auto *d = find_entry(*q1, L"FileWatcherUsers", L"directory");
            const auto *monitor_file =
                find_entry(*q1, L"FileWatcherMonitor", L"file");
            check(f && f->state == fw::shell_menu_state::broken &&
                      !f->issue.empty() &&
                      f->command ==
                          L"\"C:\\Old\\fwcli.exe\" users \"%1\" --interface",
                "corrupted file entry reported broken with current command");
            check(d && d->state == fw::shell_menu_state::ok,
                "directory entry still ok");
            check(
                monitor_file && monitor_file->state == fw::shell_menu_state::ok,
                "other menu item untouched");
        }

        auto r1 = fw::apply_shell_menu(fw::shell_menu_action::add, opts);
        check(r1.has_value() && r1->changed, "repair changes registry");
        if (r1) {
            const auto *f = find_entry(*r1, L"FileWatcherUsers", L"file");
            const auto *d = find_entry(*r1, L"FileWatcherUsers", L"directory");
            check(f && f->state == fw::shell_menu_state::ok &&
                      f->action == L"repaired" &&
                      f->command ==
                          L"\"C:\\Tools\\fwcli.exe\" users \"%1\" --interface",
                "broken file entry repaired");
            check(d && d->state == fw::shell_menu_state::ok &&
                      d->action == L"unchanged",
                "healthy directory entry left unchanged");
            int repaired_count = 0;
            for (const auto &e : r1->entries) {
                if (e.action == L"repaired") ++repaired_count;
            }
            check(repaired_count == 1, "only the corrupted entry repaired");
        }
        check(value_absent(HKEY_CURRENT_USER, file_key, L"LegacyDisable"),
            "repair removed LegacyDisable");
        check(value_absent(HKEY_CURRENT_USER, file_key + L"\\command",
                  L"DelegateExecute"),
            "repair removed DelegateExecute");

        auto rm1 = fw::apply_shell_menu(fw::shell_menu_action::remove, opts);
        check(rm1.has_value() && rm1->changed, "first remove changes registry");
        if (rm1) {
            for (const auto &e : rm1->entries)
                check(e.state == fw::shell_menu_state::absent &&
                          e.action == L"removed",
                    "remove reports removed");
        }
        auto q2 = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        check(
            q2.has_value() && q2->entries.size() == 10, "query after remove");
        if (q2) {
            bool all_absent = true;
            for (const auto &e : q2->entries) {
                if (e.state != fw::shell_menu_state::absent) all_absent = false;
            }
            check(all_absent, "all entries absent after remove");
        }

        auto rm2 = fw::apply_shell_menu(fw::shell_menu_action::remove, opts);
        check(rm2.has_value() && !rm2->changed, "second remove is a no-op");
        if (rm2) {
            for (const auto &e : rm2->entries)
                check(e.action == L"absent", "second remove reports absent");
        }
    }

    void test_item_summary() {
        const std::wstring base = std::format(
            L"Software\\fw_shell_menu_summary_{}", ::GetCurrentProcessId());
        struct cleanup {
            std::wstring base;
            ~cleanup() {
                remove_tree(HKEY_CURRENT_USER, base);
            }
        } guard{base};
        remove_tree(HKEY_CURRENT_USER, base);

        fw::shell_menu_options opts;
        opts.base = base;
        opts.exe_path = L"C:\\Tools\\fwcli.exe";

        auto q = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        check(q.has_value(), "summary query ok");
        if (!q) return;
        auto s0 = fw::summarize_shell_menu(*q);
        check(s0.size() == 4, "summary has four items");
        if (s0.size() == 4) {
            check(s0[0].verb == L"FileWatcherUsers" &&
                      s0[0].label == L"查看占用" &&
                      s0[0].targets == L"文件、文件夹、盘符",
                "users summary label and targets");
            check(s0[2].targets == L"可执行文件、快捷方式",
                "launch summary targets");
            // 查看占用 / 监控文件访问各含 3 条键（文件、文件夹、盘符），
            // 两个可执行文件项含 2 条。
            const std::size_t expected[4] = {3, 3, 2, 2};
            bool all_absent = true;
            for (size_t i = 0; i < 4; ++i) {
                const auto &s = s0[i];
                if (s.total != expected[i] || s.ok != 0 || s.broken != 0 ||
                    s.absent != expected[i] || s.status != L"未安装" ||
                    !s.detail.empty() || s.healthy() || s.installed())
                    all_absent = false;
            }
            check(all_absent, "summary initially absent");
        }

        auto a = fw::apply_shell_menu(fw::shell_menu_action::add, opts);
        check(a.has_value(), "summary add ok");
        if (a) {
            auto s1 = fw::summarize_shell_menu(*a, opts.items);
            check(s1.size() == 4 && s1[0].status == L"已安装" &&
                      s1[0].ok == 3 && s1[0].total == 3 && s1[0].healthy() &&
                      s1[0].installed() &&
                      s1[0].detail ==
                          L"\"C:\\Tools\\fwcli.exe\" users \"%1\" --interface",
                "installed summary shows command");
        }

        const std::wstring file_key = base + L"\\*\\shell\\FileWatcherUsers";
        check(set_reg_sz(HKEY_CURRENT_USER, file_key, L"MUIVerb", L"旧名字"),
            "corrupt MUIVerb for summary");
        auto q2 = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        if (q2) {
            auto s2 = fw::summarize_shell_menu(*q2);
            check(s2.size() == 4 && s2[0].broken == 1 && s2[0].ok == 2 &&
                      s2[0].status == L"已损坏（1 项需修复）" &&
                      !s2[0].healthy() && s2[0].installed(),
                "broken summary counts");
            check(s2[0].detail.find(L"文件") != std::wstring::npos &&
                      s2[0].detail.find(L"显示名不一致") != std::wstring::npos,
                "broken summary detail describes issue");
            check(s2[1].healthy() && s2[1].status == L"已安装",
                "other item still healthy");
        }

        remove_tree(HKEY_CURRENT_USER,
            base + L"\\Directory\\shell\\FileWatcherMonitor");
        auto q3 = fw::apply_shell_menu(fw::shell_menu_action::query, opts);
        if (q3) {
            auto s3 = fw::summarize_shell_menu(*q3);
            check(s3.size() == 4 && s3[1].ok == 2 && s3[1].absent == 1 &&
                      s3[1].status == L"部分安装（2/3）" && !s3[1].healthy() &&
                      s3[1].installed(),
                "partial summary counts");
            check(s3[1].detail.find(L"monitor --path") != std::wstring::npos,
                "partial summary detail shows existing command");
        }
    }

} // namespace

int main() {
    test_default_items();
    test_shell_menu_lifecycle();
    test_item_summary();

    if (failures == 0)
        std::puts("ALL TESTS PASSED");
    else
        std::println("{} TEST(S) FAILED", failures);
    return failures == 0 ? 0 : 1;
}
