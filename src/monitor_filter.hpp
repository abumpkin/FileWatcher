#pragma once

#include <cstddef>
#include <cwctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 监控界面的展示侧筛选纯逻辑（与 Win32 控件解耦，便于单测）：
// - 一级速筛：单个关键字，命中任一列即算匹配（忽略大小写）；
// - 二级精筛：多条 [列 + 包含/不包含 + 关键字] 条件按从左到右的
//   与/或组合；关键字为空的条件视为未启用、直接跳过；
// - 关键字高亮：找出文本中所有不重叠的命中区间 [start, end)；
// - 编辑框下拉速选：按当前筛选结果聚合某列的取值并去重。
namespace fw::filter {

    enum class join_mode {
        and_,
        or_
    };

    enum class match_op {
        contains,
        not_contains
    };

    struct condition {
        join_mode join = join_mode::and_;
        int column = 0;
        match_op op = match_op::contains;
        std::wstring keyword;
    };

    inline wchar_t fold_char(wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    }

    // 把单元格取值统一成视图：调用方既可以返回 std::wstring，也可以返回
    // std::wstring_view；返回的临时对象在完整表达式内仍然有效。
    inline std::wstring_view as_view(std::wstring_view v) noexcept {
        return v;
    }

    inline std::wstring_view as_view(const std::wstring &s) noexcept {
        return std::wstring_view(s.data(), s.size());
    }

    // 忽略大小写的子串匹配；空关键字视为命中任何文本。
    inline bool contains_ci(std::wstring_view text, std::wstring_view keyword) {
        if (keyword.empty()) return true;
        const size_t n = keyword.size();
        if (text.size() < n) return false;
        for (size_t i = 0; i + n <= text.size(); ++i) {
            bool ok = true;
            for (size_t j = 0; j < n; ++j) {
                if (fold_char(text[i + j]) != fold_char(keyword[j])) {
                    ok = false;
                    break;
                }
            }
            if (ok) return true;
        }
        return false;
    }

    inline bool condition_matches(std::wstring_view text, const condition &c) {
        if (c.keyword.empty()) return true;
        const bool hit = contains_ci(text, c.keyword);
        return c.op == match_op::contains ? hit : !hit;
    }

    // 二级精筛：跳过空关键字条件，其余按列表中从左到右依次组合，
    // 第一个有效条件作为基准，后续条件用各自的 join 合并。
    // 没有任何有效条件时视为全部匹配。
    template <typename CellFn>
    bool conditions_match(const std::vector<condition> &conds, CellFn &&cell) {
        bool have = false;
        bool acc = false;
        for (const condition &c : conds) {
            if (c.keyword.empty()) continue;
            const auto value = cell(c.column);
            const bool v = condition_matches(as_view(value), c);
            if (!have) {
                acc = v;
                have = true;
            }
            else if (c.join == join_mode::and_) {
                acc = acc && v;
            }
            else {
                acc = acc || v;
            }
        }
        return have ? acc : true;
    }

    // 找出 text 中所有不重叠的 keyword 命中区间（[start, end)），忽略大小写。
    inline std::vector<std::pair<size_t, size_t>> match_ranges(
        std::wstring_view text, std::wstring_view keyword) {
        std::vector<std::pair<size_t, size_t>> out;
        if (keyword.empty()) return out;
        const size_t n = keyword.size();
        size_t i = 0;
        while (i + n <= text.size()) {
            bool ok = true;
            for (size_t j = 0; j < n; ++j) {
                if (fold_char(text[i + j]) != fold_char(keyword[j])) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                out.emplace_back(i, i + n);
                i += n;
            }
            else {
                ++i;
            }
        }
        return out;
    }

    // 一级速筛：关键字为空时匹配全部，否则命中任一列即可。
    template <typename CellFn>
    bool quick_match(
        std::wstring_view keyword, int column_count, CellFn &&cell) {
        if (keyword.empty()) return true;
        for (int c = 0; c < column_count; ++c) {
            const auto value = cell(c);
            if (contains_ci(as_view(value), keyword)) return true;
        }
        return false;
    }

    // 从候选值中筛出包含 query 的项，忽略大小写去重（保留首次出现的写法），
    // 按首次出现顺序返回；limit 为 0 表示不限条数。
    inline std::vector<std::wstring> aggregate_values(
        const std::vector<std::wstring> &values, std::wstring_view query,
        size_t limit) {
        std::vector<std::wstring> out;
        std::vector<std::wstring> seen;
        for (const std::wstring &v : values) {
            if (v.empty() || !contains_ci(as_view(v), query)) continue;
            std::wstring key;
            key.reserve(v.size());
            for (const wchar_t c : v)
                key.push_back(fold_char(c));
            bool dup = false;
            for (const std::wstring &s : seen) {
                if (s == key) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            seen.push_back(std::move(key));
            out.push_back(v);
            if (limit != 0 && out.size() >= limit) break;
        }
        return out;
    }

} // namespace fw::filter
