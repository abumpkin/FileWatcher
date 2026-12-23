#include "main_ui.hpp"

#include "detail_dialog.hpp"
#include "exec_target.hpp"
#include "monitor_ui.hpp"
#include "shell_menu.hpp"
#include "users_ui.hpp"
#include "win_util.hpp"

#include <Windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>

#include <format>
#include <string>
#include <vector>

namespace fw {
    namespace {

        enum : int {
            ID_MAIN_QUICK_LABEL = 4001,
            ID_MAIN_QUERY_FILE,
            ID_MAIN_QUERY_DIR,
            ID_MAIN_MONITOR_FILE_PATH,
            ID_MAIN_MONITOR_DIR_PATH,
            ID_MAIN_MONITOR_LAUNCH,
            ID_MAIN_MONITOR_EXISTING,
            ID_MAIN_MONITOR_OPEN,
            ID_MAIN_HELP,
            ID_MAIN_MENU_LABEL,
            ID_MAIN_MENU_REFRESH,
            ID_MAIN_MENU_ADD_ALL,
            ID_MAIN_MENU_REMOVE_ALL,
            ID_MAIN_MENU_LIST,
            ID_MAIN_MENU_ADD_SEL,
            ID_MAIN_MENU_REMOVE_SEL,
            ID_MAIN_HINT_LABEL,
            ID_MAIN_HINT,
            ID_MAIN_STATUS,
        };

        struct ui_state {
            HWND hwnd = nullptr;
            HWND quick_label = nullptr;
            HWND query_file = nullptr;
            HWND query_dir = nullptr;
            HWND monitor_file_path = nullptr;
            HWND monitor_dir_path = nullptr;
            HWND monitor_launch = nullptr;
            HWND monitor_existing = nullptr;
            HWND monitor_open = nullptr;
            HWND help = nullptr;
            HWND menu_label = nullptr;
            HWND menu_refresh = nullptr;
            HWND menu_add_all = nullptr;
            HWND menu_remove_all = nullptr;
            HWND menu_list = nullptr;
            HWND menu_add_sel = nullptr;
            HWND menu_remove_sel = nullptr;
            HWND hint_label = nullptr;
            HWND hint = nullptr;
            HWND status = nullptr;
            HFONT font = nullptr;
            UINT dpi = 96;
            std::vector<shell_menu_item> items;
            std::vector<shell_menu_summary> summaries;
        };

        int scale(const ui_state &st, int value) {
            return ::MulDiv(value, static_cast<int>(st.dpi), 96);
        }

        void set_status(ui_state &st, const std::wstring &text) {
            ::SetWindowTextW(st.status, text.c_str());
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

        std::wstring one_line(std::wstring text) {
            for (wchar_t &c : text) {
                if (c == L'\n' || c == L'\r') c = L' ';
            }
            return text;
        }

        std::wstring action_counts(
            const shell_menu_report &report, bool add_mode) {
            std::size_t created = 0;
            std::size_t repaired = 0;
            std::size_t unchanged = 0;
            std::size_t removed = 0;
            std::size_t absent = 0;
            for (const auto &e : report.entries) {
                if (e.action == L"created")
                    ++created;
                else if (e.action == L"repaired")
                    ++repaired;
                else if (e.action == L"unchanged")
                    ++unchanged;
                else if (e.action == L"removed")
                    ++removed;
                else if (e.action == L"absent")
                    ++absent;
            }
            if (add_mode) {
                return std::format(L"新增 {} 项，修复 {} 项，保持不变 {} 项",
                    created, repaired, unchanged);
            }
            return std::format(
                L"移除 {} 项，原本未安装 {} 项", removed, absent);
        }

        int selected_index(const ui_state &st) {
            return ListView_GetNextItem(st.menu_list, -1, LVNI_SELECTED);
        }

        void update_controls(ui_state &st) {
            const int sel = selected_index(st);
            bool installed = false;
            bool any_installed = false;
            for (const auto &s : st.summaries) {
                if (s.installed()) any_installed = true;
            }
            if (sel >= 0 && static_cast<size_t>(sel) < st.summaries.size())
                installed = st.summaries[static_cast<size_t>(sel)].installed();
            ::EnableWindow(st.menu_add_sel, sel >= 0 ? TRUE : FALSE);
            ::EnableWindow(st.menu_remove_sel, installed ? TRUE : FALSE);
            ::EnableWindow(st.menu_remove_all, any_installed ? TRUE : FALSE);
        }

        void fill_menu_list(ui_state &st) {
            const int sel = selected_index(st);
            ::SendMessageW(st.menu_list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st.menu_list);
            for (size_t i = 0; i < st.summaries.size(); ++i) {
                const shell_menu_summary &s = st.summaries[i];
                const int index = static_cast<int>(i);
                const std::wstring detail = one_line(s.detail);
                LVITEMW item{};
                item.mask = LVIF_TEXT | LVIF_PARAM;
                item.iItem = index;
                item.iSubItem = 0;
                item.pszText = const_cast<LPWSTR>(s.label.c_str());
                item.lParam = static_cast<LPARAM>(i);
                ListView_InsertItem(st.menu_list, &item);
                ListView_SetItemText(st.menu_list, index, 1,
                    const_cast<LPWSTR>(s.targets.c_str()));
                ListView_SetItemText(st.menu_list, index, 2,
                    const_cast<LPWSTR>(s.status.c_str()));
                ListView_SetItemText(
                    st.menu_list, index, 3, const_cast<LPWSTR>(detail.c_str()));
            }
            ::SendMessageW(st.menu_list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(st.menu_list, nullptr, TRUE);
            if (sel >= 0 && static_cast<size_t>(sel) < st.summaries.size())
                ListView_SetItemState(st.menu_list, sel,
                    LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            update_controls(st);
        }

        void refresh_menu_status(ui_state &st) {
            auto res = apply_shell_menu(shell_menu_action::query, {});
            if (!res) {
                st.summaries.clear();
                fill_menu_list(st);
                set_status(st, L"读取右键菜单状态失败：" + res.error());
                return;
            }
            st.summaries = summarize_shell_menu(*res, st.items);
            fill_menu_list(st);
            std::size_t healthy = 0;
            std::size_t broken = 0;
            std::size_t absent = 0;
            for (const auto &s : st.summaries) {
                if (s.healthy())
                    ++healthy;
                else if (s.broken > 0)
                    ++broken;
                else
                    ++absent;
            }
            set_status(st, std::format(L"右键菜单状态：{}/{} 项已安装完好，{} "
                                       L"项需修复，{} 项未安装",
                               healthy, st.summaries.size(), broken, absent));
        }

        void show_summary_detail(ui_state &st, int index) {
            if (index < 0 || static_cast<size_t>(index) >= st.summaries.size())
                return;
            const shell_menu_summary &s =
                st.summaries[static_cast<size_t>(index)];
            std::wstring text = std::format(L"菜单项：{}\n", s.label);
            text += std::format(L"动词：{}\n", s.verb);
            text += std::format(L"右键对象：{}\n", s.targets);
            text += std::format(L"状态：{}\n", s.status);
            text += std::format(
                L"注册表键：完好 {} / 损坏 {} / 未安装 {}（共 {}）\n", s.ok,
                s.broken, s.absent, s.total);
            if (!s.detail.empty()) text += L"详情：\n" + s.detail + L"\n";
            show_text_detail_dialog(
                st.hwnd, st.font, st.dpi, L"右键菜单项详情", text);
        }

        void run_menu_action(ui_state &st, int index, bool add_mode) {
            if (index < 0 || static_cast<size_t>(index) >= st.items.size())
                return;
            const std::wstring label =
                st.items[static_cast<size_t>(index)].label;
            shell_menu_options opts;
            opts.items = {st.items[static_cast<size_t>(index)]};
            auto res = apply_shell_menu(
                add_mode ? shell_menu_action::add : shell_menu_action::remove,
                opts);
            if (!res) {
                set_status(
                    st, std::format(L"「{}」操作失败：{}", label, res.error()));
                ::MessageBoxW(st.hwnd, res.error().c_str(),
                    add_mode ? L"添加/修复失败" : L"移除失败",
                    MB_OK | MB_ICONERROR);
                return;
            }
            const std::wstring summary = action_counts(*res, add_mode);
            refresh_menu_status(st);
            set_status(st, std::format(L"「{}」{}完成：{}", label,
                               add_mode ? L"添加/修复" : L"移除", summary));
        }

        void run_all_menu_action(ui_state &st, bool add_mode) {
            const shell_menu_options opts;
            auto res = apply_shell_menu(
                add_mode ? shell_menu_action::add : shell_menu_action::remove,
                opts);
            if (!res) {
                set_status(st, std::format(L"操作失败：{}", res.error()));
                ::MessageBoxW(st.hwnd, res.error().c_str(),
                    add_mode ? L"全部添加/修复失败" : L"全部移除失败",
                    MB_OK | MB_ICONERROR);
                return;
            }
            const std::wstring summary = action_counts(*res, add_mode);
            refresh_menu_status(st);
            set_status(st, std::format(L"全部{}完成：{}",
                               add_mode ? L"添加/修复" : L"移除", summary));
        }

        std::wstring pick_file(
            ui_state &st, const wchar_t *title, const wchar_t *filter) {
            wchar_t buf[1024] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = st.hwnd;
            ofn.lpstrFile = buf;
            ofn.nMaxFile = 1024;
            ofn.lpstrFilter = filter;
            ofn.nFilterIndex = 1;
            ofn.lpstrTitle = title;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                        OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
            if (!::GetOpenFileNameW(&ofn)) return {};
            return buf;
        }

        std::wstring pick_folder(ui_state &st, const wchar_t *title) {
            BROWSEINFOW bi{};
            bi.hwndOwner = st.hwnd;
            bi.lpszTitle = title;
            bi.ulFlags =
                BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
            LPITEMIDLIST pidl = ::SHBrowseForFolderW(&bi);
            if (pidl == nullptr) return {};
            wchar_t buf[1024] = {};
            const bool ok = ::SHGetPathFromIDListW(pidl, buf) != FALSE;
            ::ILFree(pidl);
            return ok ? std::wstring(buf) : std::wstring();
        }

        // 子界面返回非 0 表示窗口类注册或建窗失败，它的消息循环从未跑过，
        // 主窗口只是短暂地被禁用又恢复——必须把「没打开成」说出来，
        // 否则用户以为点了没反应。
        void report_sub_failure(ui_state &st, const std::wstring &what) {
            const std::wstring text =
                what +
                L"窗口创建失败（系统桌面资源可能不足），本次未能打开子界面；"
                L"请关闭部分窗口后重试。";
            ::MessageBoxW(
                st.hwnd, text.c_str(), L"打开子界面失败", MB_OK | MB_ICONERROR);
            set_status(st, text);
        }

        // 子界面（占用查询 / 监控窗口）运行期间禁用主窗口，避免主窗口
        // 先关闭导致嵌套消息循环吞掉 WM_QUIT 后外层循环挂住。
        // 失败提示集中在这里，调用方拿到非 0 后只需别再覆盖状态栏。
        template <typename Fn>
        int run_sub_interface(ui_state &st, const wchar_t *what, Fn &&fn) {
            ::EnableWindow(st.hwnd, FALSE);
            const int rc = fn();
            ::EnableWindow(st.hwnd, TRUE);
            ::SetForegroundWindow(st.hwnd);
            if (rc != 0) report_sub_failure(st, what);
            return rc;
        }

        std::wstring help_text() {
            return L"空参数运行（本界面）\n"
                   L"  fwcli.exe 不带参数打开主界面：快捷调用占用查询/文件监控"
                   L"窗口与右键菜单分项管理。\n"
                   L"\n"
                   L"命令行子命令\n"
                   L"  fwcli users [<文件|目录>] [--json | --interface]\n"
                   L"  fwcli manage <add|remove|status> [--json]\n"
                   L"  fwcli monitor [--pid <pid> | --path <文件|目录> | "
                   L"--launch <exe|lnk> | --existing <exe|lnk>] [选项] "
                   L"[--interface]\n"
                   L"\n"
                   L"users 选项\n"
                   L"  --json                 以 JSON 输出\n"
                   L"  --interface / --gui    打开占用查询窗口（路径可省略；"
                   L"可浏览选择文件/文件夹、查看详情、终止占用进程）\n"
                   L"\n"
                   L"manage 动作\n"
                   L"  add                    "
                   L"安装或修复四项右键菜单：查看占用、"
                   L"监控文件访问（文件/文件夹/盘符）、启动并监视文件访问、"
                   L"监视现有进程文件访问（可执行文件/快捷方式）\n"
                   L"  remove                 移除这四项右键菜单\n"
                   L"  status                 查看菜单项安装状态（ok/broken/"
                   L"absent）\n"
                   L"  --json                 以 JSON 输出\n"
                   L"\n"
                   L"monitor 选项\n"
                   L"  --pid <pid>            监控指定进程及其子进程\n"
                   L"  --path <文件|目录>     "
                   L"监控触及该路径（目录含整棵子树）的"
                   L"所有进程文件操作\n"
                   L"  --launch <exe|lnk>     "
                   L"以挂起方式启动程序（支持快捷方式），"
                   L"先建 ETW 会话再恢复运行并监控进程树\n"
                   L"  --existing <exe|lnk>   "
                   L"监控正在运行的同名进程（所有匹配实例"
                   L"都作为根进程）\n"
                   L"  --duration <ms>        单次模式监控时长（默认 2000）；"
                   L"配合 --follow 为到时停止\n"
                   L"  --follow / --continuous 持续监控直到 Ctrl+C 或 "
                   L"--duration 到期\n"
                   L"  --interval <ms>        持续模式快照间隔（默认 1000，"
                   L"0 为不打印周期快照）\n"
                   L"  --events               输出事件明细\n"
                   L"  --paths                输出每个进程触及的路径列表\n"
                   L"  --no-children          只监控目标进程本身\n"
                   L"  --json                 以 JSON 输出（持续模式为 "
                   L"NDJSON）\n"
                   L"  --interface / --gui    打开监控窗口（事件、路径两个"
                   L"选项卡；可与 --pid/--path/--launch/--existing 组合）\n"
                   L"\n"
                   L"说明\n"
                   L"  - fwcli.exe 带管理员清单，启动时会请求管理员权限。\n"
                   L"  - ETW 内核会话需要管理员权限；右键菜单写在 "
                   L"HKCU\\Software\\Classes，仅对当前用户生效。\n"
                   L"  - Windows 11 上经典右键菜单项位于「显示更多选项」"
                   L"（Shift+F10）二级菜单。\n"
                   L"  - 更详细说明见仓库 docs/usage.md。";
        }

        void build_hint_text(ui_state &st) {
            const std::wstring exe = current_exe_path();
            const std::wstring text =
                std::format(L"当前权限：{}    程序路径：{}\n",
                    is_elevated() ? L"管理员" : L"普通用户",
                    exe.empty() ? L"-" : exe) +
                L"• 快捷操作：选择文件/文件夹后会打开独立的占用查询或文件监控"
                L"窗口；关闭子窗口后回到本界面。\n"
                L"• 右键菜单管理：每行对应一个菜单项（各含 2~3 条注册表键）。"
                L"选中行后可单独「添加/修复所选」或「移除所选」；损坏项点"
                L"添加/修复即可修正。\n"
                L"• 菜单写入当前用户（HKCU\\Software\\Classes），仅对当前 "
                L"Windows 账号生效；Windows 11 位于「显示更多选项」。";
            // 多行 EDIT 只认 CRLF，裸 \n 会被吞掉整段连成一行，必须归一化。
            ::SetWindowTextW(st.hint, to_crlf(text).c_str());
        }

        void layout_columns(ui_state &st, int width) {
            const int label_w = scale(st, 140);
            const int targets_w = scale(st, 150);
            const int status_w = scale(st, 160);
            int detail_w =
                width - label_w - targets_w - status_w - scale(st, 24);
            if (detail_w < scale(st, 200)) detail_w = scale(st, 200);
            ListView_SetColumnWidth(st.menu_list, 0, label_w);
            ListView_SetColumnWidth(st.menu_list, 1, targets_w);
            ListView_SetColumnWidth(st.menu_list, 2, status_w);
            ListView_SetColumnWidth(st.menu_list, 3, detail_w);
        }

        void layout_children(ui_state &st, int client_w, int client_h) {
            const int margin = scale(st, 12);
            const int gap = scale(st, 8);
            const int row_h = scale(st, 28);
            const int label_h = scale(st, 20);

            int y = margin;
            ::MoveWindow(st.quick_label, margin, y, client_w - margin * 2,
                label_h, TRUE);
            y += label_h + scale(st, 4);

            const int btn_w = (client_w - margin * 2 - gap * 3) / 4;
            const int fw = client_w - margin * 2;
            auto place4 = [&](int row_y, HWND a, HWND b, HWND c, HWND d) {
                ::MoveWindow(a, margin, row_y, btn_w, row_h, TRUE);
                ::MoveWindow(
                    b, margin + (btn_w + gap), row_y, btn_w, row_h, TRUE);
                ::MoveWindow(
                    c, margin + (btn_w + gap) * 2, row_y, btn_w, row_h, TRUE);
                ::MoveWindow(d, margin + (btn_w + gap) * 3, row_y,
                    fw - (btn_w + gap) * 3, row_h, TRUE);
            };
            place4(y, st.query_file, st.query_dir, st.monitor_file_path,
                st.monitor_dir_path);
            y += row_h + gap;
            place4(y, st.monitor_launch, st.monitor_existing, st.monitor_open,
                st.help);
            y += row_h + gap + scale(st, 4);

            // 右键菜单标题行：左侧标题，右侧三个按钮。
            const int small_btn_w = scale(st, 120);
            const int refresh_w = scale(st, 110);
            ::MoveWindow(st.menu_label, margin, y, scale(st, 220), row_h, TRUE);
            int rx = client_w - margin - small_btn_w * 2 - refresh_w - gap * 2;
            ::MoveWindow(st.menu_refresh, rx, y, refresh_w, row_h, TRUE);
            rx += refresh_w + gap;
            ::MoveWindow(st.menu_add_all, rx, y, small_btn_w, row_h, TRUE);
            rx += small_btn_w + gap;
            ::MoveWindow(st.menu_remove_all, rx, y, small_btn_w, row_h, TRUE);
            y += row_h + gap;

            const int list_top = y;

            // 底部固定区域：状态栏 → 提示框 → 提示标题 → 所选操作行。
            const int status_h = scale(st, 24);
            const int status_y = client_h - margin - status_h;
            // 提示文本归一化成 CRLF 后共 4 个逻辑行，其中「右键菜单管理」一条
            // 在默认窗口宽度下会折成两行，按 6 行留高，避免露出滚动条。
            const int hint_h = scale(st, 116);
            const int hint_y = status_y - gap - hint_h;
            const int hint_label_y = hint_y - label_h - scale(st, 2);
            const int sel_row_y = hint_label_y - gap - row_h;
            const int list_h = sel_row_y - gap - list_top;

            ::MoveWindow(st.menu_list, margin, list_top, fw,
                list_h > scale(st, 80) ? list_h : scale(st, 80), TRUE);

            const int sel_btn_w = scale(st, 130);
            ::MoveWindow(
                st.menu_add_sel, margin, sel_row_y, sel_btn_w, row_h, TRUE);
            ::MoveWindow(st.menu_remove_sel, margin + sel_btn_w + gap,
                sel_row_y, sel_btn_w, row_h, TRUE);

            ::MoveWindow(st.hint_label, margin, hint_label_y,
                client_w - margin * 2, label_h, TRUE);
            ::MoveWindow(st.hint, margin, hint_y, fw, hint_h, TRUE);
            ::MoveWindow(st.status, margin, status_y, fw, status_h, TRUE);

            RECT rc{};
            ::GetClientRect(st.menu_list, &rc);
            layout_columns(st, rc.right - rc.left);
        }

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst) {
            return ::CreateWindowExW(ex_style, cls, text,
                WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst,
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

        void on_shortcut(ui_state &st, int id) {
            const wchar_t *all_filter = L"所有文件 (*.*)\0*.*\0";
            const wchar_t *target_filter =
                L"程序或快捷方式 (*.exe;*.lnk)\0*.exe;*.lnk\0"
                L"所有文件 (*.*)\0*.*\0";
            std::wstring path;
            monitor_ui_options ui;
            switch (id) {
            case ID_MAIN_QUERY_FILE:
                path = pick_file(st, L"选择要查询占用的文件", all_filter);
                if (path.empty()) return;
                set_status(st, L"正在打开占用查询窗口…");
                if (run_sub_interface(st, L"占用查询", [&] {
                        return run_users_interface(path);
                    }) == 0)
                    set_status(st, L"占用查询窗口已关闭");
                return;
            case ID_MAIN_QUERY_DIR:
                path = pick_folder(st, L"选择要查询占用的文件夹");
                if (path.empty()) return;
                set_status(st, L"正在打开占用查询窗口…");
                if (run_sub_interface(st, L"占用查询", [&] {
                        return run_users_interface(path);
                    }) == 0)
                    set_status(st, L"占用查询窗口已关闭");
                return;
            case ID_MAIN_MONITOR_FILE_PATH:
                path = pick_file(st, L"选择要监控的文件", all_filter);
                if (path.empty()) return;
                ui.path_filter = absolute_path(path);
                ui.path_is_dir = false;
                break;
            case ID_MAIN_MONITOR_DIR_PATH:
                path = pick_folder(st, L"选择要监控的文件夹");
                if (path.empty()) return;
                ui.path_filter = absolute_path(path);
                ui.path_is_dir = true;
                break;
            case ID_MAIN_MONITOR_LAUNCH:
                path = pick_file(
                    st, L"选择要启动并监视的程序或快捷方式", target_filter);
                if (path.empty()) return;
                ui.launch_path = path;
                break;
            case ID_MAIN_MONITOR_EXISTING: {
                path = pick_file(
                    st, L"选择要监视的现有程序或快捷方式", target_filter);
                if (path.empty()) return;
                auto pids = find_running_processes(path);
                if (!pids) {
                    ::MessageBoxW(st.hwnd, pids.error().c_str(),
                        L"查找运行中进程失败", MB_OK | MB_ICONERROR);
                    set_status(st, L"查找运行中进程失败：" + pids.error());
                    return;
                }
                if (pids->empty()) {
                    const std::wstring msg = L"没有正在运行的进程：" + path;
                    ::MessageBoxW(st.hwnd, msg.c_str(), L"监视现有进程",
                        MB_OK | MB_ICONINFORMATION);
                    set_status(st, msg);
                    return;
                }
                ui.has_pid = true;
                ui.initial_pid = (*pids)[0];
                ui.extra_roots.assign(pids->begin() + 1, pids->end());
                break;
            }
            case ID_MAIN_MONITOR_OPEN:
                break;
            default:
                return;
            }
            set_status(st, L"正在打开文件监控窗口…");
            if (run_sub_interface(st, L"文件监控", [&] {
                    return run_monitor_interface(ui);
                }) == 0)
                set_status(st, L"文件监控窗口已关闭");
        }

        LRESULT CALLBACK main_wnd_proc(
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

                state->quick_label = make_child(hwnd, L"STATIC", L"快捷操作",
                    SS_LEFT, 0, ID_MAIN_QUICK_LABEL, inst);
                state->query_file = make_child(hwnd, L"BUTTON",
                    L"查询文件占用...", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_QUERY_FILE, inst);
                state->query_dir =
                    make_child(hwnd, L"BUTTON", L"查询文件夹占用...",
                        WS_TABSTOP | BS_PUSHBUTTON, 0, ID_MAIN_QUERY_DIR, inst);
                state->monitor_file_path = make_child(hwnd, L"BUTTON",
                    L"监控文件路径...", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MONITOR_FILE_PATH, inst);
                state->monitor_dir_path = make_child(hwnd, L"BUTTON",
                    L"监控文件夹路径...", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MONITOR_DIR_PATH, inst);
                state->monitor_launch = make_child(hwnd, L"BUTTON",
                    L"启动并监视...", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MONITOR_LAUNCH, inst);
                state->monitor_existing = make_child(hwnd, L"BUTTON",
                    L"监视现有进程...", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MONITOR_EXISTING, inst);
                state->monitor_open = make_child(hwnd, L"BUTTON",
                    L"打开监控界面", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MONITOR_OPEN, inst);
                state->help = make_child(hwnd, L"BUTTON", L"查看帮助...",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, ID_MAIN_HELP, inst);

                state->menu_label =
                    make_child(hwnd, L"STATIC", L"右键菜单管理（分项）",
                        SS_LEFT | SS_CENTERIMAGE, 0, ID_MAIN_MENU_LABEL, inst);
                state->menu_refresh = make_child(hwnd, L"BUTTON",
                    L"刷新状态(F5)", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MENU_REFRESH, inst);
                state->menu_add_all = make_child(hwnd, L"BUTTON",
                    L"全部添加/修复", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MENU_ADD_ALL, inst);
                state->menu_remove_all = make_child(hwnd, L"BUTTON",
                    L"全部移除", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MENU_REMOVE_ALL, inst);
                state->menu_list = make_child(hwnd, WC_LISTVIEWW, L"",
                    WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                    WS_EX_CLIENTEDGE, ID_MAIN_MENU_LIST, inst);
                ListView_SetExtendedListViewStyle(
                    state->menu_list, LVS_EX_FULLROWSELECT |
                                          LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
                const wchar_t *cols[] = {
                    L"菜单项", L"右键对象", L"状态", L"详情"};
                const int widths[] = {140, 150, 160, 420};
                for (int i = 0; i < 4; ++i)
                    add_list_column(
                        state->menu_list, i, cols[i], scale(*state, widths[i]));

                state->menu_add_sel = make_child(hwnd, L"BUTTON",
                    L"添加/修复所选", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MENU_ADD_SEL, inst);
                state->menu_remove_sel = make_child(hwnd, L"BUTTON",
                    L"移除所选", WS_TABSTOP | BS_PUSHBUTTON, 0,
                    ID_MAIN_MENU_REMOVE_SEL, inst);

                state->hint_label = make_child(hwnd, L"STATIC", L"用户提示",
                    SS_LEFT, 0, ID_MAIN_HINT_LABEL, inst);
                state->hint = make_child(hwnd, L"EDIT", L"",
                    WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                        ES_AUTOVSCROLL,
                    WS_EX_CLIENTEDGE, ID_MAIN_HINT, inst);
                state->status = make_child(hwnd, L"STATIC", L"",
                    SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0,
                    ID_MAIN_STATUS, inst);

                if (state->font != nullptr) {
                    HWND controls[] = {state->quick_label, state->query_file,
                        state->query_dir, state->monitor_file_path,
                        state->monitor_dir_path, state->monitor_launch,
                        state->monitor_existing, state->monitor_open,
                        state->help, state->menu_label, state->menu_refresh,
                        state->menu_add_all, state->menu_remove_all,
                        state->menu_list, state->menu_add_sel,
                        state->menu_remove_sel, state->hint_label, state->hint,
                        state->status};
                    for (HWND c : controls) {
                        ::SendMessageW(c, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                    HWND header = ListView_GetHeader(state->menu_list);
                    if (header != nullptr) {
                        ::SendMessageW(header, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                }
                build_hint_text(*state);
                refresh_menu_status(*state);
                return 0;
            }
            case WM_SIZE:
                if (st != nullptr)
                    layout_children(*st, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_GETMINMAXINFO:
                if (st != nullptr) {
                    auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
                    mmi->ptMinTrackSize.x = scale(*st, 860);
                    mmi->ptMinTrackSize.y = scale(*st, 620);
                }
                return 0;
            case WM_CTLCOLORSTATIC: {
                auto *hdc = reinterpret_cast<HDC>(wParam);
                if (st != nullptr &&
                    reinterpret_cast<HWND>(lParam) == st->hint) {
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
                const int id = LOWORD(wParam);
                switch (id) {
                case ID_MAIN_QUERY_FILE:
                case ID_MAIN_QUERY_DIR:
                case ID_MAIN_MONITOR_FILE_PATH:
                case ID_MAIN_MONITOR_DIR_PATH:
                case ID_MAIN_MONITOR_LAUNCH:
                case ID_MAIN_MONITOR_EXISTING:
                case ID_MAIN_MONITOR_OPEN:
                    on_shortcut(*st, id);
                    return 0;
                case ID_MAIN_HELP:
                    show_text_detail_dialog(
                        st->hwnd, st->font, st->dpi, L"帮助", help_text());
                    return 0;
                case ID_MAIN_MENU_REFRESH:
                    refresh_menu_status(*st);
                    return 0;
                case ID_MAIN_MENU_ADD_ALL:
                    run_all_menu_action(*st, true);
                    return 0;
                case ID_MAIN_MENU_REMOVE_ALL:
                    run_all_menu_action(*st, false);
                    return 0;
                case ID_MAIN_MENU_ADD_SEL:
                    run_menu_action(*st, selected_index(*st), true);
                    return 0;
                case ID_MAIN_MENU_REMOVE_SEL:
                    run_menu_action(*st, selected_index(*st), false);
                    return 0;
                default:
                    break;
                }
                break;
            }
            case WM_NOTIFY: {
                if (st == nullptr) break;
                auto *nm = reinterpret_cast<NMHDR *>(lParam);
                if (nm->hwndFrom == st->menu_list &&
                    nm->code == LVN_ITEMCHANGED) {
                    update_controls(*st);
                    return 0;
                }
                if (nm->hwndFrom == st->menu_list && nm->code == NM_DBLCLK) {
                    auto *act = reinterpret_cast<NMITEMACTIVATE *>(lParam);
                    if (act->iItem >= 0) {
                        show_summary_detail(*st, act->iItem);
                        return 0;
                    }
                }
                break;
            }
            case WM_CLOSE:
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

    int run_main_interface() {
        ::SetProcessDPIAware();
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
        ::InitCommonControlsEx(&icc);

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = main_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        wc.lpszClassName = L"FwMainInterface";
        if (::RegisterClassExW(&wc) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ui_state st;
        st.dpi = ::GetDpiForSystem();
        if (st.dpi == 0) st.dpi = 96;
        st.items = default_shell_menu_items();

        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (::SystemParametersInfoW(
                SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            st.font = ::CreateFontIndirectW(&ncm.lfMessageFont);

        const int w = scale(st, 960);
        const int h = scale(st, 700);
        RECT work{};
        ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int x = work.left + ((work.right - work.left) - w) / 2;
        const int y = work.top + ((work.bottom - work.top) - h) / 2;
        st.hwnd = ::CreateWindowExW(0, wc.lpszClassName, L"filewatcher 主界面",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr,
            wc.hInstance, &st);
        if (st.hwnd == nullptr) {
            if (st.font != nullptr) ::DeleteObject(st.font);
            if (SUCCEEDED(co)) ::CoUninitialize();
            return 1;
        }

        ACCEL acc[1]{};
        acc[0].fVirt = FVIRTKEY;
        acc[0].key = VK_F5;
        acc[0].cmd = ID_MAIN_MENU_REFRESH;
        HACCEL accel = ::CreateAcceleratorTableW(acc, 1);

        ::ShowWindow(st.hwnd, SW_SHOWNORMAL);
        ::UpdateWindow(st.hwnd);

        MSG msg{};
        while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (accel == nullptr ||
                !::TranslateAcceleratorW(st.hwnd, accel, &msg)) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }
        }
        if (accel != nullptr) ::DestroyAcceleratorTable(accel);
        if (st.font != nullptr) ::DeleteObject(st.font);
        if (SUCCEEDED(co)) ::CoUninitialize();
        return 0;
    }

} // namespace fw
