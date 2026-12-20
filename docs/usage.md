# filewatcher 用户使用说明

`fwcli` 是 filewatcher 的命令行工具，目前提供两个子命令：

| 子命令 | 作用 |
|---|---|
| `users <file>` | 查询某个文件当前正被哪些进程占用 |
| `monitor --pid <pid>` | 按进程树（目标进程 + 全部子进程）监控文件操作行为，输出逐进程统计与整树汇总 |

仅支持 Windows x64。`fwcli.exe` 内嵌 UAC 清单（`requireAdministrator`），启动时会请求管理员权限。

## 构建

需要 MSVC（Visual Studio 生成工具 2026）与 CMake ≥ 3.25。以下两条路径任选其一：

**VS 生成器**（推荐，裸 Git Bash 即可直接运行）：

```bat
cmake -S . -B build-vs -G "Visual Studio 18 2026" -A x64
cmake --build build-vs --config Release
```

产物：`build-vs/src/Release/fwcli.exe`

**Ninja**（必须经仓库内的 `scripts\msvc.bat` 包装 vcvars64）：

```bat
scripts\msvc.bat cmake -S . -B build -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
scripts\msvc.bat cmake --build build
```

产物：`build/src/fwcli.exe`

更详细的构建环境注意事项见仓库根目录的 `CLAUDE.md`。

## 运行与权限

- `fwcli.exe` 带 `requireAdministrator` 清单：双击，或在 cmd / PowerShell / 资源管理器中启动时，系统会弹出 UAC，需要点「是」。
- **不要在 Git Bash 里直接运行**：bash 不能代弹 UAC，会报 `Permission denied`。
- `users` 本身只需要 Restart Manager（不要求提权），但因为整个 exe 带管理员清单，也会随进程一起提权。
- `monitor` 使用的内核 ETW 会话必须要有管理员权限（以库函数方式在非管理员进程里调用会快速失败并返回提权提示，不会挂住）。

## 用法总览

```text
fwcli users <file> [--json]
fwcli monitor --pid <pid> [options]
```

退出码：

| 退出码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 运行错误（路径不存在、PID 不存在、权限不足等），错误信息输出到 stderr |
| `2` | 用法错误（缺少参数或参数无法识别），用法提示输出到 stderr |

## `users`：查询文件被哪些进程占用

```bat
fwcli.exe users "C:\temp\report.xlsx"
```

文本输出示例：

```text
path=C:\temp\report.xlsx backend=restart_manager handle_fallback=false
pid=1234 app=EXCEL.EXE service=- image=C:\Program Files\Microsoft Office\root\Office16\EXCEL.EXE
found 1 process(es)
```

- `path`：查询的路径；`backend`：实际使用的后端（`restart_manager` 或 `handle_enumeration`）；`handle_fallback`：是否执行过句柄枚举兜底。
- 可选 `note: ...` 行：兜底被跳过时的原因，例如 `note: 未以管理员身份运行，跳过句柄枚举兜底`。
- 每个进程一行：`pid`、`app`（应用名）、`service`（服务短名；非服务显示 `-`）、`image`（映像全路径，取不到时为空）。
- 最后一行是找到的进程数。

JSON 输出：

```bat
fwcli.exe users "C:\temp\report.xlsx" --json
```

```json
{"path":"C:\\temp\\report.xlsx","backend":"restart_manager","handle_fallback":false,"users":[{"pid":1234,"app":"EXCEL.EXE","image":"C:\\Program Files\\Microsoft Office\\root\\Office16\\EXCEL.EXE","service":"","is_service":false}]}
```

字段：`pid`、`app`、`image`（可能为空）、`service`（非服务为空字符串）、`is_service`（是否为服务进程）。

### 工作方式与限制

- 主路径是 Restart Manager（`RmStartSession` / `RmRegisterResources` / `RmGetList`），无需管理员权限，能识别打开文件的普通程序与 NT 服务。
- 主路径失败或查不到任何进程时，会尝试句柄枚举兜底（`NtQuerySystemInformation` + 复制句柄 + 查询对象名）。兜底只会在管理员身份下执行：要遍历全系统句柄（本机实测约 9.7 万条），可能耗时数秒，且只能覆盖有权限打开的进程。非管理员身份会跳过并在 `note` 中说明。
- 仅支持已存在的文件；路径不存在或不可访问时返回错误；传入目录会报错 `find_file_users 只支持文件，不支持目录: <路径>`。
- 某文件没有被任何进程打开时，正常输出 `found 0 process(es)`。

## `monitor`：按进程树监控文件操作

```bat
:: 单次采集：默认 2000ms 后停止并输出汇总
fwcli.exe monitor --pid 1234

:: 持续监控直到 Ctrl+C（每 1000ms 打印一次快照并输出事件明细）
fwcli.exe monitor --pid 1234 --follow --events

:: 持续监控 10 秒，每 500ms 打一次快照，输出 JSON 行（NDJSON）
fwcli.exe monitor --pid 1234 --follow --duration 10000 --interval 500 --json

:: 只统计目标进程本身，不纳入子进程
fwcli.exe monitor --pid 1234 --no-children --paths
```

参数：

| 参数 | 说明 |
|---|---|
| `--pid <pid>` | 必需。要监控的根进程 PID |
| `--duration <ms>` | 单次模式：监控时长（毫秒），默认 `2000`，传入 `0` 按 `1000` 处理；持续模式：到时长后自动停止（不配 `--follow` 时不生效；配 `--follow` 且为 `0` 表示不限时长） |
| `--follow` / `--continuous` | 持续模式：一直监控直到 `Ctrl+C` 或 `--duration` 到期 |
| `--interval <ms>` | 持续模式下的快照输出间隔，默认 `1000`；`0` 表示不打印周期快照，只在最终输出一次 |
| `--events` | 输出事件明细（每条 Create/Read/Write/Rename/Delete/Close 与进程启动事件） |
| `--paths` | 文本输出中在每个进程的行下列出它触及的全部去重路径 |
| `--no-children` | 只监控目标进程本身，不纳入子进程（整树模式是默认行为） |
| `--json` | 输出 JSON；持续模式下为 NDJSON（每行一个 JSON 对象，带 `type` 字段） |

单次模式下：监控期间持续采集，到期后停止 ETW 会话并输出完整统计。
持续模式下（`--follow`）：
- 循环采集事件，`--events` 时实时逐条打印事件；每 `--interval` 毫秒打印一次累计统计快照。
- 按 `Ctrl+C` 或到达 `--duration` 时停止，再输出一次最终统计。
- 文本模式下快照与最终输出各有一个 `--- snapshot ---` / `--- final ---` 分隔行。
- JSON 模式下每行形如 `{"type":"event",...}` / `{"type":"snapshot",...}` / `{"type":"final",...}`。

文本输出示例：

```text
root_pid=1234 duration_ms=2000 events_seen=81234 processes=3
pid=1234 parent=1000 image=cmd.exe creates=2 reads=5 writes=1 renames=0 deletes=1 closes=2 read_bytes=4096 write_bytes=128 paths=3
pid=5678 parent=1234 image=ping.exe creates=0 reads=0 writes=0 renames=0 deletes=0 closes=0 read_bytes=0 write_bytes=0 paths=0
TOTAL pid=1234 (tree) creates=2 reads=5 writes=1 renames=0 deletes=1 closes=2 read_bytes=4096 write_bytes=128
```

带 `--events` 时，事件明细在统计行之前逐条输出：

```text
event ts=133700000000000000 time=2026-12-20T08:00:00.000Z kind=file op=create pid=1234 tid=5678 image=cmd.exe size=0 offset=0 path=C:\temp\a.txt
event ts=133700000000000100 time=2026-12-20T08:00:00.000Z kind=file op=write pid=1234 tid=5678 image=cmd.exe size=128 offset=0 path=C:\temp\a.txt
event ts=133700000000000200 time=2026-12-20T08:00:00.001Z kind=process_start pid=5678 parent=1234 image=C:\Windows\System32\ping.exe
```

事件字段说明：
- `ts`：ETW 时间戳（FILETIME，100ns 单位）；`time`：同一时间戳的 UTC ISO-8601 形式（无法换算时显示 `-`）。
- `kind=file`：`op` 为 `create` / `read` / `write` / `rename` / `delete` / `set_delete` / `close`；`pid` 为发起进程，`tid` 为发起线程；`image` 为该进程映像名；`size` / `offset` 只对 read/write 有值（`IOSize` 与 `ByteOffset`）；`path` 是通过 `FileObject` 关联到的路径（没看到对应 Create 时为空）。
- `kind=process_start`：`pid` 是新进程，`parent` 是父进程 PID，`image` 是映像路径（只有父进程已在被监控树内的新进程才会输出）。

- 第一行：`root_pid`、实际生效的 `duration_ms`、`events_seen`（ETW 会话收到的全部事件记录数，是全系统范围内收到的记录，不只是目标进程的）、参与统计的进程数 `processes`。
- 中间每个进程一行：`pid`、`parent`（父进程 PID）、`image`（映像名/路径）、各操作计数、`read_bytes` / `write_bytes`、`paths`（该进程触及过的去重路径数量）。
- 最后一行 `TOTAL`：整棵进程树（根进程及其全部后代）的汇总计数。

各操作计数含义：

| 字段 | 对应事件 |
|---|---|
| `creates` | 打开/创建文件（`Create`、`CreateNewFile`） |
| `reads` / `read_bytes` | 读取次数与请求字节数（`Read` 的 `IOSize` 之和） |
| `writes` / `write_bytes` | 写入次数与请求字节数（`Write` 的 `IOSize` 之和） |
| `renames` | 重命名路径（`RenamePath`） |
| `deletes` | 删除路径（`DeletePath`）以及给句柄设置删除标记（`SetDelete`） |
| `closes` | 关闭文件句柄（`Close`） |

JSON 输出：

```json
{"root_pid":1234,"duration_ms":2000,"events_seen":81234,"processes":[{"pid":1234,"parent_pid":1000,"image":"cmd.exe","creates":2,"reads":5,"writes":1,"renames":0,"deletes":1,"closes":2,"read_bytes":4096,"write_bytes":128,"paths":["C:\\temp\\a.txt"]}],"tree_total":{"creates":2,"reads":5,"writes":1,"renames":0,"deletes":1,"closes":2,"read_bytes":4096,"write_bytes":128}}
```

- `processes` 按 PID 升序；每个进程的 `paths` 是该进程触及过的完整去重路径列表（UTF-8 字符串）。
- `tree_total` 是根进程及其全部后代计数之和（包含根进程自己）。
- 单次模式加 `--events` 时，JSON 顶层多一个 `events` 数组，每项是一个事件对象（字段与下文「事件字段」一致：`kind`、`timestamp`、`time`、`pid`、`thread_id`/`parent_pid`、`image`、`op`/`size`/`offset`/`path`）。
- 持续模式加 `--events` 时，每条事件单独输出一行 `{"type":"event","kind":...,...}`。

事件字段：

| 字段 | 说明 |
|---|---|
| `kind` | `file` 或 `process_start` |
| `op` | 仅 `file`：`create` / `read` / `write` / `rename` / `delete` / `set_delete` / `close` |
| `timestamp` | ETW 原始 FILETIME（100ns） |
| `time` | UTC ISO-8601 字符串（无法换算时为空串） |
| `pid` | 发起操作的进程（`process_start` 时为新进程） |
| `thread_id` | 仅 `file`：发起线程 id |
| `parent_pid` | 仅 `process_start`：父进程 PID |
| `image` | 进程映像名/路径 |
| `size` / `offset` | 仅 read/write：`IOSize` 与 `ByteOffset`，其他操作 `0` |
| `path` | 文件路径（`process_start` 时为映像路径）；未关联到路径时为空串 |

### 进程树与归因规则

- 监控开始时用系统进程快照（Toolhelp32）沿父进程关系找出根进程的全部后代。
- 监控期间新出现的进程，只有父进程已在树内才纳入；父进程不在树内的进程忽略；树外进程的文件操作不计入。
- 每个操作记到发起它的进程（ETW 事件头里的进程 ID）名下，所以子进程的操作计入子进程自己的统计，不会算到父进程头上；完整相加的结果见 `TOTAL` / `tree_total`。
- Kernel-File 的 Read / Write / Close 等事件本身不带文件名，路径通过 `FileObject` 与 `Create` / `Rename` / `Delete` 事件关联还原；NT 设备路径（如 `\Device\HarddiskVolume3\...`）会转成盘符路径（如 `C:\...`），映射不到时保留原样。
- 若只有读/写等事件而监控期间没有看到对应的 Create/打开事件，该操作仍然计数并计入字节数，但不会出现在 `paths` 列表里。
- 根进程不存在时报错 `error: 进程不存在: pid=<pid>`。

### 权限错误示例

在非管理员进程中调用 `monitor` 会快速失败：

```text
error: StartTraceW 失败: err=5 —— 启用内核 ETW 会话需要管理员权限，请以管理员身份运行
```

（或在启用 Provider 阶段：`error: EnableTraceEx2 失败: file=5 process=5 —— 启用内核 ETW Provider 需要管理员权限，请以管理员身份运行`）

## 测试

```bat
:: VS 生成器
ctest --test-dir build-vs -C Release --output-on-failure

:: Ninja
scripts\msvc.bat ctest --test-dir build --output-on-failure
```

`fwtests` 覆盖目录变更监听占位实现；`fwfeature_tests` 覆盖文件占用查询、ETW 状态机统计与进程树规则、非管理员有界失败路径。ETW 的端到端采集需要管理员权限才能实测。
