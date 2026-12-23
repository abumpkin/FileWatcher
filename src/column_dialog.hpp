#pragma once

#include "monitor_columns.hpp"

#include <Windows.h>

#include <string>
#include <vector>

namespace fw {

    // 弹出「编辑列」模态窗口：列出全部列（含当前隐藏的列），勾选显示哪些列，
    // 可一键恢复默认列布局。names 按逻辑列 id 排列。
    // 用户点「确定」后把修改写回 prefs 并返回 true；取消或关闭返回 false。
    bool show_column_dialog(HWND owner, HFONT font, UINT dpi,
        const std::wstring &title, const std::vector<std::wstring> &names,
        columns::table_prefs &prefs, const columns::table_prefs &defaults);

} // namespace fw
