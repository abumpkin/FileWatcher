#pragma once

#include <Windows.h>

#include <string>

namespace fw {

    // 弹出只读的多行文本详情窗口（模态：禁用 owner 并跑嵌套消息循环，
    // 阻塞直到窗口关闭；owner 为 nullptr 时居中到桌面）。
    // - 文本换行统一成 Windows 惯例的 CRLF；
    // - 多行 EDIT 按窗口宽度自动折行（无水平滚动条），带垂直滚动条；
    // - 打开时不选中任何文本；
    // - 「复制全部」把整段文本写入剪贴板。
    void show_text_detail_dialog(HWND owner, HFONT font, UINT dpi,
        const std::wstring &title, std::wstring text);

} // namespace fw
