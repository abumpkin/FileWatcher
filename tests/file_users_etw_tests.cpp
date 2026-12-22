#include "etw_monitor.hpp"
#include "exec_target.hpp"
#include "file_users.hpp"
#include "win_util.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <vector>
#include <windows.h>

// 功能测试：
//   1) find_file_users（Restart Manager，无需管理员）
//   2) monitor_state 纯状态机：逐进程统计 + 进程树汇总 +
//   路径/多根模式（无需管理员） 3)
//   exec_target：路径规范化、目录判断、挂起启动与运行进程查找（无需管理员） 4)
//   monitor_process_tree：非管理员必须快速失败并给出提权提示，不能挂住
namespace {

    int failures = 0;

    void check(const bool cond, const std::string &what) {
        std::println("{} {}", cond ? "  ok  " : "  FAIL", what);
        if (!cond) ++failures;
    }

    bool has_pid(const std::vector<fw::file_user> &users, DWORD pid) {
        for (const auto &u : users) {
            if (u.pid == pid) return true;
        }
        return false;
    }

    const fw::process_file_stats *find_proc(
        const fw::monitor_report &r, std::uint32_t pid) {
        for (const auto &p : r.processes) {
            if (p.pid == pid) return &p;
        }
        return nullptr;
    }

    void test_state_machine() {
        fw::detail::monitor_state st(100);
        // 快照：100 有子进程 200，200 有孙进程 300，另有无关进程 400
        st.seed_snapshot({{100, 1, L"root.exe"}, {200, 100, L"child.exe"},
            {300, 200, L"grand.exe"}, {400, 1, L"other.exe"}});

        // 监控期间新出现的进程 500（父 200）和 600（父 999，不在树里）
        st.on_process_start(
            500, 200, L"\\Device\\HarddiskVolume3\\bin\\late.exe");
        st.on_process_start(
            600, 999, L"\\Device\\HarddiskVolume3\\bin\\stranger.exe");

        st.on_create(100, 0x10, L"C:\\d\\a.txt");
        st.on_write(100, 0x10, 10);
        st.on_read(100, 0x10, 4);
        st.on_close(100, 0x10);

        // 子进程：建、写、改名、删
        st.on_create(200, 0x20, L"C:\\d\\b.txt");
        st.on_write(200, 0x20, 7);
        st.on_rename(200, 0x20, L"C:\\d\\b2.txt");
        st.on_delete(200, 0x20, L"C:\\d\\b2.txt");

        // 孙进程：读
        st.on_create(300, 0x30, L"C:\\d\\c.bin");
        st.on_read(300, 0x30, 100);

        // 树外进程的操作不应计入
        st.on_create(400, 0x40, L"C:\\d\\other.txt");
        st.on_create(600, 0x60, L"C:\\d\\stranger.txt");

        // 500 应被纳入（父 200 在树里）
        st.on_create(500, 0x50, L"C:\\d\\late.txt");
        st.on_read(500, 0x50, 3);

        const fw::monitor_report r = st.build_report(1234);

        check(
            r.root_pid == 100 && r.duration_ms == 1234, "report header fields");

        const auto *p100 = find_proc(r, 100);
        const auto *p200 = find_proc(r, 200);
        const auto *p300 = find_proc(r, 300);
        const auto *p500 = find_proc(r, 500);
        check(p100 && p200 && p300 && p500, "all in-tree processes reported");
        check(find_proc(r, 400) == nullptr && find_proc(r, 600) == nullptr,
            "out-of-tree processes excluded");

        if (p100) {
            check(p100->counts.creates == 1 && p100->counts.writes == 1 &&
                      p100->counts.reads == 1 && p100->counts.closes == 1 &&
                      p100->counts.write_bytes == 10 &&
                      p100->counts.read_bytes == 4,
                "root per-process counts");
            check(p100->paths.size() == 1 && p100->paths[0] == L"C:\\d\\a.txt",
                "root resolved path");
        }
        if (p200) {
            check(p200->parent_pid == 100 && p200->counts.writes == 1 &&
                      p200->counts.renames == 1 && p200->counts.deletes == 1 &&
                      p200->counts.write_bytes == 7,
                "child per-process counts");
            check(p200->paths.size() == 2, "child saw both old and new names");
        }
        if (p300) {
            check(p300->parent_pid == 200 && p300->counts.reads == 1 &&
                      p300->counts.read_bytes == 100,
                "grandchild per-process counts");
        }
        if (p500) {
            check(p500->parent_pid == 200 && p500->counts.creates == 1 &&
                      p500->counts.reads == 1 && p500->counts.read_bytes == 3,
                "late process attached to tree");
        }

        // 汇总 = 100 + 200 + 300 + 500
        const auto &t = r.tree_total;
        check(t.creates == 4 && t.reads == 3 && t.writes == 2 &&
                  t.renames == 1 && t.deletes == 1 && t.closes == 1 &&
                  t.read_bytes == 107 && t.write_bytes == 17,
            "tree aggregate totals");
    }

    void test_path_mode_state() {
        fw::detail::monitor_state st(0, true, L"C:\\data\\", true);
        check(st.is_path_mode(), "directory path mode enabled");
        st.seed_snapshot({{100, 1, L"a.exe"}, {200, 100, L"b.exe"}});
        st.on_create(100, 0x10, L"c:\\DATA\\x.txt");
        st.on_write(100, 0x10, 5);
        st.on_create(100, 0x11, L"C:\\data\\sub\\y.txt");
        st.on_read(100, 0x11, 3);
        st.on_create(200, 0x20, L"C:\\database\\z.txt");
        st.on_create(300, 0x30, L"C:\\data\\x.txt");
        st.on_close(100, 0x10);
        const auto r = st.build_report(10);
        check(r.path_filter == L"C:\\data", "report carries path filter");
        const auto *p100 = find_proc(r, 100);
        const auto *p200 = find_proc(r, 200);
        const auto *p300 = find_proc(r, 300);
        check(p100 != nullptr && p200 == nullptr && p300 != nullptr,
            "only processes touching the path are reported");
        if (p100) {
            check(p100->counts.creates == 2 && p100->counts.writes == 1 &&
                      p100->counts.reads == 1 && p100->counts.closes == 1 &&
                      p100->counts.write_bytes == 5 &&
                      p100->counts.read_bytes == 3,
                "path mode counts matched operations only");
            check(p100->paths.size() == 2, "path mode records matched paths");
        }
        check(r.tree_total.creates == 3 && r.tree_total.writes == 1 &&
                  r.tree_total.reads == 1,
            "path mode aggregate totals");

        // 盘符根目录（右键盘符展开出的 "D:\"）：过滤器尾部的分隔符
        // 不能破坏「前缀 + 分隔边界」匹配。
        fw::detail::monitor_state root_st(0, true, L"D:\\", true);
        check(root_st.is_path_mode(), "drive root keeps path mode");
        check(root_st.path_matches(L"D:\\a.txt"),
            "drive root matches direct child");
        check(root_st.path_matches(L"d:\\sub\\b.bin"),
            "drive root matches nested path, any case");
        check(root_st.path_matches(L"D:\\"), "drive root matches itself");
        check(!root_st.path_matches(L"E:\\a.txt"),
            "drive root rejects another drive");
        check(!root_st.path_matches(L"D:ab.txt"),
            "drive root requires separator boundary");
        const auto rr = root_st.build_report(1);
        check(rr.path_filter == L"D:\\", "report keeps the root filter text");

        // 精确文件模式：不匹配同前缀的其他文件名
        fw::detail::monitor_state file_st(0, true, L"C:\\data\\a.txt", false);
        file_st.on_create(10, 1, L"C:\\data\\a.txt");
        file_st.on_create(10, 2, L"C:\\data\\a.txt.bak");
        file_st.on_create(10, 3, L"C:\\data\\a.txt\\nested");
        const auto fr = file_st.build_report(1);
        const auto *fp = find_proc(fr, 10);
        check(fp != nullptr && fp->counts.creates == 1,
            "file path mode only matches exact path");
    }

    // 盘符根目录（右键盘符展开出的 "C:\"）：DOS↔NT 路径换算必须成对，
    // 且只有设备名本身（不带尾分隔符）也要能换回 "C:\"——目录句柄枚举
    // 会剥掉尾部反斜杠做前缀匹配，命中根目录本身时拿到的就是这个形状。
    void test_drive_root_paths() {
        wchar_t sd[8] = {};
        const DWORD n = ::GetEnvironmentVariableW(L"SystemDrive", sd, 8);
        if (n == 0 || n >= 8) {
            check(true, "SystemDrive unavailable, drive root checks skipped");
            return;
        }
        const std::wstring root = std::wstring(sd) + L"\\";
        check(fw::is_directory_path(root), "drive root is a directory");
        const std::wstring nt = fw::dos_to_nt_path(root);
        check(!nt.empty(), "drive root converts to an NT path");
        std::wstring bare = nt;
        while (bare.size() > 1 && bare.back() == L'\\') bare.pop_back();
        check(fw::nt_to_dos_path(nt) == root,
            "drive root NT path converts back to the root");
        check(fw::nt_to_dos_path(bare) == root,
            "bare device name converts to the drive root");
        check(fw::nt_to_dos_path(bare + L"\\a.txt") == root + L"a.txt",
            "child of the drive root converts with the separator restored");
    }

    void test_multi_root_state() {
        fw::detail::monitor_state st(100, true, {}, false, {200});
        st.seed_snapshot(
            {{100, 1, L"a.exe"}, {110, 100, L"a_child.exe"}, {200, 1, L"b.exe"},
                {210, 200, L"b_child.exe"}, {300, 1, L"other.exe"}});
        st.on_create(110, 1, L"C:\\d\\a.txt");
        st.on_create(210, 2, L"C:\\d\\b.txt");
        st.on_create(300, 3, L"C:\\d\\c.txt");
        const auto r = st.build_report(5);
        check(r.root_pid == 100, "first root recorded in report");
        const auto *p110 = find_proc(r, 110);
        const auto *p210 = find_proc(r, 210);
        check(
            p110 != nullptr && p210 != nullptr && find_proc(r, 300) == nullptr,
            "descendants of all roots included, unrelated excluded");
        check(r.tree_total.creates == 2, "multi-root aggregate totals");
        check(find_proc(r, 100) != nullptr && find_proc(r, 200) != nullptr,
            "both roots reported");
    }

    void test_exec_target() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir =
            fs::temp_directory_path(ec) /
            ("fw_exec_" + std::to_string(::GetCurrentProcessId()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const fs::path file = dir / "a.txt";
        {
            std::ofstream ofs(file);
            ofs << "x";
        }
        check(fw::is_directory_path(dir.wstring()) &&
                  !fw::is_directory_path(file.wstring()) &&
                  !fw::is_directory_path((dir / "nope").wstring()),
            "is_directory_path distinguishes dir/file/missing");

        wchar_t self_buf[32768] = {};
        const DWORD self_n = ::GetModuleFileNameW(nullptr, self_buf, 32768);
        const std::wstring self(self_buf, self_n);
        auto resolved = fw::resolve_launch_target(self);
        check(resolved.has_value(), "resolve executable path");
        if (resolved) {
            check(::CompareStringOrdinal(resolved->exe_path.c_str(), -1,
                      self.c_str(), -1, TRUE) == CSTR_EQUAL &&
                      resolved->arguments.empty(),
                "executable path resolved unchanged");
        }

        auto none = fw::find_running_processes((dir / "nope.exe").wstring());
        check(none.has_value() && none->empty(),
            "missing executable has no running instances");

        auto self_running = fw::find_running_processes(self);
        bool contains_self = false;
        if (self_running) {
            for (const auto p : *self_running) {
                if (p == ::GetCurrentProcessId()) contains_self = true;
            }
        }
        check(self_running.has_value() && !contains_self,
            "current process excluded from running list");

        const std::wstring cmd = L"C:\\Windows\\System32\\cmd.exe";
        auto sp = fw::create_suspended_process(cmd, false);
        check(sp.has_value(), "create suspended cmd.exe");
        if (sp) {
            const std::uint32_t pid = sp->pid;
            check(pid != 0, "suspended process has pid");
            auto found = fw::find_running_processes(cmd);
            bool contains_pid = false;
            if (found) {
                for (const auto p : *found) {
                    if (p == pid) contains_pid = true;
                }
            }
            check(contains_pid, "suspended process found by image path");
            HANDLE h =
                ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (h != nullptr) {
                check(::TerminateProcess(h, 1) != 0,
                    "terminate suspended process");
                ::WaitForSingleObject(h, 3000);
                ::CloseHandle(h);
            }
        }

        auto sp2 = fw::create_suspended_process(cmd, false);
        check(sp2.has_value(), "create second suspended cmd.exe");
        if (sp2) {
            auto resumed = sp2->resume();
            check(resumed.has_value(), "resume suspended process");
            HANDLE h =
                ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, sp2->pid);
            if (h != nullptr) {
                ::TerminateProcess(h, 1);
                ::WaitForSingleObject(h, 3000);
                ::CloseHandle(h);
            }
        }

        fs::remove_all(dir, ec);
    }

    void test_find_file_users() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir =
            fs::temp_directory_path(ec) /
            ("fw_users_" + std::to_string(::GetCurrentProcessId()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const fs::path file = dir / "held.txt";
        {
            std::ofstream ofs(file);
            ofs << "x";
        }

        HANDLE held = ::CreateFileW(file.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

        auto res = fw::find_file_users(file.wstring());
        check(res.has_value(), "find_file_users on existing file");
        if (res) {
            check(has_pid(res->users, ::GetCurrentProcessId()),
                "current process reported as holding the file");
            check(res->backend == fw::user_query_backend::restart_manager,
                "primary backend is Restart Manager");
        }

        if (held != INVALID_HANDLE_VALUE) ::CloseHandle(held);

        // 关闭句柄后 RM 应查不到；兜底句柄枚举也不应再找到当前进程
        auto res2 = fw::find_file_users(file.wstring());
        check(
            res2.has_value() && !has_pid(res2->users, ::GetCurrentProcessId()),
            "closed handle is no longer reported");

        // 不存在的路径必须返回 unexpected
        check(!fw::find_file_users((dir / "nope.txt").wstring()).has_value(),
            "missing path returns unexpected");

        // 目录查询（非管理员走 Restart Manager 批量扫描目录内文件）
        {
            const fs::path nested = dir / "sub";
            fs::create_directories(nested, ec);
            const fs::path inner = nested / "inner.txt";
            {
                std::ofstream ofs(inner);
                ofs << "y";
            }
            HANDLE h2 = ::CreateFileW(inner.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            auto dir_res = fw::find_path_users(dir.wstring());
            check(dir_res.has_value(), "find_path_users on directory");
            if (dir_res) {
                check(dir_res->is_directory, "directory flag set");
                check(has_pid(dir_res->users, ::GetCurrentProcessId()),
                    "directory scan reports holder of nested file");
                check(dir_res->files_scanned >= 2,
                    "directory scan enumerated contained files");
            }
            if (h2 != INVALID_HANDLE_VALUE) ::CloseHandle(h2);

            // 文件查询同样走 find_path_users
            auto file_res = fw::find_path_users(file.wstring());
            check(file_res.has_value() && !file_res->is_directory,
                "find_path_users on file");

            // 预置取消标志：必须立即返回 unexpected 而不是做扫描
            std::atomic<bool> cancel{true};
            fw::user_query_options opts;
            opts.cancel = &cancel;
            auto cancelled = fw::find_path_users(file.wstring(), opts);
            check(!cancelled.has_value() && cancelled.error() == L"查询已取消",
                "pre-cancelled query returns unexpected");
        }

        fs::remove_all(dir, ec);
    }

    void test_monitor_bounded() {
        // 不管有没有管理员权限，这个调用都必须快速返回：
        // 非管理员 -> unexpected（带提权提示）；管理员 -> 正常报告。
        const auto t0 = std::chrono::steady_clock::now();
        auto res = fw::monitor_process_tree(::GetCurrentProcessId(), 300);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
                            .count();
        check(ms < 8000, "monitor_process_tree returns in bounded time");
        if (!res) {
            const std::wstring &e = res.error();
            check(e.find(L"管理员") != std::wstring::npos,
                "unprivileged failure carries elevation hint");
            std::println("  (ETW end-to-end skipped: unprivileged, {} ms)", ms);
        }
        else {
            const auto *self = find_proc(*res, ::GetCurrentProcessId());
            check(self != nullptr, "monitor report includes target process");
        }

        // 不存在的 PID 必须失败而不是挂住
        check(!fw::monitor_process_tree(0xFFFFFFF0u, 100).has_value(),
            "bogus pid returns unexpected");
    }

} // namespace

int main() {
    test_state_machine();
    test_path_mode_state();
    test_drive_root_paths();
    test_multi_root_state();
    test_exec_target();
    test_find_file_users();
    test_monitor_bounded();

    if (failures == 0)
        std::puts("ALL TESTS PASSED");
    else
        std::println("{} TEST(S) FAILED", failures);
    return failures == 0 ? 0 : 1;
}
