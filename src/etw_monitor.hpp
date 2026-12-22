#pragma once

#include "etw_state.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace fw {

    namespace detail {
        class session_core;
    }

    struct monitor_options {
        bool track_children = true;      // false 时只统计目标进程本身
        std::size_t max_events = 200000; // 事件明细队列上限，超出丢弃最旧的
        // 非空时进入路径监控模式：忽略 root_pid，统计所有进程中触及该
        // 路径（path_is_dir 为 true 时含其下整棵子树）的文件操作。
        std::wstring path_filter;
        bool path_is_dir = false;
        // 额外的根进程（如 --existing 匹配到多个进程）：每个根及其后代
        // 都纳入统计；root_pid 仍作为报告里的主根。
        std::vector<std::uint32_t> extra_roots;
    };

    // 一次 ETW 监控会话（Microsoft-Windows-Kernel-Process +
    // Microsoft-Windows-Kernel-File）。start() 成功即开始采集，之后可以：
    //   - snapshot() 随时取累计统计快照；
    //   - drain_events() 取走事件明细；
    //   - stop() 停止并拿最终报告（幂等；析构也会自动停止）。
    // 非管理员调用 start() 会快速失败并返回带提权提示的 unexpected。
    class monitor_session {
        public:
        monitor_session() = default;
        ~monitor_session();
        monitor_session(monitor_session &&other) noexcept;
        monitor_session &operator=(monitor_session &&other) noexcept;
        monitor_session(const monitor_session &) = delete;
        monitor_session &operator=(const monitor_session &) = delete;

        [[nodiscard]] static std::expected<monitor_session, std::wstring> start(
            std::uint32_t root_pid, const monitor_options &options = {});

        // 当前累计统计（线程安全，可在监控期间随时调用）。
        [[nodiscard]] monitor_report snapshot() const;

        // 取走并清空自上次调用以来累积的事件明细（线程安全）。
        std::vector<monitor_event> drain_events();
        [[nodiscard]] bool has_pending_events() const;

        // 停止会话、排空并返回最终报告（幂等）。
        monitor_report stop();
        [[nodiscard]] bool running() const noexcept;

        private:
        explicit monitor_session(std::unique_ptr<detail::session_core> core);
        std::unique_ptr<detail::session_core> core_;
    };

    // 兼容旧接口：启动、等 duration_ms 毫秒、停止并返回报告。
    // duration_ms 传 0 时按 1000 处理；需要无限期监控请用 monitor_session。
    [[nodiscard]] std::expected<monitor_report, std::wstring>
    monitor_process_tree(std::uint32_t root_pid, unsigned long duration_ms,
        const monitor_options &options = {});

} // namespace fw
