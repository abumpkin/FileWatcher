#include "watcher.hpp"

#include <format>

namespace fw {
    namespace {

        // 先只取这三类。Rename 的成对语义（RenameOld/RenameNew）尚未处理，
        // 那是 CLAUDE.md「领域注意点」里挂着的事，不在配置验证这一轮里做。
        constexpr DWORD kMask = FILE_NOTIFY_CHANGE_FILE_NAME |
                                FILE_NOTIFY_CHANGE_DIR_NAME |
                                FILE_NOTIFY_CHANGE_LAST_WRITE;

    } // namespace

    watcher::~watcher() {
        close();
    }

    watcher::watcher(watcher &&other) noexcept : handle_(other.handle_) {
        other.handle_ = nullptr;
    }

    watcher &watcher::operator=(watcher &&other) noexcept {
        if (this != &other) {
            close();
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    std::expected<watcher, std::wstring> watcher::open(
        const std::wstring &dir, const bool subtree) {
        HANDLE h = ::FindFirstChangeNotificationW(
            dir.c_str(), subtree ? TRUE : FALSE, kMask);

        // 失败时该 API 可能返回 nullptr，也可能返回
        // INVALID_HANDLE_VALUE，两种都要判。
        // 两者都不是可关闭的句柄，所以这个分支里不调
        // FindCloseChangeNotification。
        if (h == nullptr || h == INVALID_HANDLE_VALUE) {
            const DWORD err = ::GetLastError();
            // 宽格式串 + 宽实参在 std::format 下成立（它有 wformat_string
            // 重载）。 但别把这个结论类推到 std::println：MSVC 的 <print>
            // 只给了窄 format_string 重载， 那边必须先把宽串转 UTF-8 —— 见
            // src/cli_main.cpp。两个 API 的重载集不一样。
            return std::unexpected(std::format(
                L"FindFirstChangeNotificationW 失败: err={} dir={}", err, dir));
        }

        watcher w;
        w.handle_ = h;
        return w;
    }

    watch_state watcher::wait(const unsigned long timeout_ms) noexcept {
        if (handle_ == nullptr) return watch_state::failed;

        const DWORD r = ::WaitForSingleObject(handle_, timeout_ms);
        if (r == WAIT_OBJECT_0) {
            // 不复位的话下一次 wait 会立刻重复返回 changed。
            ::FindNextChangeNotification(handle_);
            return watch_state::changed;
        }
        if (r == WAIT_TIMEOUT) return watch_state::quiet;
        return watch_state::failed;
    }

    void watcher::close() noexcept {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE)
            ::FindCloseChangeNotification(handle_);
        handle_ = nullptr;
    }

} // namespace fw
