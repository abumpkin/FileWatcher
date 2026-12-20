#pragma once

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
    };

    // 查询正在使用 path 的进程。主路径是 Restart Manager（无需提权）；
    // RM 查不到或失败时，退回句柄枚举（NtQuerySystemInformation + 复制句柄）。
    // path 必须是已存在的文件。
    [[nodiscard]] std::expected<file_users_result, std::wstring>
    find_file_users(const std::wstring &path);

} // namespace fw
