#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>
#include <windows.h>

namespace fw {

    // 右键菜单 / --launch / --existing 的目标解析结果。
    // 普通可执行文件原样返回（路径规范化为全路径）；.lnk 快捷方式解析出
    // 目标可执行文件、参数与起始目录。
    struct resolved_target {
        std::wstring exe_path;
        std::wstring arguments;
        std::wstring working_dir;
    };

    // 相对路径 → 全路径（失败时原样返回）；不要求路径存在。
    [[nodiscard]] std::wstring absolute_path(const std::wstring &path);

    [[nodiscard]] std::expected<resolved_target, std::wstring>
    resolve_launch_target(const std::wstring &path);

    // 以 CREATE_SUSPENDED 启动目标进程，便于调用方先启动 ETW 会话
    // 再调用 resume()，避免漏掉进程早期的文件操作。
    // 析构时若尚未 resume() 会终止该进程；resume() 之后析构只关闭句柄。
    struct suspended_process {
        HANDLE process = nullptr;
        HANDLE thread = nullptr;
        std::uint32_t pid = 0;
        bool resumed = false;

        suspended_process() = default;
        suspended_process(suspended_process &&other) noexcept;
        suspended_process &operator=(suspended_process &&other) noexcept;
        suspended_process(const suspended_process &) = delete;
        suspended_process &operator=(const suspended_process &) = delete;
        ~suspended_process();

        [[nodiscard]] std::expected<void, std::wstring> resume();
        void terminate() noexcept;

        private:
        void cleanup() noexcept;
    };

    // new_console 为 true 时用 CREATE_NEW_CONSOLE（控制台程序会在新窗口
    // 运行），false 时不新建控制台（适合测试或由界面启动）。
    [[nodiscard]] std::expected<suspended_process, std::wstring>
    create_suspended_process(const std::wstring &path, bool new_console = true);

    // 查找当前正在运行、映像路径与目标（支持 .lnk）一致的其他进程
    // （排除当前进程本身），按 PID 升序返回，可能为空。
    [[nodiscard]] std::expected<std::vector<std::uint32_t>, std::wstring>
    find_running_processes(const std::wstring &path);

    // 路径是否存在且为目录；不存在或失败返回 false。
    [[nodiscard]] bool is_directory_path(const std::wstring &path);

} // namespace fw
