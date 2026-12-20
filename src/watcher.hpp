#pragma once

// 占位 API。现在存在的唯一目的，是让 CMake 配置（/utf-8、/Zc:__cplusplus、
// cxx_std_23、Win32 链接）能被真正编译、链接、运行地验证 ——
// 不代表最终接口设计。
//
// 本文件刻意保留中文注释和宽字符串：去掉 /utf-8 后那个宽字符串字面量会在 cp936
// 下 被截断成语法错误（实测 error C2065），所以它同时是一个编码回归的哨兵。

#include <expected>
#include <string>
#include <windows.h>

namespace fw {

    enum class watch_state {
        changed,
        quiet,
        failed
    };

    // 一个目录的变更通知句柄。RAII，但 close() 是显式的 —— 见 CLAUDE.md
    // 「测试必须可终止：显式 close()，不要让测试挂在 watcher 上」。
    class watcher {
        public:
        watcher() = default;
        ~watcher();

        watcher(const watcher &) = delete;
        watcher &operator=(const watcher &) = delete;
        watcher(watcher &&other) noexcept;
        watcher &operator=(watcher &&other) noexcept;

        // subtree=true 时递归监听。失败返回 unexpected，内容是带 Win32
        // 错误码的宽字符串。
        [[nodiscard]] static std::expected<watcher, std::wstring> open(
            const std::wstring &dir, bool subtree);

        // 有界等待：timeout_ms 到点必返回 quiet，不存在无限阻塞的路径。
        watch_state wait(unsigned long timeout_ms) noexcept;

        void close() noexcept;
        [[nodiscard]] HANDLE native() const noexcept {
            return handle_;
        }

        private:
        HANDLE handle_ = nullptr;
    };

} // namespace fw
