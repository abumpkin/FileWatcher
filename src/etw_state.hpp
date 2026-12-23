#pragma once

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace fw {

    struct file_op_counts {
        std::uint64_t creates = 0;
        std::uint64_t reads = 0;
        std::uint64_t writes = 0;
        std::uint64_t renames = 0;
        std::uint64_t deletes = 0;
        std::uint64_t closes = 0;
        std::uint64_t read_bytes = 0;
        std::uint64_t write_bytes = 0;

        bool operator==(const file_op_counts &other) const = default;

        void add(const file_op_counts &o) noexcept {
            creates += o.creates;
            reads += o.reads;
            writes += o.writes;
            renames += o.renames;
            deletes += o.deletes;
            closes += o.closes;
            read_bytes += o.read_bytes;
            write_bytes += o.write_bytes;
        }

        [[nodiscard]] bool any() const noexcept {
            return creates != 0 || reads != 0 || writes != 0 || renames != 0 ||
                   deletes != 0 || closes != 0 || read_bytes != 0 ||
                   write_bytes != 0;
        }
    };

    enum class monitor_event_kind {
        file_op,
        process_start
    };

    enum class file_op_kind {
        create,
        read,
        write,
        rename,
        delete_path,
        set_delete,
        close
    };

    // 事件明细（由 monitor_session::drain_events() 返回）。
    struct monitor_event {
        monitor_event_kind kind = monitor_event_kind::file_op;
        file_op_kind op = file_op_kind::create; // file_op 时有效
        std::uint64_t timestamp = 0;            // FILETIME（UTC，100ns）
        std::uint32_t pid = 0;
        std::uint32_t parent_pid = 0;  // 仅 process_start
        std::uint32_t thread_id = 0;   // 发起操作的线程
        std::wstring image_name;       // 所属进程映像名
        std::wstring path;             // 文件路径或进程映像路径
        std::uint64_t file_object = 0; // 仅 file_op：Kernel-File 的 FileObject
        std::uint64_t file_key = 0;    // 仅 file_op：Kernel-File 的 FileKey
        std::uint64_t extra_information = 0; // SetDelete/DeletePath/RenamePath
        std::uint32_t io_flags = 0;          // read/write 的 IOFlags
        std::uint32_t extra_flags = 0;       // read/write 的 ExtraFlags（v1）
        std::uint32_t info_class = 0;        // SetDelete/DeletePath/RenamePath
        std::uint32_t create_options = 0;    // create 的 CreateOptions
        std::uint32_t create_attributes = 0; // create 的 CreateAttributes
        std::uint32_t share_access = 0;      // create 的 ShareAccess
        std::uint64_t size = 0;              // read/write 的 IOSize
        std::uint64_t offset = 0;            // read/write 的 ByteOffset
    };

    // 单条路径上的操作计数（该路径发生了什么）。
    struct path_file_stats {
        std::wstring path;
        file_op_counts counts;
    };

    struct process_file_stats {
        std::uint32_t pid = 0;
        std::uint32_t parent_pid = 0;
        std::wstring image_name; // 映像名/路径；快照来源的通常是 exe 名
        file_op_counts counts;   // 该进程自己的文件操作计数
        // 该进程触及过的去重路径及各自的操作计数（按路径排序）。
        std::vector<path_file_stats> paths;
    };

    // 紧凑的操作计数摘要，例如「创2 读15 写3 关2」；只列非零项，全零为 "-"。
    inline std::wstring format_op_summary(const file_op_counts &c) {
        std::wstring out;
        const auto add = [&out](const wchar_t *label, std::uint64_t n) {
            if (n == 0) return;
            if (!out.empty()) out += L' ';
            out += label;
            out += std::to_wstring(n);
        };
        add(L"创", c.creates);
        add(L"读", c.reads);
        add(L"写", c.writes);
        add(L"改", c.renames);
        add(L"删", c.deletes);
        add(L"关", c.closes);
        return out.empty() ? std::wstring(L"-") : out;
    }

    struct monitor_report {
        std::uint32_t root_pid = 0;
        unsigned long duration_ms = 0;
        std::vector<process_file_stats> processes; // 每个进程单独统计
        file_op_counts tree_total;                 // 目标进程及全部后代的汇总
        std::uint64_t events_seen = 0;             // 回调收到的 ETW 记录数
        std::wstring path_filter; // 路径监控模式下的过滤路径（已规范化）
        bool path_is_dir = false; // 路径监控模式：目录（含子树）还是单个文件
    };

    namespace detail {

        struct snapshot_entry {
            std::uint32_t pid = 0;
            std::uint32_t parent_pid = 0;
            std::wstring image_name;
        };

        // 与 ETW 解耦的纯状态机：进程树成员 + 每个进程的文件操作统计。
        // 单独拆出来是为了让统计逻辑能在没有管理员权限时被测试直接喂事件。
        class monitor_state {
            public:
            explicit monitor_state(std::uint32_t root_pid,
                bool track_children = true,
                const std::wstring &path_filter = {}, bool path_is_dir = false,
                const std::vector<std::uint32_t> &extra_roots = {})
                : root_pid_(root_pid), track_children_(track_children),
                  path_filter_(path_filter), path_is_dir_(path_is_dir) {
                while (
                    path_filter_.size() > 3 && (path_filter_.back() == L'\\' ||
                                                   path_filter_.back() == L'/'))
                    path_filter_.pop_back();
                path_mode_ = !path_filter_.empty();
                if (!path_mode_) {
                    roots_.push_back(root_pid_);
                    for (const std::uint32_t p : extra_roots) {
                        if (p != 0 && std::find(roots_.begin(), roots_.end(),
                                          p) == roots_.end())
                            roots_.push_back(p);
                    }
                    for (const std::uint32_t p : roots_) {
                        node root;
                        root.parent_pid = 0;
                        procs_.emplace(p, std::move(root));
                    }
                }
            }

            [[nodiscard]] bool is_tracked(std::uint32_t pid) const {
                return path_mode_ || procs_.contains(pid);
            }

            [[nodiscard]] bool is_path_mode() const noexcept {
                return path_mode_;
            }

            // 路径是否落在监控范围内：文件按完整路径精确匹配（忽略大小写），
            // 目录同时匹配其下任意子路径（要求路径分隔处边界一致）。
            [[nodiscard]] bool path_matches(const std::wstring &path) const {
                if (!path_mode_ || path.empty()) return false;
                std::wstring p = path;
                while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/'))
                    p.pop_back();
                const auto fold = [](wchar_t c) {
                    return static_cast<wchar_t>(std::towlower(c));
                };
                const size_t n = path_filter_.size();
                if (p.size() < n) return false;
                for (size_t i = 0; i < n; ++i) {
                    if (fold(p[i]) != fold(path_filter_[i])) return false;
                }
                if (p.size() == n) return true;
                if (!path_is_dir_) return false;
                // 盘符根目录（"D:\"）的过滤器本身以分隔符结尾，
                // 前缀命中后子路径直接跟在后面，没有再叠一个分隔符。
                if (path_filter_[n - 1] == L'\\' || path_filter_[n - 1] == L'/')
                    return true;
                return p[n] == L'\\' || p[n] == L'/';
            }

            // 该进程记录的映像名；不在树内返回空串。
            [[nodiscard]] std::wstring image_for(std::uint32_t pid) const {
                const auto it = procs_.find(pid);
                return it == procs_.end() ? std::wstring{}
                                          : it->second.image_name;
            }

            // 该进程已记录的某 FileObject 对应的路径；未知返回空串。
            // FileObject 是内核对象指针，系统范围内唯一（句柄继承/复制后
            // 多个进程共用同一个值），所以映射按 FileObject 全局保存。
            [[nodiscard]] std::wstring path_for(
                std::uint32_t pid, std::uint64_t file_object) const {
                if (!path_mode_ && !procs_.contains(pid)) return {};
                const auto oit = open_files_.find(file_object);
                return oit == open_files_.end() ? std::wstring{} : oit->second;
            }

            // 用监控开始时的一次性进程快照，按父链闭包补齐目标进程的后代。
            void seed_snapshot(const std::vector<snapshot_entry> &entries) {
                if (path_mode_) {
                    for (const auto &e : entries) {
                        node n;
                        n.parent_pid = e.parent_pid;
                        n.image_name = e.image_name;
                        procs_.emplace(e.pid, std::move(n));
                    }
                    return;
                }
                for (const auto &e : entries) {
                    if (std::find(roots_.begin(), roots_.end(), e.pid) ==
                        roots_.end())
                        continue;
                    auto it = procs_.find(e.pid);
                    if (it != procs_.end()) {
                        it->second.parent_pid = e.parent_pid;
                        it->second.image_name = e.image_name;
                    }
                }
                if (!track_children_) return;

                std::unordered_map<std::uint32_t,
                    std::vector<const snapshot_entry *>>
                    children;
                for (const auto &e : entries)
                    children[e.parent_pid].push_back(&e);
                std::vector<std::uint32_t> queue = roots_;
                for (size_t i = 0; i < queue.size(); ++i) {
                    const std::uint32_t parent = queue[i];
                    auto it = children.find(parent);
                    if (it == children.end()) continue;
                    for (const snapshot_entry *child : it->second) {
                        if (procs_.contains(child->pid)) continue;
                        node n;
                        n.parent_pid = parent;
                        n.image_name = child->image_name;
                        procs_.emplace(child->pid, std::move(n));
                        queue.push_back(child->pid);
                    }
                }
            }

            // 监控期间新出现的进程：父在树里才纳入；先挂起再固定点，容忍事件乱序。
            // 返回本次新纳入树内的进程（可能包括之前挂起、这次才连上的）。
            std::vector<snapshot_entry> on_process_start(std::uint32_t pid,
                std::uint32_t parent_pid, const std::wstring &image_name) {
                std::vector<snapshot_entry> added;
                if (path_mode_) {
                    auto it = procs_.find(pid);
                    if (it == procs_.end()) {
                        node n;
                        n.parent_pid = parent_pid;
                        n.image_name = image_name;
                        procs_.emplace(pid, std::move(n));
                    }
                    else if (!image_name.empty()) {
                        it->second.image_name = image_name;
                    }
                    return added;
                }
                if (!track_children_ || procs_.contains(pid)) return added;
                pending_.push_back({pid, parent_pid, image_name});
                bool changed = true;
                while (changed) {
                    changed = false;
                    for (auto it = pending_.begin(); it != pending_.end();) {
                        if (procs_.contains(it->pid)) {
                            it = pending_.erase(it);
                            continue;
                        }
                        if (procs_.contains(it->parent_pid)) {
                            const snapshot_entry e = *it;
                            node n;
                            n.parent_pid = e.parent_pid;
                            n.image_name = e.image_name;
                            procs_.emplace(e.pid, std::move(n));
                            added.push_back(e);
                            it = pending_.erase(it);
                            changed = true;
                        }
                        else {
                            ++it;
                        }
                    }
                }
                return added;
            }

            void on_create(std::uint32_t pid, std::uint64_t file_object,
                const std::wstring &path) {
                if (path_mode_) {
                    if (!path_matches(path)) return;
                    node &n = ensure_node(pid);
                    ++n.counts.creates;
                    open_files_[file_object] = path;
                    ++n.paths[path].creates;
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.creates;
                if (!path.empty()) {
                    open_files_[file_object] = path;
                    ++n->paths[path].creates;
                }
            }

            void on_read(std::uint32_t pid, std::uint64_t file_object,
                std::uint32_t size) {
                if (path_mode_) {
                    const auto it = open_files_.find(file_object);
                    if (it == open_files_.end() || !path_matches(it->second))
                        return;
                    node &n = ensure_node(pid);
                    ++n.counts.reads;
                    n.counts.read_bytes += size;
                    auto &pc = n.paths[it->second];
                    ++pc.reads;
                    pc.read_bytes += size;
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.reads;
                n->counts.read_bytes += size;
                const auto it = open_files_.find(file_object);
                if (it != open_files_.end()) {
                    auto &pc = n->paths[it->second];
                    ++pc.reads;
                    pc.read_bytes += size;
                }
            }

            void on_write(std::uint32_t pid, std::uint64_t file_object,
                std::uint32_t size) {
                if (path_mode_) {
                    const auto it = open_files_.find(file_object);
                    if (it == open_files_.end() || !path_matches(it->second))
                        return;
                    node &n = ensure_node(pid);
                    ++n.counts.writes;
                    n.counts.write_bytes += size;
                    auto &pc = n.paths[it->second];
                    ++pc.writes;
                    pc.write_bytes += size;
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.writes;
                n->counts.write_bytes += size;
                const auto it = open_files_.find(file_object);
                if (it != open_files_.end()) {
                    auto &pc = n->paths[it->second];
                    ++pc.writes;
                    pc.write_bytes += size;
                }
            }

            void on_rename(std::uint32_t pid, std::uint64_t file_object,
                const std::wstring &new_path) {
                if (path_mode_) {
                    if (!path_matches(new_path)) {
                        open_files_.erase(file_object);
                        return;
                    }
                    node &n = ensure_node(pid);
                    ++n.counts.renames;
                    open_files_[file_object] = new_path;
                    ++n.paths[new_path].renames;
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.renames;
                if (!new_path.empty()) {
                    open_files_[file_object] = new_path;
                    ++n->paths[new_path].renames;
                }
            }

            void on_delete(std::uint32_t pid, std::uint64_t file_object,
                const std::wstring &path) {
                if (path_mode_) {
                    std::wstring matched;
                    if (!path.empty()) {
                        if (!path_matches(path)) return;
                        matched = path;
                        open_files_[file_object] = path;
                    }
                    else {
                        const auto it = open_files_.find(file_object);
                        if (it == open_files_.end() ||
                            !path_matches(it->second))
                            return;
                        matched = it->second;
                    }
                    node &n = ensure_node(pid);
                    ++n.counts.deletes;
                    ++n.paths[matched].deletes;
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.deletes;
                if (!path.empty()) {
                    open_files_[file_object] = path;
                    ++n->paths[path].deletes;
                }
                else {
                    const auto it = open_files_.find(file_object);
                    if (it != open_files_.end()) ++n->paths[it->second].deletes;
                }
            }

            void on_close(std::uint32_t pid, std::uint64_t file_object) {
                if (path_mode_) {
                    const auto it = open_files_.find(file_object);
                    if (it == open_files_.end()) return;
                    if (path_matches(it->second)) {
                        node &n = ensure_node(pid);
                        ++n.counts.closes;
                        ++n.paths[it->second].closes;
                    }
                    open_files_.erase(it);
                    return;
                }
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.closes;
                const auto it = open_files_.find(file_object);
                if (it != open_files_.end()) {
                    ++n->paths[it->second].closes;
                    open_files_.erase(it);
                }
            }

            std::uint64_t events_seen = 0;

            monitor_report build_report(unsigned long duration_ms) const {
                monitor_report r;
                r.root_pid = root_pid_;
                r.duration_ms = duration_ms;
                r.events_seen = events_seen;
                r.path_filter = path_filter_;
                r.path_is_dir = path_is_dir_;
                r.processes.reserve(procs_.size());
                for (const auto &[pid, n] : procs_) {
                    if (path_mode_ && !n.counts.any()) continue;
                    process_file_stats s;
                    s.pid = pid;
                    s.parent_pid = n.parent_pid;
                    s.image_name = n.image_name;
                    s.counts = n.counts;
                    s.paths.reserve(n.paths.size());
                    for (const auto &[path, counts] : n.paths)
                        s.paths.push_back({path, counts});
                    r.tree_total.add(n.counts);
                    r.processes.push_back(std::move(s));
                }
                std::sort(r.processes.begin(), r.processes.end(),
                    [](const process_file_stats &a,
                        const process_file_stats &b) {
                        return a.pid < b.pid;
                    });
                return r;
            }

            private:
            struct node {
                std::uint32_t parent_pid = 0;
                std::wstring image_name;
                file_op_counts counts;
                // 该进程触及过的路径 → 这条路径上的操作计数（按路径排序）。
                std::map<std::wstring, file_op_counts> paths;
            };

            node *find_node(std::uint32_t pid) {
                const auto it = procs_.find(pid);
                return it == procs_.end() ? nullptr : &it->second;
            }

            node &ensure_node(std::uint32_t pid) {
                return procs_.try_emplace(pid).first->second;
            }

            std::uint32_t root_pid_ = 0;
            bool track_children_ = true;
            std::wstring path_filter_;
            bool path_is_dir_ = false;
            bool path_mode_ = false;
            // 非路径模式下的根进程列表：root_pid_ 在首位，随后是 extra_roots。
            std::vector<std::uint32_t> roots_;
            std::unordered_map<std::uint32_t, node> procs_;
            std::vector<snapshot_entry> pending_;
            // FileObject 全局映射：Create 时写入，Close 时删除，用于还原路径。
            std::unordered_map<std::uint64_t, std::wstring> open_files_;
        };

    } // namespace detail
} // namespace fw
