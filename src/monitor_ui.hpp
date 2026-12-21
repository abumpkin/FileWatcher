#pragma once

#include <cstdint>

namespace fw {

    struct monitor_ui_options {
        bool has_pid = false;
        std::uint32_t initial_pid = 0;
        bool track_children = true;
        // 大于 0 时，开始监控后经过这么多毫秒自动停止。
        unsigned long auto_stop_ms = 0;
    };

    // 打开 ETW 进程树监控的 Win32 窗口，用「事件」「路径」两个选项卡
    // 分离展示实时事件明细和各进程触及过的路径。initial_pid 存在时会
    // 自动开始监控，否则等待用户在界面里输入 PID。
    // 阻塞直到窗口关闭，正常关闭返回 0，窗口创建失败返回 1。
    // 需要在有桌面会话的交互式进程里调用。
    int run_monitor_interface(const monitor_ui_options &options);

} // namespace fw
