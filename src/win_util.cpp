#include "win_util.hpp"

#include <vector>

namespace fw {
    namespace {

        struct drive_entry {
            std::wstring dos;    // 形如 "C:"
            std::wstring device; // 形如 "\Device\HarddiskVolume3"
        };

        const std::vector<drive_entry> &drive_map() {
            static const std::vector<drive_entry> map = [] {
                std::vector<drive_entry> out;
                for (wchar_t c = L'A'; c <= L'Z'; ++c) {
                    wchar_t dos[3] = {c, L':', L'\0'};
                    wchar_t buf[512];
                    const DWORD n = ::QueryDosDeviceW(dos, buf, 512);
                    if (n == 0) continue;
                    // 返回的是多字符串，第一段就是主映射。
                    out.push_back({dos, std::wstring(buf)});
                }
                return out;
            }();
            return map;
        }

    } // namespace

    bool is_elevated() noexcept {
        HANDLE token = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
            return false;
        TOKEN_ELEVATION elev{};
        DWORD ret = 0;
        const bool ok = ::GetTokenInformation(token, TokenElevation, &elev,
                            sizeof(elev), &ret) != 0;
        ::CloseHandle(token);
        return ok && elev.TokenIsElevated != 0;
    }

    std::wstring nt_to_dos_path(const std::wstring &nt_path) {
        for (const auto &d : drive_map()) {
            const size_t n = d.device.size();
            // 设备名本身（无尾分隔符）就是盘符根目录，例如句柄枚举剥掉
            // "D:\" 的尾部反斜杠后拿到的 \Device\HarddiskVolume3。
            if (nt_path.size() == n) {
                if (::_wcsicmp(nt_path.c_str(), d.device.c_str()) == 0)
                    return d.dos + L"\\";
                continue;
            }
            if (nt_path.size() > n && nt_path[n] == L'\\' &&
                ::_wcsnicmp(nt_path.c_str(), d.device.c_str(), n) == 0) {
                return d.dos + nt_path.substr(n);
            }
        }
        return nt_path;
    }

    std::wstring dos_to_nt_path(const std::wstring &path) {
        wchar_t full[1024];
        const DWORD n = ::GetFullPathNameW(path.c_str(), 1024, full, nullptr);
        if (n == 0 || n >= 1024) return {};
        const std::wstring abs(full, n);
        for (const auto &d : drive_map()) {
            const size_t dn = d.dos.size();
            if (abs.size() > dn && abs[dn] == L'\\' &&
                ::_wcsnicmp(abs.c_str(), d.dos.c_str(), dn) == 0) {
                return d.device + abs.substr(dn);
            }
        }
        return {};
    }

    std::wstring process_image_path(std::uint32_t pid) noexcept {
        HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h == nullptr) return {};
        wchar_t buf[1024];
        DWORD size = 1024;
        std::wstring out;
        if (::QueryFullProcessImageNameW(h, 0, buf, &size))
            out.assign(buf, size);
        ::CloseHandle(h);
        return out;
    }

    std::wstring to_crlf(const std::wstring &text) {
        std::wstring out;
        out.reserve(text.size() + 16);
        for (size_t i = 0; i < text.size(); ++i) {
            const wchar_t c = text[i];
            if (c == L'\r') {
                if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
                out += L"\r\n";
            }
            else if (c == L'\n') {
                out += L"\r\n";
            }
            else {
                out += c;
            }
        }
        return out;
    }

} // namespace fw
