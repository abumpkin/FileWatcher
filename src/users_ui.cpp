#include "users_ui.hpp"

#include "detail_dialog.hpp"
#include "file_users.hpp"

#include <Windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windowsx.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fw {
    namespace {

        enum : int {
            IDC_PATH_LABEL = 1001,
            IDC_PATH_EDIT,
            IDC_BROWSE_FILE,
            IDC_BROWSE_DIR,
            IDC_REFRESH,
            IDC_KILL,
            IDC_STATUS,
            IDC_LIST,
            IDC_SHOW_DETAIL,
        };

        constexpr UINT WM_APP_QUERY_DONE = WM_APP + 1;

        struct query_outcome {
            std::uint64_t generation = 0;
            std::expected<file_users_result, std::wstring> result;
            std::uint64_t elapsed_ms = 0;
        };

        struct ui_state {
            HWND hwnd = nullptr;
            HWND path_label = nullptr;
            HWND path_edit = nullptr;
            HWND browse_file = nullptr;
            HWND browse_dir = nullptr;
            HWND refresh = nullptr;
            HWND kill = nullptr;
            HWND status = nullptr;
            HWND list = nullptr;
            HFONT font = nullptr;
            UINT dpi = 96;
            std::wstring path;
            std::vector<file_user> users;
            std::atomic<bool> cancel{false};
            std::uint64_t generation = 0;
            std::thread worker;
            bool querying = false;
        };

        int scale(const ui_state &st, int value) {
            return ::MulDiv(value, static_cast<int>(st.dpi), 96);
        }

        // 末段显示名：容忍结尾分隔符。右键盘符菜单项展开出的正是 "D:\"
        // 这种带尾分隔符的路径，原实现会返回空串让标题出现空洞。
        std::wstring base_name(const std::wstring &path) {
            size_t end = path.size();
            while (end > 0 && (path[end - 1] == L'\\' || path[end - 1] == L'/'))
                --end;
            if (end == 0) return path;
            const size_t pos = path.find_last_of(L"\\/", end - 1);
            if (pos == std::wstring::npos || pos + 1 >= end)
                return path.substr(0, end);
            return path.substr(pos + 1, end - pos - 1);
        }

        std::wstring win32_error_text(DWORD err) {
            wchar_t *buf = nullptr;
            const DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                                 FORMAT_MESSAGE_FROM_SYSTEM |
                                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, err, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
            std::wstring text;
            if (n != 0 && buf != nullptr) {
                text.assign(buf, n);
                while (!text.empty() &&
                       (text.back() == L'\r' || text.back() == L'\n' ||
                           text.back() == L' '))
                    text.pop_back();
            }
            if (buf != nullptr) ::LocalFree(buf);
            if (text.empty()) text = std::format(L"错误码 {}", err);
            return text;
        }

        bool has_selection(const ui_state &st) {
            return ListView_GetNextItem(st.list, -1, LVNI_SELECTED) >= 0;
        }

        void update_controls(ui_state &st) {
            const BOOL idle = st.querying ? FALSE : TRUE;
            const BOOL has_path = st.path.empty() ? FALSE : TRUE;
            ::EnableWindow(st.browse_file, idle);
            ::EnableWindow(st.browse_dir, idle);
            ::EnableWindow(st.refresh, idle && has_path ? TRUE : FALSE);
            ::EnableWindow(st.kill, idle && has_selection(st) ? TRUE : FALSE);
        }

        void set_status(ui_state &st, const std::wstring &text) {
            ::SetWindowTextW(st.status, text.c_str());
        }

        std::wstring describe_result(const query_outcome &out) {
            if (!out.result)
                return std::format(L"查询失败：{}", out.result.error());
            const file_users_result &r = *out.result;
            std::wstring s = std::format(
                L"后端：{} | 句柄兜底：{} | 进程数：{} | 耗时：{} ms",
                r.backend == user_query_backend::restart_manager
                    ? L"Restart Manager"
                    : L"句柄枚举",
                r.handle_fallback_used ? L"已执行" : L"未执行", r.users.size(),
                out.elapsed_ms);
            if (r.is_directory)
                s += std::format(L" | 扫描文件：{}", r.files_scanned);
            if (!r.note.empty()) s += L" | " + r.note;
            return s;
        }

        void layout_columns(ui_state &st, int list_width) {
            const int pid_w = scale(st, 74);
            const int app_w = scale(st, 170);
            const int svc_w = scale(st, 130);
            const int hit_w = scale(st, 230);
            int image_w =
                list_width - pid_w - app_w - svc_w - hit_w - scale(st, 24);
            if (image_w < scale(st, 160)) image_w = scale(st, 160);
            ListView_SetColumnWidth(st.list, 0, pid_w);
            ListView_SetColumnWidth(st.list, 1, app_w);
            ListView_SetColumnWidth(st.list, 2, svc_w);
            ListView_SetColumnWidth(st.list, 3, image_w);
            ListView_SetColumnWidth(st.list, 4, hit_w);
        }

        void layout_children(ui_state &st, int client_w, int client_h) {
            const int margin = scale(st, 12);
            const int gap = scale(st, 8);
            const int row_h = scale(st, 26);
            const int label_w = scale(st, 46);
            const int browse_file_w = scale(st, 92);
            const int browse_dir_w = scale(st, 104);
            const int refresh_w = scale(st, 82);
            const int kill_w = scale(st, 104);

            const int row1_y = margin;
            int x = margin;
            ::MoveWindow(st.path_label, x, row1_y, label_w, row_h, TRUE);
            x += label_w + scale(st, 4);
            int edit_w = client_w - x - margin -
                         (browse_file_w + browse_dir_w + gap * 2);
            if (edit_w < scale(st, 120)) edit_w = scale(st, 120);
            ::MoveWindow(st.path_edit, x, row1_y, edit_w, row_h, TRUE);
            x += edit_w + gap;
            ::MoveWindow(st.browse_file, x, row1_y, browse_file_w, row_h, TRUE);
            x += browse_file_w + gap;
            ::MoveWindow(st.browse_dir, x, row1_y, browse_dir_w, row_h, TRUE);

            const int row2_y = row1_y + row_h + gap;
            x = margin;
            ::MoveWindow(st.refresh, x, row2_y, refresh_w, row_h, TRUE);
            x += refresh_w + gap;
            ::MoveWindow(st.kill, x, row2_y, kill_w, row_h, TRUE);
            x += kill_w + gap;
            const int status_w = client_w - x - margin;
            ::MoveWindow(
                st.status, x, row2_y, status_w > 0 ? status_w : 0, row_h, TRUE);

            const int list_y = row2_y + row_h + gap;
            const int list_h = client_h - list_y - margin;
            ::MoveWindow(st.list, margin, list_y, client_w - margin * 2,
                list_h > 0 ? list_h : 0, TRUE);
            RECT rc{};
            ::GetClientRect(st.list, &rc);
            layout_columns(st, rc.right - rc.left);
        }

        void fill_list(ui_state &st) {
            ::SendMessageW(st.list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st.list);
            const int count = static_cast<int>(st.users.size());
            for (int i = 0; i < count; ++i) {
                const file_user &u = st.users[static_cast<size_t>(i)];
                const std::wstring pid = std::to_wstring(u.pid);
                const std::wstring app =
                    u.app_name.empty() ? std::wstring(L"-") : u.app_name;
                const std::wstring service =
                    u.is_service
                        ? (u.service_name.empty() ? std::wstring(L"(服务)")
                                                  : u.service_name)
                        : std::wstring(L"-");
                const std::wstring image =
                    u.image_path.empty() ? std::wstring(L"-") : u.image_path;
                std::wstring hits;
                for (size_t j = 0; j < u.matched_paths.size(); ++j) {
                    if (j != 0) hits += L"; ";
                    hits += u.matched_paths[j];
                }
                if (hits.empty()) hits = L"-";

                LVITEMW item{};
                item.mask = LVIF_TEXT | LVIF_PARAM;
                item.iItem = i;
                item.iSubItem = 0;
                item.pszText = const_cast<LPWSTR>(pid.c_str());
                item.lParam = static_cast<LPARAM>(i);
                ListView_InsertItem(st.list, &item);
                ListView_SetItemText(
                    st.list, i, 1, const_cast<LPWSTR>(app.c_str()));
                ListView_SetItemText(
                    st.list, i, 2, const_cast<LPWSTR>(service.c_str()));
                ListView_SetItemText(
                    st.list, i, 3, const_cast<LPWSTR>(image.c_str()));
                ListView_SetItemText(
                    st.list, i, 4, const_cast<LPWSTR>(hits.c_str()));
            }
            ::SendMessageW(st.list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.list, nullptr, TRUE);
        }

        std::wstring user_detail_text(const ui_state &st, const file_user &u) {
            std::wstring s;
            s += std::format(L"PID：{}\n", u.pid);
            s += std::format(
                L"进程：{}\n", u.app_name.empty() ? L"-" : u.app_name.c_str());
            s += std::format(L"服务：{}\n",
                u.service_name.empty() ? L"-" : u.service_name.c_str());
            s += std::format(L"是否服务：{}\n", u.is_service ? L"是" : L"否");
            s += std::format(L"映像路径：{}\n",
                u.image_path.empty() ? L"-" : u.image_path.c_str());
            if (u.matched_paths.empty()) {
                s += L"命中路径：-\n";
            }
            else {
                s += std::format(L"命中路径（{}）：\n", u.matched_paths.size());
                for (size_t i = 0; i < u.matched_paths.size(); ++i)
                    s += std::format(L"  {}. {}\n", i + 1, u.matched_paths[i]);
            }
            s += std::format(
                L"查询路径：{}\n", st.path.empty() ? L"-" : st.path.c_str());
            return s;
        }

        void show_user_detail(ui_state &st, int index) {
            if (index < 0 || static_cast<size_t>(index) >= st.users.size())
                return;
            const file_user &u = st.users[static_cast<size_t>(index)];
            show_text_detail_dialog(
                st.hwnd, st.font, st.dpi, L"进程详情", user_detail_text(st, u));
        }

        void finish_query(ui_state &st, query_outcome &out) {
            st.querying = false;
            const std::wstring status = describe_result(out);
            if (!out.result) {
                st.users.clear();
                ListView_DeleteAllItems(st.list);
            }
            else {
                st.users = std::move(out.result->users);
                fill_list(st);
            }
            update_controls(st);
            set_status(st, status);
        }

        void start_query(ui_state &st, std::wstring new_path) {
            if (new_path.empty()) return;
            if (st.worker.joinable()) {
                st.cancel.store(true);
                st.worker.join();
                st.cancel.store(false);
            }
            st.path = std::move(new_path);
            ::SetWindowTextW(st.path_edit, st.path.c_str());
            const std::wstring title =
                L"文件占用查询 - " + base_name(st.path) + L" - filewatcher";
            ::SetWindowTextW(st.hwnd, title.c_str());
            st.querying = true;
            st.users.clear();
            ListView_DeleteAllItems(st.list);
            update_controls(st);
            set_status(st, L"正在查询占用进程…");

            const std::uint64_t gen = ++st.generation;
            const HWND hwnd = st.hwnd;
            const std::wstring path = st.path;
            std::atomic<bool> *cancel = &st.cancel;
            st.worker = std::thread([hwnd, gen, path, cancel] {
                const auto t0 = std::chrono::steady_clock::now();
                user_query_options options;
                options.cancel = cancel;
                auto res = find_path_users(path, options);
                const auto ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
                auto *out = new query_outcome{
                    gen, std::move(res), static_cast<std::uint64_t>(ms)};
                if (!::PostMessageW(hwnd, WM_APP_QUERY_DONE, 0,
                        reinterpret_cast<LPARAM>(out)))
                    delete out;
            });
        }

        void refresh_now(ui_state &st) {
            if (st.querying) return;
            start_query(st, st.path);
        }

        void terminate_selected(ui_state &st) {
            if (st.querying) return;
            const int sel = ListView_GetNextItem(st.list, -1, LVNI_SELECTED);
            if (sel < 0 || static_cast<size_t>(sel) >= st.users.size()) return;
            const file_user &u = st.users[static_cast<size_t>(sel)];
            const std::uint32_t pid = u.pid;
            const std::wstring app =
                u.app_name.empty() ? std::wstring(L"(未知)") : u.app_name;
            const std::wstring image =
                u.image_path.empty() ? std::wstring(L"(未知)") : u.image_path;
            if (pid == ::GetCurrentProcessId()) {
                ::MessageBoxW(st.hwnd, L"不能终止本程序自身。", L"终止进程",
                    MB_OK | MB_ICONINFORMATION);
                return;
            }
            const std::wstring msg = std::format(
                L"确定要终止以下进程吗？\n\nPID：{}\n进程：{}\n映像：{}\n\n"
                L"终止后该进程未保存的数据会丢失，操作无法撤销。",
                pid, app, image);
            if (::MessageBoxW(st.hwnd, msg.c_str(), L"确认终止进程",
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
                return;

            HANDLE h = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            bool ok = false;
            std::wstring outcome;
            if (h == nullptr) {
                outcome = std::format(L"无法打开进程 PID={}：{}", pid,
                    win32_error_text(::GetLastError()));
            }
            else {
                if (::TerminateProcess(h, 1)) {
                    ok = true;
                    outcome = std::format(L"已终止进程 PID={} ({})", pid, app);
                }
                else {
                    outcome = std::format(L"终止进程 PID={} 失败：{}", pid,
                        win32_error_text(::GetLastError()));
                }
                ::CloseHandle(h);
            }
            ::MessageBoxW(st.hwnd, outcome.c_str(),
                ok ? L"终止进程" : L"终止进程失败",
                MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONERROR));
            start_query(st, st.path);
        }

        void browse_file(ui_state &st) {
            if (st.querying) return;
            wchar_t buf[1024] = {};
            if (!st.path.empty()) wcsncpy_s(buf, st.path.c_str(), _TRUNCATE);
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = st.hwnd;
            ofn.lpstrFile = buf;
            ofn.nMaxFile = 1024;
            ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
            ofn.nFilterIndex = 1;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                        OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
            if (!::GetOpenFileNameW(&ofn)) return;
            start_query(st, buf);
        }

        void browse_directory(ui_state &st) {
            if (st.querying) return;
            BROWSEINFOW bi{};
            bi.hwndOwner = st.hwnd;
            bi.lpszTitle = L"选择要查询的文件夹";
            bi.ulFlags =
                BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
            LPITEMIDLIST pidl = ::SHBrowseForFolderW(&bi);
            if (pidl == nullptr) return;
            wchar_t buf[1024] = {};
            const bool ok = ::SHGetPathFromIDListW(pidl, buf) != FALSE;
            ::ILFree(pidl);
            if (ok && buf[0] != L'\0') start_query(st, buf);
        }

        void show_context_menu(ui_state &st, LPARAM lParam) {
            const int sx = GET_X_LPARAM(lParam);
            const int sy = GET_Y_LPARAM(lParam);
            POINT pt{sx, sy};
            if (sx == -1 && sy == -1) {
                RECT rc{};
                ::GetWindowRect(st.list, &rc);
                pt.x = rc.left + scale(st, 40);
                pt.y = rc.top + scale(st, 40);
            }
            HMENU menu = ::CreatePopupMenu();
            if (menu == nullptr) return;
            ::AppendMenuW(menu, MF_STRING, IDC_SHOW_DETAIL, L"查看详情(&D)");
            ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            ::AppendMenuW(menu, MF_STRING, IDC_KILL, L"终止进程(&K)");
            ::AppendMenuW(menu, MF_STRING, IDC_REFRESH, L"刷新(&R)");
            const bool can_kill = !st.querying && has_selection(st);
            const bool can_refresh = !st.querying && !st.path.empty();
            ::EnableMenuItem(menu, IDC_SHOW_DETAIL,
                has_selection(st) ? MF_ENABLED : MF_GRAYED);
            ::EnableMenuItem(menu, IDC_KILL, can_kill ? MF_ENABLED : MF_GRAYED);
            ::EnableMenuItem(
                menu, IDC_REFRESH, can_refresh ? MF_ENABLED : MF_GRAYED);
            ::TrackPopupMenuEx(menu,
                TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y,
                st.hwnd, nullptr);
            ::DestroyMenu(menu);
        }

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst) {
            return ::CreateWindowExW(ex_style, cls, text,
                WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst,
                nullptr);
        }

        LRESULT CALLBACK users_wnd_proc(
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
                state->path_label = make_child(hwnd, L"STATIC", L"路径:",
                    SS_LEFT | SS_CENTERIMAGE, 0, IDC_PATH_LABEL, inst);
                state->path_edit = make_child(hwnd, L"EDIT", L"",
                    WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY, WS_EX_CLIENTEDGE,
                    IDC_PATH_EDIT, inst);
                state->browse_file = make_child(hwnd, L"BUTTON", L"选择文件...",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BROWSE_FILE, inst);
                state->browse_dir =
                    make_child(hwnd, L"BUTTON", L"选择文件夹...",
                        WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BROWSE_DIR, inst);
                state->refresh = make_child(hwnd, L"BUTTON", L"刷新(F5)",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_REFRESH, inst);
                state->kill = make_child(hwnd, L"BUTTON", L"终止进程(Del)",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_KILL, inst);
                state->status = make_child(hwnd, L"STATIC", L"",
                    SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, IDC_STATUS,
                    inst);
                state->list = make_child(hwnd, WC_LISTVIEWW, L"",
                    WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                    WS_EX_CLIENTEDGE, IDC_LIST, inst);
                ListView_SetExtendedListViewStyle(
                    state->list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
                struct col_def {
                    const wchar_t *title;
                    int width;
                };
                const col_def cols[] = {{L"PID", 74}, {L"进程", 170},
                    {L"服务", 130}, {L"映像路径", 360}, {L"命中路径", 230}};
                for (int i = 0; i < 5; ++i) {
                    LVCOLUMNW col{};
                    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
                    col.pszText = const_cast<LPWSTR>(cols[i].title);
                    col.cx = scale(*state, cols[i].width);
                    col.iSubItem = i;
                    ListView_InsertColumn(state->list, i, &col);
                }
                if (state->font != nullptr) {
                    HWND controls[] = {state->path_label, state->path_edit,
                        state->browse_file, state->browse_dir, state->refresh,
                        state->kill, state->status, state->list};
                    for (HWND c : controls) {
                        ::SendMessageW(c, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                    HWND header = ListView_GetHeader(state->list);
                    if (header != nullptr) {
                        ::SendMessageW(header, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                }
                ::EnableWindow(state->kill, FALSE);
                return 0;
            }
            case WM_SIZE:
                if (st != nullptr)
                    layout_children(*st, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_GETMINMAXINFO:
                if (st != nullptr) {
                    auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
                    mmi->ptMinTrackSize.x = scale(*st, 760);
                    mmi->ptMinTrackSize.y = scale(*st, 420);
                }
                return 0;
            case WM_CTLCOLORSTATIC: {
                auto *hdc = reinterpret_cast<HDC>(wParam);
                if (st != nullptr &&
                    reinterpret_cast<HWND>(lParam) == st->path_edit) {
                    ::SetBkColor(hdc, ::GetSysColor(COLOR_WINDOW));
                    return reinterpret_cast<LRESULT>(
                        ::GetSysColorBrush(COLOR_WINDOW));
                }
                ::SetBkMode(hdc, TRANSPARENT);
                return reinterpret_cast<LRESULT>(
                    ::GetSysColorBrush(COLOR_BTNFACE));
            }
            case WM_COMMAND: {
                if (st == nullptr) break;
                switch (LOWORD(wParam)) {
                case IDC_BROWSE_FILE:
                    browse_file(*st);
                    return 0;
                case IDC_BROWSE_DIR:
                    browse_directory(*st);
                    return 0;
                case IDC_REFRESH:
                    refresh_now(*st);
                    return 0;
                case IDC_KILL:
                    terminate_selected(*st);
                    return 0;
                case IDC_SHOW_DETAIL: {
                    const int sel =
                        ListView_GetNextItem(st->list, -1, LVNI_SELECTED);
                    show_user_detail(*st, sel);
                    return 0;
                }
                default:
                    break;
                }
                break;
            }
            case WM_NOTIFY: {
                if (st == nullptr) break;
                auto *nm = reinterpret_cast<NMHDR *>(lParam);
                if (nm->hwndFrom == st->list && nm->code == LVN_ITEMCHANGED) {
                    update_controls(*st);
                    return 0;
                }
                if (nm->hwndFrom == st->list && nm->code == NM_DBLCLK) {
                    auto *act = reinterpret_cast<NMITEMACTIVATE *>(lParam);
                    if (act->iItem >= 0) {
                        show_user_detail(*st, act->iItem);
                        return 0;
                    }
                }
                break;
            }
            case WM_CONTEXTMENU:
                if (st != nullptr &&
                    reinterpret_cast<HWND>(wParam) == st->list) {
                    show_context_menu(*st, lParam);
                    return 0;
                }
                break;
            case WM_APP_QUERY_DONE: {
                auto *out = reinterpret_cast<query_outcome *>(lParam);
                if (st != nullptr && out != nullptr &&
                    out->generation == st->generation)
                    finish_query(*st, *out);
                delete out;
                return 0;
            }
            case WM_CLOSE:
                if (st != nullptr) {
                    st->cancel.store(true);
                    if (st->worker.joinable()) st->worker.join();
                    MSG pending{};
                    while (::PeekMessageW(&pending, hwnd, WM_APP_QUERY_DONE,
                        WM_APP_QUERY_DONE, PM_REMOVE)) {
                        delete reinterpret_cast<query_outcome *>(
                            pending.lParam);
                    }
                }
                ::DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                ::PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
        }

    } // namespace

    int run_users_interface(const std::wstring &initial_path) {
        ::SetProcessDPIAware();
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
        ::InitCommonControlsEx(&icc);

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = users_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        wc.lpszClassName = L"FwUsersInterface";
        if (::RegisterClassExW(&wc) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ui_state st;
        st.dpi = ::GetDpiForSystem();
        if (st.dpi == 0) st.dpi = 96;
        st.path = initial_path;

        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (::SystemParametersInfoW(
                SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            st.font = ::CreateFontIndirectW(&ncm.lfMessageFont);

        const int w = scale(st, 980);
        const int h = scale(st, 600);
        RECT work{};
        ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int x = work.left + ((work.right - work.left) - w) / 2;
        const int y = work.top + ((work.bottom - work.top) - h) / 2;
        st.hwnd = ::CreateWindowExW(0, wc.lpszClassName,
            L"文件占用查询 - filewatcher",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr,
            wc.hInstance, &st);
        if (st.hwnd == nullptr) {
            if (st.font != nullptr) ::DeleteObject(st.font);
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ACCEL acc[2]{};
        acc[0].fVirt = FVIRTKEY;
        acc[0].key = VK_F5;
        acc[0].cmd = IDC_REFRESH;
        acc[1].fVirt = FVIRTKEY;
        acc[1].key = VK_DELETE;
        acc[1].cmd = IDC_KILL;
        HACCEL accel = ::CreateAcceleratorTableW(acc, 2);

        ::ShowWindow(st.hwnd, SW_SHOWNORMAL);
        ::UpdateWindow(st.hwnd);
        if (initial_path.empty()) {
            set_status(st, L"请选择要查询的文件或文件夹");
            update_controls(st);
        }
        else {
            start_query(st, initial_path);
        }

        MSG msg{};
        while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (accel == nullptr ||
                !::TranslateAcceleratorW(st.hwnd, accel, &msg)) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }
        }
        if (accel != nullptr) ::DestroyAcceleratorTable(accel);
        st.cancel.store(true);
        if (st.worker.joinable()) st.worker.join();
        if (st.font != nullptr) ::DeleteObject(st.font);
        if (SUCCEEDED(co)) ::CoUninitialize();
        return 0;
    }

} // namespace fw
