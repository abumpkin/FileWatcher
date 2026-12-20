#pragma once

#include <cstdint>
#include <string>
#include <windows.h>

namespace fw {

    // 当前进程是否以提升权限（管理员）运行。
    bool is_elevated() noexcept;

    // NT 设备路径（\Device\HarddiskVolume3\a\b.txt）→ 盘符路径（C:\a\b.txt）。
    // 映射不到时原样返回。
    std::wstring nt_to_dos_path(const std::wstring &nt_path);

    // 盘符/绝对路径 → NT 设备路径。映射不到时返回空串。
    std::wstring dos_to_nt_path(const std::wstring &path);

    // 取进程映像全路径；权限不足或进程不存在时返回空串。
    std::wstring process_image_path(std::uint32_t pid) noexcept;

} // namespace fw
