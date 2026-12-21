#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace fw {

    struct file_user {
        std::uint32_t pid = 0;
        std::wstring app_name;     // 进程名（RM 的 strAppName 或映像文件名）
        std::wstring image_path;   // 映像全路径，取不到为空
        std::wstring service_name; // RM 报告的服务短名；非服务为空
        bool is_service = false;
        // 该进程命中的路径（盘符路径）：文件查询是查询的文件；目录查询走
        // 句柄枚举时是目录内命中的文件/子目录；目录查询走 Restart Manager
        // 批量兜底时为空。
        std::vector<std::wstring> matched_paths;
    };

    enum class user_query_backend {
        restart_manager,
        handle_enumeration
    };

    struct file_users_result {
        std::vector<file_user> users;
        user_query_backend backend = user_query_backend::restart_manager;
        bool handle_fallback_used = false;
        std::wstring note; // 兜底未执行/失败原因，可为空
        bool is_directory = false;
        std::size_t files_scanned = 0; // 目录批量兜底时提交查询的文件数
        bool scan_truncated = false;   // 目录内文件超过上限被截断
    };

    struct user_query_options {
        // 非空时查询过程中会周期性检查，为 true 则尽快返回
        // unexpected("查询已取消")。
        const std::atomic<bool> *cancel = nullptr;
        // 目录查询（Restart Manager 批量兜底）最多枚举的文件数。
        std::size_t max_dir_entries = 4000;
    };

    // 查询正在使用 path 的进程。path 可以是文件或目录：
    // - 文件：Restart Manager 为主，管理员身份下句柄枚举兜底；
    // - 目录：管理员身份下做一次系统句柄枚举，按 NT 路径前缀匹配目录本身
    //   及其下任意文件/子目录；非管理员身份下退回对目录内文件分批调用
    //   Restart Manager（受 max_dir_entries 限制）。
    [[nodiscard]] std::expected<file_users_result, std::wstring>
    find_path_users(
        const std::wstring &path, const user_query_options &options = {});

    // 查询正在使用文件 path 的进程（只支持文件）。
    [[nodiscard]] std::expected<file_users_result, std::wstring>
    find_file_users(const std::wstring &path);

} // namespace fw
