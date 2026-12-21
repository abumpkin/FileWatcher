#include "monitor_ui.hpp"

#include "etw_monitor.hpp"

#include <Windows.h>
#include <commctrl.h>
#include <objbase.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fw {
    namespace {

        enum : int {
            IDC_PID_LABEL = 2001,
            IDC_PID_EDIT,
            IDC_TRACK_CHILDREN,
            IDC_START,
            IDC_STOP,
            IDC_AUTOSCROLL,
            IDC_STATUS,
            IDC_TABS,
            IDC_EVENTS_LIST,
            IDC_PATHS_LIST,
            IDC_DETAIL_EDIT = 2011,
        };

        constexpr UINT_PTR kRefreshTimer = 1;
        constexpr UINT kRefreshIntervalMs = 200;
        constexpr std::size_t kMaxUiEvents = 5000;
        constexpr int kEventColPath = 17;
        constexpr int kEventColNote = 18;
        constexpr int kEventColCount = 19;

        struct path_row {
            std::uint32_t pid = 0;
            std::wstring image;
            std::wstring path;

            bool operator==(const path_row &other) const = default;
        };

        struct ui_state {
            HWND hwnd = nullptr;
            HWND pid_label = nullptr;
            HWND pid_edit = nullptr;
            HWND track_children = nullptr;
            HWND start = nullptr;
            HWND stop = nullptr;
            HWND auto_scroll = nullptr;
            HWND status = nullptr;
            HWND tabs = nullptr;
            HWND events_list = nullptr;
            HWND paths_list = nullptr;
            HFONT font = nullptr;
            UINT dpi = 96;
            HDC measure_dc = nullptr;
            int max_event_path_width = 0;
            int max_paths_path_width = 0;

            std::wstring initial_pid_text;
            bool initial_track_children = true;
            unsigned long auto_stop_ms = 0;

            std::optional<monitor_session> session;
            bool running = false;
            bool has_started_once = false;
            bool has_auto_stop = false;
            std::chrono::steady_clock::time_point auto_stop_at{};

            std::vector<monitor_event> events;
            std::uint64_t total_events_received = 0;
            std::vector<path_row> path_rows;
            std::wstring events_tab_text;
            std::wstring paths_tab_text;
        };

        int scale(const ui_state &st, int value) {
            return ::MulDiv(value, static_cast<int>(st.dpi), 96);
        }

        int measure_text_width(ui_state &st, const std::wstring &text) {
            if (st.measure_dc == nullptr || text.empty()) return 0;
            SIZE sz{};
            if (!::GetTextExtentPoint32W(st.measure_dc, text.c_str(),
                    static_cast<int>(text.size()), &sz))
                return 0;
            return sz.cx;
        }

        void layout_event_columns(ui_state &st, int width);
        void layout_path_columns(ui_state &st, int width);

        std::wstring trim_copy(const std::wstring &s) {
            const size_t first = s.find_first_not_of(L" \t\r\n");
            if (first == std::wstring::npos) return {};
            const size_t last = s.find_last_not_of(L" \t\r\n");
            return s.substr(first, last - first + 1);
        }

        bool parse_pid(const std::wstring &raw, std::uint32_t &out) {
            const std::wstring text = trim_copy(raw);
            if (text.empty()) return false;
            std::uint64_t value = 0;
            for (const wchar_t c : text) {
                if (c < L'0' || c > L'9') return false;
                value = value * 10 + static_cast<std::uint64_t>(c - L'0');
                if (value > 0xFFFFFFFFULL) return false;
            }
            if (value == 0) return false;
            out = static_cast<std::uint32_t>(value);
            return true;
        }

        std::wstring format_event_time(std::uint64_t ft) {
            if (ft < 116444736000000000ULL) return L"-";
            FILETIME f{};
            f.dwLowDateTime = static_cast<DWORD>(ft & 0xFFFFFFFFULL);
            f.dwHighDateTime = static_cast<DWORD>(ft >> 32);
            FILETIME local{};
            if (!::FileTimeToLocalFileTime(&f, &local)) return L"-";
            SYSTEMTIME st{};
            if (!::FileTimeToSystemTime(&local, &st)) return L"-";
            return std::format(
                L"{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}.{:03d}", st.wYear,
                st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                st.wMilliseconds);
        }

        const wchar_t *op_label(file_op_kind op) {
            switch (op) {
            case file_op_kind::create:
                return L"打开/创建";
            case file_op_kind::read:
                return L"读取";
            case file_op_kind::write:
                return L"写入";
            case file_op_kind::rename:
                return L"重命名";
            case file_op_kind::delete_path:
                return L"删除";
            case file_op_kind::set_delete:
                return L"标记删除";
            case file_op_kind::close:
                return L"关闭";
            }
            return L"未知";
        }

        const wchar_t *op_token(file_op_kind op) {
            switch (op) {
            case file_op_kind::create:
                return L"create";
            case file_op_kind::read:
                return L"read";
            case file_op_kind::write:
                return L"write";
            case file_op_kind::rename:
                return L"rename";
            case file_op_kind::delete_path:
                return L"delete";
            case file_op_kind::set_delete:
                return L"set_delete";
            case file_op_kind::close:
                return L"close";
            }
            return L"unknown";
        }

        bool has_size_info(const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   (e.op == file_op_kind::read || e.op == file_op_kind::write);
        }

        bool has_io_flags(const monitor_event &e) {
            return has_size_info(e);
        }

        bool has_info_class(const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   (e.op == file_op_kind::set_delete ||
                       e.op == file_op_kind::delete_path ||
                       e.op == file_op_kind::rename);
        }

        bool has_create_info(const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   e.op == file_op_kind::create;
        }

        bool has_file_key(const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   e.op != file_op_kind::create;
        }

        void set_status(ui_state &st, const std::wstring &text) {
            ::SetWindowTextW(st.status, text.c_str());
        }

        void update_controls(ui_state &st) {
            const BOOL idle = st.running ? FALSE : TRUE;
            const BOOL has_pid = ::GetWindowTextLengthW(st.pid_edit) > 0;
            ::EnableWindow(st.pid_edit, idle);
            ::EnableWindow(st.track_children, idle);
            ::EnableWindow(st.start, idle && has_pid ? TRUE : FALSE);
            ::EnableWindow(st.stop, idle ? FALSE : TRUE);
        }

        void set_tab_text(
            ui_state &st, int index, std::wstring &cache, std::wstring text) {
            if (cache == text) return;
            cache = std::move(text);
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<LPWSTR>(cache.c_str());
            TabCtrl_SetItem(st.tabs, index, &item);
        }

        void update_tab_titles(ui_state &st) {
            set_tab_text(st, 0, st.events_tab_text,
                std::format(L"事件 ({})", st.total_events_received));
            set_tab_text(st, 1, st.paths_tab_text,
                std::format(L"路径 ({})", st.path_rows.size()));
        }

        std::wstring format_handle(std::uint64_t handle) {
            return std::format(L"0x{:X}", handle);
        }

        struct flag_name {
            std::uint32_t bit;
            const wchar_t *name;
        };

        template <std::size_t N>
        std::wstring decode_flags(
            std::uint32_t value, const flag_name (&flags)[N]) {
            std::wstring out;
            for (const flag_name &f : flags) {
                if ((value & f.bit) == 0) continue;
                if (!out.empty()) out += L'|';
                out += f.name;
            }
            return out;
        }

        template <std::size_t N>
        std::wstring format_flags(
            std::uint32_t value, const flag_name (&flags)[N]) {
            std::wstring out = format_handle(value);
            const std::wstring decoded = decode_flags(value, flags);
            if (!decoded.empty()) {
                out += L' ';
                out += decoded;
            }
            return out;
        }

        // IRP 标志（wdm.h），Kernel-File 的 Read/Write 事件里 IOFlags 即此值。
        constexpr flag_name kIoFlags[] = {
            {0x00000001, L"NOCACHE"},
            {0x00000002, L"PAGING_IO"},
            {0x00000004, L"SYNCHRONOUS_API"},
            {0x00000008, L"ASSOCIATED_IRP"},
            {0x00000010, L"BUFFERED_IO"},
            {0x00000020, L"DEALLOCATE_BUFFER"},
            {0x00000040, L"SYNCHRONOUS_PAGING_IO"},
            {0x00000080, L"CREATE_OPERATION"},
            {0x00000100, L"READ_OPERATION"},
            {0x00000200, L"WRITE_OPERATION"},
            {0x00000400, L"CLOSE_OPERATION"},
            {0x00000800, L"DEFER_IO_COMPLETION"},
            {0x00001000, L"OB_QUERY_NAME"},
            {0x00002000, L"HOLD_DEVICE_QUEUE"},
        };

        // NtCreateFile 的 CreateOptions（winternl.h）。
        constexpr flag_name kCreateOptions[] = {
            {0x00000001, L"DIRECTORY"},
            {0x00000002, L"WRITE_THROUGH"},
            {0x00000004, L"SEQUENTIAL_ONLY"},
            {0x00000008, L"NO_INTERMEDIATE_BUFFERING"},
            {0x00000010, L"SYNCHRONOUS_IO_ALERT"},
            {0x00000020, L"SYNCHRONOUS_IO_NONALERT"},
            {0x00000040, L"NON_DIRECTORY"},
            {0x00000080, L"CREATE_TREE_CONNECTION"},
            {0x00000100, L"COMPLETE_IF_OPLOCKED"},
            {0x00000200, L"NO_EA_KNOWLEDGE"},
            {0x00000400, L"OPEN_REMOTE_INSTANCE"},
            {0x00000800, L"RANDOM_ACCESS"},
            {0x00001000, L"DELETE_ON_CLOSE"},
            {0x00002000, L"OPEN_BY_FILE_ID"},
            {0x00004000, L"OPEN_FOR_BACKUP_INTENT"},
            {0x00008000, L"NO_COMPRESSION"},
            {0x00010000, L"OPEN_REQUIRING_OPLOCK"},
            {0x00100000, L"RESERVE_OPFILTER"},
            {0x00200000, L"OPEN_REPARSE_POINT"},
            {0x00400000, L"OPEN_NO_RECALL"},
            {0x00800000, L"OPEN_FOR_FREE_SPACE_QUERY"},
        };

        constexpr flag_name kShareAccess[] = {
            {0x00000001, L"READ"},
            {0x00000002, L"WRITE"},
            {0x00000004, L"DELETE"},
        };

        // FILE_ATTRIBUTE_*（winnt.h）。
        constexpr flag_name kCreateAttributes[] = {
            {0x00000001, L"READONLY"},
            {0x00000002, L"HIDDEN"},
            {0x00000004, L"SYSTEM"},
            {0x00000010, L"DIRECTORY"},
            {0x00000020, L"ARCHIVE"},
            {0x00000080, L"NORMAL"},
            {0x00000100, L"TEMPORARY"},
            {0x00000200, L"SPARSE_FILE"},
            {0x00000400, L"REPARSE_POINT"},
            {0x00000800, L"COMPRESSED"},
            {0x00001000, L"OFFLINE"},
            {0x00002000, L"NOT_CONTENT_INDEXED"},
            {0x00004000, L"ENCRYPTED"},
        };

        const wchar_t *info_class_name(std::uint32_t info_class) {
            switch (info_class) {
            case 4:
                return L"FileBasicInformation";
            case 10:
                return L"FileRenameInformation";
            case 11:
                return L"FileLinkInformation";
            case 13:
                return L"FileDispositionInformation";
            case 14:
                return L"FilePositionInformation";
            case 19:
                return L"FileAllocationInformation";
            case 20:
                return L"FileEndOfFileInformation";
            case 64:
                return L"FileDispositionInformationEx";
            case 65:
                return L"FileRenameInformationEx";
            case 66:
                return L"FileRenameInformationExBypassAccessCheck";
            case 72:
                return L"FileLinkInformationEx";
            default:
                return nullptr;
            }
        }

        std::wstring format_info_class(std::uint32_t info_class) {
            const wchar_t *name = info_class_name(info_class);
            if (name == nullptr) return std::to_wstring(info_class);
            return std::format(L"{} ({})", info_class, name);
        }

        // 路径列空白的记录：说明它对应的是什么操作、为什么没能关联到路径。
        std::wstring path_note(const monitor_event &e) {
            if (e.kind == monitor_event_kind::process_start) return L"-";
            if (!e.path.empty()) return L"-";
            switch (e.op) {
            case file_op_kind::read:
            case file_op_kind::write:
                return L"路径未知：句柄在监控开始前已打开（未见 Create）";
            case file_op_kind::close:
                return L"路径未知：关闭的是监控开始前已打开的句柄";
            case file_op_kind::set_delete:
                return L"路径未知：对监控开始前已打开的句柄设置删除标记";
            default:
                return L"路径未知：监控期间未见对应 Create/Name 事件";
            }
        }

        std::wstring event_cell_text(const monitor_event &e, int column) {
            const bool is_process = e.kind == monitor_event_kind::process_start;
            switch (column) {
            case 0:
                return format_event_time(e.timestamp);
            case 1:
                return is_process ? L"进程" : L"文件";
            case 2:
                return is_process ? L"启动" : op_label(e.op);
            case 3:
                return std::to_wstring(e.pid);
            case 4:
                return is_process ? std::format(L"父 {}", e.parent_pid)
                                  : std::to_wstring(e.thread_id);
            case 5:
                return is_process ? std::wstring(L"-")
                                  : format_handle(e.file_object);
            case 6:
                return has_file_key(e) && e.file_key != 0
                           ? format_handle(e.file_key)
                           : std::wstring(L"-");
            case 7:
                return e.image_name.empty() ? std::wstring(L"-") : e.image_name;
            case 8:
                return has_size_info(e) ? std::to_wstring(e.size)
                                        : std::wstring();
            case 9:
                return has_size_info(e) ? std::to_wstring(e.offset)
                                        : std::wstring();
            case 10:
                return has_io_flags(e) ? format_flags(e.io_flags, kIoFlags)
                                       : std::wstring(L"-");
            case 11:
                return has_io_flags(e) ? format_handle(e.extra_flags)
                                       : std::wstring(L"-");
            case 12:
                return has_info_class(e) ? format_info_class(e.info_class)
                                         : std::wstring(L"-");
            case 13:
                return has_info_class(e) && e.extra_information != 0
                           ? format_handle(e.extra_information)
                           : std::wstring(L"-");
            case 14:
                return has_create_info(e)
                           ? format_flags(e.create_options, kCreateOptions)
                           : std::wstring(L"-");
            case 15:
                return has_create_info(e)
                           ? format_flags(e.share_access, kShareAccess)
                           : std::wstring(L"-");
            case 16:
                return has_create_info(e) ? format_flags(e.create_attributes,
                                                kCreateAttributes)
                                          : std::wstring(L"-");
            case 17:
                return e.path.empty() ? std::wstring(L"-") : e.path;
            case 18:
                return path_note(e);
            default:
                return {};
            }
        }

        std::wstring path_cell_text(const path_row &row, int column) {
            switch (column) {
            case 0:
                return std::to_wstring(row.pid);
            case 1:
                return row.image.empty() ? std::wstring(L"-") : row.image;
            case 2:
                return row.path.empty() ? std::wstring(L"-") : row.path;
            default:
                return {};
            }
        }

        void insert_event_row(ui_state &st, int index, const monitor_event &e) {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = index;
            item.iSubItem = 0;
            std::wstring text = event_cell_text(e, 0);
            item.pszText = const_cast<LPWSTR>(text.c_str());
            ListView_InsertItem(st.events_list, &item);
            for (int col = 1; col < kEventColCount; ++col) {
                text = event_cell_text(e, col);
                ListView_SetItemText(st.events_list, index, col,
                    const_cast<LPWSTR>(text.c_str()));
            }
            const int path_width =
                measure_text_width(st, event_cell_text(e, kEventColPath));
            if (path_width > st.max_event_path_width)
                st.max_event_path_width = path_width;
        }

        void rebuild_events_list(ui_state &st) {
            st.max_event_path_width = 0;
            ::SendMessageW(st.events_list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st.events_list);
            for (size_t i = 0; i < st.events.size(); ++i)
                insert_event_row(st, static_cast<int>(i), st.events[i]);
            ::SendMessageW(st.events_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.events_list, nullptr, TRUE);
            RECT rc{};
            if (::GetClientRect(st.events_list, &rc) && rc.right > 0)
                layout_event_columns(st, rc.right);
        }

        void append_events(
            ui_state &st, const std::vector<monitor_event> &batch) {
            if (batch.empty()) return;
            st.total_events_received += batch.size();
            const int old_path_width = st.max_event_path_width;
            const bool auto_scroll = ::SendMessageW(st.auto_scroll, BM_GETCHECK,
                                         0, 0) == BST_CHECKED;
            size_t begin = 0;
            if (batch.size() >= kMaxUiEvents) {
                st.events.clear();
                st.max_event_path_width = 0;
                ListView_DeleteAllItems(st.events_list);
                begin = batch.size() - kMaxUiEvents;
            }
            ::SendMessageW(st.events_list, WM_SETREDRAW, FALSE, 0);
            for (size_t i = begin; i < batch.size(); ++i) {
                if (st.events.size() >= kMaxUiEvents) {
                    const size_t excess = st.events.size() - kMaxUiEvents + 1;
                    st.events.erase(st.events.begin(),
                        st.events.begin() +
                            static_cast<std::ptrdiff_t>(excess));
                    if (excess >= 256) {
                        rebuild_events_list(st);
                    }
                    else {
                        for (size_t j = 0; j < excess; ++j)
                            ListView_DeleteItem(st.events_list, 0);
                    }
                }
                const int index = static_cast<int>(st.events.size());
                insert_event_row(st, index, batch[i]);
                st.events.push_back(batch[i]);
            }
            ::SendMessageW(st.events_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.events_list, nullptr, TRUE);
            if (st.max_event_path_width != old_path_width) {
                RECT rc{};
                if (::GetClientRect(st.events_list, &rc) && rc.right > 0)
                    layout_event_columns(st, rc.right);
            }
            if (auto_scroll && !st.events.empty())
                ListView_EnsureVisible(st.events_list,
                    static_cast<int>(st.events.size()) - 1, FALSE);
            update_tab_titles(st);
        }

        void rebuild_paths_list(ui_state &st) {
            st.max_paths_path_width = 0;
            ::SendMessageW(st.paths_list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st.paths_list);
            for (size_t i = 0; i < st.path_rows.size(); ++i) {
                const path_row &row = st.path_rows[i];
                const int index = static_cast<int>(i);
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = index;
                item.iSubItem = 0;
                std::wstring text = path_cell_text(row, 0);
                item.pszText = const_cast<LPWSTR>(text.c_str());
                ListView_InsertItem(st.paths_list, &item);
                for (int col = 1; col < 3; ++col) {
                    text = path_cell_text(row, col);
                    ListView_SetItemText(st.paths_list, index, col,
                        const_cast<LPWSTR>(text.c_str()));
                }
                const int path_width =
                    measure_text_width(st, path_cell_text(row, 2));
                if (path_width > st.max_paths_path_width)
                    st.max_paths_path_width = path_width;
            }
            ::SendMessageW(st.paths_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.paths_list, nullptr, TRUE);
            RECT rc{};
            if (::GetClientRect(st.paths_list, &rc) && rc.right > 0)
                layout_path_columns(st, rc.right);
        }

        void refresh_paths(ui_state &st, const monitor_report &report) {
            std::vector<path_row> rows;
            for (const process_file_stats &p : report.processes) {
                for (const std::wstring &path : p.paths)
                    rows.push_back({p.pid, p.image_name, path});
            }
            if (rows == st.path_rows) return;
            st.path_rows = std::move(rows);
            rebuild_paths_list(st);
            update_tab_titles(st);
        }

        std::wstring describe_report(
            const monitor_report &r, bool running, std::uint64_t total_events) {
            const file_op_counts &t = r.tree_total;
            return std::format(
                L"{} | PID：{} | 耗时：{} ms | 进程：{} | 事件：{} | "
                L"创建 {} 读取 {} 写入 {} 重命名 {} 删除 {} 关闭 {} | "
                L"读 {} B 写 {} B",
                running ? L"监控中" : L"已停止", r.root_pid, r.duration_ms,
                r.processes.size(), total_events, t.creates, t.reads, t.writes,
                t.renames, t.deletes, t.closes, t.read_bytes, t.write_bytes);
        }

        void stop_monitoring(ui_state &st) {
            ::KillTimer(st.hwnd, kRefreshTimer);
            if (!st.session) {
                st.running = false;
                update_controls(st);
                return;
            }
            auto first = st.session->drain_events();
            append_events(st, first);
            const monitor_report report = st.session->stop();
            auto tail = st.session->drain_events();
            append_events(st, tail);
            refresh_paths(st, report);
            st.session.reset();
            st.running = false;
            st.has_auto_stop = false;
            set_status(
                st, describe_report(report, false, st.total_events_received));
            ::SetWindowTextW(st.hwnd, L"文件操作监控 - filewatcher");
            update_controls(st);
        }

        void refresh_from_session(ui_state &st) {
            if (!st.session) return;
            auto batch = st.session->drain_events();
            append_events(st, batch);
            const monitor_report report = st.session->snapshot();
            refresh_paths(st, report);
            set_status(
                st, describe_report(report, true, st.total_events_received));
            if (st.has_auto_stop &&
                std::chrono::steady_clock::now() >= st.auto_stop_at)
                stop_monitoring(st);
        }

        void start_monitoring(ui_state &st) {
            if (st.session) stop_monitoring(st);
            wchar_t buf[64] = {};
            ::GetWindowTextW(
                st.pid_edit, buf, static_cast<int>(std::size(buf)));
            std::uint32_t pid = 0;
            if (!parse_pid(buf, pid)) {
                set_status(st, L"请输入有效的 PID（正整数）");
                ::MessageBoxW(st.hwnd, L"PID 必须是大于 0 的整数。",
                    L"无效的 PID", MB_OK | MB_ICONWARNING);
                return;
            }

            monitor_options options;
            options.track_children = ::SendMessageW(st.track_children,
                                         BM_GETCHECK, 0, 0) == BST_CHECKED;
            auto started = monitor_session::start(pid, options);
            if (!started) {
                const std::wstring msg = L"启动监控失败：" + started.error();
                set_status(st, msg);
                ::MessageBoxW(st.hwnd, msg.c_str(), L"启动监控失败",
                    MB_OK | MB_ICONERROR);
                return;
            }

            st.session = std::move(*started);
            st.running = true;
            st.has_started_once = true;
            st.events.clear();
            st.path_rows.clear();
            st.total_events_received = 0;
            st.max_event_path_width = 0;
            st.max_paths_path_width = 0;
            ListView_DeleteAllItems(st.events_list);
            ListView_DeleteAllItems(st.paths_list);
            RECT rc{};
            if (::GetClientRect(st.events_list, &rc) && rc.right > 0) {
                layout_event_columns(st, rc.right);
                layout_path_columns(st, rc.right);
            }
            update_tab_titles(st);

            const std::wstring title =
                std::format(L"文件操作监控 - PID {} - filewatcher", pid);
            ::SetWindowTextW(st.hwnd, title.c_str());
            set_status(st, std::format(L"监控中 | PID：{} | 正在采集…", pid));

            if (st.auto_stop_ms > 0) {
                st.has_auto_stop = true;
                st.auto_stop_at = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(st.auto_stop_ms);
            }
            else {
                st.has_auto_stop = false;
            }
            ::SetTimer(st.hwnd, kRefreshTimer, kRefreshIntervalMs, nullptr);
            update_controls(st);
        }

        void show_active_tab(ui_state &st) {
            const int sel = TabCtrl_GetCurSel(st.tabs);
            const bool show_events = sel <= 0;
            HWND active = show_events ? st.events_list : st.paths_list;
            HWND hidden = show_events ? st.paths_list : st.events_list;
            ::ShowWindow(hidden, SW_HIDE);
            ::ShowWindow(active, SW_SHOW);
            ::SetWindowPos(active, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }

        void layout_event_columns(ui_state &st, int width) {
            const int widths[] = {155, 50, 74, 58, 78, 145, 145, 120, 70, 80,
                200, 90, 230, 145, 230, 130, 200};
            int fixed = 0;
            for (int i = 0; i < kEventColPath; ++i) {
                const int w = scale(st, widths[i]);
                ListView_SetColumnWidth(st.events_list, i, w);
                fixed += w;
            }
            int path_w = width - fixed - scale(st, 24);
            const int content_w = st.max_event_path_width + scale(st, 16);
            if (content_w > path_w) path_w = content_w;
            if (path_w < scale(st, 180)) path_w = scale(st, 180);
            const int max_w = 30000;
            if (path_w > max_w) path_w = max_w;
            ListView_SetColumnWidth(st.events_list, kEventColPath, path_w);
            ListView_SetColumnWidth(
                st.events_list, kEventColNote, scale(st, 340));
        }

        void layout_path_columns(ui_state &st, int width) {
            const int pid_w = scale(st, 70);
            const int image_w = scale(st, 180);
            ListView_SetColumnWidth(st.paths_list, 0, pid_w);
            ListView_SetColumnWidth(st.paths_list, 1, image_w);
            int path_w = width - pid_w - image_w - scale(st, 24);
            const int content_w = st.max_paths_path_width + scale(st, 16);
            if (content_w > path_w) path_w = content_w;
            if (path_w < scale(st, 200)) path_w = scale(st, 200);
            const int max_w = 30000;
            if (path_w > max_w) path_w = max_w;
            ListView_SetColumnWidth(st.paths_list, 2, path_w);
        }

        void layout_pages(ui_state &st, int tabs_w, int tabs_h) {
            RECT page{};
            page.right = tabs_w;
            page.bottom = tabs_h;
            TabCtrl_AdjustRect(st.tabs, FALSE, &page);
            ::MapWindowPoints(
                st.tabs, st.hwnd, reinterpret_cast<LPPOINT>(&page), 2);
            const int w = page.right - page.left;
            const int h = page.bottom - page.top;
            ::MoveWindow(st.events_list, page.left, page.top, w, h, TRUE);
            ::MoveWindow(st.paths_list, page.left, page.top, w, h, TRUE);
            layout_event_columns(st, w);
            layout_path_columns(st, w);
        }

        void layout_children(ui_state &st, int client_w, int client_h) {
            const int margin = scale(st, 12);
            const int gap = scale(st, 8);
            const int row_h = scale(st, 26);
            const int label_w = scale(st, 34);
            const int edit_w = scale(st, 96);
            const int chk_w = scale(st, 112);
            const int btn_w = scale(st, 92);
            const int auto_w = scale(st, 116);

            int x = margin;
            const int row1_y = margin;
            ::MoveWindow(st.pid_label, x, row1_y, label_w, row_h, TRUE);
            x += label_w + scale(st, 4);
            ::MoveWindow(st.pid_edit, x, row1_y, edit_w, row_h, TRUE);
            x += edit_w + gap;
            ::MoveWindow(st.track_children, x, row1_y, chk_w, row_h, TRUE);
            x += chk_w + gap;
            ::MoveWindow(st.start, x, row1_y, btn_w, row_h, TRUE);
            x += btn_w + gap;
            ::MoveWindow(st.stop, x, row1_y, btn_w, row_h, TRUE);

            const int auto_x = client_w - margin - auto_w;
            ::MoveWindow(st.auto_scroll, auto_x, row1_y, auto_w, row_h, TRUE);

            const int row2_y = row1_y + row_h + gap;
            const int status_w = client_w - margin * 2;
            ::MoveWindow(st.status, margin, row2_y, status_w, row_h, TRUE);

            const int tab_y = row2_y + row_h + gap;
            const int tab_w = client_w - margin * 2;
            const int tab_h = client_h - tab_y - margin;
            const int eff_h = tab_h > 0 ? tab_h : 0;
            ::MoveWindow(st.tabs, margin, tab_y, tab_w, eff_h, TRUE);
            if (eff_h > 0) layout_pages(st, tab_w, eff_h);
        }

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst,
            bool visible = true) {
            return ::CreateWindowExW(ex_style, cls, text,
                WS_CHILD | (visible ? WS_VISIBLE : 0) | style, 0, 0, 0, 0,
                parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst,
                nullptr);
        }

        void add_list_column(
            HWND list, int index, const wchar_t *title, int width) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = const_cast<LPWSTR>(title);
            col.cx = width;
            col.iSubItem = index;
            ListView_InsertColumn(list, index, &col);
        }

        // 列表为空时给 ListView 一个居中的空状态提示，避免大片纯白
        // 看起来像界面没有绘制。
        void fill_empty_markup(ui_state &st, NMLVEMPTYMARKUP *em) {
            const wchar_t *text = L"";
            if (em->hdr.hwndFrom == st.events_list) {
                if (st.running)
                    text = L"监控中，暂无事件…";
                else if (st.has_started_once)
                    text = L"监控已停止，未捕获到事件";
                else
                    text = L"请输入 PID 并点击「开始监控」";
            }
            else if (em->hdr.hwndFrom == st.paths_list) {
                if (st.running)
                    text = L"监控中，暂无路径记录…";
                else if (st.has_started_once)
                    text = L"监控已停止，未捕获到路径";
                else
                    text = L"开始监控后这里列出各进程触及的路径";
            }
            em->dwFlags = EMF_CENTERED;
            const size_t cap = sizeof(em->szMarkup) / sizeof(em->szMarkup[0]);
            size_t n = 0;
            while (text[n] != L'\0' && n + 1 < cap) {
                em->szMarkup[n] = text[n];
                ++n;
            }
            em->szMarkup[n] = L'\0';
        }

        std::wstring event_detail_text(const monitor_event &e) {
            std::wstring s;
            s += std::format(
                L"时间（本地）：{}\n", format_event_time(e.timestamp));
            s += std::format(L"时间戳（FILETIME）：{}\n", e.timestamp);
            if (e.kind == monitor_event_kind::process_start) {
                s += L"类型：进程启动 (process_start)\n";
                s += std::format(L"PID：{}\n", e.pid);
                s += std::format(L"父 PID：{}\n", e.parent_pid);
                s += std::format(L"映像路径：{}\n",
                    e.image_name.empty() ? std::wstring(L"-") : e.image_name);
            }
            else {
                s += L"类型：文件操作 (file)\n";
                s += std::format(
                    L"操作：{} ({})\n", op_label(e.op), op_token(e.op));
                s += std::format(L"PID：{}\n", e.pid);
                s += std::format(L"线程 ID：{}\n", e.thread_id);
                s += std::format(L"文件句柄 (FileObject)：{}\n",
                    format_handle(e.file_object));
                s += std::format(L"文件键 (FileKey)：{}\n",
                    has_file_key(e) && e.file_key != 0
                        ? format_handle(e.file_key)
                        : std::wstring(L"-"));
                s += std::format(L"进程：{}\n",
                    e.image_name.empty() ? std::wstring(L"-") : e.image_name);
                s += std::format(L"大小：{}\n", has_size_info(e)
                                                    ? std::to_wstring(e.size)
                                                    : std::wstring(L"-"));
                s += std::format(L"偏移：{}\n", has_size_info(e)
                                                    ? std::to_wstring(e.offset)
                                                    : std::wstring(L"-"));
                s += std::format(L"IO 标志 (IOFlags)：{}\n",
                    has_io_flags(e) ? format_flags(e.io_flags, kIoFlags)
                                    : std::wstring(L"-"));
                s += std::format(L"扩展标志 (ExtraFlags)：{}\n",
                    has_io_flags(e) ? format_handle(e.extra_flags)
                                    : std::wstring(L"-"));
                s += std::format(L"信息类 (InfoClass)：{}\n",
                    has_info_class(e) ? format_info_class(e.info_class)
                                      : std::wstring(L"-"));
                s += std::format(L"附加信息 (ExtraInformation)：{}\n",
                    has_info_class(e) && e.extra_information != 0
                        ? format_handle(e.extra_information)
                        : std::wstring(L"-"));
                s += std::format(L"创建选项 (CreateOptions)：{}\n",
                    has_create_info(e)
                        ? format_flags(e.create_options, kCreateOptions)
                        : std::wstring(L"-"));
                s += std::format(L"共享访问 (ShareAccess)：{}\n",
                    has_create_info(e)
                        ? format_flags(e.share_access, kShareAccess)
                        : std::wstring(L"-"));
                s += std::format(L"创建属性 (CreateAttributes)：{}\n",
                    has_create_info(e)
                        ? format_flags(e.create_attributes, kCreateAttributes)
                        : std::wstring(L"-"));
                s += std::format(L"路径：{}\n",
                    e.path.empty() ? std::wstring(L"-") : e.path);
                if (e.path.empty())
                    s += std::format(L"路径说明：{}\n", path_note(e));
            }
            return s;
        }

        std::wstring path_detail_text(const path_row &row) {
            return std::format(L"PID：{}\n进程：{}\n路径：{}\n", row.pid,
                row.image.empty() ? std::wstring(L"-") : row.image,
                row.path.empty() ? std::wstring(L"-") : row.path);
        }

        struct detail_dialog_state {
            HWND hwnd = nullptr;
            HWND edit = nullptr;
            HWND copy = nullptr;
            HWND close = nullptr;
            HFONT font = nullptr;
            UINT dpi = 96;
            std::wstring text;
        };

        int detail_scale(const detail_dialog_state &d, int value) {
            return ::MulDiv(value, static_cast<int>(d.dpi), 96);
        }

        void layout_detail_dialog(
            detail_dialog_state &d, int width, int height) {
            const int margin = detail_scale(d, 12);
            const int gap = detail_scale(d, 8);
            const int btn_w = detail_scale(d, 96);
            const int btn_h = detail_scale(d, 28);
            const int btn_y = height - margin - btn_h;
            ::MoveWindow(d.edit, margin, margin, width - margin * 2,
                btn_y - gap - margin, TRUE);
            ::MoveWindow(
                d.close, width - margin - btn_w, btn_y, btn_w, btn_h, TRUE);
            ::MoveWindow(d.copy, width - margin - btn_w * 2 - gap, btn_y, btn_w,
                btn_h, TRUE);
        }

        bool copy_to_clipboard(HWND owner, const std::wstring &text) {
            if (!::OpenClipboard(owner)) return false;
            ::EmptyClipboard();
            bool ok = false;
            const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
            HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (mem != nullptr) {
                void *dst = ::GlobalLock(mem);
                if (dst != nullptr) {
                    std::memcpy(dst, text.c_str(), bytes);
                    ::GlobalUnlock(mem);
                    if (::SetClipboardData(CF_UNICODETEXT, mem) != nullptr) {
                        mem = nullptr; // 所有权交给剪贴板
                        ok = true;
                    }
                }
                if (mem != nullptr) ::GlobalFree(mem);
            }
            ::CloseClipboard();
            return ok;
        }

        LRESULT CALLBACK detail_wnd_proc(
            HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
            auto *d = reinterpret_cast<detail_dialog_state *>(
                ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
            case WM_NCCREATE: {
                auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
                auto *state =
                    static_cast<detail_dialog_state *>(cs->lpCreateParams);
                if (state != nullptr) {
                    ::SetWindowLongPtrW(
                        hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
                    state->hwnd = hwnd;
                }
                return TRUE;
            }
            case WM_CREATE: {
                auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
                auto *state =
                    static_cast<detail_dialog_state *>(cs->lpCreateParams);
                if (state == nullptr) return -1;
                HINSTANCE inst = cs->hInstance;
                state->edit = make_child(hwnd, L"EDIT", state->text.c_str(),
                    WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                        ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL |
                        ES_NOHIDESEL,
                    WS_EX_CLIENTEDGE, IDC_DETAIL_EDIT, inst);
                state->copy = make_child(hwnd, L"BUTTON", L"复制全部",
                    WS_TABSTOP | BS_DEFPUSHBUTTON, 0, IDOK, inst);
                state->close = make_child(hwnd, L"BUTTON", L"关闭",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDCANCEL, inst);
                if (state->font != nullptr) {
                    HWND controls[] = {state->edit, state->copy, state->close};
                    for (HWND c : controls) {
                        ::SendMessageW(c, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                }
                RECT rc{};
                ::GetClientRect(hwnd, &rc);
                layout_detail_dialog(*state, rc.right, rc.bottom);
                return 0;
            }
            case WM_SIZE:
                if (d != nullptr)
                    layout_detail_dialog(*d, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_COMMAND: {
                if (d == nullptr) break;
                const int id = LOWORD(wParam);
                if (id == IDOK) {
                    ::SetWindowTextW(d->copy, copy_to_clipboard(hwnd, d->text)
                                                  ? L"已复制"
                                                  : L"复制失败");
                    return 0;
                }
                if (id == IDCANCEL) {
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                break;
            }
            case WM_CLOSE:
                ::DestroyWindow(hwnd);
                return 0;
            default:
                break;
            }
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        void show_detail_dialog(
            ui_state &owner, const std::wstring &title, std::wstring text) {
            detail_dialog_state dlg;
            dlg.font = owner.font;
            dlg.dpi = owner.dpi;
            dlg.text = std::move(text);
            const int w = scale(owner, 620);
            const int h = scale(owner, 430);
            RECT owner_rect{};
            ::GetWindowRect(owner.hwnd, &owner_rect);
            const int x = owner_rect.left +
                          ((owner_rect.right - owner_rect.left) - w) / 2;
            const int y =
                owner_rect.top + ((owner_rect.bottom - owner_rect.top) - h) / 2;
            dlg.hwnd = ::CreateWindowExW(
                WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"FwMonitorDetail",
                title.c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h,
                owner.hwnd, nullptr, ::GetModuleHandleW(nullptr), &dlg);
            if (dlg.hwnd == nullptr) return;
            ::EnableWindow(owner.hwnd, FALSE);
            ::ShowWindow(dlg.hwnd, SW_SHOW);
            ::SetForegroundWindow(dlg.hwnd);
            ::SetFocus(dlg.edit);
            ::SendMessageW(dlg.edit, EM_SETSEL, 0, -1);
            bool got_quit = false;
            MSG msg{};
            while (::IsWindow(dlg.hwnd)) {
                const BOOL r = ::GetMessageW(&msg, nullptr, 0, 0);
                if (r <= 0) {
                    got_quit = r == 0;
                    break;
                }
                if (!::IsDialogMessageW(dlg.hwnd, &msg)) {
                    ::TranslateMessage(&msg);
                    ::DispatchMessageW(&msg);
                }
            }
            ::EnableWindow(owner.hwnd, TRUE);
            ::SetForegroundWindow(owner.hwnd);
            if (got_quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
        }

        LRESULT CALLBACK monitor_wnd_proc(
            HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
            auto *st = reinterpret_cast<ui_state *>(
                ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
            case WM_NCCREATE: {
                auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
                auto *state = static_cast<ui_state *>(cs->lpCreateParams);
                if (state != nullptr) {
                    ::SetWindowLongPtrW(
                        hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
                    state->hwnd = hwnd;
                }
                return TRUE;
            }
            case WM_CREATE: {
                auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
                auto *state = static_cast<ui_state *>(cs->lpCreateParams);
                if (state == nullptr) return -1;
                HINSTANCE inst = cs->hInstance;

                state->pid_label = make_child(hwnd, L"STATIC", L"PID：",
                    SS_LEFT | SS_CENTERIMAGE, 0, IDC_PID_LABEL, inst);
                state->pid_edit = make_child(hwnd, L"EDIT", L"",
                    WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, WS_EX_CLIENTEDGE,
                    IDC_PID_EDIT, inst);
                state->track_children = make_child(hwnd, L"BUTTON",
                    L"包含子进程", WS_TABSTOP | BS_AUTOCHECKBOX, 0,
                    IDC_TRACK_CHILDREN, inst);
                state->start = make_child(hwnd, L"BUTTON", L"开始监控",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_START, inst);
                state->stop = make_child(hwnd, L"BUTTON", L"停止监控",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_STOP, inst);
                state->auto_scroll =
                    make_child(hwnd, L"BUTTON", L"自动滚动事件",
                        WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_AUTOSCROLL, inst);
                state->status = make_child(hwnd, L"STATIC", L"",
                    SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, IDC_STATUS,
                    inst);

                state->tabs = make_child(hwnd, WC_TABCONTROLW, L"",
                    WS_TABSTOP | WS_CLIPSIBLINGS | TCS_TABS, 0, IDC_TABS, inst);
                TCITEMW tab{};
                tab.mask = TCIF_TEXT;
                tab.pszText = const_cast<LPWSTR>(L"事件 (0)");
                TabCtrl_InsertItem(state->tabs, 0, &tab);
                tab.pszText = const_cast<LPWSTR>(L"路径 (0)");
                TabCtrl_InsertItem(state->tabs, 1, &tab);
                state->events_tab_text = L"事件 (0)";
                state->paths_tab_text = L"路径 (0)";

                state->events_list = make_child(hwnd, WC_LISTVIEWW, L"",
                    WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT | LVS_SINGLESEL |
                        LVS_SHOWSELALWAYS,
                    WS_EX_CLIENTEDGE, IDC_EVENTS_LIST, inst);
                state->paths_list = make_child(hwnd, WC_LISTVIEWW, L"",
                    WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT | LVS_SINGLESEL |
                        LVS_SHOWSELALWAYS,
                    WS_EX_CLIENTEDGE, IDC_PATHS_LIST, inst, false);
                ListView_SetExtendedListViewStyle(state->events_list,
                    LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER |
                        LVS_EX_INFOTIP);
                ListView_SetExtendedListViewStyle(state->paths_list,
                    LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER |
                        LVS_EX_INFOTIP);

                const wchar_t *event_cols[] = {L"时间", L"类型", L"操作",
                    L"PID", L"线程/父PID", L"文件句柄", L"文件键", L"进程",
                    L"大小", L"偏移", L"IO标志", L"Extra标志", L"信息类",
                    L"附加信息", L"创建选项", L"共享", L"属性", L"路径",
                    L"说明"};
                const int event_widths[] = {155, 50, 74, 58, 78, 145, 145, 120,
                    70, 80, 200, 90, 230, 145, 230, 130, 200, 320, 340};
                for (int i = 0; i < kEventColCount; ++i)
                    add_list_column(state->events_list, i, event_cols[i],
                        scale(*state, event_widths[i]));
                const wchar_t *path_cols[] = {L"PID", L"进程", L"路径"};
                const int path_widths[] = {70, 180, 520};
                for (int i = 0; i < 3; ++i)
                    add_list_column(state->paths_list, i, path_cols[i],
                        scale(*state, path_widths[i]));

                ::SetWindowTextW(
                    state->pid_edit, state->initial_pid_text.c_str());
                ::SendMessageW(state->track_children, BM_SETCHECK,
                    state->initial_track_children ? BST_CHECKED : BST_UNCHECKED,
                    0);
                ::SendMessageW(state->auto_scroll, BM_SETCHECK, BST_CHECKED, 0);

                if (state->font != nullptr) {
                    HWND controls[] = {state->pid_label, state->pid_edit,
                        state->track_children, state->start, state->stop,
                        state->auto_scroll, state->status, state->tabs,
                        state->events_list, state->paths_list};
                    for (HWND c : controls) {
                        ::SendMessageW(c, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                    HWND headers[] = {ListView_GetHeader(state->events_list),
                        ListView_GetHeader(state->paths_list)};
                    for (HWND h : headers) {
                        if (h != nullptr)
                            ::SendMessageW(h, WM_SETFONT,
                                reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                }
                // Tab 控件按默认 Z 序会盖在 ListView 的页面区上方，把整块
                // 区域刷成自己的白色底。显式把它沉到同级 Z 序最底层，
                // 让列表浮在它上面；标签区域仍在列表之外，不受影响。
                ::SetWindowPos(state->tabs, HWND_BOTTOM, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                ::SetWindowPos(state->events_list, HWND_TOP, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

                update_controls(*state);
                return 0;
            }
            case WM_SIZE:
                if (st != nullptr)
                    layout_children(*st, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_GETMINMAXINFO:
                if (st != nullptr) {
                    auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
                    mmi->ptMinTrackSize.x = scale(*st, 980);
                    mmi->ptMinTrackSize.y = scale(*st, 480);
                }
                return 0;
            case WM_CTLCOLORSTATIC: {
                auto *hdc = reinterpret_cast<HDC>(wParam);
                ::SetBkMode(hdc, TRANSPARENT);
                return reinterpret_cast<LRESULT>(
                    ::GetSysColorBrush(COLOR_BTNFACE));
            }
            case WM_COMMAND: {
                if (st == nullptr) break;
                switch (LOWORD(wParam)) {
                case IDC_START:
                    start_monitoring(*st);
                    return 0;
                case IDC_STOP:
                    stop_monitoring(*st);
                    return 0;
                case IDC_PID_EDIT:
                    if (HIWORD(wParam) == EN_CHANGE) update_controls(*st);
                    return 0;
                default:
                    break;
                }
                break;
            }
            case WM_NOTIFY: {
                if (st == nullptr) break;
                auto *nm = reinterpret_cast<NMHDR *>(lParam);
                if (nm->code == LVN_GETEMPTYMARKUP) {
                    fill_empty_markup(
                        *st, reinterpret_cast<NMLVEMPTYMARKUP *>(lParam));
                    return TRUE;
                }
                if (nm->code == NM_DBLCLK) {
                    auto *act = reinterpret_cast<NMITEMACTIVATE *>(lParam);
                    if (act->iItem >= 0) {
                        const size_t index = static_cast<size_t>(act->iItem);
                        if (nm->hwndFrom == st->events_list &&
                            index < st->events.size()) {
                            show_detail_dialog(*st, L"事件详情",
                                event_detail_text(st->events[index]));
                            return 0;
                        }
                        if (nm->hwndFrom == st->paths_list &&
                            index < st->path_rows.size()) {
                            show_detail_dialog(*st, L"路径详情",
                                path_detail_text(st->path_rows[index]));
                            return 0;
                        }
                    }
                }
                if (nm->hwndFrom == st->tabs && nm->code == TCN_SELCHANGE) {
                    show_active_tab(*st);
                    return 0;
                }
                break;
            }
            case WM_TIMER:
                if (st != nullptr && wParam == kRefreshTimer) {
                    refresh_from_session(*st);
                    return 0;
                }
                break;
            case WM_CLOSE:
                if (st != nullptr && st->session) stop_monitoring(*st);
                ::DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                ::KillTimer(hwnd, kRefreshTimer);
                ::PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
        }

    } // namespace

    int run_monitor_interface(const monitor_ui_options &options) {
        ::SetProcessDPIAware();
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC =
            ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES;
        ::InitCommonControlsEx(&icc);

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = monitor_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        wc.lpszClassName = L"FwMonitorInterface";
        if (::RegisterClassExW(&wc) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }
        WNDCLASSEXW detail_class{};
        detail_class.cbSize = sizeof(detail_class);
        detail_class.lpfnWndProc = detail_wnd_proc;
        detail_class.hInstance = wc.hInstance;
        detail_class.hCursor = wc.hCursor;
        detail_class.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        detail_class.lpszClassName = L"FwMonitorDetail";
        if (::RegisterClassExW(&detail_class) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ui_state st;
        st.dpi = ::GetDpiForSystem();
        if (st.dpi == 0) st.dpi = 96;
        st.initial_pid_text =
            options.has_pid ? std::to_wstring(options.initial_pid) : L"";
        st.initial_track_children = options.track_children;
        st.auto_stop_ms = options.auto_stop_ms;

        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (::SystemParametersInfoW(
                SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            st.font = ::CreateFontIndirectW(&ncm.lfMessageFont);
        st.measure_dc = ::CreateCompatibleDC(nullptr);
        if (st.measure_dc != nullptr && st.font != nullptr)
            ::SelectObject(st.measure_dc, st.font);

        const int w = scale(st, 1280);
        const int h = scale(st, 720);
        RECT work{};
        ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int x = work.left + ((work.right - work.left) - w) / 2;
        const int y = work.top + ((work.bottom - work.top) - h) / 2;
        st.hwnd = ::CreateWindowExW(0, wc.lpszClassName,
            L"文件操作监控 - filewatcher",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr,
            wc.hInstance, &st);
        if (st.hwnd == nullptr) {
            if (st.measure_dc != nullptr) ::DeleteDC(st.measure_dc);
            if (st.font != nullptr) ::DeleteObject(st.font);
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ::ShowWindow(st.hwnd, SW_SHOWNORMAL);
        ::UpdateWindow(st.hwnd);
        if (options.has_pid && options.initial_pid != 0) {
            start_monitoring(st);
        }
        else {
            set_status(st, L"请输入要监控的 PID，然后点击「开始监控」");
            update_controls(st);
        }

        MSG msg{};
        while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
        if (st.session) {
            st.session->stop();
            st.session.reset();
        }
        if (st.measure_dc != nullptr) ::DeleteDC(st.measure_dc);
        if (st.font != nullptr) ::DeleteObject(st.font);
        if (SUCCEEDED(co)) ::CoUninitialize();
        return 0;
    }

} // namespace fw
