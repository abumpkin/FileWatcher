#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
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

    struct process_file_stats {
        std::uint32_t pid = 0;
        std::uint32_t parent_pid = 0;
        std::wstring image_name;         // 映像名/路径；快照来源的通常是 exe 名
        file_op_counts counts;           // 该进程自己的文件操作计数
        std::vector<std::wstring> paths; // 该进程触及过的去重路径
    };

    struct monitor_report {
        std::uint32_t root_pid = 0;
        unsigned long duration_ms = 0;
        std::vector<process_file_stats> processes; // 每个进程单独统计
        file_op_counts tree_total;                 // 目标进程及全部后代的汇总
        std::uint64_t events_seen = 0;             // 回调收到的 ETW 记录数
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
            explicit monitor_state(
                std::uint32_t root_pid, bool track_children = true)
                : root_pid_(root_pid), track_children_(track_children) {
                node root;
                root.parent_pid = 0;
                procs_.emplace(root_pid, std::move(root));
            }

            [[nodiscard]] bool is_tracked(std::uint32_t pid) const {
                return procs_.contains(pid);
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
                if (!procs_.contains(pid)) return {};
                const auto oit = open_files_.find(file_object);
                return oit == open_files_.end() ? std::wstring{} : oit->second;
            }

            // 用监控开始时的一次性进程快照，按父链闭包补齐目标进程的后代。
            void seed_snapshot(const std::vector<snapshot_entry> &entries) {
                const snapshot_entry *root_entry = nullptr;
                for (const auto &e : entries) {
                    if (e.pid == root_pid_) root_entry = &e;
                }
                if (root_entry != nullptr) {
                    auto it = procs_.find(root_pid_);
                    if (it != procs_.end()) {
                        it->second.parent_pid = root_entry->parent_pid;
                        it->second.image_name = root_entry->image_name;
                    }
                }
                if (!track_children_) return;

                std::unordered_map<std::uint32_t,
                    std::vector<const snapshot_entry *>>
                    children;
                for (const auto &e : entries)
                    children[e.parent_pid].push_back(&e);
                std::vector<std::uint32_t> queue{root_pid_};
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
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.creates;
                if (!path.empty()) {
                    open_files_[file_object] = path;
                    n->paths.insert(path);
                }
            }

            void on_read(std::uint32_t pid, std::uint64_t file_object,
                std::uint32_t size) {
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.reads;
                n->counts.read_bytes += size;
                const auto it = open_files_.find(file_object);
                if (it != open_files_.end()) n->paths.insert(it->second);
            }

            void on_write(std::uint32_t pid, std::uint64_t file_object,
                std::uint32_t size) {
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.writes;
                n->counts.write_bytes += size;
                const auto it = open_files_.find(file_object);
                if (it != open_files_.end()) n->paths.insert(it->second);
            }

            void on_rename(std::uint32_t pid, std::uint64_t file_object,
                const std::wstring &new_path) {
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.renames;
                if (!new_path.empty()) {
                    open_files_[file_object] = new_path;
                    n->paths.insert(new_path);
                }
            }

            void on_delete(std::uint32_t pid, std::uint64_t file_object,
                const std::wstring &path) {
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.deletes;
                if (!path.empty()) {
                    open_files_[file_object] = path;
                    n->paths.insert(path);
                }
                else {
                    const auto it = open_files_.find(file_object);
                    if (it != open_files_.end()) n->paths.insert(it->second);
                }
            }

            void on_close(std::uint32_t pid, std::uint64_t file_object) {
                node *n = find_node(pid);
                if (n == nullptr) return;
                ++n->counts.closes;
                open_files_.erase(file_object);
            }

            std::uint64_t events_seen = 0;

            monitor_report build_report(unsigned long duration_ms) const {
                monitor_report r;
                r.root_pid = root_pid_;
                r.duration_ms = duration_ms;
                r.events_seen = events_seen;
                r.processes.reserve(procs_.size());
                for (const auto &[pid, n] : procs_) {
                    process_file_stats s;
                    s.pid = pid;
                    s.parent_pid = n.parent_pid;
                    s.image_name = n.image_name;
                    s.counts = n.counts;
                    s.paths.assign(n.paths.begin(), n.paths.end());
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
                std::set<std::wstring> paths;
            };

            node *find_node(std::uint32_t pid) {
                const auto it = procs_.find(pid);
                return it == procs_.end() ? nullptr : &it->second;
            }

            std::uint32_t root_pid_ = 0;
            bool track_children_ = true;
            std::unordered_map<std::uint32_t, node> procs_;
            std::vector<snapshot_entry> pending_;
            // FileObject 全局映射：Create 时写入，Close 时删除，用于还原路径。
            std::unordered_map<std::uint64_t, std::wstring> open_files_;
        };

    } // namespace detail
} // namespace fw
