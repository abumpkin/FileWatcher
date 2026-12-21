#include "detail_dialog.hpp"

#include <cstring>
#include <utility>

namespace fw {
    namespace {

        constexpr int kDetailEdit = 3001;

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

        // EDIT 控件与 CF_UNICODETEXT 都按 CRLF 解释换行，先把 \n / \r 归一化。
        std::wstring to_crlf(const std::wstring &text) {
            std::wstring out;
            out.reserve(text.size() + 16);
            for (size_t i = 0; i < text.size(); ++i) {
                const wchar_t c = text[i];
                if (c == L'\r') {
                    if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
                    out += L"\r\n";
                }
                else if (c == L'\n') {
                    out += L"\r\n";
                }
                else {
                    out += c;
                }
            }
            return out;
        }

        void layout_detail_dialog(
            detail_dialog_state &d, int width, int height) {
            const int margin = detail_scale(d, 12);
            const int gap = detail_scale(d, 8);
            const int btn_w = detail_scale(d, 96);
            const int btn_h = detail_scale(d, 28);
            const int btn_y = height - margin - btn_h;
            const int edit_h = btn_y - gap - margin;
            ::MoveWindow(d.edit, margin, margin, width - margin * 2,
                edit_h > 0 ? edit_h : 0, TRUE);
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

        HWND make_child(HWND parent, const wchar_t *cls, const wchar_t *text,
            DWORD style, DWORD ex_style, int id, HINSTANCE inst) {
            return ::CreateWindowExW(ex_style, cls, text,
                WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst,
                nullptr);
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
                // 不带 ES_AUTOHSCROLL / WS_HSCROLL：多行 EDIT 自动按词折行。
                state->edit = make_child(hwnd, L"EDIT", state->text.c_str(),
                    WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                        ES_AUTOVSCROLL | ES_NOHIDESEL,
                    WS_EX_CLIENTEDGE, kDetailEdit, inst);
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

    } // namespace

    void show_text_detail_dialog(HWND owner, HFONT font, UINT dpi,
        const std::wstring &title, std::wstring text) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = detail_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
        wc.lpszClassName = L"FwTextDetailDialog";
        if (::RegisterClassExW(&wc) == 0 &&
            ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return;

        detail_dialog_state dlg;
        dlg.font = font;
        dlg.dpi = dpi == 0 ? 96 : dpi;
        dlg.text = to_crlf(text);
        const int w = detail_scale(dlg, 680);
        const int h = detail_scale(dlg, 480);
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
        if (dlg.hwnd == nullptr) return;
        const bool disable_owner = owner != nullptr && ::IsWindow(owner);
        if (disable_owner) ::EnableWindow(owner, FALSE);
        ::ShowWindow(dlg.hwnd, SW_SHOW);
        ::SetForegroundWindow(dlg.hwnd);
        ::SetFocus(dlg.edit);
        // 默认不选中任何文本：把选区折叠到开头（单行 EDIT 获焦会全选，
        // 多行虽不会，这里统一显式清掉）。
        ::SendMessageW(dlg.edit, EM_SETSEL, 0, 0);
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
    }

} // namespace fw
