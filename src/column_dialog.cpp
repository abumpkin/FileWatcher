#include "column_dialog.hpp"

#include <commctrl.h>

#include <utility>

namespace fw {
    namespace {

        constexpr int kColDialogList = 5001;
        constexpr int kColDialogReset = 5002;

        struct column_dialog_state {
            HWND hwnd = nullptr;
            HWND hint = nullptr;
            HWND list = nullptr;
            HWND ok = nullptr;
            HWND cancel = nullptr;
            HWND reset = nullptr;
            HFONT font = nullptr;
            UINT dpi = 96;
            const std::vector<std::wstring> *names = nullptr;
            const columns::table_prefs *defaults = nullptr;
            columns::table_prefs prefs;
            bool accepted = false;
        };

        int dialog_scale(const column_dialog_state &d, int value) {
            return ::MulDiv(value, static_cast<int>(d.dpi), 96);
        }

        void layout_dialog(column_dialog_state &d, int width, int height) {
            const int margin = dialog_scale(d, 12);
            const int gap = dialog_scale(d, 8);
            const int row_h = dialog_scale(d, 24);
            const int btn_w = dialog_scale(d, 96);
            const int btn_h = dialog_scale(d, 28);
            const int hint_y = margin;
            ::MoveWindow(
                d.hint, margin, hint_y, width - margin * 2, row_h, TRUE);
            const int btn_y = height - margin - btn_h;
            const int list_y = hint_y + row_h + gap;
            const int list_h = btn_y - gap - list_y;
            ::MoveWindow(d.list, margin, list_y, width - margin * 2,
                list_h > 0 ? list_h : 0, TRUE);
            ::MoveWindow(d.reset, margin, btn_y, btn_w + dialog_scale(d, 16),
                btn_h, TRUE);
            ::MoveWindow(
                d.cancel, width - margin - btn_w, btn_y, btn_w, btn_h, TRUE);
            ::MoveWindow(d.ok, width - margin - btn_w * 2 - gap, btn_y, btn_w,
                btn_h, TRUE);
            RECT rc{};
            ::GetClientRect(d.list, &rc);
            if (rc.right > 0) {
                ListView_SetColumnWidth(
                    d.list, 0, rc.right - dialog_scale(d, 24));
            }
        }

        void fill_list(column_dialog_state &d) {
            if (d.list == nullptr || d.names == nullptr) return;
            ::SendMessageW(d.list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(d.list);
            const int count = static_cast<int>(d.prefs.order.size());
            for (int row = 0; row < count; ++row) {
                const int id = d.prefs.order[static_cast<size_t>(row)];
                if (id < 0 || static_cast<size_t>(id) >= d.names->size())
                    continue;
                const std::wstring &name = (*d.names)[static_cast<size_t>(id)];
                LVITEMW item{};
                item.mask = LVIF_TEXT | LVIF_PARAM;
                item.iItem = row;
                item.iSubItem = 0;
                item.pszText = const_cast<LPWSTR>(name.c_str());
                item.lParam = static_cast<LPARAM>(id);
                ListView_InsertItem(d.list, &item);
                const bool vis =
                    id < static_cast<int>(d.prefs.visible.size()) &&
                    d.prefs.visible[static_cast<size_t>(id)];
                ListView_SetCheckState(d.list, row, vis ? TRUE : FALSE);
            }
            ::SendMessageW(d.list, WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(d.list, nullptr, TRUE);
        }

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst) {
            return ::CreateWindowExW(ex_style, cls, text,
                WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst,
                nullptr);
        }

        LRESULT CALLBACK column_dialog_wnd_proc(
            HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
            auto *d = reinterpret_cast<column_dialog_state *>(
                ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
            case WM_NCCREATE: {
                auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
                auto *state =
                    static_cast<column_dialog_state *>(cs->lpCreateParams);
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
                    static_cast<column_dialog_state *>(cs->lpCreateParams);
                if (state == nullptr) return -1;
                HINSTANCE inst = cs->hInstance;
                state->hint = make_child(hwnd, L"STATIC",
                    L"勾选要显示的列；列顺序可在主窗口拖动列头调整",
                    SS_LEFT | SS_CENTERIMAGE, 0, 0, inst);
                state->list = make_child(hwnd, WC_LISTVIEWW, L"",
                    WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT | LVS_SINGLESEL |
                        LVS_SHOWSELALWAYS,
                    WS_EX_CLIENTEDGE, kColDialogList, inst);
                ListView_SetExtendedListViewStyle(
                    state->list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                     LVS_EX_DOUBLEBUFFER);
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
                col.pszText = const_cast<LPWSTR>(L"列名");
                col.cx = 260;
                col.iSubItem = 0;
                ListView_InsertColumn(state->list, 0, &col);
                state->ok = make_child(hwnd, L"BUTTON", L"确定",
                    WS_TABSTOP | BS_DEFPUSHBUTTON, 0, IDOK, inst);
                state->cancel = make_child(hwnd, L"BUTTON", L"取消",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, IDCANCEL, inst);
                state->reset = make_child(hwnd, L"BUTTON", L"恢复默认",
                    WS_TABSTOP | BS_PUSHBUTTON, 0, kColDialogReset, inst);
                if (state->font != nullptr) {
                    HWND controls[] = {state->hint, state->list, state->ok,
                        state->cancel, state->reset};
                    for (HWND c : controls) {
                        ::SendMessageW(c, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                    }
                    HWND header = ListView_GetHeader(state->list);
                    if (header != nullptr)
                        ::SendMessageW(header, WM_SETFONT,
                            reinterpret_cast<WPARAM>(state->font), TRUE);
                }
                fill_list(*state);
                RECT rc{};
                ::GetClientRect(hwnd, &rc);
                layout_dialog(*state, rc.right, rc.bottom);
                return 0;
            }
            case WM_SIZE:
                if (d != nullptr)
                    layout_dialog(*d, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_COMMAND: {
                if (d == nullptr) break;
                const int id = LOWORD(wParam);
                if (id == IDOK) {
                    int checked = 0;
                    const int count = ListView_GetItemCount(d->list);
                    for (int row = 0; row < count; ++row) {
                        LVITEMW item{};
                        item.mask = LVIF_PARAM;
                        item.iItem = row;
                        if (!ListView_GetItem(d->list, &item)) continue;
                        const int col = static_cast<int>(item.lParam);
                        if (col < 0 ||
                            static_cast<size_t>(col) >= d->prefs.visible.size())
                            continue;
                        const bool vis =
                            ListView_GetCheckState(d->list, row) != FALSE;
                        d->prefs.visible[static_cast<size_t>(col)] = vis;
                        if (vis) ++checked;
                    }
                    if (checked == 0) {
                        ::MessageBoxW(hwnd, L"至少保留一列显示。", L"编辑列",
                            MB_OK | MB_ICONINFORMATION);
                        return 0;
                    }
                    d->accepted = true;
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                if (id == IDCANCEL) {
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                if (id == kColDialogReset) {
                    if (d->defaults != nullptr) {
                        d->prefs = *d->defaults;
                        fill_list(*d);
                    }
                    return 0;
                }
                break;
            }
            case WM_NOTIFY: {
                if (d == nullptr) break;
                auto *nm = reinterpret_cast<NMHDR *>(lParam);
                if (nm->hwndFrom == d->list && nm->code == NM_DBLCLK) {
                    auto *act = reinterpret_cast<NMITEMACTIVATE *>(lParam);
                    if (act->iItem >= 0) {
                        const bool checked = ListView_GetCheckState(
                                                 d->list, act->iItem) != FALSE;
                        ListView_SetCheckState(
                            d->list, act->iItem, checked ? FALSE : TRUE);
                    }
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

    } // namespace

    bool show_column_dialog(HWND owner, HFONT font, UINT dpi,
        const std::wstring &title, const std::vector<std::wstring> &names,
        columns::table_prefs &prefs, const columns::table_prefs &defaults) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = column_dialog_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        wc.lpszClassName = L"FwColumnDialog";
        if (::RegisterClassExW(&wc) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;

        column_dialog_state dlg;
        dlg.font = font;
        dlg.dpi = dpi == 0 ? 96 : dpi;
        dlg.names = &names;
        dlg.defaults = &defaults;
        dlg.prefs = prefs;
        const int w = dialog_scale(dlg, 420);
        const int h = dialog_scale(dlg, 460);
        int x = 0;
        int y = 0;
        RECT anchor{};
        if (owner != nullptr && ::IsWindow(owner) &&
            ::GetWindowRect(owner, &anchor) != FALSE) {
            x = anchor.left + ((anchor.right - anchor.left) - w) / 2;
            y = anchor.top + ((anchor.bottom - anchor.top) - h) / 2;
        }
        else {
            ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &anchor, 0);
            x = anchor.left + ((anchor.right - anchor.left) - w) / 2;
            y = anchor.top + ((anchor.bottom - anchor.top) - h) / 2;
        }
        dlg.hwnd = ::CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
            wc.lpszClassName, title.c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU,
            x, y, w, h, owner, nullptr, wc.hInstance, &dlg);
        if (dlg.hwnd == nullptr) return false;
        const bool disable_owner = owner != nullptr && ::IsWindow(owner);
        if (disable_owner) ::EnableWindow(owner, FALSE);
        ::ShowWindow(dlg.hwnd, SW_SHOW);
        ::SetForegroundWindow(dlg.hwnd);
        ::SetFocus(dlg.list);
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
        if (disable_owner) {
            ::EnableWindow(owner, TRUE);
            ::SetForegroundWindow(owner);
        }
        if (got_quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
        if (dlg.accepted) prefs = std::move(dlg.prefs);
        return dlg.accepted;
    }

} // namespace fw
