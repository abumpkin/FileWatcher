#include "watcher.hpp"

#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <windows.h>

// 中文注释：占位测试。重点验证「测试必须可终止」这条约定在当前配置下成立 ——
// 所有等待都有 timeout，且句柄被显式 close()。

namespace {

    int failures = 0;

    void check(const bool cond, const std::string &what) {
        std::println("{} {}", cond ? "  ok  " : "  FAIL", what);
        if (!cond) ++failures;
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    std::error_code ec;

    // 用私有临时目录，不直接盯 %TEMP%：别的进程在 temp 里建文件会让 quiet
    // 断言变 flaky。
    const std::string tag =
        "fw_probe_" + std::to_string(::GetCurrentProcessId());
    const fs::path root = fs::temp_directory_path(ec) / tag;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    if (ec) {
        std::println(stderr, "cannot create probe dir: {}", ec.message());
        return 2;
    }

    {
        auto w = fw::watcher::open(root.wstring(), /*subtree=*/false);
        check(w.has_value(), "open() on an empty dir");

        if (w) {
            // 1) 空闲目录必须在 timeout 内返回 quiet —— 这就是「可终止」
            check(w->wait(150) == fw::watch_state::quiet,
                "idle wait returns quiet (terminates)");

            // 2) 先拿到句柄，再制造变化，才能看到 changed
            {
                std::ofstream ofs(root / "a.txt");
                ofs << "x";
            }
            check(w->wait(1500) == fw::watch_state::changed,
                "file creation is seen");

            // 3) 排空通知流，最终必须落到 quiet。
            //    这里刻意不断言「一次逻辑操作 == 一次 changed」：实测建 a.txt
            //    会先来一个 FILE_NAME 通知，随后 ofs 写入/关闭再来 LAST_WRITE
            //    通知 —— 即 CLAUDE.md
            //    「事件抖动」那条注意点的具体表现。合并/去抖是待定的领域设计，不在这轮做；
            //    测试只保证两件事：re-arm 有效（不会永远
            //    changed），且排空过程有界（不会挂住）。
            fw::watch_state drained = fw::watch_state::changed;
            int rounds = 0;
            while (drained == fw::watch_state::changed && rounds < 16) {
                drained = w->wait(200);
                ++rounds;
            }
            check(drained == fw::watch_state::quiet,
                "notification stream drains to quiet within a bounded loop "
                "(re-armed)");

            w->close();
            check(w->native() == nullptr, "close() releases the handle");
        }
    }

    // 4) 非法目录要返回 unexpected，而不是崩溃或永久阻塞
    check(!fw::watcher::open(L"Z:\\definitely-not-here", false).has_value(),
        "bogus dir returns unexpected");

    fs::remove_all(root, ec);

    if (failures == 0)
        std::puts("ALL TESTS PASSED");
    else
        std::println("{} TEST(S) FAILED", failures);

    return failures == 0 ? 0 : 1;
}
