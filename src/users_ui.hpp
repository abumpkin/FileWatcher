#pragma once

#include <string>

namespace fw {

    // 用 Win32 桌面窗口显示 path（文件或目录）的占用进程，允许选中占用
    // 进程并终止它。initial_path 为空时只打开窗口、不立即查询，等待用户
    // 在界面里选择文件或文件夹。阻塞直到窗口关闭，正常关闭返回 0，窗口
    // 创建失败返回 1。需要在有桌面会话的交互式进程里调用。
    int run_users_interface(const std::wstring &initial_path);

} // namespace fw
