#include "etw_monitor.hpp"

#include "win_util.hpp"

#include <evntcons.h>
#include <evntrace.h>
#include <tdh.h>
#include <tlhelp32.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace fw {
    namespace detail {
        namespace {

            // Microsoft-Windows-Kernel-File
            const GUID kKernelFileGuid = {0xedd08927, 0x9cc4, 0x4e65,
                {0xb9, 0x70, 0xc2, 0x56, 0x0f, 0xb5, 0xc2, 0x89}};
            // Microsoft-Windows-Kernel-Process
            const GUID kKernelProcessGuid = {0x22fb2cd6, 0x0e7b, 0x422b,
                {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};

            // KERNEL_FILE_KEYWORD_*:
            // FILENAME|FILEIO|CREATE|READ|WRITE|DELETE_PATH|
            // RENAME_SETLINK_PATH|CREATE_NEW_FILE
            constexpr ULONGLONG kFileKeywords = 0x10ULL | 0x20ULL | 0x80ULL |
                                                0x100ULL | 0x200ULL | 0x400ULL |
                                                0x800ULL | 0x1000ULL;
            // WINEVENT_KEYWORD_PROCESS
            constexpr ULONGLONG kProcessKeywords = 0x10ULL;

            thread_local session_core *tl_core = nullptr;

            // ------------------------------------------------------------
            // TDH 属性读取

            bool read_prop(const EVENT_RECORD &rec, const wchar_t *name,
                std::vector<BYTE> &out) {
                PROPERTY_DATA_DESCRIPTOR desc{};
                desc.PropertyName = reinterpret_cast<ULONGLONG>(name);
                PEVENT_RECORD ev = const_cast<PEVENT_RECORD>(&rec);
                ULONG size = 0;
                if (::TdhGetPropertySize(ev, 0, nullptr, 1, &desc, &size) !=
                        ERROR_SUCCESS ||
                    size == 0)
                    return false;
                out.resize(size);
                return ::TdhGetProperty(ev, 0, nullptr, 1, &desc, size,
                           out.data()) == ERROR_SUCCESS;
            }

            bool read_u32(const EVENT_RECORD &rec, const wchar_t *name,
                std::uint32_t &v) {
                std::vector<BYTE> b;
                if (!read_prop(rec, name, b) || b.size() < 4) return false;
                std::memcpy(&v, b.data(), 4);
                return true;
            }

            bool read_u64(const EVENT_RECORD &rec, const wchar_t *name,
                std::uint64_t &v) {
                std::vector<BYTE> b;
                if (!read_prop(rec, name, b) || b.size() < 8) return false;
                std::memcpy(&v, b.data(), 8);
                return true;
            }

            std::wstring decode_string(const std::vector<BYTE> &b) {
                if (b.empty()) return {};
                // TdhGetProperty 输出的是以 NUL 结尾的缓冲：UnicodeString 为
                // UTF-16，AnsiString 为 ANSI。按奇数位零字节的占比猜编码。
                const size_t chars = b.size() / 2;
                size_t odd_zero = 0;
                for (size_t i = 1; i < b.size(); i += 2) {
                    if (b[i] == 0) ++odd_zero;
                }
                if (b.size() >= 2 && b.size() % 2 == 0 && chars > 0 &&
                    odd_zero * 2 >= chars) {
                    const auto *w = reinterpret_cast<const wchar_t *>(b.data());
                    return std::wstring(w, ::wcsnlen(w, chars));
                }
                const char *c = reinterpret_cast<const char *>(b.data());
                const size_t n = ::strnlen(c, b.size());
                if (n == 0) return {};
                const int need = ::MultiByteToWideChar(
                    CP_ACP, 0, c, static_cast<int>(n), nullptr, 0);
                if (need <= 0) return {};
                std::wstring out(static_cast<size_t>(need), L'\0');
                ::MultiByteToWideChar(
                    CP_ACP, 0, c, static_cast<int>(n), out.data(), need);
                return out;
            }

            bool read_wstr(const EVENT_RECORD &rec, const wchar_t *name,
                std::wstring &out) {
                std::vector<BYTE> b;
                if (!read_prop(rec, name, b)) return false;
                out = decode_string(b);
                return true;
            }

            // ------------------------------------------------------------
            // 会话属性与进程快照

            struct props_buffer {
                std::vector<BYTE> storage;
                EVENT_TRACE_PROPERTIES *get() {
                    return reinterpret_cast<EVENT_TRACE_PROPERTIES *>(
                        storage.data());
                }
            };

            props_buffer make_props(
                const std::wstring &name, ULONG log_file_mode) {
                const size_t name_bytes = (name.size() + 1) * sizeof(wchar_t);
                props_buffer b;
                b.storage.assign(
                    sizeof(EVENT_TRACE_PROPERTIES) + name_bytes, 0);
                EVENT_TRACE_PROPERTIES *p = b.get();
                p->Wnode.BufferSize = static_cast<ULONG>(b.storage.size());
                p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
                p->Wnode.ClientContext = 1; // QPC
                p->LogFileMode = log_file_mode;
                p->FlushTimer = 1;
                p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
                std::memcpy(b.storage.data() + sizeof(EVENT_TRACE_PROPERTIES),
                    name.c_str(), name_bytes);
                return b;
            }

            bool collect_snapshot(std::vector<snapshot_entry> &out,
                bool &root_found, std::uint32_t root_pid) {
                HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snap == INVALID_HANDLE_VALUE) return false;
                PROCESSENTRY32W e{};
                e.dwSize = sizeof(e);
                if (::Process32FirstW(snap, &e)) {
                    do {
                        if (e.th32ProcessID == root_pid) root_found = true;
                        out.push_back({e.th32ProcessID, e.th32ParentProcessID,
                            e.szExeFile});
                    } while (::Process32NextW(snap, &e));
                }
                ::CloseHandle(snap);
                return true;
            }

        } // namespace

        class session_core {
            public:
            session_core(std::uint32_t root_pid, bool track_children,
                std::size_t max, const std::wstring &path_filter,
                bool path_is_dir, const std::vector<std::uint32_t> &extra_roots)
                : state(root_pid, track_children, path_filter, path_is_dir,
                      extra_roots),
                  max_events_(max) {}
            ~session_core();

            static std::expected<std::unique_ptr<session_core>, std::wstring>
            start(std::uint32_t root_pid, const monitor_options &options);

            [[nodiscard]] monitor_report snapshot() const;
            std::vector<monitor_event> drain_events();
            [[nodiscard]] bool has_pending_events() const;
            monitor_report stop();
            [[nodiscard]] bool running() const noexcept {
                return !stopped_.load();
            }

            void on_record(const EVENT_RECORD &rec);
            void push_event(monitor_event &&ev);

            mutable std::mutex mu;
            monitor_state state;
            std::deque<monitor_event> events;
            std::size_t max_events_ = 200000;
            std::wstring name;
            props_buffer props;
            CONTROLTRACE_ID trace_id = 0;
            PROCESSTRACE_HANDLE consumer = INVALID_PROCESSTRACE_HANDLE;
            std::thread worker;
            std::chrono::steady_clock::time_point started_at{};
            std::atomic<bool> stopped_{false};
            ULONG process_rc = 0;
        };

        namespace {

            void handle_file_event(
                session_core &core, const EVENT_RECORD &rec) {
                const std::uint32_t pid = rec.EventHeader.ProcessId;
                if (!core.state.is_tracked(pid)) return;
                const USHORT id = rec.EventHeader.EventDescriptor.Id;
                monitor_event ev;
                ev.kind = monitor_event_kind::file_op;
                ev.timestamp = static_cast<std::uint64_t>(
                    rec.EventHeader.TimeStamp.QuadPart);
                ev.pid = pid;
                ev.thread_id = rec.EventHeader.ThreadId;
                ev.image_name = core.state.image_for(pid);
                std::uint64_t file_object = 0;
                std::uint64_t file_key = 0;
                std::uint64_t extra_information = 0;
                std::uint32_t io_flags = 0;
                std::uint32_t extra_flags = 0;
                std::uint32_t info_class = 0;
                std::uint32_t create_options = 0;
                std::uint32_t create_attributes = 0;
                std::uint32_t share_access = 0;
                std::wstring path;
                switch (id) {
                case 12: // Create
                case 30: // CreateNewFile
                    if (!read_u64(rec, L"FileObject", file_object) ||
                        !read_wstr(rec, L"FileName", path))
                        return;
                    read_u32(rec, L"CreateOptions", create_options);
                    read_u32(rec, L"CreateAttributes", create_attributes);
                    read_u32(rec, L"ShareAccess", share_access);
                    path = nt_to_dos_path(path);
                    core.state.on_create(pid, file_object, path);
                    ev.op = file_op_kind::create;
                    ev.path = std::move(path);
                    break;
                case 15: { // Read
                    std::uint32_t size = 0;
                    std::uint64_t offset = 0;
                    if (!read_u64(rec, L"FileObject", file_object) ||
                        !read_u32(rec, L"IOSize", size))
                        return;
                    read_u64(rec, L"ByteOffset", offset);
                    read_u64(rec, L"FileKey", file_key);
                    read_u32(rec, L"IOFlags", io_flags);
                    read_u32(rec, L"ExtraFlags", extra_flags);
                    ev.path = core.state.path_for(pid, file_object);
                    core.state.on_read(pid, file_object, size);
                    ev.op = file_op_kind::read;
                    ev.size = size;
                    ev.offset = offset;
                    break;
                }
                case 16: { // Write
                    std::uint32_t size = 0;
                    std::uint64_t offset = 0;
                    if (!read_u64(rec, L"FileObject", file_object) ||
                        !read_u32(rec, L"IOSize", size))
                        return;
                    read_u64(rec, L"ByteOffset", offset);
                    read_u64(rec, L"FileKey", file_key);
                    read_u32(rec, L"IOFlags", io_flags);
                    read_u32(rec, L"ExtraFlags", extra_flags);
                    ev.path = core.state.path_for(pid, file_object);
                    core.state.on_write(pid, file_object, size);
                    ev.op = file_op_kind::write;
                    ev.size = size;
                    ev.offset = offset;
                    break;
                }
                case 14: // Close
                    if (!read_u64(rec, L"FileObject", file_object)) return;
                    read_u64(rec, L"FileKey", file_key);
                    ev.path = core.state.path_for(pid, file_object);
                    core.state.on_close(pid, file_object);
                    ev.op = file_op_kind::close;
                    break;
                case 26: // DeletePath
                case 27: // RenamePath（新路径）
                    if (!read_u64(rec, L"FileObject", file_object) ||
                        !read_wstr(rec, L"FilePath", path))
                        return;
                    read_u64(rec, L"FileKey", file_key);
                    read_u64(rec, L"ExtraInformation", extra_information);
                    read_u32(rec, L"InfoClass", info_class);
                    path = nt_to_dos_path(path);
                    if (id == 26) {
                        core.state.on_delete(pid, file_object, path);
                        ev.op = file_op_kind::delete_path;
                    }
                    else {
                        core.state.on_rename(pid, file_object, path);
                        ev.op = file_op_kind::rename;
                    }
                    ev.path = std::move(path);
                    break;
                case 18: // SetDelete
                    if (!read_u64(rec, L"FileObject", file_object)) return;
                    read_u64(rec, L"FileKey", file_key);
                    read_u64(rec, L"ExtraInformation", extra_information);
                    read_u32(rec, L"InfoClass", info_class);
                    ev.path = core.state.path_for(pid, file_object);
                    core.state.on_delete(pid, file_object, {});
                    ev.op = file_op_kind::set_delete;
                    break;
                default:
                    return;
                }
                ev.file_object = file_object;
                ev.file_key = file_key;
                ev.extra_information = extra_information;
                ev.io_flags = io_flags;
                ev.extra_flags = extra_flags;
                ev.info_class = info_class;
                ev.create_options = create_options;
                ev.create_attributes = create_attributes;
                ev.share_access = share_access;
                if (core.state.is_path_mode() &&
                    (ev.path.empty() || !core.state.path_matches(ev.path)))
                    return;
                core.push_event(std::move(ev));
            }

            void handle_process_event(
                session_core &core, const EVENT_RECORD &rec) {
                if (rec.EventHeader.EventDescriptor.Id != 1) // ProcessStart
                    return;
                std::uint32_t pid = 0;
                std::uint32_t parent = 0;
                if (!read_u32(rec, L"ProcessID", pid) ||
                    !read_u32(rec, L"ParentProcessID", parent))
                    return;
                std::wstring image;
                read_wstr(rec, L"ImageName", image);
                image = nt_to_dos_path(image);
                const auto added =
                    core.state.on_process_start(pid, parent, image);
                const std::uint64_t ts = static_cast<std::uint64_t>(
                    rec.EventHeader.TimeStamp.QuadPart);
                for (const auto &e : added) {
                    monitor_event ev;
                    ev.kind = monitor_event_kind::process_start;
                    ev.timestamp = ts;
                    ev.pid = e.pid;
                    ev.parent_pid = e.parent_pid;
                    ev.image_name = e.image_name;
                    ev.path = e.image_name;
                    core.push_event(std::move(ev));
                }
            }

            void WINAPI event_callback(PEVENT_RECORD rec) {
                if (rec == nullptr || tl_core == nullptr) return;
                tl_core->on_record(*rec);
            }

        } // namespace

        void session_core::push_event(monitor_event &&ev) {
            if (max_events_ != 0 && events.size() >= max_events_)
                events.pop_front();
            events.push_back(std::move(ev));
        }

        void session_core::on_record(const EVENT_RECORD &rec) {
            std::lock_guard<std::mutex> lock(mu);
            ++state.events_seen;
            const GUID &prov = rec.EventHeader.ProviderId;
            if (::IsEqualGUID(prov, kKernelFileGuid))
                handle_file_event(*this, rec);
            else if (::IsEqualGUID(prov, kKernelProcessGuid))
                handle_process_event(*this, rec);
        }

        std::expected<std::unique_ptr<session_core>, std::wstring>
        session_core::start(
            std::uint32_t root_pid, const monitor_options &options) {
            const bool path_mode = !options.path_filter.empty();
            std::vector<snapshot_entry> entries;
            bool root_found = false;
            if (!collect_snapshot(entries, root_found, root_pid))
                return std::unexpected(L"CreateToolhelp32Snapshot 失败");
            if (!path_mode && !root_found)
                return std::unexpected(
                    std::format(L"进程不存在: pid={}", root_pid));

            const std::uint32_t root = path_mode ? 0 : root_pid;
            auto core = std::make_unique<session_core>(root,
                options.track_children, options.max_events, options.path_filter,
                options.path_is_dir, options.extra_roots);
            core->state.seed_snapshot(entries);

            static std::atomic<unsigned> counter{0};
            core->name = L"fw-monitor-" +
                         std::to_wstring(::GetCurrentProcessId()) + L"-" +
                         std::to_wstring(counter.fetch_add(1));
            core->props = make_props(core->name,
                EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE);
            // 2 = 系统时间（FILETIME，100ns）。默认 1 是 QPC。
            core->props.get()->Wnode.ClientContext = 2;
            ULONG st = ::StartTraceW(
                &core->trace_id, core->name.c_str(), core->props.get());
            if (st != ERROR_SUCCESS) {
                if (st == ERROR_ACCESS_DENIED) {
                    return std::unexpected(
                        std::format(L"StartTraceW 失败: err={} —— 启用内核 ETW "
                                    L"会话需要管理员权限，请以管理员身份运行",
                            st));
                }
                return std::unexpected(
                    std::format(L"StartTraceW 失败: err={}", st));
            }

            EVENT_TRACE_LOGFILEW logfile{};
            logfile.LoggerName = const_cast<LPWSTR>(core->name.c_str());
            logfile.ProcessTraceMode =
                PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
            logfile.EventRecordCallback = &event_callback;
            core->consumer = ::OpenTraceW(&logfile);
            if (core->consumer == INVALID_PROCESSTRACE_HANDLE ||
                core->consumer == 0) {
                const DWORD err = ::GetLastError();
                core->stop();
                return std::unexpected(
                    std::format(L"OpenTraceW 失败: err={}", err));
            }

            core->started_at = std::chrono::steady_clock::now();
            session_core *raw = core.get();
            core->worker = std::thread([raw]() {
                tl_core = raw;
                raw->process_rc =
                    ::ProcessTrace(&raw->consumer, 1, nullptr, nullptr);
                tl_core = nullptr;
            });

            ULONG st_file = ::EnableTraceEx2(core->trace_id, &kKernelFileGuid,
                EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE,
                kFileKeywords, 0, 0, nullptr);
            ULONG st_proc = ::EnableTraceEx2(core->trace_id,
                &kKernelProcessGuid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                TRACE_LEVEL_VERBOSE, kProcessKeywords, 0, 0, nullptr);
            if (st_file != ERROR_SUCCESS || st_proc != ERROR_SUCCESS) {
                core->stop();
                if (st_file == ERROR_ACCESS_DENIED ||
                    st_proc == ERROR_ACCESS_DENIED) {
                    return std::unexpected(std::format(
                        L"EnableTraceEx2 失败: file={} process={} —— 启用内核 "
                        L"ETW Provider 需要管理员权限，请以管理员身份运行",
                        st_file, st_proc));
                }
                return std::unexpected(
                    std::format(L"EnableTraceEx2 失败: file={} process={}",
                        st_file, st_proc));
            }
            return core;
        }

        monitor_report session_core::snapshot() const {
            std::lock_guard<std::mutex> lock(mu);
            long long elapsed = 0;
            if (started_at.time_since_epoch().count() != 0) {
                elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started_at)
                              .count();
                if (elapsed < 0) elapsed = 0;
            }
            return state.build_report(static_cast<unsigned long>(elapsed));
        }

        std::vector<monitor_event> session_core::drain_events() {
            std::lock_guard<std::mutex> lock(mu);
            std::vector<monitor_event> out;
            out.reserve(events.size());
            for (auto &e : events)
                out.push_back(std::move(e));
            events.clear();
            return out;
        }

        bool session_core::has_pending_events() const {
            std::lock_guard<std::mutex> lock(mu);
            return !events.empty();
        }

        monitor_report session_core::stop() {
            if (!stopped_.exchange(true)) {
                if (trace_id != 0) {
                    ::ControlTraceW(trace_id, name.c_str(), props.get(),
                        EVENT_TRACE_CONTROL_STOP);
                }
                if (worker.joinable()) worker.join();
                if (consumer != INVALID_PROCESSTRACE_HANDLE && consumer != 0) {
                    ::CloseTrace(consumer);
                    consumer = 0;
                }
            }
            long long elapsed = 0;
            if (started_at.time_since_epoch().count() != 0) {
                elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started_at)
                              .count();
                if (elapsed < 0) elapsed = 0;
            }
            std::lock_guard<std::mutex> lock(mu);
            return state.build_report(static_cast<unsigned long>(elapsed));
        }

        session_core::~session_core() {
            stop();
        }

    } // namespace detail

    monitor_session::monitor_session(std::unique_ptr<detail::session_core> core)
        : core_(std::move(core)) {}

    monitor_session::~monitor_session() = default;

    monitor_session::monitor_session(
        monitor_session &&other) noexcept = default;
    monitor_session &monitor_session::operator=(
        monitor_session &&other) noexcept = default;

    std::expected<monitor_session, std::wstring> monitor_session::start(
        std::uint32_t root_pid, const monitor_options &options) {
        auto core = detail::session_core::start(root_pid, options);
        if (!core) return std::unexpected(core.error());
        return monitor_session(std::move(*core));
    }

    monitor_report monitor_session::snapshot() const {
        if (!core_) return {};
        return core_->snapshot();
    }

    std::vector<monitor_event> monitor_session::drain_events() {
        if (!core_) return {};
        return core_->drain_events();
    }

    bool monitor_session::has_pending_events() const {
        return core_ && core_->has_pending_events();
    }

    monitor_report monitor_session::stop() {
        if (!core_) return {};
        return core_->stop();
    }

    bool monitor_session::running() const noexcept {
        return core_ && core_->running();
    }

    std::expected<monitor_report, std::wstring> monitor_process_tree(
        std::uint32_t root_pid, unsigned long duration_ms,
        const monitor_options &options) {
        if (duration_ms == 0) duration_ms = 1000;
        auto session = monitor_session::start(root_pid, options);
        if (!session) return std::unexpected(session.error());
        std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms));
        monitor_report r = session->stop();
        r.duration_ms = duration_ms;
        return r;
    }

} // namespace fw
