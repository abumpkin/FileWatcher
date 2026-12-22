#include "file_users.hpp"

#include "win_util.hpp"

#include <RestartManager.h>
#include <Windows.h>
#include <winternl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <format>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fw {
    namespace {

        constexpr std::size_t kMaxMatchedPaths = 64;
        constexpr std::chrono::milliseconds kNameQueryTimeout{200};

        std::wstring base_name(const std::wstring &path) {
            const size_t pos = path.find_last_of(L"\\/");
            return pos == std::wstring::npos ? path : path.substr(pos + 1);
        }

        bool is_cancelled(const user_query_options &options) {
            return options.cancel != nullptr && options.cancel->load();
        }

        std::wstring full_path(const std::wstring &path) {
            wchar_t buf[1024];
            const DWORD n =
                ::GetFullPathNameW(path.c_str(), 1024, buf, nullptr);
            if (n == 0 || n >= 1024) return path;
            return std::wstring(buf, n);
        }

        // 去掉末尾斜杠（根目录 "C:\" 保留）。
        std::wstring strip_trailing_slash(std::wstring path) {
            while (path.size() > 3 &&
                   (path.back() == L'\\' || path.back() == L'/'))
                path.pop_back();
            return path;
        }

        void sort_users(std::vector<file_user> &users) {
            std::sort(users.begin(), users.end(),
                [](const file_user &a, const file_user &b) {
                    return a.pid < b.pid;
                });
        }

        // ------------------------------------------------------------ Restart
        // Manager

        file_user make_rm_user(const RM_PROCESS_INFO &info) {
            file_user u;
            u.pid = info.Process.dwProcessId;
            u.app_name = info.strAppName;
            u.service_name = info.strServiceShortName;
            u.is_service =
                info.ApplicationType == RmService || !u.service_name.empty();
            u.image_path = process_image_path(u.pid);
            if (u.app_name.empty() && !u.image_path.empty())
                u.app_name = base_name(u.image_path);
            return u;
        }

        struct rm_session_guard {
            DWORD handle = 0;
            ~rm_session_guard() {
                if (handle != 0) ::RmEndSession(handle);
            }
        };

        // 一次 RmGetList 拉取全部结果（处理 MORE_DATA 重试）。
        std::expected<std::vector<RM_PROCESS_INFO>, std::wstring> rm_get_list(
            DWORD session) {
            UINT needed = 0;
            UINT count = 0;
            DWORD reasons = 0;
            DWORD st = ::RmGetList(session, &needed, &count, nullptr, &reasons);
            if (st == ERROR_SUCCESS && needed == 0)
                return std::vector<RM_PROCESS_INFO>{};
            if (st != ERROR_MORE_DATA && st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmGetList 失败: err={}", st));

            for (int attempt = 0; attempt < 4; ++attempt) {
                std::vector<RM_PROCESS_INFO> infos(needed);
                count = needed;
                st = ::RmGetList(
                    session, &needed, &count, infos.data(), &reasons);
                if (st == ERROR_MORE_DATA) continue; // 列表变长了，重试
                if (st != ERROR_SUCCESS)
                    return std::unexpected(
                        std::format(L"RmGetList 失败: err={}", st));
                infos.resize(count);
                return infos;
            }
            return std::unexpected(
                std::wstring(L"RmGetList 多次重试后仍返回 MORE_DATA"));
        }

        std::expected<std::vector<file_user>, std::wstring>
        query_restart_manager(const std::wstring &path) {
            DWORD session = 0;
            wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
            DWORD st = ::RmStartSession(&session, 0, key);
            if (st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmStartSession 失败: err={}", st));
            rm_session_guard guard{session};

            LPCWSTR files[] = {path.c_str()};
            st = ::RmRegisterResources(
                session, 1, files, 0, nullptr, 0, nullptr);
            if (st != ERROR_SUCCESS)
                return std::unexpected(
                    std::format(L"RmRegisterResources 失败: err={}", st));

            auto infos = rm_get_list(session);
            if (!infos) return std::unexpected(infos.error());
            std::vector<file_user> users;
            users.reserve(infos->size());
            for (const RM_PROCESS_INFO &info : *infos)
                users.push_back(make_rm_user(info));
            return users;
        }

        // 目录批量扫描：把目录内文件分批注册进 Restart Manager 会话，
        // 同一进程只保留一条（RM 不告诉是哪个文件，matched_paths 为空）。
        std::expected<std::vector<file_user>, std::wstring>
        query_restart_manager_scan(const std::vector<std::wstring> &files,
            const std::atomic<bool> *cancel, std::size_t &scanned,
            bool &cancelled) {
            constexpr std::size_t kBatch = 128;
            std::vector<file_user> users;
            std::unordered_set<DWORD> seen;
            std::wstring last_error;

            for (std::size_t off = 0; off < files.size(); off += kBatch) {
                if (cancel != nullptr && cancel->load()) {
                    cancelled = true;
                    break;
                }
                const std::size_t count = std::min(kBatch, files.size() - off);
                std::vector<LPCWSTR> names(count);
                for (std::size_t i = 0; i < count; ++i) {
                    names[i] = files[off + i].c_str();
                }

                DWORD session = 0;
                wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
                DWORD st = ::RmStartSession(&session, 0, key);
                if (st != ERROR_SUCCESS) {
                    last_error =
                        std::format(L"RmStartSession 失败: err={}", st);
                    break;
                }
                rm_session_guard guard{session};

                st = ::RmRegisterResources(session, static_cast<UINT>(count),
                    names.data(), 0, nullptr, 0, nullptr);
                if (st != ERROR_SUCCESS) {
                    // 批内可能有文件在枚举后被删/改名，逐个注册并忽略
                    // 单个失败。
                    for (std::size_t i = 0; i < count; ++i) {
                        ::RmRegisterResources(
                            session, 1, &names[i], 0, nullptr, 0, nullptr);
                    }
                }
                scanned += count;

                auto infos = rm_get_list(session);
                if (!infos) {
                    last_error = infos.error();
                    continue;
                }
                for (const RM_PROCESS_INFO &info : *infos) {
                    const DWORD pid = info.Process.dwProcessId;
                    if (seen.contains(pid)) continue;
                    seen.insert(pid);
                    users.push_back(make_rm_user(info));
                }
            }
            if (!cancelled && users.empty() && !last_error.empty())
                return std::unexpected(last_error);
            return users;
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
            // ObjectNameInformation（class 1）在 winternl.h 的枚举里没有
            // 名字，直接传 1。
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

        // 在后台线程里查对象名，主线程有界等待。
        // 实测某些进程持有的磁盘句柄会让
        // NtQueryObject(ObjectNameInformation)
        // 永久阻塞（GetFinalPathNameByHandleW 和 GetFileInformationByHandle
        // 同样阻塞），而 GetFileType / ObjectTypeInformation
        // 是正常的；不能为一个无关进程的异常句柄卡死
        // 整次枚举，所以名称查询放到工作线程并加超时，超时就放弃该句柄继续
        // 扫描。
        class name_query_runner {
            struct job {
                HANDLE handle = nullptr;
                std::wstring name;
                bool ok = false;
                bool done = false;
                bool has_job = false;
                bool stop = false;
                bool abandoned = false;
                std::mutex mutex;
                std::condition_variable cv;
            };

            static void worker(const std::shared_ptr<job> &st) {
                std::unique_lock<std::mutex> lk(st->mutex);
                for (;;) {
                    st->cv.wait(lk, [&] {
                        return st->has_job || st->stop;
                    });
                    if (st->stop) return;
                    st->has_job = false;
                    const HANDLE h = st->handle;
                    lk.unlock();
                    std::wstring name;
                    const bool ok = query_object_name(h, name);
                    ::CloseHandle(h);
                    lk.lock();
                    if (st->abandoned) return;
                    st->name = std::move(name);
                    st->ok = ok;
                    st->done = true;
                    st->cv.notify_all();
                }
            }

            std::shared_ptr<job> job_ = std::make_shared<job>();
            std::thread worker_;

            void spawn() {
                worker_ = std::thread(worker, job_);
            }

            public:
            name_query_runner() {
                spawn();
            }
            ~name_query_runner() {
                if (worker_.joinable()) {
                    {
                        std::lock_guard<std::mutex> lk(job_->mutex);
                        job_->stop = true;
                    }
                    job_->cv.notify_all();
                    worker_.join();
                }
            }
            name_query_runner(const name_query_runner &) = delete;
            name_query_runner &operator=(const name_query_runner &) = delete;

            // 接管 handle 的关闭责任（成功、失败或超时都由工作线程关闭）。
            // 超时返回 false：卡住的工作线程被就地放弃（可能一直阻塞在内核里，
            // 进程退出时回收），下一次查询使用新的工作线程和状态。
            bool query(HANDLE handle, std::wstring &name,
                std::chrono::milliseconds timeout) {
                if (!worker_.joinable()) spawn();
                {
                    std::lock_guard<std::mutex> lk(job_->mutex);
                    job_->handle = handle;
                    job_->ok = false;
                    job_->done = false;
                    job_->abandoned = false;
                    job_->has_job = true;
                }
                job_->cv.notify_all();
                std::unique_lock<std::mutex> lk(job_->mutex);
                if (!job_->cv.wait_for(lk, timeout, [&] {
                        return job_->done;
                    })) {
                    job_->abandoned = true;
                    lk.unlock();
                    worker_.detach();
                    job_ = std::make_shared<job>();
                    spawn();
                    return false;
                }
                if (!job_->ok) return false;
                name = std::move(job_->name);
                return true;
            }
        };

        struct handle_holder {
            std::uint32_t pid = 0;
            std::vector<std::wstring> paths; // 目录前缀模式下命中的盘符路径
        };

        // 枚举全系统文件句柄：
        //   dir_prefix=false：精确匹配 nt_target（单个文件）；
        //   dir_prefix=true ：匹配 nt_target 本身或其下任意路径（目录）。
        // 每个进程只在结果里出现一次；目录模式下每个进程最多记录
        // kMaxMatchedPaths 条命中路径。
        std::vector<handle_holder> query_handle_holders(
            const std::wstring &nt_target, bool dir_prefix,
            const std::atomic<bool> *cancel, bool &cancelled) {
            cancelled = false;
            std::vector<handle_holder> result;
            std::vector<BYTE> buffer;
            if (!query_extended_handles(buffer)) return result;

            const auto *header =
                reinterpret_cast<const ext_handle_header *>(buffer.data());
            const auto *entries = reinterpret_cast<const ext_handle_entry *>(
                buffer.data() + sizeof(ext_handle_header));
            const ULONG_PTR total = header->number_of_handles;
            const DWORD self = ::GetCurrentProcessId();
            const size_t nt_len = nt_target.size();

            std::unordered_map<DWORD, HANDLE> processes;
            std::unordered_map<DWORD, std::size_t> index;
            name_query_runner name_queries;

            for (ULONG_PTR i = 0; i < total; ++i) {
                if (cancel != nullptr && (i & 0xFF) == 0 && cancel->load()) {
                    cancelled = true;
                    break;
                }
                const DWORD pid = static_cast<DWORD>(entries[i].pid);
                if (pid == 0 || pid == 4) continue;

                const auto found = index.find(pid);
                if (found != index.end()) {
                    if (!dir_prefix) continue; // 文件模式：已命中过
                    if (result[found->second].paths.size() >= kMaxMatchedPaths)
                        continue;
                }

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
                std::wstring display;
                // 只有磁盘文件才去查对象名：同步命名管道、部分设备句柄的
                // NtQueryObject(ObjectNameInformation) 会无限阻塞（实测卡死），
                // GetFileType 只读设备类型、不会阻塞，可先过滤掉非磁盘句柄。
                // 即便是磁盘句柄也可能阻塞（实测某个后台进程的一个句柄让
                // 名称/属性查询全部卡死），所以名称查询走带超时的工作线程，
                // 超时就放弃该句柄继续扫描。
                if (::GetFileType(dup) == FILE_TYPE_DISK && is_file_type(dup)) {
                    std::wstring name;
                    if (name_queries.query(dup, name, kNameQueryTimeout)) {
                        if (dir_prefix) {
                            if (name.size() >= nt_len &&
                                ::_wcsnicmp(name.c_str(), nt_target.c_str(),
                                    nt_len) == 0 &&
                                (name.size() == nt_len ||
                                    name[nt_len] == L'\\')) {
                                hit = true;
                                display = nt_to_dos_path(name);
                            }
                        }
                        else if (::_wcsicmp(name.c_str(), nt_target.c_str()) ==
                                 0) {
                            hit = true;
                        }
                    }
                }
                else {
                    ::CloseHandle(dup);
                }
                if (!hit) continue;

                auto ins = index.emplace(pid, result.size());
                if (ins.second) {
                    handle_holder h;
                    h.pid = pid;
                    result.push_back(std::move(h));
                }
                if (dir_prefix) {
                    auto &paths = result[ins.first->second].paths;
                    if (std::find(paths.begin(), paths.end(), display) ==
                        paths.end())
                        paths.push_back(std::move(display));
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

        // 递归枚举目录内的普通文件（不跟进符号链接/联接点，避免环路）。
        std::vector<std::wstring> enumerate_directory_files(
            const std::wstring &dir, std::size_t max_files,
            const std::atomic<bool> *cancel, bool &cancelled, bool &truncated) {
            cancelled = false;
            truncated = false;
            std::vector<std::wstring> files;
            std::vector<std::wstring> stack;
            stack.push_back(dir);
            while (!stack.empty() && !cancelled && !truncated) {
                if (cancel != nullptr && cancel->load()) {
                    cancelled = true;
                    break;
                }
                const std::wstring cur = std::move(stack.back());
                stack.pop_back();
                WIN32_FIND_DATAW fd{};
                const std::wstring pattern =
                    (cur.empty() || cur.back() == L'\\') ? cur + L"*"
                                                         : cur + L"\\*";
                HANDLE h = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic,
                    &fd, FindExSearchNameMatch, nullptr, 0);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    if (cancel != nullptr && cancel->load()) {
                        cancelled = true;
                        break;
                    }
                    const std::wstring name = fd.cFileName;
                    if (name == L"." || name == L"..") continue;
                    const std::wstring full =
                        (cur.empty() || cur.back() == L'\\')
                            ? cur + name
                            : cur + L"\\" + name;
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                        if ((fd.dwFileAttributes &
                                FILE_ATTRIBUTE_REPARSE_POINT) == 0)
                            stack.push_back(full);
                    }
                    else {
                        if (files.size() >= max_files) {
                            truncated = true;
                            break;
                        }
                        files.push_back(full);
                    }
                } while (::FindNextFileW(h, &fd));
                ::FindClose(h);
            }
            return files;
        }

        std::expected<file_users_result, std::wstring> find_directory_users(
            const std::wstring &path, const user_query_options &options) {
            if (is_cancelled(options))
                return std::unexpected(std::wstring(L"查询已取消"));

            file_users_result result;
            result.is_directory = true;
            const std::wstring dir_full = strip_trailing_slash(full_path(path));

            if (is_elevated()) {
                std::wstring nt = dos_to_nt_path(dir_full);
                // 盘符根目录（"D:\"）换算出的 NT 路径以分隔符结尾
                // （\Device\HarddiskVolume3\），留着会让「前缀 + 分隔边界」
                // 判定永远落空；去掉尾分隔符后根目录本身与子路径都能命中。
                while (nt.size() > 1 && nt.back() == L'\\')
                    nt.pop_back();
                if (nt.empty()) {
                    result.note =
                        L"无法把目录路径换算成 NT 设备路径，无法做句柄枚举";
                    return result;
                }
                bool cancelled = false;
                result.handle_fallback_used = true;
                const auto holders =
                    query_handle_holders(nt, true, options.cancel, cancelled);
                if (cancelled)
                    return std::unexpected(std::wstring(L"查询已取消"));
                result.backend = user_query_backend::handle_enumeration;
                for (const auto &h : holders) {
                    file_user u = describe_process(h.pid);
                    u.matched_paths = h.paths;
                    result.users.push_back(std::move(u));
                }
                sort_users(result.users);
                return result;
            }

            // 非管理员：扫描目录内文件，批量询问 Restart Manager。
            bool cancelled = false;
            bool truncated = false;
            const auto files = enumerate_directory_files(dir_full,
                options.max_dir_entries, options.cancel, cancelled, truncated);
            if (cancelled) return std::unexpected(std::wstring(L"查询已取消"));
            result.files_scanned = files.size();
            result.scan_truncated = truncated;
            std::size_t scanned = 0;
            auto users = query_restart_manager_scan(
                files, options.cancel, scanned, cancelled);
            if (cancelled) return std::unexpected(std::wstring(L"查询已取消"));
            if (!users) return std::unexpected(users.error());
            result.users = std::move(*users);
            sort_users(result.users);
            result.note =
                truncated
                    ? std::format(L"未以管理员身份运行：目录占用由 Restart "
                                  L"Manager 扫描目录内前 {} 个文件得出（文件"
                                  L"更多，已截断），不含仅打开目录句柄的进程",
                          result.files_scanned)
                    : std::wstring(L"未以管理员身份运行：目录占用由 Restart "
                                   L"Manager 扫描目录内文件得出，不含仅打开"
                                   L"目录句柄的进程");
            return result;
        }

        std::expected<file_users_result, std::wstring> find_single_file_users(
            const std::wstring &path, const user_query_options &options) {
            if (is_cancelled(options))
                return std::unexpected(std::wstring(L"查询已取消"));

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
            // 句柄枚举要遍历全系统句柄（本机约 9.7 万条）并复制/查询，
            // 既慢又只能看到自己有权限访问的进程，因此只在管理员身份下才执行。
            if (result.users.empty()) {
                if (!is_elevated()) {
                    result.note = L"未以管理员身份运行，跳过句柄枚举兜底";
                }
                else if (dos_to_nt_path(path).empty()) {
                    result.note =
                        L"无法把路径换算成 NT 设备路径，跳过句柄枚举兜底";
                }
                else {
                    bool cancelled = false;
                    result.handle_fallback_used = true;
                    const auto holders = query_handle_holders(
                        dos_to_nt_path(path), false, options.cancel, cancelled);
                    if (cancelled)
                        return std::unexpected(std::wstring(L"查询已取消"));
                    for (const auto &h : holders)
                        result.users.push_back(describe_process(h.pid));
                    if (!result.users.empty())
                        result.backend = user_query_backend::handle_enumeration;
                }
            }

            if (result.users.empty() && !rm_error.empty())
                return std::unexpected(rm_error);
            sort_users(result.users);
            return result;
        }

    } // namespace

    std::expected<file_users_result, std::wstring> find_path_users(
        const std::wstring &path, const user_query_options &options) {
        if (is_cancelled(options))
            return std::unexpected(std::wstring(L"查询已取消"));
        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES)
            return std::unexpected(
                std::format(L"路径不存在或无法访问: {}", path));
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
            return find_directory_users(path, options);
        return find_single_file_users(path, options);
    }

    std::expected<file_users_result, std::wstring> find_file_users(
        const std::wstring &path) {
        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES)
            return std::unexpected(
                std::format(L"路径不存在或无法访问: {}", path));
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
            return std::unexpected(std::format(
                L"find_file_users 只支持文件，不支持目录: {}", path));
        return find_single_file_users(path, {});
    }

} // namespace fw
