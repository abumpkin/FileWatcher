#include "monitor_ui.hpp"

#include "column_dialog.hpp"
#include "detail_dialog.hpp"
#include "etw_monitor.hpp"
#include "exec_target.hpp"
#include "monitor_columns.hpp"
#include "monitor_filter.hpp"

#include <Windows.h>
#include <commctrl.h>
#include <objbase.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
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
            IDC_QUICK_FILTER_LABEL,
            IDC_QUICK_FILTER,
            IDC_QUICK_HINT,
            IDC_FILTER_ADD,
            IDC_FILTER_HINT,
            IDC_FILTER_TOGGLE,
            IDC_FILTER_ROW_JOIN_BASE = 3000,
            IDC_FILTER_ROW_COL_BASE = 3100,
            IDC_FILTER_ROW_OP_BASE = 3200,
            IDC_FILTER_ROW_KW_BASE = 3300,
            IDC_FILTER_ROW_DEL_BASE = 3400,
        };

        constexpr UINT_PTR kRefreshTimer = 1;
        constexpr UINT_PTR kFilterTimer = 2;
        constexpr UINT kRefreshIntervalMs = 200;
        constexpr UINT kFilterDebounceMs = 150;
        constexpr std::size_t kMaxUiEvents = 5000;
        constexpr std::size_t kMaxFilterRows = 6;
        constexpr int kEventColPath = 17;
        constexpr int kEventColCount = 19;
        constexpr int kPathColPath = 2;
        constexpr int kPathColCount = 5;
        constexpr int kEventDefaultWidths[kEventColCount] = {155, 50, 74, 58,
            78, 145, 145, 120, 70, 80, 200, 90, 230, 145, 230, 130, 200, 320,
            340};
        constexpr int kPathDefaultWidths[kPathColCount] = {
            70, 180, 520, 200, 180};
        constexpr UINT kMsgSyncColumnOrder = WM_APP + 1;
        constexpr UINT kMsgSyncColumnWidth = WM_APP + 2;
        constexpr UINT_PTR kListSubclassId = 1;
        constexpr UINT_PTR kHeaderSubclassId = 1;
        constexpr UINT kMenuHideColumn = 4001;
        constexpr UINT kMenuEditColumns = 4002;
        constexpr COLORREF kHighlightColor = RGB(220, 0, 0);
        constexpr COLORREF kHighlightColorSelected = RGB(255, 170, 170);

        constexpr const wchar_t *kEventColumnNames[kEventColCount] = {L"时间",
            L"类型", L"操作", L"PID", L"线程/父PID", L"文件句柄", L"文件键",
            L"进程", L"大小", L"偏移", L"IO标志", L"Extra标志", L"信息类",
            L"附加信息", L"创建选项", L"共享", L"属性", L"路径", L"说明"};
        constexpr const wchar_t *kPathColumnNames[kPathColCount] = {
            L"PID", L"进程", L"路径", L"操作", L"字节"};

        struct path_row {
            std::uint32_t pid = 0;
            std::wstring image;
            std::wstring path;
            file_op_counts counts;

            bool operator==(const path_row &other) const = default;
        };

        struct condition_row_ui {
            HWND join = nullptr;
            HWND column = nullptr;
            HWND op = nullptr;
            HWND keyword = nullptr;
            HWND remove = nullptr;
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
            HWND quick_label = nullptr;
            HWND quick_edit = nullptr;
            HWND quick_hint = nullptr;
            HWND filter_add = nullptr;
            HWND filter_hint = nullptr;
            HWND filter_toggle = nullptr;
            HINSTANCE inst = nullptr;
            // 二级筛选区是否折叠：状态存在 col_prefs.events.filter_collapsed，
            // 随 fwmonitor.ini 持久化；这里不另存副本，避免两处漂移。
            HFONT font = nullptr;
            UINT dpi = 96;
            HDC measure_dc = nullptr;
            int max_event_path_width = 0;
            int max_paths_path_width = 0;

            std::wstring initial_pid_text;
            bool initial_track_children = true;
            unsigned long auto_stop_ms = 0;
            std::wstring path_filter;
            bool path_is_dir = false;
            std::vector<std::uint32_t> initial_extra_roots;
            std::wstring launch_path;
            // 最近一次成功启动的根 PID：停止后标题继续显示它，
            // 免得窗口退化成不带任何目标的「文件操作监控 - filewatcher」。
            std::uint32_t started_pid = 0;

            std::optional<monitor_session> session;
            bool running = false;
            bool has_started_once = false;
            bool has_auto_stop = false;
            std::chrono::steady_clock::time_point auto_stop_at{};

            std::vector<monitor_event> events;
            std::uint64_t total_events_received = 0;
            std::vector<path_row> path_rows;     // 筛选后显示的路径行
            std::vector<path_row> all_path_rows; // 未筛选的全部路径行
            std::wstring events_tab_text;
            std::wstring paths_tab_text;

            // 展示侧筛选状态：一级关键字（事件/路径共用）+ 事件页二级条件。
            std::wstring quick_filter; // 已生效的一级关键字
            std::vector<filter::condition> conditions;
            std::vector<condition_row_ui> filter_rows;
            std::vector<size_t>
                visible_events; // 显示中的事件下标（按当前排序）
            bool updating_filter_ui = false;

            // 列偏好：列顺序/显隐/宽度、排序状态与程序目录下的持久化文件。
            columns::column_prefs col_prefs;
            columns::column_prefs saved_col_prefs;
            std::wstring prefs_path;
            std::vector<int> event_display_cols; // 显示位置 -> 逻辑列 id
            std::vector<int> path_display_cols;
            bool rebuilding_columns = false;
            bool width_sync_pending = false;
            bool order_sync_pending = false;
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
        void layout_children(ui_state &st, int client_w, int client_h);
        bool event_matches(const ui_state &st, const monitor_event &e);
        bool path_row_matches(const ui_state &st, const path_row &row);
        void apply_filters(ui_state &st);
        void sync_conditions_from_ui(ui_state &st);
        void rebuild_filter_row_controls(ui_state &st);
        void update_filter_visibility(ui_state &st);
        void update_filter_toggle_text(ui_state &st);
        void toggle_filter_area(ui_state &st);
        void populate_keyword_candidates(ui_state &st, size_t idx);
        void add_condition(ui_state &st);
        void remove_condition(ui_state &st, size_t idx);
        void commit_filters(ui_state &st);
        void rebuild_events_list(ui_state &st);
        void rebuild_paths_list(ui_state &st);
        void rebuild_event_columns(ui_state &st);
        void rebuild_path_columns(ui_state &st);
        void sync_sort_indicators(ui_state &st, bool events_table);
        void recompute_visible_events(ui_state &st);
        void recompute_path_rows(ui_state &st, bool force_rebuild);
        void apply_events_prefs_change(
            ui_state &st, const columns::table_prefs &old);
        void apply_paths_prefs_change(
            ui_state &st, const columns::table_prefs &old);
        void save_column_prefs(ui_state &st);
        void load_column_prefs(ui_state &st);
        std::wstring monitor_prefs_path();
        int compare_event_cells(
            const monitor_event &a, const monitor_event &b, int logical);
        int compare_path_rows(
            const path_row &a, const path_row &b, int logical);
        LRESULT CALLBACK list_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam,
            LPARAM lParam, UINT_PTR uid, DWORD_PTR ref);
        LRESULT CALLBACK header_subclass_proc(HWND hwnd, UINT msg,
            WPARAM wParam, LPARAM lParam, UINT_PTR uid, DWORD_PTR ref);
        std::vector<int> default_widths(const int *values, int count);
        columns::column_prefs default_column_prefs();
        void auto_widen_event_path(ui_state &st);
        void auto_widen_paths_path(ui_state &st);
        void hide_column(ui_state &st, bool events_table, int logical);
        void edit_columns(ui_state &st, bool events_table);
        void show_header_menu(ui_state &st, bool events_table,
            int display_index, int screen_x, int screen_y);
        void sync_column_order(ui_state &st, bool events_table);
        void sync_column_widths(ui_state &st, bool events_table);
        void handle_header_sort(
            ui_state &st, bool events_table, int display_index);
        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst,
            bool visible = true);
        void add_list_column(
            HWND list, int index, const wchar_t *title, int width);
        LRESULT handle_custom_draw(ui_state &st, NMLVCUSTOMDRAW *cd);

        std::wstring window_text(HWND hwnd) {
            const int n = ::GetWindowTextLengthW(hwnd);
            if (n <= 0) return {};
            std::wstring s(static_cast<size_t>(n) + 1, L'\0');
            const int copied = ::GetWindowTextW(hwnd, s.data(), n + 1);
            s.resize(static_cast<size_t>(copied > 0 ? copied : 0));
            return s;
        }

        std::wstring trim_copy(const std::wstring &s) {
            const size_t first = s.find_first_not_of(L" \t\r\n");
            if (first == std::wstring::npos) return {};
            const size_t last = s.find_last_not_of(L" \t\r\n");
            return s.substr(first, last - first + 1);
        }

        // 路径末段名，容忍结尾分隔符："D:\" → "D:"，"C:\dir\" → "dir"。
        std::wstring path_file_name(const std::wstring &path) {
            size_t end = path.size();
            while (end > 0 && (path[end - 1] == L'\\' || path[end - 1] == L'/'))
                --end;
            if (end == 0) return path;
            const size_t pos = path.find_last_of(L"\\/", end - 1);
            if (pos == std::wstring::npos || pos + 1 >= end)
                return path.substr(0, end);
            return path.substr(pos + 1, end - pos - 1);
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
            const bool path_mode = !st.path_filter.empty();
            // 「启动并监视」模式下 PID 框开局是空的（进程由本界面挂起启动后
            // 才填入 PID），不能按「必须有 PID」置灰，否则自动开始和手动
            // 点击都会被挡住。
            const bool launch_mode = !st.launch_path.empty();
            const BOOL has_pid = ::GetWindowTextLengthW(st.pid_edit) > 0;
            ::EnableWindow(st.pid_edit, idle && !path_mode ? TRUE : FALSE);
            ::EnableWindow(
                st.track_children, idle && !path_mode ? TRUE : FALSE);
            ::EnableWindow(st.start,
                idle && (path_mode || launch_mode || has_pid) ? TRUE : FALSE);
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

        bool has_active_conditions(const ui_state &st) {
            for (const filter::condition &c : st.conditions) {
                if (!c.keyword.empty()) return true;
            }
            return false;
        }

        void update_tab_titles(ui_state &st) {
            const bool ev_filtered =
                !st.quick_filter.empty() || has_active_conditions(st);
            if (ev_filtered) {
                set_tab_text(st, 0, st.events_tab_text,
                    std::format(L"事件 ({} / {})", st.visible_events.size(),
                        st.total_events_received));
            }
            else {
                set_tab_text(st, 0, st.events_tab_text,
                    std::format(L"事件 ({})", st.total_events_received));
            }
            if (!st.quick_filter.empty()) {
                set_tab_text(st, 1, st.paths_tab_text,
                    std::format(L"路径 ({} / {})", st.path_rows.size(),
                        st.all_path_rows.size()));
            }
            else {
                set_tab_text(st, 1, st.paths_tab_text,
                    std::format(L"路径 ({})", st.path_rows.size()));
            }
            if (st.quick_hint != nullptr) {
                std::wstring hint;
                if (!st.quick_filter.empty() || ev_filtered) {
                    hint = std::format(L"显示：事件 {} / {}，路径 {} / {}",
                        st.visible_events.size(), st.events.size(),
                        st.path_rows.size(), st.all_path_rows.size());
                }
                else {
                    hint = L"忽略大小写，命中任意列即显示并标红；路径页只用一级"
                           L"关键字，事件页在页内再叠加条件";
                }
                ::SetWindowTextW(st.quick_hint, hint.c_str());
            }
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

        std::wstring format_byte_summary(const file_op_counts &c) {
            std::wstring out;
            if (c.read_bytes != 0) out += std::format(L"读 {} B", c.read_bytes);
            if (c.write_bytes != 0) {
                if (!out.empty()) out += L' ';
                out += std::format(L"写 {} B", c.write_bytes);
            }
            return out.empty() ? std::wstring(L"-") : out;
        }

        std::wstring path_cell_text(const path_row &row, int column) {
            switch (column) {
            case 0:
                return std::to_wstring(row.pid);
            case 1:
                return row.image.empty() ? std::wstring(L"-") : row.image;
            case 2:
                return row.path.empty() ? std::wstring(L"-") : row.path;
            case 3:
                return format_op_summary(row.counts);
            case 4:
                return format_byte_summary(row.counts);
            default:
                return {};
            }
        }

        bool event_matches(const ui_state &st, const monitor_event &e) {
            if (!st.quick_filter.empty()) {
                bool hit = false;
                for (int c = 0; c < kEventColCount; ++c) {
                    if (filter::contains_ci(
                            event_cell_text(e, c), st.quick_filter)) {
                        hit = true;
                        break;
                    }
                }
                if (!hit) return false;
            }
            return filter::conditions_match(st.conditions, [&e](int c) {
                return event_cell_text(e, c);
            });
        }

        bool path_row_matches(const ui_state &st, const path_row &row) {
            if (st.quick_filter.empty()) return true;
            for (int c = 0; c < kPathColCount; ++c) {
                if (filter::contains_ci(
                        path_cell_text(row, c), st.quick_filter))
                    return true;
            }
            return false;
        }

        void apply_filters(ui_state &st) {
            recompute_visible_events(st);
            rebuild_events_list(st);
            recompute_path_rows(st, false);
            update_tab_titles(st);
        }

        LRESULT handle_custom_draw(ui_state &st, NMLVCUSTOMDRAW *cd) {
            if (st.quick_filter.empty()) return CDRF_DODEFAULT;
            const DWORD stage = cd->nmcd.dwDrawStage;
            if (stage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (stage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
            if (stage != (CDDS_ITEMPREPAINT | CDDS_SUBITEM))
                return CDRF_DODEFAULT;
            HWND list = cd->nmcd.hdr.hwndFrom;
            const int item = static_cast<int>(cd->nmcd.dwItemSpec);
            const int sub = cd->iSubItem;
            std::wstring text;
            if (list == st.events_list) {
                if (item < 0 ||
                    static_cast<size_t>(item) >= st.visible_events.size() ||
                    sub < 0 ||
                    static_cast<size_t>(sub) >= st.event_display_cols.size())
                    return CDRF_DODEFAULT;
                text = event_cell_text(
                    st.events[st.visible_events[static_cast<size_t>(item)]],
                    st.event_display_cols[static_cast<size_t>(sub)]);
            }
            else if (list == st.paths_list) {
                if (item < 0 ||
                    static_cast<size_t>(item) >= st.path_rows.size() ||
                    sub < 0 ||
                    static_cast<size_t>(sub) >= st.path_display_cols.size())
                    return CDRF_DODEFAULT;
                text = path_cell_text(st.path_rows[static_cast<size_t>(item)],
                    st.path_display_cols[static_cast<size_t>(sub)]);
            }
            else {
                return CDRF_DODEFAULT;
            }
            const auto ranges = filter::match_ranges(text, st.quick_filter);
            if (ranges.empty()) return CDRF_DODEFAULT;
            HDC hdc = cd->nmcd.hdc;
            RECT rc = cd->nmcd.rc;
            const bool selected = (cd->nmcd.uItemState & CDIS_SELECTED) != 0;
            const COLORREF bg = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                         : ::GetSysColor(COLOR_WINDOW);
            const COLORREF fg = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                         : ::GetSysColor(COLOR_WINDOWTEXT);
            const COLORREF hl =
                selected ? kHighlightColorSelected : kHighlightColor;
            const int saved = ::SaveDC(hdc);
            ::SetBkMode(hdc, TRANSPARENT);
            HBRUSH brush = ::CreateSolidBrush(bg);
            ::FillRect(hdc, &rc, brush);
            ::DeleteObject(brush);
            ::IntersectClipRect(hdc, rc.left, rc.top, rc.right, rc.bottom);
            if (st.font != nullptr) ::SelectObject(hdc, st.font);
            int x = rc.left + scale(st, 4);
            const auto draw_segment = [&](size_t from, size_t to,
                                          COLORREF color) {
                if (to <= from) return;
                SIZE sz{};
                ::GetTextExtentPoint32W(
                    hdc, text.data() + from, static_cast<int>(to - from), &sz);
                RECT seg{x, rc.top, x + sz.cx, rc.bottom};
                ::SetTextColor(hdc, color);
                ::DrawTextW(hdc, text.data() + from,
                    static_cast<int>(to - from), &seg,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                x += sz.cx;
            };
            size_t pos = 0;
            for (const auto &[a, b] : ranges) {
                draw_segment(pos, a, fg);
                draw_segment(a, b, hl);
                pos = b;
            }
            draw_segment(pos, text.size(), fg);
            ::RestoreDC(hdc, saved);
            return CDRF_SKIPDEFAULT;
        }

        void sync_conditions_from_ui(ui_state &st) {
            const size_t n = st.filter_rows.size() < st.conditions.size()
                                 ? st.filter_rows.size()
                                 : st.conditions.size();
            for (size_t i = 0; i < n; ++i) {
                const condition_row_ui &row = st.filter_rows[i];
                filter::condition &c = st.conditions[i];
                const LRESULT j = ::SendMessageW(row.join, CB_GETCURSEL, 0, 0);
                c.join =
                    (j == 1) ? filter::join_mode::or_ : filter::join_mode::and_;
                const LRESULT col =
                    ::SendMessageW(row.column, CB_GETCURSEL, 0, 0);
                if (col >= 0 && col < kEventColCount)
                    c.column = static_cast<int>(col);
                const LRESULT op = ::SendMessageW(row.op, CB_GETCURSEL, 0, 0);
                c.op = (op == 1) ? filter::match_op::not_contains
                                 : filter::match_op::contains;
                c.keyword = trim_copy(window_text(row.keyword));
            }
        }

        void update_filter_visibility(ui_state &st) {
            const bool events_tab =
                st.tabs == nullptr || TabCtrl_GetCurSel(st.tabs) <= 0;
            // 二级条件区画在事件页内部：切到路径页整体隐藏，事件页收起时
            // 只留折叠标题。条件控件隐藏不销毁，收起期间照常参与筛选。
            const bool expanded =
                events_tab && !st.col_prefs.events.filter_collapsed;
            for (const condition_row_ui &row : st.filter_rows) {
                HWND handles[] = {
                    row.join, row.column, row.op, row.keyword, row.remove};
                for (HWND h : handles) {
                    if (h != nullptr)
                        ::ShowWindow(h, expanded ? SW_SHOW : SW_HIDE);
                }
            }
            if (st.filter_add != nullptr)
                ::ShowWindow(st.filter_add, expanded ? SW_SHOW : SW_HIDE);
            if (st.filter_hint != nullptr)
                ::ShowWindow(st.filter_hint, expanded ? SW_SHOW : SW_HIDE);
            if (st.filter_toggle != nullptr)
                ::ShowWindow(st.filter_toggle, events_tab ? SW_SHOW : SW_HIDE);
            update_filter_toggle_text(st);
            RECT rc{};
            if (st.hwnd != nullptr && ::GetClientRect(st.hwnd, &rc) &&
                rc.right > 0)
                layout_children(st, rc.right, rc.bottom);
        }

        void update_filter_toggle_text(ui_state &st) {
            if (st.filter_toggle == nullptr) return;
            size_t active = 0;
            for (const filter::condition &c : st.conditions) {
                if (!c.keyword.empty()) ++active;
            }
            const size_t total = st.conditions.size();
            std::wstring text;
            if (st.col_prefs.events.filter_collapsed) {
                // 收起时把「条件还在生效」写在标题上，避免看起来像筛选被清了。
                text =
                    active > 0
                        ? std::format(L"展开筛选条件（{} 条，生效中）", total)
                        : std::format(L"展开筛选条件（{} 条）", total);
            }
            else if (total == 0) {
                text = L"收起筛选条件（暂无条件）";
            }
            else {
                text = std::format(L"收起筛选条件（{} 条）", total);
            }
            ::SetWindowTextW(st.filter_toggle, text.c_str());
        }

        void toggle_filter_area(ui_state &st) {
            st.col_prefs.events.filter_collapsed =
                !st.col_prefs.events.filter_collapsed;
            // 折叠只收界面：不回读控件、不重算筛选，条件保持原样生效。
            update_filter_visibility(st);
            save_column_prefs(st);
        }

        void populate_keyword_candidates(ui_state &st, size_t idx) {
            if (idx >= st.filter_rows.size() || idx >= st.conditions.size())
                return;
            sync_conditions_from_ui(st);
            const int column = st.conditions[idx].column;
            std::vector<std::wstring> values;
            values.reserve(st.events.size());
            for (const monitor_event &e : st.events) {
                if (!st.quick_filter.empty()) {
                    bool hit = false;
                    for (int c = 0; c < kEventColCount; ++c) {
                        if (filter::contains_ci(
                                event_cell_text(e, c), st.quick_filter)) {
                            hit = true;
                            break;
                        }
                    }
                    if (!hit) continue;
                }
                values.push_back(event_cell_text(e, column));
            }
            const std::vector<std::wstring> items =
                filter::aggregate_values(values, L"", 100);
            HWND combo = st.filter_rows[idx].keyword;
            const std::wstring current = window_text(combo);
            ::SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            for (const std::wstring &item : items) {
                ::SendMessageW(combo, CB_ADDSTRING, 0,
                    reinterpret_cast<LPARAM>(item.c_str()));
            }
            if (window_text(combo) != current)
                ::SetWindowTextW(combo, current.c_str());
        }

        void commit_filters(ui_state &st) {
            if (st.updating_filter_ui) return;
            if (st.hwnd != nullptr) ::KillTimer(st.hwnd, kFilterTimer);
            sync_conditions_from_ui(st);
            st.quick_filter = trim_copy(window_text(st.quick_edit));
            apply_filters(st);
        }

        void schedule_filter_update(ui_state &st) {
            if (st.updating_filter_ui || st.hwnd == nullptr) return;
            ::SetTimer(st.hwnd, kFilterTimer, kFilterDebounceMs, nullptr);
        }

        void rebuild_filter_row_controls(ui_state &st) {
            for (condition_row_ui &row : st.filter_rows) {
                HWND handles[] = {
                    row.join, row.column, row.op, row.keyword, row.remove};
                for (HWND h : handles) {
                    if (h != nullptr && ::IsWindow(h)) ::DestroyWindow(h);
                }
            }
            st.filter_rows.clear();

            const bool prev_updating = st.updating_filter_ui;
            st.updating_filter_ui = true;
            const DWORD list_style = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;
            for (size_t i = 0; i < st.conditions.size(); ++i) {
                const int base = static_cast<int>(i);
                condition_row_ui row;
                row.join = make_child(st.hwnd, L"COMBOBOX", L"", list_style, 0,
                    IDC_FILTER_ROW_JOIN_BASE + base, st.inst);
                row.column = make_child(st.hwnd, L"COMBOBOX", L"", list_style,
                    0, IDC_FILTER_ROW_COL_BASE + base, st.inst);
                row.op = make_child(st.hwnd, L"COMBOBOX", L"", list_style, 0,
                    IDC_FILTER_ROW_OP_BASE + base, st.inst);
                row.keyword = make_child(st.hwnd, L"COMBOBOX", L"",
                    WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN, WS_EX_CLIENTEDGE,
                    IDC_FILTER_ROW_KW_BASE + base, st.inst);
                row.remove = make_child(st.hwnd, L"BUTTON", L"×",
                    WS_TABSTOP | BS_PUSHBUTTON, 0,
                    IDC_FILTER_ROW_DEL_BASE + base, st.inst);

                ::SendMessageW(row.join, CB_ADDSTRING, 0,
                    reinterpret_cast<LPARAM>(L"并且"));
                ::SendMessageW(row.join, CB_ADDSTRING, 0,
                    reinterpret_cast<LPARAM>(L"或者"));
                for (int c = 0; c < kEventColCount; ++c) {
                    ::SendMessageW(row.column, CB_ADDSTRING, 0,
                        reinterpret_cast<LPARAM>(kEventColumnNames[c]));
                }
                ::SendMessageW(
                    row.op, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"包含"));
                ::SendMessageW(row.op, CB_ADDSTRING, 0,
                    reinterpret_cast<LPARAM>(L"不包含"));

                const filter::condition &c = st.conditions[i];
                ::SendMessageW(row.join, CB_SETCURSEL,
                    c.join == filter::join_mode::or_ ? 1 : 0, 0);
                ::SendMessageW(row.column, CB_SETCURSEL, c.column, 0);
                ::SendMessageW(row.op, CB_SETCURSEL,
                    c.op == filter::match_op::not_contains ? 1 : 0, 0);
                ::SetWindowTextW(row.keyword, c.keyword.c_str());

                if (st.font != nullptr) {
                    HWND handles[] = {
                        row.join, row.column, row.op, row.keyword, row.remove};
                    for (HWND h : handles) {
                        ::SendMessageW(h, WM_SETFONT,
                            reinterpret_cast<WPARAM>(st.font), TRUE);
                    }
                }
                st.filter_rows.push_back(row);
            }
            st.updating_filter_ui = prev_updating;

            if (st.filter_add != nullptr) {
                ::EnableWindow(st.filter_add,
                    st.conditions.size() < kMaxFilterRows ? TRUE : FALSE);
            }
            update_filter_visibility(st);
        }

        void add_condition(ui_state &st) {
            if (st.conditions.size() >= kMaxFilterRows) return;
            sync_conditions_from_ui(st);
            filter::condition c;
            c.column = 2; // 默认选在「操作」列，最常单独筛
            st.conditions.push_back(std::move(c));
            rebuild_filter_row_controls(st);
            if (!st.filter_rows.empty())
                ::SetFocus(st.filter_rows.back().keyword);
        }

        void remove_condition(ui_state &st, size_t idx) {
            if (idx >= st.conditions.size()) return;
            sync_conditions_from_ui(st);
            st.conditions.erase(
                st.conditions.begin() + static_cast<std::ptrdiff_t>(idx));
            rebuild_filter_row_controls(st);
            commit_filters(st);
        }

        void insert_event_row(ui_state &st, int index, const monitor_event &e) {
            if (st.event_display_cols.empty()) return;
            const int first_logical = st.event_display_cols[0];
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = index;
            item.iSubItem = 0;
            std::wstring text = event_cell_text(e, first_logical);
            item.pszText = const_cast<LPWSTR>(text.c_str());
            ListView_InsertItem(st.events_list, &item);
            for (int disp = 1;
                disp < static_cast<int>(st.event_display_cols.size()); ++disp) {
                const int logical = st.event_display_cols[disp];
                text = event_cell_text(e, logical);
                ListView_SetItemText(st.events_list, index, disp,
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
            for (size_t row = 0; row < st.visible_events.size(); ++row) {
                const size_t idx = st.visible_events[row];
                if (idx >= st.events.size()) continue;
                insert_event_row(st, static_cast<int>(row), st.events[idx]);
            }
            ::SendMessageW(st.events_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.events_list, nullptr, TRUE);
            auto_widen_event_path(st);
        }

        void append_events(
            ui_state &st, const std::vector<monitor_event> &batch) {
            if (batch.empty()) return;
            st.total_events_received += batch.size();
            // 排序生效时不能简单追加到末尾，统一重算可见下标后重建列表。
            if (st.col_prefs.events.sort_column >= 0) {
                for (const monitor_event &e : batch)
                    st.events.push_back(e);
                if (st.events.size() > kMaxUiEvents) {
                    const size_t excess = st.events.size() - kMaxUiEvents;
                    st.events.erase(st.events.begin(),
                        st.events.begin() +
                            static_cast<std::ptrdiff_t>(excess));
                }
                recompute_visible_events(st);
                rebuild_events_list(st);
                update_tab_titles(st);
                return;
            }
            const int old_path_width = st.max_event_path_width;
            const bool auto_scroll = ::SendMessageW(st.auto_scroll, BM_GETCHECK,
                                         0, 0) == BST_CHECKED;
            size_t begin = 0;
            if (batch.size() >= kMaxUiEvents) {
                st.events.clear();
                st.visible_events.clear();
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
                    size_t first_kept = 0;
                    while (first_kept < st.visible_events.size() &&
                           st.visible_events[first_kept] < excess) {
                        ++first_kept;
                    }
                    if (excess >= 256) {
                        for (size_t k = first_kept;
                            k < st.visible_events.size(); ++k)
                            st.visible_events[k] -= excess;
                        st.visible_events.erase(st.visible_events.begin(),
                            st.visible_events.begin() +
                                static_cast<std::ptrdiff_t>(first_kept));
                        st.max_event_path_width = 0;
                        ListView_DeleteAllItems(st.events_list);
                        for (size_t k = 0; k < st.visible_events.size(); ++k) {
                            insert_event_row(st, static_cast<int>(k),
                                st.events[st.visible_events[k]]);
                        }
                    }
                    else {
                        for (size_t k = 0; k < first_kept; ++k)
                            ListView_DeleteItem(st.events_list, 0);
                        for (size_t k = first_kept;
                            k < st.visible_events.size(); ++k)
                            st.visible_events[k] -= excess;
                        st.visible_events.erase(st.visible_events.begin(),
                            st.visible_events.begin() +
                                static_cast<std::ptrdiff_t>(first_kept));
                    }
                }
                const size_t index = st.events.size();
                st.events.push_back(batch[i]);
                if (event_matches(st, st.events.back())) {
                    insert_event_row(st,
                        static_cast<int>(st.visible_events.size()),
                        st.events.back());
                    st.visible_events.push_back(index);
                }
            }
            ::SendMessageW(st.events_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.events_list, nullptr, TRUE);
            if (st.max_event_path_width != old_path_width)
                auto_widen_event_path(st);
            if (auto_scroll && !st.visible_events.empty())
                ListView_EnsureVisible(st.events_list,
                    static_cast<int>(st.visible_events.size()) - 1, FALSE);
            update_tab_titles(st);
        }

        void rebuild_paths_list(ui_state &st) {
            st.max_paths_path_width = 0;
            ::SendMessageW(st.paths_list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st.paths_list);
            for (size_t i = 0; i < st.path_rows.size(); ++i) {
                const path_row &row = st.path_rows[i];
                const int index = static_cast<int>(i);
                if (st.path_display_cols.empty()) continue;
                const int first_logical = st.path_display_cols[0];
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = index;
                item.iSubItem = 0;
                std::wstring text = path_cell_text(row, first_logical);
                item.pszText = const_cast<LPWSTR>(text.c_str());
                ListView_InsertItem(st.paths_list, &item);
                for (int disp = 1;
                    disp < static_cast<int>(st.path_display_cols.size());
                    ++disp) {
                    const int logical = st.path_display_cols[disp];
                    text = path_cell_text(row, logical);
                    ListView_SetItemText(st.paths_list, index, disp,
                        const_cast<LPWSTR>(text.c_str()));
                }
                const int path_width =
                    measure_text_width(st, path_cell_text(row, kPathColPath));
                if (path_width > st.max_paths_path_width)
                    st.max_paths_path_width = path_width;
            }
            ::SendMessageW(st.paths_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.paths_list, nullptr, TRUE);
            auto_widen_paths_path(st);
        }

        void recompute_path_rows(ui_state &st, bool force_rebuild) {
            std::vector<path_row> rows;
            rows.reserve(st.all_path_rows.size());
            for (const path_row &row : st.all_path_rows) {
                if (path_row_matches(st, row)) rows.push_back(row);
            }
            const int sort_col = st.col_prefs.paths.sort_column;
            if (sort_col >= 0 && sort_col < kPathColCount) {
                columns::stable_sort_by(rows,
                    st.col_prefs.paths.sort_descending,
                    [sort_col](const path_row &a, const path_row &b) {
                        return compare_path_rows(a, b, sort_col);
                    });
            }
            if (force_rebuild || rows != st.path_rows) {
                st.path_rows = std::move(rows);
                rebuild_paths_list(st);
            }
            update_tab_titles(st);
        }

        void refresh_paths(ui_state &st, const monitor_report &report) {
            std::vector<path_row> rows;
            for (const process_file_stats &p : report.processes) {
                for (const path_file_stats &entry : p.paths)
                    rows.push_back(
                        {p.pid, p.image_name, entry.path, entry.counts});
            }
            if (rows == st.all_path_rows) return;
            st.all_path_rows = std::move(rows);
            recompute_path_rows(st, false);
        }

        std::wstring base_window_title(const ui_state &st) {
            if (!st.path_filter.empty())
                return L"文件操作监控 - " + st.path_filter + L" - filewatcher";
            // 「启动并监视」窗口在挂起进程真正跑起来之前，标题先显示目标名，
            // 免得建窗瞬间只有一串裸 PID 或干脆没有目标。
            if (!st.launch_path.empty())
                return L"文件操作监控 - 启动并监视 " +
                       path_file_name(st.launch_path) + L" - filewatcher";
            // 停止后不回退成不带目标的标题：继续显示最近一次监控的根 PID。
            if (st.started_pid != 0)
                return L"文件操作监控 - PID " +
                       std::to_wstring(st.started_pid) + L" - filewatcher";
            return L"文件操作监控 - filewatcher";
        }

        std::wstring describe_report(
            const monitor_report &r, bool running, std::uint64_t total_events) {
            const file_op_counts &t = r.tree_total;
            if (!r.path_filter.empty()) {
                return std::format(
                    L"{} | 路径：{} | 耗时：{} ms | 进程：{} | 事件：{} | "
                    L"创建 {} 读取 {} 写入 {} 重命名 {} 删除 {} 关闭 {} | "
                    L"读 {} B 写 {} B",
                    running ? L"监控中" : L"已停止", r.path_filter,
                    r.duration_ms, r.processes.size(), total_events, t.creates,
                    t.reads, t.writes, t.renames, t.deletes, t.closes,
                    t.read_bytes, t.write_bytes);
            }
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
            ::SetWindowTextW(st.hwnd, base_window_title(st).c_str());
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
            const bool path_mode = !st.path_filter.empty();
            // 启动并监视模式自己产生根进程（挂起启动 → 建会话 → 恢复），
            // 和路径模式一样不适用「必须先填 PID」的门禁。
            const bool launch_mode = !st.launch_path.empty();
            std::uint32_t pid = 0;
            if (!path_mode && !launch_mode) {
                wchar_t buf[64] = {};
                ::GetWindowTextW(
                    st.pid_edit, buf, static_cast<int>(std::size(buf)));
                if (!parse_pid(buf, pid)) {
                    set_status(st, L"请输入有效的 PID（正整数）");
                    ::MessageBoxW(st.hwnd, L"PID 必须是大于 0 的整数。",
                        L"无效的 PID", MB_OK | MB_ICONWARNING);
                    return;
                }
            }

            monitor_options options;
            options.track_children = ::SendMessageW(st.track_children,
                                         BM_GETCHECK, 0, 0) == BST_CHECKED;
            std::optional<suspended_process> launched;
            if (path_mode) {
                options.path_filter = st.path_filter;
                options.path_is_dir = st.path_is_dir;
            }
            else {
                if (!st.launch_path.empty()) {
                    auto sp = create_suspended_process(st.launch_path, false);
                    if (!sp) {
                        const std::wstring msg = L"启动进程失败：" + sp.error();
                        set_status(st, msg);
                        ::MessageBoxW(st.hwnd, msg.c_str(), L"启动进程失败",
                            MB_OK | MB_ICONERROR);
                        return;
                    }
                    pid = sp->pid;
                    launched.emplace(std::move(*sp));
                }
                if (!st.initial_extra_roots.empty()) {
                    options.extra_roots = st.initial_extra_roots;
                    st.initial_extra_roots.clear();
                }
            }
            auto started = monitor_session::start(path_mode ? 0 : pid, options);
            if (!started) {
                const std::wstring msg = L"启动监控失败：" + started.error();
                set_status(st, msg);
                ::MessageBoxW(st.hwnd, msg.c_str(), L"启动监控失败",
                    MB_OK | MB_ICONERROR);
                return;
            }
            if (launched) {
                auto resumed = launched->resume();
                if (!resumed) {
                    const std::wstring msg =
                        L"恢复进程运行失败：" + resumed.error();
                    set_status(st, msg);
                    ::MessageBoxW(st.hwnd, msg.c_str(), L"启动进程失败",
                        MB_OK | MB_ICONERROR);
                    return;
                }
                st.launch_path.clear();
                const std::wstring pid_text = std::to_wstring(pid);
                ::SetWindowTextW(st.pid_edit, pid_text.c_str());
            }

            st.session = std::move(*started);
            st.running = true;
            st.has_started_once = true;
            // 记住本次的根 PID：停止后 base_window_title 继续带着它显示，
            // 不再退化成不带目标的标题。路径模式 pid 恒为 0，
            // 标题走 path_filter 分支，不受影响。
            st.started_pid = pid;
            st.events.clear();
            st.visible_events.clear();
            st.path_rows.clear();
            st.all_path_rows.clear();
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

            if (path_mode) {
                ::SetWindowTextW(st.hwnd, base_window_title(st).c_str());
                set_status(st, std::format(L"监控中 | 路径：{} | 正在采集…",
                                   st.path_filter));
            }
            else {
                const std::wstring title =
                    std::format(L"文件操作监控 - PID {} - filewatcher", pid);
                ::SetWindowTextW(st.hwnd, title.c_str());
                set_status(
                    st, std::format(L"监控中 | PID：{} | 正在采集…", pid));
            }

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

        // 按列偏好把显示列宽写回 ListView。路径列开启 auto_fit_path 时
        // 额外按内容宽度与剩余宽度撑开，并随窗口宽度变化。
        void layout_event_columns(ui_state &st, int width) {
            if (st.events_list == nullptr || st.event_display_cols.empty())
                return;
            const bool prev_rebuilding = st.rebuilding_columns;
            st.rebuilding_columns = true;
            const columns::table_prefs &prefs = st.col_prefs.events;
            std::vector<int> widths(st.event_display_cols.size(), 0);
            int path_disp = -1;
            int fixed = 0;
            for (size_t d = 0; d < st.event_display_cols.size(); ++d) {
                const int logical = st.event_display_cols[d];
                const int base =
                    logical >= 0 && logical < kEventColCount
                        ? (logical < static_cast<int>(prefs.widths.size())
                                  ? prefs.widths[static_cast<size_t>(logical)]
                                  : kEventDefaultWidths[logical])
                        : 80;
                widths[d] = scale(st, base);
                if (logical == kEventColPath)
                    path_disp = static_cast<int>(d);
                else
                    fixed += widths[d];
            }
            if (path_disp >= 0 && prefs.auto_fit_path) {
                int path_w = width - fixed - scale(st, 24);
                const int content_w = st.max_event_path_width + scale(st, 16);
                if (content_w > path_w) path_w = content_w;
                if (path_w < scale(st, 180)) path_w = scale(st, 180);
                if (path_w > 30000) path_w = 30000;
                widths[static_cast<size_t>(path_disp)] = path_w;
            }
            for (size_t d = 0; d < widths.size(); ++d)
                ListView_SetColumnWidth(
                    st.events_list, static_cast<int>(d), widths[d]);
            st.rebuilding_columns = prev_rebuilding;
        }

        void layout_path_columns(ui_state &st, int width) {
            if (st.paths_list == nullptr || st.path_display_cols.empty())
                return;
            const bool prev_rebuilding = st.rebuilding_columns;
            st.rebuilding_columns = true;
            const columns::table_prefs &prefs = st.col_prefs.paths;
            std::vector<int> widths(st.path_display_cols.size(), 0);
            int path_disp = -1;
            int fixed = 0;
            for (size_t d = 0; d < st.path_display_cols.size(); ++d) {
                const int logical = st.path_display_cols[d];
                const int base =
                    logical >= 0 && logical < kPathColCount
                        ? (logical < static_cast<int>(prefs.widths.size())
                                  ? prefs.widths[static_cast<size_t>(logical)]
                                  : kPathDefaultWidths[logical])
                        : 80;
                widths[d] = scale(st, base);
                if (logical == kPathColPath)
                    path_disp = static_cast<int>(d);
                else
                    fixed += widths[d];
            }
            if (path_disp >= 0 && prefs.auto_fit_path) {
                int path_w = width - fixed - scale(st, 24);
                const int content_w = st.max_paths_path_width + scale(st, 16);
                if (content_w > path_w) path_w = content_w;
                if (path_w < scale(st, 200)) path_w = scale(st, 200);
                if (path_w > 30000) path_w = 30000;
                widths[static_cast<size_t>(path_disp)] = path_w;
            }
            for (size_t d = 0; d < widths.size(); ++d)
                ListView_SetColumnWidth(
                    st.paths_list, static_cast<int>(d), widths[d]);
            st.rebuilding_columns = prev_rebuilding;
        }

        std::vector<int> default_widths(const int *values, int count) {
            if (values == nullptr || count <= 0) return {};
            return std::vector<int>(values, values + count);
        }

        columns::column_prefs default_column_prefs() {
            columns::column_prefs p;
            p.events = columns::make_default_table(kEventColCount,
                default_widths(kEventDefaultWidths, kEventColCount));
            p.paths = columns::make_default_table(kPathColCount,
                default_widths(kPathDefaultWidths, kPathColCount));
            return p;
        }

        // 列偏好文件放在可执行文件同目录；非管理员若把程序装在只读目录，
        // 打开失败时自动退回默认布局，不影响使用。
        std::wstring monitor_prefs_path() {
            std::wstring buf(MAX_PATH, L'\0');
            while (true) {
                const DWORD n = ::GetModuleFileNameW(
                    nullptr, buf.data(), static_cast<DWORD>(buf.size()));
                if (n == 0) return L"fwmonitor.ini";
                if (n < buf.size()) {
                    buf.resize(n);
                    break;
                }
                if (buf.size() >= 32768) return L"fwmonitor.ini";
                buf.resize(buf.size() * 2);
            }
            const size_t sep = buf.find_last_of(L"\\/");
            if (sep == std::wstring::npos) return L"fwmonitor.ini";
            buf.resize(sep + 1);
            buf += L"fwmonitor.ini";
            return buf;
        }

        int compare_event_cells(
            const monitor_event &a, const monitor_event &b, int logical) {
            if (columns::event_column_uses_text(logical)) {
                const std::wstring ta = event_cell_text(a, logical);
                const std::wstring tb = event_cell_text(b, logical);
                return columns::compare_text_ci(ta, tb);
            }
            return columns::compare_event_numeric(a, b, logical);
        }

        int compare_path_rows(
            const path_row &a, const path_row &b, int logical) {
            switch (logical) {
            case 0:
                return columns::compare_u64(a.pid, b.pid);
            case 1:
                return columns::compare_text_ci(a.image, b.image);
            case 2:
                return columns::compare_text_ci(a.path, b.path);
            case 3:
                return columns::compare_u64(
                    columns::op_total(a.counts), columns::op_total(b.counts));
            case 4:
                return columns::compare_u64(columns::byte_total(a.counts),
                    columns::byte_total(b.counts));
            default:
                return 0;
            }
        }

        // 按当前一级/二级条件重算可见事件下标，并按事件页当前排序列稳定排序。
        void recompute_visible_events(ui_state &st) {
            std::vector<size_t> visible;
            visible.reserve(st.events.size());
            for (size_t i = 0; i < st.events.size(); ++i) {
                if (event_matches(st, st.events[i])) visible.push_back(i);
            }
            const int sort_col = st.col_prefs.events.sort_column;
            if (sort_col >= 0 && sort_col < kEventColCount) {
                columns::stable_sort_by(visible,
                    st.col_prefs.events.sort_descending,
                    [&st, sort_col](size_t a, size_t b) {
                        return compare_event_cells(
                            st.events[a], st.events[b], sort_col);
                    });
            }
            st.visible_events = std::move(visible);
        }

        void rebuild_event_columns(ui_state &st) {
            if (st.events_list == nullptr) return;
            st.rebuilding_columns = true;
            HWND list = st.events_list;
            while (ListView_DeleteColumn(list, 0)) {}
            st.event_display_cols =
                columns::visible_columns(st.col_prefs.events);
            const int count = static_cast<int>(st.event_display_cols.size());
            for (int d = 0; d < count; ++d) {
                const int logical =
                    st.event_display_cols[static_cast<size_t>(d)];
                if (logical < 0 || logical >= kEventColCount) continue;
                const int base = static_cast<size_t>(logical) <
                                         st.col_prefs.events.widths.size()
                                     ? st.col_prefs.events
                                           .widths[static_cast<size_t>(logical)]
                                     : kEventDefaultWidths[logical];
                add_list_column(
                    list, d, kEventColumnNames[logical], scale(st, base));
            }
            st.rebuilding_columns = false;
            sync_sort_indicators(st, true);
        }

        void rebuild_path_columns(ui_state &st) {
            if (st.paths_list == nullptr) return;
            st.rebuilding_columns = true;
            HWND list = st.paths_list;
            while (ListView_DeleteColumn(list, 0)) {}
            st.path_display_cols = columns::visible_columns(st.col_prefs.paths);
            const int count = static_cast<int>(st.path_display_cols.size());
            for (int d = 0; d < count; ++d) {
                const int logical =
                    st.path_display_cols[static_cast<size_t>(d)];
                if (logical < 0 || logical >= kPathColCount) continue;
                const int base = static_cast<size_t>(logical) <
                                         st.col_prefs.paths.widths.size()
                                     ? st.col_prefs.paths
                                           .widths[static_cast<size_t>(logical)]
                                     : kPathDefaultWidths[logical];
                add_list_column(
                    list, d, kPathColumnNames[logical], scale(st, base));
            }
            st.rebuilding_columns = false;
            sync_sort_indicators(st, false);
        }

        void sync_sort_indicators(ui_state &st, bool events_table) {
            HWND list = events_table ? st.events_list : st.paths_list;
            if (list == nullptr) return;
            HWND header = ListView_GetHeader(list);
            if (header == nullptr) return;
            const std::vector<int> &cols =
                events_table ? st.event_display_cols : st.path_display_cols;
            const columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const int count = static_cast<int>(cols.size());
            for (int d = 0; d < count; ++d) {
                HDITEMW item{};
                item.mask = HDI_FORMAT;
                if (!Header_GetItem(header, d, &item)) continue;
                item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                if (cols[static_cast<size_t>(d)] == prefs.sort_column) {
                    item.fmt |=
                        prefs.sort_descending ? HDF_SORTDOWN : HDF_SORTUP;
                }
                item.mask = HDI_FORMAT;
                Header_SetItem(header, d, &item);
            }
        }

        void auto_widen_event_path(ui_state &st) {
            if (st.events_list == nullptr || !st.col_prefs.events.auto_fit_path)
                return;
            RECT rc{};
            if (::GetClientRect(st.events_list, &rc) && rc.right > 0)
                layout_event_columns(st, rc.right);
        }

        void auto_widen_paths_path(ui_state &st) {
            if (st.paths_list == nullptr || !st.col_prefs.paths.auto_fit_path)
                return;
            RECT rc{};
            if (::GetClientRect(st.paths_list, &rc) && rc.right > 0)
                layout_path_columns(st, rc.right);
        }

        void save_column_prefs(ui_state &st) {
            if (st.prefs_path.empty()) st.prefs_path = monitor_prefs_path();
            if (st.prefs_path.empty() || st.col_prefs == st.saved_col_prefs)
                return;
            const std::string text = columns::serialize(st.col_prefs);
            std::ofstream out(std::filesystem::path(st.prefs_path),
                std::ios::binary | std::ios::trunc);
            if (!out) return;
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            out.flush();
            if (!out) return;
            st.saved_col_prefs = st.col_prefs;
        }

        void load_column_prefs(ui_state &st) {
            st.prefs_path = monitor_prefs_path();
            st.col_prefs = default_column_prefs();
            std::ifstream in(
                std::filesystem::path(st.prefs_path), std::ios::binary);
            if (in) {
                const std::string text((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
                st.col_prefs = columns::parse(text, kEventColCount,
                    default_widths(kEventDefaultWidths, kEventColCount),
                    kPathColCount,
                    default_widths(kPathDefaultWidths, kPathColCount));
            }
            st.event_display_cols =
                columns::visible_columns(st.col_prefs.events);
            st.path_display_cols = columns::visible_columns(st.col_prefs.paths);
            if (st.event_display_cols.empty()) {
                st.col_prefs.events = default_column_prefs().events;
                st.event_display_cols =
                    columns::visible_columns(st.col_prefs.events);
            }
            if (st.path_display_cols.empty()) {
                st.col_prefs.paths = default_column_prefs().paths;
                st.path_display_cols =
                    columns::visible_columns(st.col_prefs.paths);
            }
            st.saved_col_prefs = st.col_prefs;
        }

        void apply_events_prefs_change(
            ui_state &st, const columns::table_prefs &old) {
            const columns::table_prefs &now = st.col_prefs.events;
            const bool structure =
                old.order != now.order || old.visible != now.visible;
            const bool sort_changed =
                old.sort_column != now.sort_column ||
                old.sort_descending != now.sort_descending;
            if (structure) rebuild_event_columns(st);
            if (sort_changed) recompute_visible_events(st);
            if (structure || sort_changed) {
                rebuild_events_list(st);
            }
            else if (old.widths != now.widths ||
                     old.auto_fit_path != now.auto_fit_path) {
                RECT rc{};
                if (st.events_list != nullptr &&
                    ::GetClientRect(st.events_list, &rc) && rc.right > 0)
                    layout_event_columns(st, rc.right);
            }
            sync_sort_indicators(st, true);
            save_column_prefs(st);
        }

        void apply_paths_prefs_change(
            ui_state &st, const columns::table_prefs &old) {
            const columns::table_prefs &now = st.col_prefs.paths;
            const bool structure =
                old.order != now.order || old.visible != now.visible;
            const bool sort_changed =
                old.sort_column != now.sort_column ||
                old.sort_descending != now.sort_descending;
            if (structure) rebuild_path_columns(st);
            if (sort_changed) {
                recompute_path_rows(st, true);
            }
            else if (structure) {
                rebuild_paths_list(st);
            }
            else if (old.widths != now.widths ||
                     old.auto_fit_path != now.auto_fit_path) {
                RECT rc{};
                if (st.paths_list != nullptr &&
                    ::GetClientRect(st.paths_list, &rc) && rc.right > 0)
                    layout_path_columns(st, rc.right);
            }
            sync_sort_indicators(st, false);
            save_column_prefs(st);
        }

        void hide_column(ui_state &st, bool events_table, int logical) {
            columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const columns::table_prefs old = prefs;
            if (!columns::set_column_visible(prefs, logical, false)) {
                set_status(st, L"至少保留一列显示");
                return;
            }
            if (prefs == old) return;
            if (events_table)
                apply_events_prefs_change(st, old);
            else
                apply_paths_prefs_change(st, old);
        }

        void edit_columns(ui_state &st, bool events_table) {
            std::vector<std::wstring> names;
            if (events_table) {
                names.reserve(kEventColCount);
                for (const wchar_t *n : kEventColumnNames)
                    names.emplace_back(n);
            }
            else {
                names.reserve(kPathColCount);
                for (const wchar_t *n : kPathColumnNames)
                    names.emplace_back(n);
            }
            const columns::column_prefs defaults = default_column_prefs();
            columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const columns::table_prefs old = prefs;
            columns::table_prefs edited = prefs;
            const bool keep_collapsed = prefs.filter_collapsed;
            const bool ok = show_column_dialog(st.hwnd, st.font, st.dpi,
                events_table ? L"编辑事件列" : L"编辑路径列", names, edited,
                events_table ? defaults.events : defaults.paths);
            if (!ok || edited == old) return;
            prefs = std::move(edited);
            // 「恢复默认」还原的是列（显隐/顺序/宽度/排序/自动撑开），
            // 但它是整表赋值，会把与列无关的折叠状态一并冲掉，这里写回去。
            prefs.filter_collapsed = keep_collapsed;
            if (events_table)
                apply_events_prefs_change(st, old);
            else
                apply_paths_prefs_change(st, old);
        }

        void show_header_menu(ui_state &st, bool events_table,
            int display_index, int screen_x, int screen_y) {
            const std::vector<int> &cols =
                events_table ? st.event_display_cols : st.path_display_cols;
            if (display_index < 0 ||
                static_cast<size_t>(display_index) >= cols.size())
                return;
            const int logical = cols[static_cast<size_t>(display_index)];
            const columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            HMENU menu = ::CreatePopupMenu();
            if (menu == nullptr) return;
            UINT hide_flags = MF_STRING;
            if (columns::visible_count(prefs) <= 1) hide_flags |= MF_GRAYED;
            ::AppendMenuW(menu, hide_flags, kMenuHideColumn, L"隐藏列");
            ::AppendMenuW(menu, MF_STRING, kMenuEditColumns, L"编辑列");
            ::SetForegroundWindow(st.hwnd);
            const int cmd = ::TrackPopupMenu(menu,
                TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN, screen_x,
                screen_y, 0, st.hwnd, nullptr);
            ::DestroyMenu(menu);
            ::PostMessageW(st.hwnd, WM_NULL, 0, 0);
            if (cmd == kMenuHideColumn)
                hide_column(st, events_table, logical);
            else if (cmd == kMenuEditColumns)
                edit_columns(st, events_table);
        }

        void sync_column_order(ui_state &st, bool events_table) {
            HWND list = events_table ? st.events_list : st.paths_list;
            if (list == nullptr) return;
            HWND header = ListView_GetHeader(list);
            if (header == nullptr) return;
            const std::vector<int> &cols =
                events_table ? st.event_display_cols : st.path_display_cols;
            const int count = static_cast<int>(cols.size());
            std::vector<int> order(static_cast<size_t>(count), -1);
            for (int i = 0; i < count; ++i) {
                HDITEMW item{};
                item.mask = HDI_ORDER;
                if (!Header_GetItem(header, i, &item) || item.iOrder < 0 ||
                    item.iOrder >= count ||
                    order[static_cast<size_t>(item.iOrder)] != -1)
                    return;
                order[static_cast<size_t>(item.iOrder)] = i;
            }
            std::vector<int> new_visible(static_cast<size_t>(count));
            for (int p = 0; p < count; ++p) {
                new_visible[static_cast<size_t>(p)] =
                    cols[static_cast<size_t>(order[static_cast<size_t>(p)])];
            }
            columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const columns::table_prefs old = prefs;
            if (!columns::apply_visible_order(prefs, new_visible)) return;
            if (prefs == old) return;
            if (events_table)
                apply_events_prefs_change(st, old);
            else
                apply_paths_prefs_change(st, old);
        }

        void sync_column_widths(ui_state &st, bool events_table) {
            HWND list = events_table ? st.events_list : st.paths_list;
            if (list == nullptr) return;
            const std::vector<int> &cols =
                events_table ? st.event_display_cols : st.path_display_cols;
            columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const int path_col = events_table ? kEventColPath : kPathColPath;
            const columns::table_prefs old = prefs;
            const int dpi = st.dpi == 0 ? 96 : static_cast<int>(st.dpi);
            for (int d = 0; d < static_cast<int>(cols.size()); ++d) {
                const int logical = cols[static_cast<size_t>(d)];
                if (logical < 0 ||
                    static_cast<size_t>(logical) >= prefs.widths.size())
                    continue;
                // 自动适配开启时，路径列显示宽度由布局算出来，不写回偏好。
                if (logical == path_col && prefs.auto_fit_path) continue;
                const int px = ListView_GetColumnWidth(list, d);
                if (px <= 0) continue;
                int base = ::MulDiv(px, 96, dpi);
                if (base < 10) base = 10;
                if (base > 30000) base = 30000;
                prefs.widths[static_cast<size_t>(logical)] = base;
            }
            if (prefs == old) return;
            // 用户已经拖出的宽度就是 ListView 当前宽度，只落盘偏好；
            // 不再回写列宽，免得在拖动收尾时又把宽度撑回去。
            save_column_prefs(st);
        }

        void handle_header_sort(
            ui_state &st, bool events_table, int display_index) {
            const std::vector<int> &cols =
                events_table ? st.event_display_cols : st.path_display_cols;
            if (display_index < 0 ||
                static_cast<size_t>(display_index) >= cols.size())
                return;
            const int logical = cols[static_cast<size_t>(display_index)];
            columns::table_prefs &prefs =
                events_table ? st.col_prefs.events : st.col_prefs.paths;
            const columns::table_prefs old = prefs;
            if (prefs.sort_column == logical)
                prefs.sort_descending = !prefs.sort_descending;
            else {
                prefs.sort_column = logical;
                prefs.sort_descending = false;
            }
            if (prefs == old) return;
            if (events_table)
                apply_events_prefs_change(st, old);
            else
                apply_paths_prefs_change(st, old);
        }

        LRESULT CALLBACK list_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam,
            LPARAM lParam, UINT_PTR uid, DWORD_PTR ref) {
            auto *st = reinterpret_cast<ui_state *>(ref);
            if (st != nullptr) {
                if (msg == kMsgSyncColumnOrder) {
                    st->order_sync_pending = false;
                    sync_column_order(*st, hwnd == st->events_list);
                    return 0;
                }
                if (msg == kMsgSyncColumnWidth) {
                    st->width_sync_pending = false;
                    sync_column_widths(*st, hwnd == st->events_list);
                    return 0;
                }
                // 列头拖动排序与列宽拖动：先让 ListView 自己处理完通知，
                // 再异步同步偏好，避免在通知分发过程中重建列。
                if (msg == WM_NOTIFY && !st->rebuilding_columns) {
                    auto *nm = reinterpret_cast<NMHDR *>(lParam);
                    if (nm != nullptr &&
                        nm->hwndFrom == ListView_GetHeader(hwnd)) {
                        if (nm->code == HDN_ENDDRAG) {
                            const LRESULT r =
                                ::DefSubclassProc(hwnd, msg, wParam, lParam);
                            if (!st->order_sync_pending) {
                                st->order_sync_pending = true;
                                ::PostMessageW(hwnd, kMsgSyncColumnOrder, 0, 0);
                            }
                            return r;
                        }
                        // 列宽拖动结束才同步偏好，避免拖动过程中的
                        // HDN_ITEMCHANGED 把列宽写回 ListView 打断拖动。
                        if (nm->code == HDN_ENDTRACK) {
                            const LRESULT r =
                                ::DefSubclassProc(hwnd, msg, wParam, lParam);
                            const bool events_table = hwnd == st->events_list;
                            const std::vector<int> &cols =
                                events_table ? st->event_display_cols
                                             : st->path_display_cols;
                            const int i = static_cast<int>(wParam);
                            const int path_col =
                                events_table ? kEventColPath : kPathColPath;
                            // 手动拖动路径列宽后关闭自动适配，保留手动宽度。
                            if (i >= 0 &&
                                static_cast<size_t>(i) < cols.size() &&
                                cols[static_cast<size_t>(i)] == path_col) {
                                if (events_table)
                                    st->col_prefs.events.auto_fit_path = false;
                                else
                                    st->col_prefs.paths.auto_fit_path = false;
                            }
                            if (!st->width_sync_pending) {
                                st->width_sync_pending = true;
                                ::PostMessageW(hwnd, kMsgSyncColumnWidth, 0, 0);
                            }
                            return r;
                        }
                    }
                }
            }
            if (msg == WM_NCDESTROY)
                ::RemoveWindowSubclass(hwnd, list_subclass_proc, uid);
            return ::DefSubclassProc(hwnd, msg, wParam, lParam);
        }

        LRESULT CALLBACK header_subclass_proc(HWND hwnd, UINT msg,
            WPARAM wParam, LPARAM lParam, UINT_PTR uid, DWORD_PTR ref) {
            auto *st = reinterpret_cast<ui_state *>(ref);
            if (st != nullptr && msg == WM_CONTEXTMENU) {
                POINT pt{};
                if (lParam == -1) {
                    ::GetCursorPos(&pt);
                }
                else {
                    pt.x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
                    pt.y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
                }
                const int screen_x = pt.x;
                const int screen_y = pt.y;
                ::ScreenToClient(hwnd, &pt);
                HDHITTESTINFO hti{};
                hti.pt = pt;
                const int disp = static_cast<int>(::SendMessageW(
                    hwnd, HDM_HITTEST, 0, reinterpret_cast<LPARAM>(&hti)));
                if (disp >= 0) {
                    // HDM_HITTEST 返回的是 header item 索引，列被拖动过后
                    // 索引不等于显示位置，要按 HDI_ORDER 换算。
                    HDITEMW order_item{};
                    order_item.mask = HDI_ORDER;
                    const int display_index =
                        Header_GetItem(hwnd, disp, &order_item) &&
                                order_item.iOrder >= 0
                            ? order_item.iOrder
                            : disp;
                    const HWND list = ::GetParent(hwnd);
                    show_header_menu(*st, list == st->events_list,
                        display_index, screen_x, screen_y);
                }
                return 0;
            }
            if (msg == WM_NCDESTROY)
                ::RemoveWindowSubclass(hwnd, header_subclass_proc, uid);
            return ::DefSubclassProc(hwnd, msg, wParam, lParam);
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

            // 二级筛选区在事件页内部：页面矩形顶行放折叠标题，展开时再放
            // 条件行与「添加条件」行，事件列表从区底往下；路径页没有二级
            // 条件，列表铺满整页。收起时把区高整体还给列表。
            const bool events_tab =
                st.tabs == nullptr || TabCtrl_GetCurSel(st.tabs) <= 0;
            const bool collapsed = st.col_prefs.events.filter_collapsed;
            const int pad = scale(st, 6);
            const int gap = scale(st, 6);
            const int row_h = scale(st, 26);
            int list_top = page.top;
            if (events_tab && st.filter_toggle != nullptr) {
                int cy = page.top + pad;
                ::MoveWindow(st.filter_toggle, page.left + pad, cy, w - pad * 2,
                    row_h, TRUE);
                cy += row_h + gap;
                if (!collapsed) {
                    const int combo_h = row_h + scale(st, 200);
                    const int join_w = scale(st, 76);
                    const int col_w = scale(st, 120);
                    const int op_w = scale(st, 96);
                    const int kw_w = scale(st, 260);
                    const int del_w = scale(st, 32);
                    for (const condition_row_ui &row : st.filter_rows) {
                        int cx = page.left + pad;
                        ::MoveWindow(row.join, cx, cy, join_w, combo_h, TRUE);
                        cx += join_w + gap;
                        ::MoveWindow(row.column, cx, cy, col_w, combo_h, TRUE);
                        cx += col_w + gap;
                        ::MoveWindow(row.op, cx, cy, op_w, combo_h, TRUE);
                        cx += op_w + gap;
                        ::MoveWindow(row.keyword, cx, cy, kw_w, combo_h, TRUE);
                        cx += kw_w + gap;
                        ::MoveWindow(row.remove, cx, cy, del_w, row_h, TRUE);
                        cy += row_h + gap;
                    }
                    const int add_w = scale(st, 110);
                    ::MoveWindow(
                        st.filter_add, page.left + pad, cy, add_w, row_h, TRUE);
                    const int fx = page.left + pad + add_w + gap;
                    const int fh_w = page.right - pad - fx;
                    ::MoveWindow(st.filter_hint, fx, cy, fh_w > 0 ? fh_w : 0,
                        row_h, TRUE);
                    cy += row_h + gap;
                }
                list_top = cy + pad;
            }
            const int ev_h = page.bottom - list_top;
            ::MoveWindow(st.events_list, page.left, list_top, w,
                ev_h > 0 ? ev_h : 0, TRUE);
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

            int y = margin;
            int x = margin;
            ::MoveWindow(st.pid_label, x, y, label_w, row_h, TRUE);
            x += label_w + scale(st, 4);
            ::MoveWindow(st.pid_edit, x, y, edit_w, row_h, TRUE);
            x += edit_w + gap;
            ::MoveWindow(st.track_children, x, y, chk_w, row_h, TRUE);
            x += chk_w + gap;
            ::MoveWindow(st.start, x, y, btn_w, row_h, TRUE);
            x += btn_w + gap;
            ::MoveWindow(st.stop, x, y, btn_w, row_h, TRUE);

            const int auto_x = client_w - margin - auto_w;
            ::MoveWindow(st.auto_scroll, auto_x, y, auto_w, row_h, TRUE);
            y += row_h + gap;

            ::MoveWindow(
                st.status, margin, y, client_w - margin * 2, row_h, TRUE);
            y += row_h + gap;

            // 一级速筛行：跨事件页与路径页共用的关键字输入。
            const int quick_label_w = scale(st, 70);
            const int quick_edit_w = scale(st, 260);
            ::MoveWindow(st.quick_label, margin, y, quick_label_w, row_h, TRUE);
            int qx = margin + quick_label_w + scale(st, 4);
            ::MoveWindow(st.quick_edit, qx, y, quick_edit_w, row_h, TRUE);
            qx += quick_edit_w + gap;
            const int hint_w = client_w - margin - qx;
            ::MoveWindow(
                st.quick_hint, qx, y, hint_w > 0 ? hint_w : 0, row_h, TRUE);
            y += row_h + gap;

            // 二级条件区不在这里摆：它属于事件页内部，位置由 layout_pages 定。
            const int tab_y = y;
            const int tab_w = client_w - margin * 2;
            const int tab_h = client_h - tab_y - margin;
            const int eff_h = tab_h > 0 ? tab_h : 0;
            ::MoveWindow(st.tabs, margin, tab_y, tab_w, eff_h, TRUE);
            if (eff_h > 0) layout_pages(st, tab_w, eff_h);
        }

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst, bool visible) {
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
                if (!st.events.empty() && st.visible_events.empty())
                    text = L"没有符合当前筛选条件的事件";
                else if (st.running)
                    text = L"监控中，暂无事件…";
                else if (st.has_started_once)
                    text = L"监控已停止，未捕获到事件";
                else if (!st.path_filter.empty())
                    text = L"点击「开始监控」监控该路径上的文件访问";
                else
                    text = L"请输入 PID 并点击「开始监控」";
            }
            else if (em->hdr.hwndFrom == st.paths_list) {
                if (!st.all_path_rows.empty() && st.path_rows.empty())
                    text = L"没有符合当前筛选条件的路径";
                else if (st.running)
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
            return std::format(
                L"PID：{}\n进程：{}\n路径：{}\n操作：{}\n字节：{}\n", row.pid,
                row.image.empty() ? std::wstring(L"-") : row.image,
                row.path.empty() ? std::wstring(L"-") : row.path,
                format_op_summary(row.counts), format_byte_summary(row.counts));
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
                state->inst = inst;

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

                state->quick_label = make_child(hwnd, L"STATIC", L"筛选：",
                    SS_LEFT | SS_CENTERIMAGE, 0, IDC_QUICK_FILTER_LABEL, inst);
                state->quick_edit =
                    make_child(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
                        WS_EX_CLIENTEDGE, IDC_QUICK_FILTER, inst);
                state->quick_hint = make_child(hwnd, L"STATIC", L"",
                    SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0,
                    IDC_QUICK_HINT, inst);
                state->filter_add = make_child(hwnd, L"BUTTON", L"添加条件",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_FILTER_ADD, inst);
                state->filter_hint = make_child(hwnd, L"STATIC",
                    L"每条条件填关键字即生效；切换列可从已有事件里选值",
                    SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0,
                    IDC_FILTER_HINT, inst);
                state->filter_toggle = make_child(hwnd, L"BUTTON", L"筛选条件",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_FILTER_TOGGLE, inst);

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
                const DWORD list_ex = LVS_EX_FULLROWSELECT |
                                      LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP |
                                      LVS_EX_HEADERDRAGDROP;
                ListView_SetExtendedListViewStyle(state->events_list, list_ex);
                ListView_SetExtendedListViewStyle(state->paths_list, list_ex);

                ::SetWindowTextW(
                    state->pid_edit, state->initial_pid_text.c_str());
                ::SendMessageW(state->track_children, BM_SETCHECK,
                    state->initial_track_children ? BST_CHECKED : BST_UNCHECKED,
                    0);
                ::SendMessageW(state->auto_scroll, BM_SETCHECK, BST_CHECKED, 0);

                if (state->font != nullptr) {
                    HWND controls[] = {state->pid_label, state->pid_edit,
                        state->track_children, state->start, state->stop,
                        state->auto_scroll, state->status, state->quick_label,
                        state->quick_edit, state->quick_hint, state->filter_add,
                        state->filter_hint, state->filter_toggle, state->tabs,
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

                ::SetWindowSubclass(state->events_list, list_subclass_proc,
                    kListSubclassId, reinterpret_cast<DWORD_PTR>(state));
                ::SetWindowSubclass(state->paths_list, list_subclass_proc,
                    kListSubclassId, reinterpret_cast<DWORD_PTR>(state));
                HWND event_header = ListView_GetHeader(state->events_list);
                if (event_header != nullptr) {
                    ::SetWindowSubclass(event_header, header_subclass_proc,
                        kHeaderSubclassId, reinterpret_cast<DWORD_PTR>(state));
                }
                HWND path_header = ListView_GetHeader(state->paths_list);
                if (path_header != nullptr) {
                    ::SetWindowSubclass(path_header, header_subclass_proc,
                        kHeaderSubclassId, reinterpret_cast<DWORD_PTR>(state));
                }

                load_column_prefs(*state);
                rebuild_event_columns(*state);
                rebuild_path_columns(*state);
                rebuild_filter_row_controls(*state);

                update_controls(*state);
                update_tab_titles(*state);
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
                const int id = LOWORD(wParam);
                const int code = HIWORD(wParam);
                if (id == IDC_START) {
                    start_monitoring(*st);
                    return 0;
                }
                if (id == IDC_STOP) {
                    stop_monitoring(*st);
                    return 0;
                }
                if (id == IDC_PID_EDIT) {
                    if (code == EN_CHANGE) update_controls(*st);
                    return 0;
                }
                if (id == IDC_QUICK_FILTER) {
                    if (code == EN_CHANGE) schedule_filter_update(*st);
                    return 0;
                }
                if (id == IDC_FILTER_ADD) {
                    if (code == BN_CLICKED) add_condition(*st);
                    return 0;
                }
                if (id == IDC_FILTER_TOGGLE) {
                    if (code == BN_CLICKED) toggle_filter_area(*st);
                    return 0;
                }
                if (id >= IDC_FILTER_ROW_JOIN_BASE &&
                    id < IDC_FILTER_ROW_JOIN_BASE +
                             static_cast<int>(kMaxFilterRows)) {
                    if (code == CBN_SELCHANGE) commit_filters(*st);
                    return 0;
                }
                if (id >= IDC_FILTER_ROW_COL_BASE &&
                    id < IDC_FILTER_ROW_COL_BASE +
                             static_cast<int>(kMaxFilterRows)) {
                    if (code == CBN_SELCHANGE) {
                        const size_t idx =
                            static_cast<size_t>(id - IDC_FILTER_ROW_COL_BASE);
                        sync_conditions_from_ui(*st);
                        populate_keyword_candidates(*st, idx);
                        commit_filters(*st);
                    }
                    return 0;
                }
                if (id >= IDC_FILTER_ROW_OP_BASE &&
                    id < IDC_FILTER_ROW_OP_BASE +
                             static_cast<int>(kMaxFilterRows)) {
                    if (code == CBN_SELCHANGE) commit_filters(*st);
                    return 0;
                }
                if (id >= IDC_FILTER_ROW_KW_BASE &&
                    id < IDC_FILTER_ROW_KW_BASE +
                             static_cast<int>(kMaxFilterRows)) {
                    const size_t idx =
                        static_cast<size_t>(id - IDC_FILTER_ROW_KW_BASE);
                    if (code == CBN_EDITCHANGE)
                        schedule_filter_update(*st);
                    else if (code == CBN_SELCHANGE)
                        commit_filters(*st);
                    else if (code == CBN_DROPDOWN)
                        populate_keyword_candidates(*st, idx);
                    return 0;
                }
                if (id >= IDC_FILTER_ROW_DEL_BASE &&
                    id < IDC_FILTER_ROW_DEL_BASE +
                             static_cast<int>(kMaxFilterRows)) {
                    if (code == BN_CLICKED) {
                        remove_condition(*st,
                            static_cast<size_t>(id - IDC_FILTER_ROW_DEL_BASE));
                    }
                    return 0;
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
                if (nm->code == NM_CUSTOMDRAW) {
                    return handle_custom_draw(
                        *st, reinterpret_cast<NMLVCUSTOMDRAW *>(lParam));
                }
                if (nm->code == LVN_COLUMNCLICK &&
                    (nm->hwndFrom == st->events_list ||
                        nm->hwndFrom == st->paths_list)) {
                    auto *nmlv = reinterpret_cast<NMLISTVIEW *>(lParam);
                    handle_header_sort(
                        *st, nm->hwndFrom == st->events_list, nmlv->iSubItem);
                    return 0;
                }
                if (nm->code == NM_DBLCLK) {
                    auto *act = reinterpret_cast<NMITEMACTIVATE *>(lParam);
                    if (act->iItem >= 0) {
                        const size_t index = static_cast<size_t>(act->iItem);
                        if (nm->hwndFrom == st->events_list &&
                            index < st->visible_events.size()) {
                            const size_t event_index =
                                st->visible_events[index];
                            if (event_index < st->events.size()) {
                                show_text_detail_dialog(st->hwnd, st->font,
                                    st->dpi, L"事件详情",
                                    event_detail_text(st->events[event_index]));
                            }
                            return 0;
                        }
                        if (nm->hwndFrom == st->paths_list &&
                            index < st->path_rows.size()) {
                            show_text_detail_dialog(st->hwnd, st->font, st->dpi,
                                L"路径详情",
                                path_detail_text(st->path_rows[index]));
                            return 0;
                        }
                    }
                }
                if (nm->hwndFrom == st->tabs && nm->code == TCN_SELCHANGE) {
                    show_active_tab(*st);
                    update_filter_visibility(*st);
                    return 0;
                }
                break;
            }
            case WM_TIMER:
                if (st != nullptr && wParam == kRefreshTimer) {
                    refresh_from_session(*st);
                    return 0;
                }
                if (st != nullptr && wParam == kFilterTimer) {
                    commit_filters(*st);
                    return 0;
                }
                break;
            case WM_CLOSE:
                if (st != nullptr && st->session) stop_monitoring(*st);
                ::DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                ::KillTimer(hwnd, kRefreshTimer);
                ::KillTimer(hwnd, kFilterTimer);
                if (st != nullptr) save_column_prefs(*st);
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

        ui_state st;
        st.dpi = ::GetDpiForSystem();
        if (st.dpi == 0) st.dpi = 96;
        st.path_filter = options.path_filter;
        st.path_is_dir = options.path_is_dir;
        st.initial_extra_roots = options.extra_roots;
        st.launch_path = options.launch_path;
        st.initial_pid_text =
            !options.path_filter.empty()
                ? options.path_filter
                : (options.has_pid ? std::to_wstring(options.initial_pid)
                                   : L"");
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
        const std::wstring initial_title = base_window_title(st);
        st.hwnd = ::CreateWindowExW(0, wc.lpszClassName, initial_title.c_str(),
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
        const bool auto_start = (options.has_pid && options.initial_pid != 0) ||
                                !options.path_filter.empty() ||
                                !options.launch_path.empty();
        if (auto_start) {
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
