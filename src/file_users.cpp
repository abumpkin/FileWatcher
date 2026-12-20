#include "file_users.hpp"

#include "win_util.hpp"

#include <RestartManager.h>
#include <Windows.h>
#include <winternl.h>

#include <format>
#include <unordered_map>
#include <unordered_set>

namespace fw {
    namespace {

        std::wstring base_name(const std::wstring &path) {
            const size_t pos = path.find_last_of(L"\\/");
            return pos == std::wstring::npos ? path : path.substr(pos + 1);
        }

        // ------------------------------------------------------------ Restart
        // Manager

        std::expected<std::vector<file_user>, std::wstring>
        query_restart_manager(const std::wstring &path) {
            DWORD session = 0;
            wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
            DWORD st = ::RmStartSession(&session, 0, key);
            if (st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmStartSession 失败: err={}", st));

            struct end_guard {
                DWORD handle;
                ~end_guard() {
                    ::RmEndSession(handle);
                }
            } guard{session};

            LPCWSTR files[] = {path.c_str()};
            st = ::RmRegisterResources(
                session, 1, files, 0, nullptr, 0, nullptr);
            if (st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmRegisterResources 失败: err={}", st));

            UINT needed = 0;
            UINT count = 0;
            DWORD reasons = 0;
            st = ::RmGetList(session, &needed, &count, nullptr, &reasons);
            if (st == ERROR_SUCCESS && needed == 0)
                return std::vector<file_user>{};
            if (st != ERROR_MORE_DATA && st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmGetList 失败: err={}", st));

            std::vector<file_user> users;
            for (int attempt = 0; attempt < 4; ++attempt) {
                std::vector<RM_PROCESS_INFO> infos(needed);
                count = needed;
                st = ::RmGetList(
                    session, &needed, &count, infos.data(), &reasons);
                if (st == ERROR_MORE_DATA)
                    continue; // 列表在两次调用之间变长了，重试
                if (st != ERROR_SUCCESS)
                    return std::unexpected(
                        std::format(L"RmGetList 失败: err={}", st));
                users.clear();
                for (UINT i = 0; i < count; ++i) {
                    const RM_PROCESS_INFO &info = infos[i];
                    file_user u;
                    u.pid = info.Process.dwProcessId;
                    u.app_name = info.strAppName;
                    u.service_name = info.strServiceShortName;
                    u.is_service = info.ApplicationType == RmService ||
                                   !u.service_name.empty();
                    u.image_path = process_image_path(u.pid);
                    if (u.app_name.empty() && !u.image_path.empty())
                        u.app_name = base_name(u.image_path);
                    users.push_back(std::move(u));
                }
                return users;
            }
            return std::unexpected(
                std::wstring(L"RmGetList 多次重试后仍返回 MORE_DATA"));
        }

        // ------------------------------------------------------------
        // 句柄枚举兜底

        // SystemExtendedHandleInformation (class 64) 的条目布局，x64 下 40
        // 字节。
        struct ext_handle_entry {
            void *object;
            ULONG_PTR pid;
            ULONG_PTR handle_value;
            ULONG granted_access;
            USHORT creator_backtrace;
            USHORT object_type;
            ULONG handle_attributes;
            ULONG reserved;
        };
        static_assert(sizeof(ext_handle_entry) == 40);

        struct ext_handle_header {
            ULONG_PTR number_of_handles;
            ULONG_PTR reserved;
        };

        constexpr ULONG kSystemExtendedHandleInformation = 64;
        constexpr LONG kStatusInfoLengthMismatch =
            static_cast<LONG>(0xC0000004u);

        bool query_extended_handles(std::vector<BYTE> &buffer) {
            ULONG len = 0;
            NTSTATUS st = ::NtQuerySystemInformation(
                static_cast<SYSTEM_INFORMATION_CLASS>(
                    kSystemExtendedHandleInformation),
                nullptr, 0, &len);
            if (st != kStatusInfoLengthMismatch) return false;
            buffer.assign(len + 65536, 0); // 留余量，减少二次分配
            for (int attempt = 0; attempt < 5; ++attempt) {
                ULONG got = 0;
                st = ::NtQuerySystemInformation(
                    static_cast<SYSTEM_INFORMATION_CLASS>(
                        kSystemExtendedHandleInformation),
                    buffer.data(), static_cast<ULONG>(buffer.size()), &got);
                if (st == 0) return true;
                if (st != kStatusInfoLengthMismatch) return false;
                buffer.assign(static_cast<size_t>(got) + 65536, 0);
            }
            return false;
        }

        bool is_file_type(HANDLE h) {
            BYTE buf[512];
            ULONG ret = 0;
            if (::NtQueryObject(
                    h, ObjectTypeInformation, buf, sizeof(buf), &ret) != 0)
                return false;
            const auto *ti =
                reinterpret_cast<PUBLIC_OBJECT_TYPE_INFORMATION *>(buf);
            return ti->TypeName.Buffer != nullptr && ti->TypeName.Length == 8 &&
                   ::_wcsnicmp(ti->TypeName.Buffer, L"File", 4) == 0;
        }

        bool query_object_name(HANDLE h, std::wstring &name) {
            std::vector<BYTE> buf(4096);
            ULONG ret = 0;
            // ObjectNameInformation（class 1）在 winternl.h
            // 的枚举里没有名字，直接传 1。
            LONG st =
                ::NtQueryObject(h, static_cast<OBJECT_INFORMATION_CLASS>(1),
                    buf.data(), static_cast<ULONG>(buf.size()), &ret);
            if (st == static_cast<LONG>(0xC0000004u) && ret > buf.size()) {
                buf.resize(ret);
                st =
                    ::NtQueryObject(h, static_cast<OBJECT_INFORMATION_CLASS>(1),
                        buf.data(), static_cast<ULONG>(buf.size()), &ret);
            }
            if (st != 0) return false;
            const auto *us = reinterpret_cast<UNICODE_STRING *>(buf.data());
            if (us->Buffer == nullptr) return false;
            name.assign(us->Buffer, us->Length / sizeof(wchar_t));
            return true;
        }

        std::vector<std::uint32_t> query_handle_holders(
            const std::wstring &nt_target) {
            std::vector<BYTE> buffer;
            if (!query_extended_handles(buffer)) return {};

            const auto *header =
                reinterpret_cast<const ext_handle_header *>(buffer.data());
            const auto *entries = reinterpret_cast<const ext_handle_entry *>(
                buffer.data() + sizeof(ext_handle_header));
            const ULONG_PTR total = header->number_of_handles;
            const DWORD self = ::GetCurrentProcessId();

            std::unordered_map<DWORD, HANDLE> processes;
            std::unordered_set<DWORD> matched;
            std::vector<std::uint32_t> result;

            for (ULONG_PTR i = 0; i < total; ++i) {
                const DWORD pid = static_cast<DWORD>(entries[i].pid);
                if (pid == 0 || pid == 4) continue;
                if (matched.contains(pid))
                    continue; // 该进程已确认持有，跳过剩余句柄

                HANDLE proc = nullptr;
                if (pid == self) {
                    proc = ::GetCurrentProcess();
                }
                else {
                    auto it = processes.find(pid);
                    if (it == processes.end()) {
                        proc = ::OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid);
                        processes.emplace(pid, proc);
                    }
                    else {
                        proc = it->second;
                    }
                }
                if (proc == nullptr) continue;

                HANDLE dup = nullptr;
                if (!::DuplicateHandle(proc,
                        reinterpret_cast<HANDLE>(entries[i].handle_value),
                        ::GetCurrentProcess(), &dup, 0, FALSE,
                        DUPLICATE_SAME_ACCESS)) {
                    continue;
                }
                bool hit = false;
                // 只有磁盘文件才去查对象名：同步命名管道、部分设备句柄的
                // NtQueryObject(ObjectNameInformation) 会无限阻塞（实测卡死），
                // GetFileType 只读设备类型、不会阻塞，可先过滤掉非磁盘句柄。
                if (::GetFileType(dup) == FILE_TYPE_DISK && is_file_type(dup)) {
                    std::wstring name;
                    if (query_object_name(dup, name) &&
                        ::_wcsicmp(name.c_str(), nt_target.c_str()) == 0) {
                        hit = true;
                    }
                }
                ::CloseHandle(dup);
                if (hit) {
                    matched.insert(pid);
                    result.push_back(pid);
                }
            }

            for (auto &[pid, h] : processes) {
                if (h != nullptr) ::CloseHandle(h);
            }
            return result;
        }

        file_user describe_process(std::uint32_t pid) {
            file_user u;
            u.pid = pid;
            u.image_path = process_image_path(pid);
            if (!u.image_path.empty()) u.app_name = base_name(u.image_path);
            return u;
        }

    } // namespace

    std::expected<file_users_result, std::wstring> find_file_users(
        const std::wstring &path) {
        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES)
            return std::unexpected(
                std::format(L"路径不存在或无法访问: {}", path));
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
            return std::unexpected(std::format(
                L"find_file_users 只支持文件，不支持目录: {}", path));

        file_users_result result;
        std::wstring rm_error;
        auto rm = query_restart_manager(path);
        if (rm) {
            result.users = std::move(*rm);
        }
        else {
            rm_error = rm.error();
        }

        // 兜底：RM 失败或没查到任何进程时，用句柄枚举再查一遍。
        // 句柄枚举要遍历全系统句柄（本机约 9.7
        // 万条）并复制/查询，既慢又只能看到
        // 自己有权限访问的进程，因此只在管理员身份下才执行。
        if (result.users.empty()) {
            if (!is_elevated()) {
                result.note = L"未以管理员身份运行，跳过句柄枚举兜底";
            }
            else if (dos_to_nt_path(path).empty()) {
                result.note = L"无法把路径换算成 NT 设备路径，跳过句柄枚举兜底";
            }
            else {
                result.handle_fallback_used = true;
                const auto pids = query_handle_holders(dos_to_nt_path(path));
                for (std::uint32_t pid : pids)
                    result.users.push_back(describe_process(pid));
                if (!result.users.empty())
                    result.backend = user_query_backend::handle_enumeration;
            }
        }

        if (result.users.empty() && !rm_error.empty())
            return std::unexpected(rm_error);
        return result;
    }

} // namespace fw
