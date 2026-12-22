#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fw {

    struct monitor_ui_options {
        bool has_pid = false;
        std::uint32_t initial_pid = 0;
        bool track_children = true;
        // 大于 0 时，开始监控后经过这么多毫秒自动停止。
        unsigned long auto_stop_ms = 0;
        // 非空时进入路径监控模式（界面禁用 PID 输入，按该路径过滤）。
        std::wstring path_filter;
        bool path_is_dir = false;
        // 与 initial_pid 一起作为根进程组（--existing 匹配到多个进程时）。
        std::vector<std::uint32_t> extra_roots;
        // 非空时首次自动启动会以挂起方式创建该进程（可执行文件或 .lnk），
        // 先启动 ETW 会话再恢复运行；启动后清空，后续按钮按 PID 模式工作。
        std::wstring launch_path;
    };

    // 打开 ETW 进程树监控的 Win32 窗口，用「事件」「路径」两个选项卡
    // 分离展示实时事件明细和各进程触及过的路径。initial_pid 存在时（或
    // 路径/启动模式）会自动开始监控，否则等待用户在界面里输入 PID。
    // 阻塞直到窗口关闭，正常关闭返回 0，窗口创建失败返回 1。
    // 需要在有桌面会话的交互式进程里调用。
    int run_monitor_interface(const monitor_ui_options &options);

} // namespace fw
