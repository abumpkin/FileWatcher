#include "exec_target.hpp"

#include "win_util.hpp"

#include <objbase.h>
#include <shobjidl.h>
#include <tlhelp32.h>

#include <algorithm>
#include <format>
#include <utility>

namespace fw {
    namespace {

        // 显式给出 GUID，避免依赖 uuid.lib 的符号。
        const CLSID kClsidShellLink = {0x00021401, 0x0000, 0x0000,
            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
        const IID kIidShellLinkW = {0x000214F9, 0x0000, 0x0000,
            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
        const IID kIidPersistFile = {0x0000010B, 0x0000, 0x0000,
            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

        std::wstring win32_error_text(DWORD code) {
            wchar_t *buf = nullptr;
            const DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                                 FORMAT_MESSAGE_FROM_SYSTEM |
                                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, code, 0, reinterpret_cast<wchar_t *>(&buf), 0,
                nullptr);
            std::wstring s;
            if (n != 0 && buf != nullptr) {
                s.assign(buf, n);
                while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' ||
                                         s.back() == L' '))
                    s.pop_back();
            }
            if (buf != nullptr) ::LocalFree(buf);
            return s;
        }

        std::wstring trim_copy(const std::wstring &s) {
            const size_t first = s.find_first_not_of(L" \t\r\n");
            if (first == std::wstring::npos) return {};
            const size_t last = s.find_last_not_of(L" \t\r\n");
            return s.substr(first, last - first + 1);
        }

        std::wstring expand_env(const std::wstring &s) {
            if (s.find(L'%') == std::wstring::npos) return s;
            const DWORD need =
                ::ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
            if (need == 0) return s;
            std::wstring out(need, L'\0');
            const DWORD n =
                ::ExpandEnvironmentStringsW(s.c_str(), out.data(), need);
            if (n == 0 || n > need) return s;
            while (!out.empty() && out.back() == L'\0')
                out.pop_back();
            return out;
        }

        bool is_absolute_path(const std::wstring &p) {
            if (p.size() >= 3 && p[1] == L':' &&
                (p[2] == L'\\' || p[2] == L'/'))
                return true;
            if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
            return false;
        }

        std::wstring parent_directory(const std::wstring &path) {
            const size_t pos = path.find_last_of(L"\\/");
            if (pos == std::wstring::npos) return {};
            if (pos == 2 && path.size() > 1 && path[1] == L':')
                return path.substr(0, 3);
            if (pos == 0) return path.substr(0, 1);
            return path.substr(0, pos);
        }

        std::wstring full_path(const std::wstring &path) {
            if (path.empty()) return {};
            const DWORD need =
                ::GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
            if (need == 0) return expand_env(path);
            std::wstring buf(need, L'\0');
            const DWORD n =
                ::GetFullPathNameW(path.c_str(), need, buf.data(), nullptr);
            if (n == 0 || n >= need) return expand_env(path);
            buf.resize(n);
            return buf;
        }

        bool has_lnk_extension(const std::wstring &path) {
            if (path.size() < 4) return false;
            return ::_wcsicmp(path.c_str() + path.size() - 4, L".lnk") == 0;
        }

        struct com_guard {
            bool uninit = false;
            com_guard() {
                const HRESULT hr =
                    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                uninit = SUCCEEDED(hr);
            }
            ~com_guard() {
                if (uninit) ::CoUninitialize();
            }
            com_guard(const com_guard &) = delete;
            com_guard &operator=(const com_guard &) = delete;
        };

    } // namespace

    std::wstring absolute_path(const std::wstring &path) {
        return full_path(path);
    }

    std::expected<resolved_target, std::wstring> resolve_launch_target(
        const std::wstring &path) {
        if (path.empty()) return std::unexpected(std::wstring(L"目标路径为空"));
        if (!has_lnk_extension(path))
            return resolved_target{full_path(path), {}, {}};

        const std::wstring lnk_path = full_path(path);
        com_guard com;
        IShellLinkW *raw_link = nullptr;
        HRESULT hr =
            ::CoCreateInstance(kClsidShellLink, nullptr, CLSCTX_INPROC_SERVER,
                kIidShellLinkW, reinterpret_cast<void **>(&raw_link));
        if (FAILED(hr) || raw_link == nullptr)
            return std::unexpected(
                std::format(L"创建 IShellLink 失败: hr=0x{:08X}",
                    static_cast<unsigned>(hr)));

        IPersistFile *raw_file = nullptr;
        hr = raw_link->QueryInterface(
            kIidPersistFile, reinterpret_cast<void **>(&raw_file));
        if (FAILED(hr) || raw_file == nullptr) {
            raw_link->Release();
            return std::unexpected(
                std::format(L"获取 IPersistFile 失败: hr=0x{:08X}",
                    static_cast<unsigned>(hr)));
        }

        hr = raw_file->Load(lnk_path.c_str(), STGM_READ);
        if (FAILED(hr)) {
            raw_file->Release();
            raw_link->Release();
            return std::unexpected(
                std::format(L"读取快捷方式失败: path={} hr=0x{:08X}", lnk_path,
                    static_cast<unsigned>(hr)));
        }

        wchar_t target_buf[32768] = {};
        hr = raw_link->GetPath(target_buf, ARRAYSIZE(target_buf), nullptr, 0);
        if (FAILED(hr) || target_buf[0] == L'\0') {
            raw_file->Release();
            raw_link->Release();
            return std::unexpected(
                std::format(L"快捷方式没有可执行目标: {}", lnk_path));
        }

        wchar_t args_buf[4096] = {};
        raw_link->GetArguments(args_buf, ARRAYSIZE(args_buf));
        wchar_t dir_buf[32768] = {};
        raw_link->GetWorkingDirectory(dir_buf, ARRAYSIZE(dir_buf));

        raw_file->Release();
        raw_link->Release();

        std::wstring exe = expand_env(target_buf);
        std::wstring workdir = expand_env(dir_buf);
        if (!is_absolute_path(exe)) {
            if (!workdir.empty())
                exe = workdir + L"\\" + exe;
            else
                exe = parent_directory(lnk_path) + L"\\" + exe;
        }
        exe = full_path(exe);
        return resolved_target{
            std::move(exe), trim_copy(args_buf), trim_copy(workdir)};
    }

    suspended_process::suspended_process(suspended_process &&other) noexcept
        : process(other.process), thread(other.thread), pid(other.pid),
          resumed(other.resumed) {
        other.process = nullptr;
        other.thread = nullptr;
        other.pid = 0;
        other.resumed = false;
    }

    suspended_process &suspended_process::operator=(
        suspended_process &&other) noexcept {
        if (this != &other) {
            cleanup();
            process = other.process;
            thread = other.thread;
            pid = other.pid;
            resumed = other.resumed;
            other.process = nullptr;
            other.thread = nullptr;
            other.pid = 0;
            other.resumed = false;
        }
        return *this;
    }

    suspended_process::~suspended_process() {
        cleanup();
    }

    void suspended_process::cleanup() noexcept {
        if (process != nullptr) {
            if (!resumed) ::TerminateProcess(process, 1);
            if (thread != nullptr) ::CloseHandle(thread);
            ::CloseHandle(process);
        }
        process = nullptr;
        thread = nullptr;
        pid = 0;
    }

    void suspended_process::terminate() noexcept {
        if (process != nullptr && !resumed) ::TerminateProcess(process, 1);
    }

    std::expected<void, std::wstring> suspended_process::resume() {
        if (thread == nullptr)
            return std::unexpected(std::wstring(L"进程线程句柄无效"));
        if (::ResumeThread(thread) == static_cast<DWORD>(-1)) {
            const DWORD err = ::GetLastError();
            const std::wstring msg = win32_error_text(err);
            if (msg.empty())
                return std::unexpected(
                    std::format(L"恢复进程运行失败: err={}", err));
            return std::unexpected(
                std::format(L"恢复进程运行失败: err={} —— {}", err, msg));
        }
        resumed = true;
        return {};
    }

    std::expected<suspended_process, std::wstring> create_suspended_process(
        const std::wstring &path, bool new_console) {
        auto resolved = resolve_launch_target(path);
        if (!resolved) return std::unexpected(resolved.error());

        std::wstring cmdline = L"\"" + resolved->exe_path + L"\"";
        if (!resolved->arguments.empty()) {
            cmdline += L' ';
            cmdline += resolved->arguments;
        }
        std::wstring workdir = resolved->working_dir;
        if (workdir.empty()) workdir = parent_directory(resolved->exe_path);

        std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
        mutable_cmd.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        const DWORD flags =
            CREATE_SUSPENDED | (new_console ? CREATE_NEW_CONSOLE : 0);
        const BOOL ok = ::CreateProcessW(resolved->exe_path.c_str(),
            mutable_cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
            workdir.empty() ? nullptr : workdir.c_str(), &si, &pi);
        if (!ok) {
            const DWORD err = ::GetLastError();
            const std::wstring msg = win32_error_text(err);
            if (msg.empty())
                return std::unexpected(std::format(
                    L"启动进程失败: path={} err={}", resolved->exe_path, err));
            return std::unexpected(
                std::format(L"启动进程失败: path={} err={} —— {}",
                    resolved->exe_path, err, msg));
        }
        suspended_process sp;
        sp.process = pi.hProcess;
        sp.thread = pi.hThread;
        sp.pid = pi.dwProcessId;
        return sp;
    }

    std::expected<std::vector<std::uint32_t>, std::wstring>
    find_running_processes(const std::wstring &path) {
        auto resolved = resolve_launch_target(path);
        if (!resolved) return std::unexpected(resolved.error());
        const std::wstring &target = resolved->exe_path;

        HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return std::unexpected(
                std::wstring(L"CreateToolhelp32Snapshot 失败"));
        std::vector<std::uint32_t> pids;
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        const DWORD self = ::GetCurrentProcessId();
        if (::Process32FirstW(snap, &entry)) {
            do {
                const std::uint32_t pid = entry.th32ProcessID;
                if (pid == 0 || pid == self) continue;
                const std::wstring image = process_image_path(pid);
                if (image.empty()) continue;
                if (::CompareStringOrdinal(image.c_str(),
                        static_cast<int>(image.size()), target.c_str(),
                        static_cast<int>(target.size()), TRUE) == CSTR_EQUAL)
                    pids.push_back(pid);
            } while (::Process32NextW(snap, &entry));
        }
        ::CloseHandle(snap);
        std::sort(pids.begin(), pids.end());
        return pids;
    }

    bool is_directory_path(const std::wstring &path) {
        if (path.empty()) return false;
        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES &&
               (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

} // namespace fw
