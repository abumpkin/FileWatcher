#pragma once

#include "etw_state.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// 监控界面的列布局偏好（与 Win32 控件解耦，便于单测）：
// - order：逻辑列 id 的显示顺序（始终是 0..count-1 的排列）；
// - visible：按逻辑列 id 索引的显示开关，至少保留一列；
// - widths：按逻辑列 id 索引的列宽（96 DPI 基准像素）；
// - sort_column / sort_descending：按哪一逻辑列排序及方向；
// - 提供轻量 INI 风格文本的序列化/解析，用于程序目录下的偏好文件。
namespace fw::columns {

    struct table_prefs {
        std::vector<int> order;
        std::vector<bool> visible;
        std::vector<int> widths;
        int sort_column = -1; // 逻辑列 id；-1 表示不排序
        bool sort_descending = false;
        // 路径列是否随内容自动加宽（默认开启）；用户手动调整过路径列宽后关闭，
        // 以免手动缩窄的列宽被内容自动撑回去。
        bool auto_fit_path = true;
        // 事件页二级筛选条件区是否折叠（默认展开）。只折叠界面，条件照常生效；
        // 路径页没有二级条件，该字段对路径表无意义但仍随表持久化。
        bool filter_collapsed = false;

        bool operator==(const table_prefs &other) const = default;
    };

    struct column_prefs {
        table_prefs events;
        table_prefs paths;

        bool operator==(const column_prefs &other) const = default;
    };

    inline table_prefs make_default_table(
        int count, const std::vector<int> &default_widths) {
        table_prefs t;
        if (count <= 0) return t;
        t.order.resize(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i)
            t.order[static_cast<size_t>(i)] = i;
        t.visible.assign(static_cast<size_t>(count), true);
        t.widths.resize(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const int w = i < static_cast<int>(default_widths.size())
                              ? default_widths[static_cast<size_t>(i)]
                              : 0;
            t.widths[static_cast<size_t>(i)] = w > 0 ? w : 80;
        }
        return t;
    }

    // 修复损坏或缺失的偏好：保证 order 是合法排列、visible 至少有一列、
    // widths 非零且在合理范围内、sort_column 合法。
    inline void normalize_table(
        table_prefs &t, int count, const std::vector<int> &default_widths) {
        if (count <= 0) {
            t = {};
            return;
        }
        const size_t n = static_cast<size_t>(count);

        std::vector<int> widths(n);
        for (int i = 0; i < count; ++i) {
            int base = i < static_cast<int>(default_widths.size())
                           ? default_widths[static_cast<size_t>(i)]
                           : 0;
            if (base <= 0) base = 80;
            int v = i < static_cast<int>(t.widths.size())
                        ? t.widths[static_cast<size_t>(i)]
                        : 0;
            if (v <= 0) v = base;
            if (v < 10) v = 10;
            if (v > 30000) v = 30000;
            widths[static_cast<size_t>(i)] = v;
        }
        t.widths = std::move(widths);

        t.visible.resize(n, true);
        bool any_visible = false;
        for (const bool v : t.visible)
            any_visible = any_visible || v;
        if (!any_visible) t.visible[0] = true;

        std::vector<int> cleaned;
        cleaned.reserve(n);
        std::vector<bool> seen(n, false);
        for (const int id : t.order) {
            if (id < 0 || id >= count) continue;
            if (seen[static_cast<size_t>(id)]) continue;
            seen[static_cast<size_t>(id)] = true;
            cleaned.push_back(id);
        }
        for (int id = 0; id < count; ++id) {
            if (!seen[static_cast<size_t>(id)]) cleaned.push_back(id);
        }
        t.order = std::move(cleaned);

        if (t.sort_column < 0 || t.sort_column >= count) {
            t.sort_column = -1;
            t.sort_descending = false;
        }
    }

    inline std::vector<int> visible_columns(const table_prefs &t) {
        std::vector<int> out;
        out.reserve(t.order.size());
        for (const int id : t.order) {
            if (id < 0 || static_cast<size_t>(id) >= t.visible.size()) continue;
            if (t.visible[static_cast<size_t>(id)]) out.push_back(id);
        }
        return out;
    }

    inline int visible_count(const table_prefs &t) {
        int n = 0;
        for (const bool v : t.visible) {
            if (v) ++n;
        }
        return n;
    }

    // 设置某列的显示开关；隐藏最后一列时返回 false 且不修改。
    inline bool set_column_visible(table_prefs &t, int id, bool show) {
        if (id < 0 || static_cast<size_t>(id) >= t.visible.size()) return false;
        if (!show) {
            if (!t.visible[static_cast<size_t>(id)]) return true;
            if (visible_count(t) <= 1) return false;
            t.visible[static_cast<size_t>(id)] = false;
        }
        else {
            t.visible[static_cast<size_t>(id)] = true;
        }
        return true;
    }

    // 用户拖动列头后把新的可见列顺序写回。new_visible 必须正好是当前
    // 可见列的一个排列；隐藏列保留在 order 中的原位置不动。
    inline bool apply_visible_order(
        table_prefs &t, const std::vector<int> &new_visible) {
        std::vector<int> current_visible;
        for (const int id : t.order) {
            if (id < 0 || static_cast<size_t>(id) >= t.visible.size()) continue;
            if (t.visible[static_cast<size_t>(id)])
                current_visible.push_back(id);
        }
        if (new_visible.size() != current_visible.size()) return false;
        std::vector<bool> seen(t.visible.size(), false);
        for (const int id : new_visible) {
            if (id < 0 || static_cast<size_t>(id) >= t.visible.size())
                return false;
            if (!t.visible[static_cast<size_t>(id)]) return false;
            if (seen[static_cast<size_t>(id)]) return false;
            seen[static_cast<size_t>(id)] = true;
        }
        size_t next = 0;
        for (int &slot : t.order) {
            if (slot < 0 || static_cast<size_t>(slot) >= t.visible.size())
                continue;
            if (t.visible[static_cast<size_t>(slot)])
                slot = new_visible[next++];
        }
        return true;
    }

    inline int compare_u64(std::uint64_t a, std::uint64_t b) {
        if (a < b) return -1;
        if (a > b) return 1;
        return 0;
    }

    inline int compare_text_ci(std::wstring_view a, std::wstring_view b) {
        const size_t n = std::min(a.size(), b.size());
        for (size_t i = 0; i < n; ++i) {
            const wchar_t ca = static_cast<wchar_t>(std::towlower(a[i]));
            const wchar_t cb = static_cast<wchar_t>(std::towlower(b[i]));
            if (ca < cb) return -1;
            if (ca > cb) return 1;
        }
        if (a.size() == b.size()) return 0;
        return a.size() < b.size() ? -1 : 1;
    }

    // 事件页 19 列中哪些按文本排序（其余按数值/时间字段排序）。
    // 文本列：进程、路径、说明；操作/类型按枚举顺序排更符合直觉。
    inline bool event_column_uses_text(int column) {
        return column == 7 || column == 17 || column == 18;
    }

    inline bool event_column_is_numeric(int column) {
        return column >= 0 && column < 19 && !event_column_uses_text(column);
    }

    inline bool path_column_is_numeric(int column) {
        return column == 0 || column == 3 || column == 4;
    }

    inline std::uint64_t op_total(const file_op_counts &c) {
        return c.creates + c.reads + c.writes + c.renames + c.deletes +
               c.closes;
    }

    inline std::uint64_t byte_total(const file_op_counts &c) {
        return c.read_bytes + c.write_bytes;
    }

    // 事件页的数值比较：按字段实体比较，不解析显示文本（避免 "99"/"100"
    // 之类的字典序错误）。文本列返回 0，由调用方用事件文本比较。
    inline int compare_event_numeric(
        const monitor_event &a, const monitor_event &b, int column) {
        const auto is_read_write = [](const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   (e.op == file_op_kind::read || e.op == file_op_kind::write);
        };
        const auto is_info_event = [](const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   (e.op == file_op_kind::set_delete ||
                       e.op == file_op_kind::delete_path ||
                       e.op == file_op_kind::rename);
        };
        const auto is_create = [](const monitor_event &e) {
            return e.kind == monitor_event_kind::file_op &&
                   e.op == file_op_kind::create;
        };
        switch (column) {
        case 0:
            return compare_u64(a.timestamp, b.timestamp);
        case 1:
            return compare_u64(static_cast<std::uint64_t>(a.kind),
                static_cast<std::uint64_t>(b.kind));
        case 2: {
            const auto key = [](const monitor_event &e) -> std::uint64_t {
                return e.kind == monitor_event_kind::process_start
                           ? 100ULL
                           : static_cast<std::uint64_t>(e.op);
            };
            return compare_u64(key(a), key(b));
        }
        case 3:
            return compare_u64(a.pid, b.pid);
        case 4: {
            const auto key = [](const monitor_event &e) -> std::uint64_t {
                return e.kind == monitor_event_kind::process_start
                           ? static_cast<std::uint64_t>(e.parent_pid)
                           : static_cast<std::uint64_t>(e.thread_id);
            };
            return compare_u64(key(a), key(b));
        }
        case 5:
            return compare_u64(a.file_object, b.file_object);
        case 6:
            return compare_u64(a.file_key, b.file_key);
        case 8:
            return compare_u64(
                is_read_write(a) ? a.size : 0, is_read_write(b) ? b.size : 0);
        case 9:
            return compare_u64(is_read_write(a) ? a.offset : 0,
                is_read_write(b) ? b.offset : 0);
        case 10:
            return compare_u64(is_read_write(a) ? a.io_flags : 0,
                is_read_write(b) ? b.io_flags : 0);
        case 11:
            return compare_u64(is_read_write(a) ? a.extra_flags : 0,
                is_read_write(b) ? b.extra_flags : 0);
        case 12:
            return compare_u64(is_info_event(a) ? a.info_class : 0,
                is_info_event(b) ? b.info_class : 0);
        case 13:
            return compare_u64(is_info_event(a) ? a.extra_information : 0,
                is_info_event(b) ? b.extra_information : 0);
        case 14:
            return compare_u64(is_create(a) ? a.create_options : 0,
                is_create(b) ? b.create_options : 0);
        case 15:
            return compare_u64(is_create(a) ? a.share_access : 0,
                is_create(b) ? b.share_access : 0);
        case 16:
            return compare_u64(is_create(a) ? a.create_attributes : 0,
                is_create(b) ? b.create_attributes : 0);
        default:
            return 0;
        }
    }

    // 按比较函数的符号排序；降序时反转比较方向，相等项保持原有相对顺序。
    template <typename T, typename Compare>
    void stable_sort_by(
        std::vector<T> &items, bool descending, Compare compare) {
        if (descending) {
            std::stable_sort(
                items.begin(), items.end(), [&compare](const T &a, const T &b) {
                    return compare(a, b) > 0;
                });
        }
        else {
            std::stable_sort(
                items.begin(), items.end(), [&compare](const T &a, const T &b) {
                    return compare(a, b) < 0;
                });
        }
    }

    inline std::string serialize_table(const table_prefs &t) {
        std::string out;
        out += "order=";
        for (size_t i = 0; i < t.order.size(); ++i) {
            if (i != 0) out += ',';
            out += std::to_string(t.order[i]);
        }
        out += "\nvisible=";
        for (size_t i = 0; i < t.visible.size(); ++i) {
            if (i != 0) out += ',';
            out += t.visible[i] ? '1' : '0';
        }
        out += "\nwidths=";
        for (size_t i = 0; i < t.widths.size(); ++i) {
            if (i != 0) out += ',';
            out += std::to_string(t.widths[i]);
        }
        out += "\nsort=" + std::to_string(t.sort_column);
        out += "\ndesc=" + std::string(t.sort_descending ? "1" : "0");
        out += "\nauto_path=" + std::string(t.auto_fit_path ? "1" : "0");
        out += "\ncollapsed=" + std::string(t.filter_collapsed ? "1" : "0");
        out += '\n';
        return out;
    }

    inline std::string serialize(const column_prefs &p) {
        std::string out = "# filewatcher monitor column preferences\n";
        out += "[events]\n" + serialize_table(p.events);
        out += "[paths]\n" + serialize_table(p.paths);
        return out;
    }

    inline std::string_view trim_sv(std::string_view s) {
        size_t a = 0;
        while (a < s.size() &&
               (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
            ++a;
        size_t b = s.size();
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                            s[b - 1] == '\r' || s[b - 1] == '\n'))
            --b;
        return s.substr(a, b - a);
    }

    inline bool parse_int_sv(std::string_view s, int &out) {
        s = trim_sv(s);
        if (s.empty()) return false;
        int value = 0;
        const auto *begin = s.data();
        const auto *end = s.data() + s.size();
        const auto res = std::from_chars(begin, end, value);
        if (res.ec != std::errc{} || res.ptr != end) return false;
        out = value;
        return true;
    }

    inline bool parse_int_list(std::string_view value, std::vector<int> &out) {
        out.clear();
        value = trim_sv(value);
        if (value.empty()) return true;
        while (true) {
            const size_t comma = value.find(',');
            const std::string_view part = trim_sv(value.substr(0, comma));
            int v = 0;
            if (!parse_int_sv(part, v)) return false;
            out.push_back(v);
            if (comma == std::string_view::npos) break;
            value.remove_prefix(comma + 1);
        }
        return true;
    }

    inline bool parse_bool_sv(std::string_view s, bool &out) {
        s = trim_sv(s);
        if (s == "1" || s == "true" || s == "yes") {
            out = true;
            return true;
        }
        if (s == "0" || s == "false" || s == "no") {
            out = false;
            return true;
        }
        int v = 0;
        if (!parse_int_sv(s, v)) return false;
        out = v != 0;
        return true;
    }

    // 解析偏好文本；缺失或损坏的键保留默认值，解析完再 normalize 兜底。
    inline column_prefs parse(std::string_view text, int event_count,
        const std::vector<int> &event_widths, int path_count,
        const std::vector<int> &path_widths) {
        column_prefs result;
        result.events = make_default_table(event_count, event_widths);
        result.paths = make_default_table(path_count, path_widths);

        int section = 0; // 0=无 1=events 2=paths
        while (!text.empty()) {
            const size_t nl = text.find('\n');
            const std::string_view raw =
                nl == std::string_view::npos ? text : text.substr(0, nl);
            text = nl == std::string_view::npos ? std::string_view{}
                                                : text.substr(nl + 1);
            const std::string_view line = trim_sv(raw);
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line.front() == '[' && line.back() == ']') {
                const std::string_view name =
                    trim_sv(line.substr(1, line.size() - 2));
                if (name == "events")
                    section = 1;
                else if (name == "paths")
                    section = 2;
                else
                    section = 0;
                continue;
            }
            if (section == 0) continue;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            const std::string_view key = trim_sv(line.substr(0, eq));
            const std::string_view val = trim_sv(line.substr(eq + 1));
            table_prefs &t = section == 1 ? result.events : result.paths;
            if (key == "order") {
                std::vector<int> v;
                if (parse_int_list(val, v)) t.order = std::move(v);
            }
            else if (key == "visible") {
                std::vector<int> v;
                if (parse_int_list(val, v)) {
                    t.visible.assign(v.size(), false);
                    for (size_t i = 0; i < v.size(); ++i)
                        t.visible[i] = v[i] != 0;
                }
            }
            else if (key == "widths") {
                std::vector<int> v;
                if (parse_int_list(val, v)) t.widths = std::move(v);
            }
            else if (key == "sort") {
                int v = 0;
                if (parse_int_sv(val, v)) t.sort_column = v;
            }
            else if (key == "desc") {
                bool v = false;
                if (parse_bool_sv(val, v)) t.sort_descending = v;
            }
            else if (key == "auto_path") {
                bool v = true;
                if (parse_bool_sv(val, v)) t.auto_fit_path = v;
            }
            else if (key == "collapsed") {
                bool v = false;
                if (parse_bool_sv(val, v)) t.filter_collapsed = v;
            }
        }
        normalize_table(result.events, event_count, event_widths);
        normalize_table(result.paths, path_count, path_widths);
        return result;
    }

} // namespace fw::columns
