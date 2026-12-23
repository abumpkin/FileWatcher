#include "etw_monitor.hpp"
#include "exec_target.hpp"
#include "file_users.hpp"
#include "monitor_columns.hpp"
#include "monitor_filter.hpp"
#include "win_util.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <vector>
#include <windows.h>

// 功能测试：
//   1) find_file_users（Restart Manager，无需管理员）
//   2) monitor_state 纯状态机：逐进程统计 + 逐路径操作计数 + 进程树汇总 +
//   路径/多根模式（无需管理员）
//   3) monitor_filter：一级关键字/二级条件组合/高亮区间/下拉候选聚合（纯逻辑）
//   4) exec_target：路径规范化、目录判断、挂起启动与运行进程查找（无需管理员）
//   5) monitor_process_tree：非管理员必须快速失败并给出提权提示，不能挂住
namespace {

    int failures = 0;

    void check(const bool cond, const std::string &what) {
        std::println("{} {}", cond ? "  ok  " : "  FAIL", what);
        if (!cond) ++failures;
    }

    bool has_pid(const std::vector<fw::file_user> &users, DWORD pid) {
        for (const auto &u : users) {
            if (u.pid == pid) return true;
        }
        return false;
    }

    const fw::process_file_stats *find_proc(
        const fw::monitor_report &r, std::uint32_t pid) {
        for (const auto &p : r.processes) {
            if (p.pid == pid) return &p;
        }
        return nullptr;
    }

    const fw::path_file_stats *find_path(
        const fw::process_file_stats &p, const std::wstring &path) {
        for (const auto &entry : p.paths) {
            if (entry.path == path) return &entry;
        }
        return nullptr;
    }

    void test_state_machine() {
        fw::detail::monitor_state st(100);
        // 快照：100 有子进程 200，200 有孙进程 300，另有无关进程 400
        st.seed_snapshot({{100, 1, L"root.exe"}, {200, 100, L"child.exe"},
            {300, 200, L"grand.exe"}, {400, 1, L"other.exe"}});

        // 监控期间新出现的进程 500（父 200）和 600（父 999，不在树里）
        st.on_process_start(
            500, 200, L"\\Device\\HarddiskVolume3\\bin\\late.exe");
        st.on_process_start(
            600, 999, L"\\Device\\HarddiskVolume3\\bin\\stranger.exe");

        st.on_create(100, 0x10, L"C:\\d\\a.txt");
        st.on_write(100, 0x10, 10);
        st.on_read(100, 0x10, 4);
        st.on_close(100, 0x10);

        // 子进程：建、写、改名、删
        st.on_create(200, 0x20, L"C:\\d\\b.txt");
        st.on_write(200, 0x20, 7);
        st.on_rename(200, 0x20, L"C:\\d\\b2.txt");
        st.on_delete(200, 0x20, L"C:\\d\\b2.txt");

        // 孙进程：读
        st.on_create(300, 0x30, L"C:\\d\\c.bin");
        st.on_read(300, 0x30, 100);

        // 树外进程的操作不应计入
        st.on_create(400, 0x40, L"C:\\d\\other.txt");
        st.on_create(600, 0x60, L"C:\\d\\stranger.txt");

        // 500 应被纳入（父 200 在树里）
        st.on_create(500, 0x50, L"C:\\d\\late.txt");
        st.on_read(500, 0x50, 3);

        const fw::monitor_report r = st.build_report(1234);

        check(
            r.root_pid == 100 && r.duration_ms == 1234, "report header fields");

        const auto *p100 = find_proc(r, 100);
        const auto *p200 = find_proc(r, 200);
        const auto *p300 = find_proc(r, 300);
        const auto *p500 = find_proc(r, 500);
        check(p100 && p200 && p300 && p500, "all in-tree processes reported");
        check(find_proc(r, 400) == nullptr && find_proc(r, 600) == nullptr,
            "out-of-tree processes excluded");

        if (p100) {
            check(p100->counts.creates == 1 && p100->counts.writes == 1 &&
                      p100->counts.reads == 1 && p100->counts.closes == 1 &&
                      p100->counts.write_bytes == 10 &&
                      p100->counts.read_bytes == 4,
                "root per-process counts");
            check(p100->paths.size() == 1 &&
                      p100->paths[0].path == L"C:\\d\\a.txt",
                "root resolved path");
            const auto *a = find_path(*p100, L"C:\\d\\a.txt");
            check(a != nullptr && a->counts.creates == 1 &&
                      a->counts.writes == 1 && a->counts.reads == 1 &&
                      a->counts.closes == 1 && a->counts.write_bytes == 10 &&
                      a->counts.read_bytes == 4,
                "root per-path operation counts");
        }
        if (p200) {
            check(p200->parent_pid == 100 && p200->counts.writes == 1 &&
                      p200->counts.renames == 1 && p200->counts.deletes == 1 &&
                      p200->counts.write_bytes == 7,
                "child per-process counts");
            check(p200->paths.size() == 2, "child saw both old and new names");
            const auto *old_name = find_path(*p200, L"C:\\d\\b.txt");
            const auto *new_name = find_path(*p200, L"C:\\d\\b2.txt");
            check(old_name != nullptr && old_name->counts.creates == 1 &&
                      old_name->counts.writes == 1 &&
                      old_name->counts.write_bytes == 7 &&
                      old_name->counts.renames == 0 &&
                      old_name->counts.deletes == 0,
                "old name keeps its create/write counts");
            check(new_name != nullptr && new_name->counts.renames == 1 &&
                      new_name->counts.deletes == 1,
                "new name gets rename/delete counts");
        }
        if (p300) {
            check(p300->parent_pid == 200 && p300->counts.reads == 1 &&
                      p300->counts.read_bytes == 100,
                "grandchild per-process counts");
            const auto *c = find_path(*p300, L"C:\\d\\c.bin");
            check(c != nullptr && c->counts.creates == 1 &&
                      c->counts.reads == 1 && c->counts.read_bytes == 100 &&
                      c->counts.closes == 0,
                "grandchild per-path counts");
        }
        if (p500) {
            check(p500->parent_pid == 200 && p500->counts.creates == 1 &&
                      p500->counts.reads == 1 && p500->counts.read_bytes == 3,
                "late process attached to tree");
            const auto *late = find_path(*p500, L"C:\\d\\late.txt");
            check(late != nullptr && late->counts.creates == 1 &&
                      late->counts.reads == 1 && late->counts.read_bytes == 3,
                "late process per-path counts");
        }

        // 汇总 = 100 + 200 + 300 + 500
        const auto &t = r.tree_total;
        check(t.creates == 4 && t.reads == 3 && t.writes == 2 &&
                  t.renames == 1 && t.deletes == 1 && t.closes == 1 &&
                  t.read_bytes == 107 && t.write_bytes == 17,
            "tree aggregate totals");

        // 句柄在监控开始前就已打开（没见过 Create）：进程计数照常累加，
        // 但不会产生路径条目。
        fw::detail::monitor_state unknown(700);
        unknown.on_read(700, 0x999, 12);
        unknown.on_write(700, 0x999, 4);
        unknown.on_close(700, 0x999);
        const auto ur = unknown.build_report(1);
        const auto *u = find_proc(ur, 700);
        check(u != nullptr && u->counts.reads == 1 && u->counts.writes == 1 &&
                  u->counts.closes == 1 && u->counts.read_bytes == 12 &&
                  u->counts.write_bytes == 4 && u->paths.empty(),
            "unknown-handle ops count on process but have no path entry");
    }

    void test_path_mode_state() {
        fw::detail::monitor_state st(0, true, L"C:\\data\\", true);
        check(st.is_path_mode(), "directory path mode enabled");
        st.seed_snapshot({{100, 1, L"a.exe"}, {200, 100, L"b.exe"}});
        st.on_create(100, 0x10, L"c:\\DATA\\x.txt");
        st.on_write(100, 0x10, 5);
        st.on_create(100, 0x11, L"C:\\data\\sub\\y.txt");
        st.on_read(100, 0x11, 3);
        st.on_create(200, 0x20, L"C:\\database\\z.txt");
        st.on_create(300, 0x30, L"C:\\data\\x.txt");
        st.on_close(100, 0x10);
        const auto r = st.build_report(10);
        check(r.path_filter == L"C:\\data", "report carries path filter");
        const auto *p100 = find_proc(r, 100);
        const auto *p200 = find_proc(r, 200);
        const auto *p300 = find_proc(r, 300);
        check(p100 != nullptr && p200 == nullptr && p300 != nullptr,
            "only processes touching the path are reported");
        if (p100) {
            check(p100->counts.creates == 2 && p100->counts.writes == 1 &&
                      p100->counts.reads == 1 && p100->counts.closes == 1 &&
                      p100->counts.write_bytes == 5 &&
                      p100->counts.read_bytes == 3,
                "path mode counts matched operations only");
            check(p100->paths.size() == 2, "path mode records matched paths");
            const auto *x = find_path(*p100, L"c:\\DATA\\x.txt");
            const auto *y = find_path(*p100, L"C:\\data\\sub\\y.txt");
            check(x != nullptr && x->counts.creates == 1 &&
                      x->counts.writes == 1 && x->counts.write_bytes == 5 &&
                      x->counts.reads == 0 && x->counts.closes == 1,
                "path mode per-path counts for closed file");
            check(y != nullptr && y->counts.creates == 1 &&
                      y->counts.reads == 1 && y->counts.read_bytes == 3 &&
                      y->counts.writes == 0 && y->counts.closes == 0,
                "path mode per-path counts for read file");
        }
        check(r.tree_total.creates == 3 && r.tree_total.writes == 1 &&
                  r.tree_total.reads == 1,
            "path mode aggregate totals");

        // 盘符根目录（右键盘符展开出的 "D:\"）：过滤器尾部的分隔符
        // 不能破坏「前缀 + 分隔边界」匹配。
        fw::detail::monitor_state root_st(0, true, L"D:\\", true);
        check(root_st.is_path_mode(), "drive root keeps path mode");
        check(root_st.path_matches(L"D:\\a.txt"),
            "drive root matches direct child");
        check(root_st.path_matches(L"d:\\sub\\b.bin"),
            "drive root matches nested path, any case");
        check(root_st.path_matches(L"D:\\"), "drive root matches itself");
        check(!root_st.path_matches(L"E:\\a.txt"),
            "drive root rejects another drive");
        check(!root_st.path_matches(L"D:ab.txt"),
            "drive root requires separator boundary");
        const auto rr = root_st.build_report(1);
        check(rr.path_filter == L"D:\\", "report keeps the root filter text");

        // 精确文件模式：不匹配同前缀的其他文件名
        fw::detail::monitor_state file_st(0, true, L"C:\\data\\a.txt", false);
        file_st.on_create(10, 1, L"C:\\data\\a.txt");
        file_st.on_create(10, 2, L"C:\\data\\a.txt.bak");
        file_st.on_create(10, 3, L"C:\\data\\a.txt\\nested");
        const auto fr = file_st.build_report(1);
        const auto *fp = find_proc(fr, 10);
        check(fp != nullptr && fp->counts.creates == 1,
            "file path mode only matches exact path");
    }

    void test_filter_logic() {
        using namespace fw::filter;
        check(contains_ci(L"C:\\Temp\\A.txt", L"temp"),
            "contains_ci matches case-insensitively");
        check(contains_ci(L"读取文件", L"读取"), "contains_ci matches CJK");
        check(!contains_ci(L"abc", L"abcd"),
            "contains_ci rejects a longer keyword");
        check(contains_ci(L"abc", L""), "empty keyword matches any text");
        check(
            !condition_matches(L"READ", condition{join_mode::and_, 1,
                                            match_op::not_contains, L"read"}) &&
                condition_matches(
                    L"write", condition{join_mode::and_, 1,
                                  match_op::not_contains, L"read"}),
            "not_contains negates the substring match");
        check(condition_matches(L"anything",
                  condition{join_mode::and_, 1, match_op::contains, L""}),
            "condition with empty keyword always matches");

        const std::vector<std::wstring> row = {
            L"2026-12-20 10:00", L"文件", L"读取", L"1234"};
        const auto cell = [&row](const int col) -> std::wstring_view {
            return row[static_cast<size_t>(col)];
        };
        // true OR false -> true，再 AND true -> true（从左到右组合）
        std::vector<condition> conds = {
            {join_mode::and_, 2, match_op::contains, L"读取"},
            {join_mode::or_, 2, match_op::contains, L"不存在"},
            {join_mode::and_, 3, match_op::contains, L"1234"},
        };
        check(conditions_match(conds, cell),
            "conditions combine left to right with OR then AND");
        conds[0].keyword = L"写入";
        check(!conditions_match(conds, cell),
            "false OR false is false before the trailing AND");
        // 空关键字条件跳过，后面的第一个有效条件作为基准
        std::vector<condition> sparse = {
            {join_mode::and_, 2, match_op::contains, L""},
            {join_mode::or_, 2, match_op::contains, L"读取"},
        };
        check(conditions_match(sparse, cell),
            "empty-keyword condition is skipped and the next active one is the "
            "base");
        check(
            conditions_match(
                {{join_mode::and_, 2, match_op::not_contains, L"写入"}}, cell),
            "not_contains condition passes a non-matching cell");
        check(
            !conditions_match(
                {{join_mode::and_, 2, match_op::not_contains, L"读取"}}, cell),
            "not_contains condition rejects a matching cell");
        check(conditions_match({}, cell), "no conditions matches every row");

        const auto ranges = match_ranges(L"C:\\Temp\\temp.txt", L"TEMP");
        check(ranges.size() == 2 && ranges[0].first == 3 &&
                  ranges[0].second == 7 && ranges[1].first == 8 &&
                  ranges[1].second == 12,
            "match_ranges finds all case-insensitive occurrences");
        check(match_ranges(L"abc", L"").empty(),
            "match_ranges returns nothing for an empty keyword");
        check(match_ranges(L"abc", L"zzz").empty(),
            "match_ranges returns nothing when the keyword is absent");

        const std::vector<std::wstring> values = {
            L"读取", L"写入", L"读取", L"关闭", L"重命名"};
        const auto all = aggregate_values(values, L"", 100);
        check(all.size() == 4, "aggregate_values deduplicates values");
        const auto narrowed = aggregate_values(values, L"读", 100);
        check(narrowed.size() == 1 && narrowed[0] == L"读取",
            "aggregate_values narrows by the typed text");
        check(aggregate_values(values, L"", 2).size() == 2,
            "aggregate_values respects the item limit");

        const std::vector<std::wstring> cols = {L"read", L"C:\\Temp", L"a.txt"};
        const auto col = [&cols](const int c) -> std::wstring_view {
            return cols[static_cast<size_t>(c)];
        };
        check(quick_match(L"temp", 3, col) && quick_match(L"read", 3, col),
            "quick_match hits any cell case-insensitively");
        check(
            !quick_match(L"write", 3, col), "quick_match rejects absent text");
        check(
            quick_match(L"", 0, col), "empty quick keyword matches everything");
    }

    void test_column_prefs() {
        using namespace fw::columns;
        const std::vector<int> ev_w = {155, 50, 74, 58, 78, 145, 145, 120, 70,
            80, 200, 90, 230, 145, 230, 130, 200, 320, 340};
        const std::vector<int> path_w = {70, 180, 520, 200, 180};
        const column_prefs def = parse("", 19, ev_w, 5, path_w);
        check(def.events.order.size() == 19 && def.events.order[0] == 0 &&
                  def.events.order[18] == 18,
            "default event order is identity");
        check(def.paths.widths == path_w, "default path widths preserved");
        check(def.events.sort_column == -1 && !def.events.sort_descending,
            "default sort is off");

        // 显隐：隐藏一列后 visible_columns 少一个，最后一列不能隐藏
        table_prefs t = make_default_table(5, path_w);
        check(set_column_visible(t, 2, false), "hide non-last column");
        const auto vis = visible_columns(t);
        check(vis.size() == 4 && vis[0] == 0 && vis[1] == 1 && vis[2] == 3 &&
                  vis[3] == 4,
            "visible_columns omits hidden column");
        check(apply_visible_order(t, {4, 0, 3, 1}),
            "apply_visible_order accepts a permutation of visible columns");
        check(visible_columns(t) == std::vector<int>({4, 0, 3, 1}),
            "apply_visible_order updates order and preserves hidden slot");
        check(t.order.size() == 5 && t.order[2] == 2,
            "hidden column stays in its original order slot");
        check(!apply_visible_order(t, {4, 0, 3, 2}),
            "apply_visible_order rejects a hidden column in new order");
        check(!apply_visible_order(t, {4, 0, 3, 3}),
            "apply_visible_order rejects duplicates");

        table_prefs one = make_default_table(1, {100});
        check(!set_column_visible(one, 0, false),
            "cannot hide the last visible column");
        check(visible_count(one) == 1, "one column remains visible");

        // normalize：非法值修复
        table_prefs bad;
        bad.order = {99, 1, 1, -1};
        bad.visible = {0, 0, 0};
        bad.widths = {-5, 99999};
        bad.sort_column = 42;
        normalize_table(bad, 3, {100, 200, 300});
        check(bad.order.size() == 3 && bad.order[0] == 1,
            "normalize keeps valid leading order and appends missing ids");
        check(bad.visible.size() == 3 && bad.visible[0] && !bad.visible[1] &&
                  !bad.visible[2],
            "normalize keeps at least one visible column");
        check(bad.widths[0] == 100 && bad.widths[1] == 30000 &&
                  bad.widths[2] == 300,
            "normalize clamps widths and fills defaults");
        check(bad.sort_column == -1 && !bad.sort_descending,
            "normalize clears invalid sort");

        // 序列化/解析往返
        column_prefs p;
        p.events = make_default_table(19, ev_w);
        p.paths = make_default_table(5, path_w);
        set_column_visible(p.events, 0, false);
        p.events.order[18] = 0;
        p.events.order[0] = 18;
        p.events.sort_column = 3;
        p.events.sort_descending = true;
        p.events.auto_fit_path = false;
        p.events.filter_collapsed = true;
        p.paths.widths[2] = 777;
        const column_prefs round = parse(serialize(p), 19, ev_w, 5, path_w);
        check(round == p, "serialize/parse round-trips all columns prefs");
        check(round.events.filter_collapsed, "collapsed flag round-trips");
        check(!round.paths.filter_collapsed,
            "collapsed flag stays per table on round-trip");

        // 事件页筛选区折叠：默认展开，文本可读写，垃圾值退回默认
        check(!def.events.filter_collapsed && !def.paths.filter_collapsed,
            "filter area is expanded by default");
        const column_prefs folded =
            parse("[events]\ncollapsed=1\n[paths]\ncollapsed=no\n", 19, ev_w, 5,
                path_w);
        check(folded.events.filter_collapsed && !folded.paths.filter_collapsed,
            "collapsed parses from INI text");
        const column_prefs junk_collapsed =
            parse("[events]\ncollapsed=maybe\n", 19, ev_w, 5, path_w);
        check(!junk_collapsed.events.filter_collapsed,
            "unparsable collapsed keeps the expanded default");
        const column_prefs corrupt =
            parse("garbage\n[events]\norder=x,y\nwidths=-1\nsort=oops\n", 19,
                ev_w, 5, path_w);
        check(corrupt.paths == make_default_table(5, path_w),
            "corrupt text falls back to default path prefs");
        check(corrupt.events.widths.size() == 19,
            "corrupt event widths normalized to column count");

        // 文本/数值比较与排序
        check(compare_text_ci(L"abc", L"ABC") == 0,
            "compare_text_ci ignores case");
        check(
            compare_text_ci(L"b", L"A") > 0 && compare_text_ci(L"A", L"B") < 0,
            "compare_text_ci orders case-insensitively");
        check(compare_text_ci(L"ab", L"abc") < 0,
            "compare_text_ci shorter prefix sorts first");
        check(event_column_uses_text(7) && event_column_uses_text(17) &&
                  event_column_uses_text(18),
            "event text columns recognized");
        check(event_column_is_numeric(0) && !event_column_is_numeric(7),
            "event numeric columns recognized");
        check(path_column_is_numeric(0) && path_column_is_numeric(3) &&
                  path_column_is_numeric(4) && !path_column_is_numeric(2),
            "path numeric columns recognized");

        fw::monitor_event a;
        a.timestamp = 200;
        a.pid = 10;
        fw::monitor_event b;
        b.timestamp = 100;
        b.pid = 20;
        check(compare_event_numeric(a, b, 0) > 0,
            "event timestamp numeric compare");
        check(compare_event_numeric(a, b, 3) < 0, "event pid numeric compare");
        check(compare_event_numeric(a, b, 17) == 0,
            "event numeric compare returns 0 for text columns");

        fw::file_op_counts ca;
        ca.creates = 2;
        ca.reads = 3;
        ca.read_bytes = 10;
        fw::file_op_counts cb;
        cb.writes = 1;
        cb.write_bytes = 99;
        check(op_total(ca) == 5 && byte_total(ca) == 10,
            "op_total and byte_total sum counts");
        check(byte_total(ca) < byte_total(cb), "byte_total compares bytes");

        std::vector<int> items = {5, 1, 3, 2, 4};
        stable_sort_by(items, false, [](int x, int y) {
            return (x < y) ? -1 : (x > y ? 1 : 0);
        });
        check(items == std::vector<int>({1, 2, 3, 4, 5}),
            "stable_sort_by ascending");
        stable_sort_by(items, true, [](int x, int y) {
            return (x < y) ? -1 : (x > y ? 1 : 0);
        });
        check(items == std::vector<int>({5, 4, 3, 2, 1}),
            "stable_sort_by descending");
    }

    void test_op_summary() {
        fw::file_op_counts c;
        c.creates = 2;
        c.reads = 15;
        c.writes = 3;
        c.closes = 2;
        check(fw::format_op_summary(c) == L"创2 读15 写3 关2",
            "op summary matches the compact form");
        fw::file_op_counts full;
        full.creates = 1;
        full.reads = 2;
        full.writes = 3;
        full.renames = 4;
        full.deletes = 5;
        full.closes = 6;
        check(fw::format_op_summary(full) == L"创1 读2 写3 改4 删5 关6",
            "op summary keeps create/read/write/rename/delete/close order");
        check(fw::format_op_summary(fw::file_op_counts{}) == L"-",
            "empty op summary is a dash");
    }

    // 盘符根目录（右键盘符展开出的 "C:\"）：DOS↔NT 路径换算必须成对，
    // 且只有设备名本身（不带尾分隔符）也要能换回 "C:\"——目录句柄枚举
    // 会剥掉尾部反斜杠做前缀匹配，命中根目录本身时拿到的就是这个形状。
    void test_drive_root_paths() {
        wchar_t sd[8] = {};
        const DWORD n = ::GetEnvironmentVariableW(L"SystemDrive", sd, 8);
        if (n == 0 || n >= 8) {
            check(true, "SystemDrive unavailable, drive root checks skipped");
            return;
        }
        const std::wstring root = std::wstring(sd) + L"\\";
        check(fw::is_directory_path(root), "drive root is a directory");
        const std::wstring nt = fw::dos_to_nt_path(root);
        check(!nt.empty(), "drive root converts to an NT path");
        std::wstring bare = nt;
        while (bare.size() > 1 && bare.back() == L'\\')
            bare.pop_back();
        check(fw::nt_to_dos_path(nt) == root,
            "drive root NT path converts back to the root");
        check(fw::nt_to_dos_path(bare) == root,
            "bare device name converts to the drive root");
        check(fw::nt_to_dos_path(bare + L"\\a.txt") == root + L"a.txt",
            "child of the drive root converts with the separator restored");
    }

    void test_multi_root_state() {
        fw::detail::monitor_state st(100, true, {}, false, {200});
        st.seed_snapshot(
            {{100, 1, L"a.exe"}, {110, 100, L"a_child.exe"}, {200, 1, L"b.exe"},
                {210, 200, L"b_child.exe"}, {300, 1, L"other.exe"}});
        st.on_create(110, 1, L"C:\\d\\a.txt");
        st.on_create(210, 2, L"C:\\d\\b.txt");
        st.on_create(300, 3, L"C:\\d\\c.txt");
        const auto r = st.build_report(5);
        check(r.root_pid == 100, "first root recorded in report");
        const auto *p110 = find_proc(r, 110);
        const auto *p210 = find_proc(r, 210);
        check(
            p110 != nullptr && p210 != nullptr && find_proc(r, 300) == nullptr,
            "descendants of all roots included, unrelated excluded");
        check(r.tree_total.creates == 2, "multi-root aggregate totals");
        check(find_proc(r, 100) != nullptr && find_proc(r, 200) != nullptr,
            "both roots reported");
    }

    void test_exec_target() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir =
            fs::temp_directory_path(ec) /
            ("fw_exec_" + std::to_string(::GetCurrentProcessId()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const fs::path file = dir / "a.txt";
        {
            std::ofstream ofs(file);
            ofs << "x";
        }
        check(fw::is_directory_path(dir.wstring()) &&
                  !fw::is_directory_path(file.wstring()) &&
                  !fw::is_directory_path((dir / "nope").wstring()),
            "is_directory_path distinguishes dir/file/missing");

        wchar_t self_buf[32768] = {};
        const DWORD self_n = ::GetModuleFileNameW(nullptr, self_buf, 32768);
        const std::wstring self(self_buf, self_n);
        auto resolved = fw::resolve_launch_target(self);
        check(resolved.has_value(), "resolve executable path");
        if (resolved) {
            check(::CompareStringOrdinal(resolved->exe_path.c_str(), -1,
                      self.c_str(), -1, TRUE) == CSTR_EQUAL &&
                      resolved->arguments.empty(),
                "executable path resolved unchanged");
        }

        auto none = fw::find_running_processes((dir / "nope.exe").wstring());
        check(none.has_value() && none->empty(),
            "missing executable has no running instances");

        auto self_running = fw::find_running_processes(self);
        bool contains_self = false;
        if (self_running) {
            for (const auto p : *self_running) {
                if (p == ::GetCurrentProcessId()) contains_self = true;
            }
        }
        check(self_running.has_value() && !contains_self,
            "current process excluded from running list");

        const std::wstring cmd = L"C:\\Windows\\System32\\cmd.exe";
        auto sp = fw::create_suspended_process(cmd, false);
        check(sp.has_value(), "create suspended cmd.exe");
        if (sp) {
            const std::uint32_t pid = sp->pid;
            check(pid != 0, "suspended process has pid");
            auto found = fw::find_running_processes(cmd);
            bool contains_pid = false;
            if (found) {
                for (const auto p : *found) {
                    if (p == pid) contains_pid = true;
                }
            }
            check(contains_pid, "suspended process found by image path");
            HANDLE h =
                ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (h != nullptr) {
                check(::TerminateProcess(h, 1) != 0,
                    "terminate suspended process");
                ::WaitForSingleObject(h, 3000);
                ::CloseHandle(h);
            }
        }

        auto sp2 = fw::create_suspended_process(cmd, false);
        check(sp2.has_value(), "create second suspended cmd.exe");
        if (sp2) {
            auto resumed = sp2->resume();
            check(resumed.has_value(), "resume suspended process");
            HANDLE h =
                ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, sp2->pid);
            if (h != nullptr) {
                ::TerminateProcess(h, 1);
                ::WaitForSingleObject(h, 3000);
                ::CloseHandle(h);
            }
        }

        fs::remove_all(dir, ec);
    }

    void test_find_file_users() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir =
            fs::temp_directory_path(ec) /
            ("fw_users_" + std::to_string(::GetCurrentProcessId()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const fs::path file = dir / "held.txt";
        {
            std::ofstream ofs(file);
            ofs << "x";
        }

        HANDLE held = ::CreateFileW(file.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

        auto res = fw::find_file_users(file.wstring());
        check(res.has_value(), "find_file_users on existing file");
        if (res) {
            check(has_pid(res->users, ::GetCurrentProcessId()),
                "current process reported as holding the file");
            check(res->backend == fw::user_query_backend::restart_manager,
                "primary backend is Restart Manager");
        }

        if (held != INVALID_HANDLE_VALUE) ::CloseHandle(held);

        // 关闭句柄后 RM 应查不到；兜底句柄枚举也不应再找到当前进程
        auto res2 = fw::find_file_users(file.wstring());
        check(
            res2.has_value() && !has_pid(res2->users, ::GetCurrentProcessId()),
            "closed handle is no longer reported");

        // 不存在的路径必须返回 unexpected
        check(!fw::find_file_users((dir / "nope.txt").wstring()).has_value(),
            "missing path returns unexpected");

        // 目录查询（非管理员走 Restart Manager 批量扫描目录内文件）
        {
            const fs::path nested = dir / "sub";
            fs::create_directories(nested, ec);
            const fs::path inner = nested / "inner.txt";
            {
                std::ofstream ofs(inner);
                ofs << "y";
            }
            HANDLE h2 = ::CreateFileW(inner.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            auto dir_res = fw::find_path_users(dir.wstring());
            check(dir_res.has_value(), "find_path_users on directory");
            if (dir_res) {
                check(dir_res->is_directory, "directory flag set");
                check(has_pid(dir_res->users, ::GetCurrentProcessId()),
                    "directory scan reports holder of nested file");
                check(dir_res->files_scanned >= 2,
                    "directory scan enumerated contained files");
            }
            if (h2 != INVALID_HANDLE_VALUE) ::CloseHandle(h2);

            // 文件查询同样走 find_path_users
            auto file_res = fw::find_path_users(file.wstring());
            check(file_res.has_value() && !file_res->is_directory,
                "find_path_users on file");

            // 预置取消标志：必须立即返回 unexpected 而不是做扫描
            std::atomic<bool> cancel{true};
            fw::user_query_options opts;
            opts.cancel = &cancel;
            auto cancelled = fw::find_path_users(file.wstring(), opts);
            check(!cancelled.has_value() && cancelled.error() == L"查询已取消",
                "pre-cancelled query returns unexpected");
        }

        fs::remove_all(dir, ec);
    }

    void test_monitor_bounded() {
        // 不管有没有管理员权限，这个调用都必须快速返回：
        // 非管理员 -> unexpected（带提权提示）；管理员 -> 正常报告。
        const auto t0 = std::chrono::steady_clock::now();
        auto res = fw::monitor_process_tree(::GetCurrentProcessId(), 300);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
                            .count();
        check(ms < 8000, "monitor_process_tree returns in bounded time");
        if (!res) {
            const std::wstring &e = res.error();
            check(e.find(L"管理员") != std::wstring::npos,
                "unprivileged failure carries elevation hint");
            std::println("  (ETW end-to-end skipped: unprivileged, {} ms)", ms);
        }
        else {
            const auto *self = find_proc(*res, ::GetCurrentProcessId());
            check(self != nullptr, "monitor report includes target process");
        }

        // 不存在的 PID 必须失败而不是挂住
        check(!fw::monitor_process_tree(0xFFFFFFF0u, 100).has_value(),
            "bogus pid returns unexpected");
    }

} // namespace

int main() {
    test_state_machine();
    test_path_mode_state();
    test_filter_logic();
    test_column_prefs();
    test_op_summary();
    test_drive_root_paths();
    test_multi_root_state();
    test_exec_target();
    test_find_file_users();
    test_monitor_bounded();

    if (failures == 0)
        std::puts("ALL TESTS PASSED");
    else
        std::println("{} TEST(S) FAILED", failures);
    return failures == 0 ? 0 : 1;
}
