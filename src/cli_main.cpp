#include "etw_monitor.hpp"
#include "file_users.hpp"
#include "monitor_ui.hpp"
#include "users_ui.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <format>
#include <print>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

// 命令行入口：
//   fwcli users [<文件或目录路径>] [--json | --interface]
//   fwcli monitor [--pid <pid>] [options] [--interface]
//
// 打印边界仍然只用窄格式串（MSVC <print> 没有宽 format_string 重载），
// 库内部错误串是宽字符，在这里统一转 UTF-8。
namespace {

    std::atomic<bool> g_stop_requested{false};

    BOOL WINAPI ctrl_handler(DWORD ctrl_type) {
        switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_stop_requested.store(true);
            return TRUE;
        default:
            return FALSE;
        }
    }

    std::string to_utf8(const std::wstring &w) {
        if (w.empty()) return {};
        const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(),
            static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
            s.data(), n, nullptr, nullptr);
        return s;
    }

    std::string json_escape(const std::string &s) {
        std::string out;
        out.reserve(s.size() + 8);
        for (unsigned char c : s) {
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20)
                    out += std::format("\\u{:04x}", static_cast<int>(c));
                else
                    out.push_back(static_cast<char>(c));
                break;
            }
        }
        return out;
    }

    const char *backend_name(fw::user_query_backend b) {
        return b == fw::user_query_backend::restart_manager
                   ? "restart_manager"
                   : "handle_enumeration";
    }

    const char *op_name(fw::file_op_kind op) {
        switch (op) {
        case fw::file_op_kind::create:
            return "create";
        case fw::file_op_kind::read:
            return "read";
        case fw::file_op_kind::write:
            return "write";
        case fw::file_op_kind::rename:
            return "rename";
        case fw::file_op_kind::delete_path:
            return "delete";
        case fw::file_op_kind::set_delete:
            return "set_delete";
        case fw::file_op_kind::close:
            return "close";
        }
        return "unknown";
    }

    // ETW 事件时间戳（FILETIME，UTC）转 ISO-8601。不是合法 FILETIME
    // （例如 QPC 计数值）时返回空串。
    std::string format_etw_time(std::uint64_t ft) {
        if (ft < 116444736000000000ULL) return {}; // 1970 之前视为非法
        FILETIME f{};
        f.dwLowDateTime = static_cast<DWORD>(ft & 0xFFFFFFFFULL);
        f.dwHighDateTime = static_cast<DWORD>(ft >> 32);
        SYSTEMTIME st{};
        if (!::FileTimeToSystemTime(&f, &st)) return {};
        return std::format("{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}.{:03d}Z",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
            st.wMilliseconds);
    }

    int print_usage() {
        std::println(stderr,
            "usage:\n"
            "  fwcli users [<file|dir>] [--json | --interface]\n"
            "  fwcli monitor [--pid <pid>] [options] [--interface]\n"
            "users options:\n"
            "  --json                JSON output\n"
            "  --interface, --gui    open the Win32 window (path optional; "
            "browse holders and terminate the selected process)\n"
            "monitor options:\n"
            "  --interface, --gui    open the Win32 window (events and "
            "paths tabs; --pid optional)\n"
            "  --duration <ms>       one-shot: monitor duration (default 2000; "
            "0=>1000)\n"
            "                       with --follow: stop after ms (default: "
            "until Ctrl+C)\n"
            "  --follow, --continuous  keep monitoring until Ctrl+C or "
            "--duration\n"
            "  --interval <ms>       with --follow: snapshot interval (default "
            "1000, 0=off)\n"
            "  --events              print per-event details\n"
            "  --paths               text output: list touched paths per "
            "process\n"
            "  --no-children         monitor only the target process itself\n"
            "  --json                JSON output (NDJSON in --follow mode)");
        return 2;
    }

    int run_users(const std::vector<std::wstring> &args) {
        bool json = false;
        bool use_ui = false;
        std::wstring path;
        for (size_t i = 2; i < args.size(); ++i) {
            const std::wstring &a = args[i];
            if (a == L"--json")
                json = true;
            else if (a == L"--interface" || a == L"--gui")
                use_ui = true;
            else if (a.starts_with(L"--"))
                return print_usage();
            else if (path.empty())
                path = a;
            else
                return print_usage();
        }
        if (use_ui) return fw::run_users_interface(path);
        if (path.empty()) return print_usage();

        auto res = fw::find_path_users(path);
        if (!res) {
            std::println(stderr, "error: {}", to_utf8(res.error()));
            return 1;
        }
        const fw::file_users_result &r = *res;
        if (json) {
            std::print(
                "{{\"path\":\"{}\",\"type\":\"{}\",\"backend\":\"{}\","
                "\"handle_fallback\":{},\"is_directory\":{},"
                "\"files_scanned\":{},\"scan_truncated\":{},\"note\":\"{}\","
                "\"users\":[",
                json_escape(to_utf8(path)),
                r.is_directory ? "directory" : "file", backend_name(r.backend),
                r.handle_fallback_used ? "true" : "false",
                r.is_directory ? "true" : "false", r.files_scanned,
                r.scan_truncated ? "true" : "false",
                json_escape(to_utf8(r.note)));
            for (size_t i = 0; i < r.users.size(); ++i) {
                const auto &u = r.users[i];
                std::print("{}{{\"pid\":{},\"app\":\"{}\",\"image\":\"{}\","
                           "\"service\":\"{}\",\"is_service\":{},\"matched_"
                           "paths\":[",
                    i == 0 ? "" : ",", u.pid, json_escape(to_utf8(u.app_name)),
                    json_escape(to_utf8(u.image_path)),
                    json_escape(to_utf8(u.service_name)),
                    u.is_service ? "true" : "false");
                for (size_t j = 0; j < u.matched_paths.size(); ++j) {
                    std::print("{}\"{}\"", j == 0 ? "" : ",",
                        json_escape(to_utf8(u.matched_paths[j])));
                }
                std::print("]}}");
            }
            std::println("]}}");
        }
        else {
            std::println("path={} type={} backend={} handle_fallback={}",
                to_utf8(path), r.is_directory ? "directory" : "file",
                backend_name(r.backend),
                r.handle_fallback_used ? "true" : "false");
            if (r.is_directory) {
                std::println("files_scanned={} truncated={}", r.files_scanned,
                    r.scan_truncated ? "true" : "false");
            }
            if (!r.note.empty()) std::println("note: {}", to_utf8(r.note));
            for (const auto &u : r.users) {
                std::println("pid={} app={} service={} image={}", u.pid,
                    to_utf8(u.app_name),
                    u.is_service ? to_utf8(u.service_name) : "-",
                    to_utf8(u.image_path));
                for (const auto &hit : u.matched_paths)
                    std::println("  hit: {}", to_utf8(hit));
            }
            std::println("found {} process(es)", r.users.size());
        }
        return 0;
    }

    void print_event_text(const fw::monitor_event &e) {
        const std::string iso = format_etw_time(e.timestamp);
        const std::string when = iso.empty() ? "-" : iso;
        if (e.kind == fw::monitor_event_kind::process_start) {
            std::println(
                "event ts={} time={} kind=process_start pid={} parent={} "
                "image={}",
                e.timestamp, when, e.pid, e.parent_pid, to_utf8(e.image_name));
        }
        else {
            std::println(
                "event ts={} time={} kind=file op={} pid={} tid={} image={} "
                "size={} offset={} file_object=0x{:X} file_key=0x{:X} "
                "io_flags=0x{:X} extra_flags=0x{:X} info_class={} "
                "extra_information=0x{:X} create_options=0x{:X} "
                "share_access=0x{:X} create_attributes=0x{:X} path={}",
                e.timestamp, when, op_name(e.op), e.pid, e.thread_id,
                to_utf8(e.image_name), e.size, e.offset, e.file_object,
                e.file_key, e.io_flags, e.extra_flags, e.info_class,
                e.extra_information, e.create_options, e.share_access,
                e.create_attributes, to_utf8(e.path));
        }
    }

    void print_event_json_fields(const fw::monitor_event &e) {
        const std::string iso = format_etw_time(e.timestamp);
        if (e.kind == fw::monitor_event_kind::process_start) {
            std::print(
                "\"kind\":\"process_start\",\"timestamp\":{},\"time\":\"{}\","
                "\"pid\":{},\"parent_pid\":{},\"image\":\"{}\"",
                e.timestamp, iso, e.pid, e.parent_pid,
                json_escape(to_utf8(e.image_name)));
        }
        else {
            std::print("\"kind\":\"file\",\"op\":\"{}\",\"timestamp\":{},"
                       "\"time\":\"{}\",\"pid\":{},\"thread_id\":{},"
                       "\"image\":\"{}\",\"size\":{},\"offset\":{},"
                       "\"file_object\":\"0x{:X}\",\"file_key\":\"0x{:X}\","
                       "\"io_flags\":\"0x{:X}\",\"extra_flags\":\"0x{:X}\","
                       "\"info_class\":{},\"extra_information\":\"0x{:X}\","
                       "\"create_options\":\"0x{:X}\","
                       "\"share_access\":\"0x{:X}\","
                       "\"create_attributes\":\"0x{:X}\",\"path\":\"{}\"",
                op_name(e.op), e.timestamp, iso, e.pid, e.thread_id,
                json_escape(to_utf8(e.image_name)), e.size, e.offset,
                e.file_object, e.file_key, e.io_flags, e.extra_flags,
                e.info_class, e.extra_information, e.create_options,
                e.share_access, e.create_attributes,
                json_escape(to_utf8(e.path)));
        }
    }

    void print_event_json_line(const fw::monitor_event &e) {
        std::print("{{\"type\":\"event\",");
        print_event_json_fields(e);
        std::println("}}");
    }

    void print_report_text(const fw::monitor_report &r, bool show_paths) {
        std::println("root_pid={} duration_ms={} events_seen={} processes={}",
            r.root_pid, r.duration_ms, r.events_seen, r.processes.size());
        for (const auto &p : r.processes) {
            std::println(
                "pid={} parent={} image={} creates={} reads={} writes={} "
                "renames={} deletes={} closes={} read_bytes={} write_bytes={} "
                "paths={}",
                p.pid, p.parent_pid, to_utf8(p.image_name), p.counts.creates,
                p.counts.reads, p.counts.writes, p.counts.renames,
                p.counts.deletes, p.counts.closes, p.counts.read_bytes,
                p.counts.write_bytes, p.paths.size());
            if (show_paths) {
                for (const auto &path : p.paths)
                    std::println("  path: {}", to_utf8(path));
            }
        }
        const auto &t = r.tree_total;
        std::println(
            "TOTAL pid={} (tree) creates={} reads={} writes={} renames={} "
            "deletes={} closes={} read_bytes={} write_bytes={}",
            r.root_pid, t.creates, t.reads, t.writes, t.renames, t.deletes,
            t.closes, t.read_bytes, t.write_bytes);
    }

    void print_report_json_fields(const fw::monitor_report &r,
        const std::vector<fw::monitor_event> *events) {
        std::print("\"root_pid\":{},\"duration_ms\":{},\"events_seen\":{},"
                   "\"processes\":[",
            r.root_pid, r.duration_ms, r.events_seen);
        for (size_t i = 0; i < r.processes.size(); ++i) {
            const auto &p = r.processes[i];
            std::print(
                "{}{{\"pid\":{},\"parent_pid\":{},\"image\":\"{}\","
                "\"creates\":{},\"reads\":{},\"writes\":{},\"renames\":{},"
                "\"deletes\":{},\"closes\":{},\"read_bytes\":{},"
                "\"write_bytes\":{},\"paths\":[",
                i == 0 ? "" : ",", p.pid, p.parent_pid,
                json_escape(to_utf8(p.image_name)), p.counts.creates,
                p.counts.reads, p.counts.writes, p.counts.renames,
                p.counts.deletes, p.counts.closes, p.counts.read_bytes,
                p.counts.write_bytes);
            for (size_t j = 0; j < p.paths.size(); ++j) {
                std::print("{}\"{}\"", j == 0 ? "" : ",",
                    json_escape(to_utf8(p.paths[j])));
            }
            std::print("]}}");
        }
        const auto &t = r.tree_total;
        std::print("],\"tree_total\":{{\"creates\":{},\"reads\":{},"
                   "\"writes\":{},\"renames\":{},\"deletes\":{},"
                   "\"closes\":{},\"read_bytes\":{},\"write_bytes\":{}}}",
            t.creates, t.reads, t.writes, t.renames, t.deletes, t.closes,
            t.read_bytes, t.write_bytes);
        if (events != nullptr) {
            std::print(",\"events\":[");
            for (size_t i = 0; i < events->size(); ++i) {
                std::print("{}{{", i == 0 ? "" : ",");
                print_event_json_fields((*events)[i]);
                std::print("}}");
            }
            std::print("]");
        }
    }

    int run_monitor(const std::vector<std::wstring> &args) {
        std::uint32_t pid = 0;
        bool has_pid = false;
        unsigned long duration_ms = 2000;
        bool has_duration = false;
        bool follow = false;
        unsigned long interval_ms = 1000;
        bool show_events = false;
        bool show_paths = false;
        bool track_children = true;
        bool json = false;
        bool use_ui = false;

        for (size_t i = 2; i < args.size(); ++i) {
            const std::wstring &a = args[i];
            if (a == L"--pid" && i + 1 < args.size()) {
                try {
                    pid = static_cast<std::uint32_t>(std::stoul(args[++i]));
                    has_pid = true;
                }
                catch (...) {
                    return print_usage();
                }
            }
            else if (a == L"--duration" && i + 1 < args.size()) {
                try {
                    duration_ms = std::stoul(args[++i]);
                    has_duration = true;
                }
                catch (...) {
                    return print_usage();
                }
            }
            else if (a == L"--follow" || a == L"--continuous") {
                follow = true;
            }
            else if (a == L"--interval" && i + 1 < args.size()) {
                try {
                    interval_ms = std::stoul(args[++i]);
                }
                catch (...) {
                    return print_usage();
                }
            }
            else if (a == L"--events") {
                show_events = true;
            }
            else if (a == L"--paths") {
                show_paths = true;
            }
            else if (a == L"--no-children") {
                track_children = false;
            }
            else if (a == L"--json") {
                json = true;
            }
            else if (a == L"--interface" || a == L"--gui") {
                use_ui = true;
            }
            else {
                return print_usage();
            }
        }
        if (use_ui) {
            fw::monitor_ui_options ui;
            ui.has_pid = has_pid;
            ui.initial_pid = pid;
            ui.track_children = track_children;
            if (has_duration && duration_ms > 0) ui.auto_stop_ms = duration_ms;
            return fw::run_monitor_interface(ui);
        }
        if (!has_pid) return print_usage();

        fw::monitor_options options;
        options.track_children = track_children;
        auto session = fw::monitor_session::start(pid, options);
        if (!session) {
            std::println(stderr, "error: {}", to_utf8(session.error()));
            return 1;
        }

        if (!follow) {
            const unsigned long eff = duration_ms == 0 ? 1000 : duration_ms;
            std::this_thread::sleep_for(std::chrono::milliseconds(eff));
            auto report = session->stop();
            auto events = session->drain_events();
            report.duration_ms = eff;
            if (json) {
                std::print("{{");
                print_report_json_fields(
                    report, show_events ? &events : nullptr);
                std::println("}}");
            }
            else {
                if (show_events) {
                    for (const auto &e : events)
                        print_event_text(e);
                }
                print_report_text(report, show_paths);
            }
            return 0;
        }

        // 持续监控：默认直到 Ctrl+C；给了 --duration 则到时长停止。
        g_stop_requested.store(false);
        ::SetConsoleCtrlHandler(&ctrl_handler, TRUE);
        const auto start = std::chrono::steady_clock::now();
        const bool has_deadline = has_duration && duration_ms > 0;
        const auto deadline =
            start + std::chrono::milliseconds(has_deadline ? duration_ms : 0);
        auto last_report = start;

        auto emit_events = [&](const std::vector<fw::monitor_event> &events) {
            if (!show_events) return;
            for (const auto &e : events) {
                if (json)
                    print_event_json_line(e);
                else
                    print_event_text(e);
            }
            if (!events.empty()) std::fflush(stdout);
        };

        while (!g_stop_requested.load()) {
            if (has_deadline && std::chrono::steady_clock::now() >= deadline)
                break;
            emit_events(session->drain_events());
            const auto now = std::chrono::steady_clock::now();
            if (interval_ms > 0 &&
                now - last_report >= std::chrono::milliseconds(interval_ms)) {
                const auto snap = session->snapshot();
                if (json) {
                    std::print("{{\"type\":\"snapshot\",");
                    print_report_json_fields(snap, nullptr);
                    std::println("}}");
                }
                else {
                    std::println("--- snapshot ---");
                    print_report_text(snap, show_paths);
                }
                std::fflush(stdout);
                last_report = now;
            }
            std::chrono::milliseconds sleep(50);
            if (has_deadline) {
                const auto left = deadline - std::chrono::steady_clock::now();
                if (left < sleep)
                    sleep =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            left);
            }
            if (sleep.count() > 0) std::this_thread::sleep_for(sleep);
        }
        ::SetConsoleCtrlHandler(&ctrl_handler, FALSE);

        auto report = session->stop();
        emit_events(session->drain_events());
        if (json) {
            std::print("{{\"type\":\"final\",");
            print_report_json_fields(report, nullptr);
            std::println("}}");
        }
        else {
            std::println("--- final ---");
            print_report_text(report, show_paths);
        }
        std::fflush(stdout);
        return 0;
    }

} // namespace

int wmain(int argc, wchar_t **argv) {
    std::vector<std::wstring> args;
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i)
        args.emplace_back(argv[i]);
    if (args.size() < 2) return print_usage();
    if (args[1] == L"users") return run_users(args);
    if (args[1] == L"monitor") return run_monitor(args);
    return print_usage();
}
