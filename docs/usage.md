# filewatcher 用户使用说明

`fwcli` 是 filewatcher 的命令行工具，目前提供三个子命令；不带任何参数运行时打开主界面窗口：

| 子命令 | 作用 |
|---|---|
| 不带参数 | 打开主界面窗口：快捷调用占用查询 / 文件监控界面、右键菜单分项管理（逐项添加/修复/移除）、用户提示与帮助 |
| `users <file\|dir>` | 查询某个文件或文件夹当前正被哪些进程占用；加 `--interface` 打开可视化窗口 |
| `manage <add\|remove\|status>` | 在资源管理器右键菜单中为文件、文件夹和盘符添加（含修复）或移除「查看占用」「监控文件访问」，为可执行文件和快捷方式添加（含修复）或移除「启动并监视文件访问」「监视现有进程文件访问」，`status` 查看当前状态 |
| `monitor --pid <pid>` | 按进程树（目标进程 + 全部子进程）监控文件操作行为，输出逐进程统计与整树汇总；另支持 `--path <文件\|目录>`、`--launch <程序\|快捷方式>`、`--existing <程序\|快捷方式>`；加 `--interface` 打开可视化窗口 |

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
- **界面模式不残留控制台窗口**：不带参数运行，或子命令带 `--interface/--gui` 时，程序在打开界面前调用 `FreeConsole()` 脱离控制台——从资源管理器双击或右键菜单项启动时，不会留下黑色命令行窗口；从 cmd / PowerShell 启动时父窗口照常存在（控制台属于 shell，只是本进程脱离），参数报错等提示在脱离之前仍照常打到 stderr。纯文本子命令不受影响。

## 用法总览

```text
fwcli
fwcli users [<file|dir>] [--json | --interface]
fwcli manage <add|remove|status> [--json]
fwcli monitor [--pid <pid> | --path <file|dir> | --launch <exe|lnk> | --existing <exe|lnk>] [options] [--interface]
```

`users` 选项：

| 参数 | 说明 |
|---|---|
| `--json` | 以 JSON 输出查询结果（不加时为文本） |
| `--interface` / `--gui` | 打开 Win32 桌面窗口，浏览占用进程并可选中终止；路径可省略，省略时不立即查询，等待在界面里选择；与 `--json` 同时传入时以界面为准 |

退出码：

| 退出码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 运行错误（路径不存在、PID 不存在、权限不足等），错误信息输出到 stderr |
| `2` | 用法错误（缺少参数或参数无法识别），用法提示输出到 stderr |

## 主界面（不带参数运行）

```bat
fwcli.exe
```

不带任何参数运行 `fwcli.exe` 时打开原生 Win32 主界面窗口（不再输出用法提示到 stderr），集中提供：

```text
+-----------------------------------------------------------------------------------+
| 快捷操作                                                                          |
| [查询文件占用...] [查询文件夹占用...] [监控文件路径...] [监控文件夹路径...]        |
| [启动并监视...]   [监视现有进程...]   [打开监控界面]   [查看帮助...]               |
+-----------------------------------------------------------------------------------+
| 右键菜单管理（分项）                        [刷新状态(F5)] [全部添加/修复] [全部移除] |
| 菜单项               | 右键对象           | 状态         | 详情                    |
| 查看占用             | 文件、文件夹、盘符   | 已安装       | "C:\...\fwcli.exe" users "%1" --interface |
| 监控文件访问         | 文件、文件夹、盘符   | 未安装       |                         |
| 启动并监视文件访问   | 可执行文件、快捷方式 | 已损坏（1 项需修复） | 文件夹：...      |
| 监视现有进程文件访问 | 可执行文件、快捷方式 | 部分安装（1/2） | ...                    |
| [添加/修复所选] [移除所选]                                                        |
+-----------------------------------------------------------------------------------+
| 用户提示                                                                          |
| 当前权限：管理员    程序路径：C:\...\fwcli.exe                                    |
| • 快捷操作：选择文件/文件夹后会打开独立的占用查询或文件监控窗口；...              |
+-----------------------------------------------------------------------------------+
| 状态栏：右键菜单状态：1/4 项已安装完好，1 项需修复，2 项未安装                    |
+-----------------------------------------------------------------------------------+
```

界面与操作逻辑：

- **快捷操作**：八个按钮都直接调用对应功能——「查询文件占用...」「查询文件夹占用...」弹出文件/文件夹选择框后打开 `users --interface` 窗口（带所选路径立即查询）；「监控文件路径...」「监控文件夹路径...」打开 `monitor --path` 模式的监控窗口并自动开始；「启动并监视...」选择程序或快捷方式后打开 `monitor --launch` 窗口（挂起启动 → 建 ETW 会话 → 恢复运行）；「监视现有进程...」选择程序或快捷方式后调用 `--existing` 的逻辑查找运行中的同名进程，找不到时弹提示框，找到后打开监控窗口（多个实例全部作为根进程）；「打开监控界面」打开不带 PID 的监控窗口等待输入 PID；「查看帮助...」弹出只读帮助框（与详情框共用 `detail_dialog.cpp`，支持一键复制全部）。
- **子窗口期间**：子界面（占用查询 / 监控窗口）运行期间主窗口暂时禁用，关闭子窗口后恢复并回到主界面；主界面窗口本身关闭后结束进程。子窗口创建失败时（注册窗口类或建窗返回失败）会弹错误框并在状态栏说明原因，不会静默返回。
- **右键菜单管理（分项）**：列表每行对应一个菜单项（共 4 项、10 条注册表键，「查看占用」「监控文件访问」各含文件 / 文件夹 / 盘符 3 条，另两项各含可执行文件 / 快捷方式 2 条，与 `fwcli manage` 操作的是同一组键），列出菜单项显示名、右键对象（文件、文件夹、盘符 / 可执行文件、快捷方式）、状态与详情：
  - 状态取值：`已安装`（该项所有键完好，详情显示当前命令）、`未安装`（键都不存在）、`已损坏（N 项需修复）`（详情列出每个异常键的问题，如显示名不一致、命令指向旧程序、存在 `LegacyDisable` 等）、`部分安装（N/M）`（只装了部分对象，详情列出已有命令或问题）。
  - **分项管理**：选中某一行后点「添加/修复所选」（对该菜单项执行 add：不存在则创建、损坏则修复、已正确则不变）或「移除所选」（删除该菜单项的全部键，未安装时置灰）；「全部添加/修复」「全部移除」对全部 4 项生效；「刷新状态(F5)」重新读取注册表状态。操作结果在状态栏与提示框反馈，失败时弹错误框。
  - 双击任意行弹出只读详情框：显示菜单项、动词、右键对象、状态、注册表键计数与逐项详情。
- **用户提示**：显示当前是否管理员权限（`is_elevated()`）、当前 `fwcli.exe` 路径，以及快捷操作、右键菜单分项管理和 HKCU 生效范围的简要说明。
- **状态栏**：默认显示右键菜单汇总状态（`N/4 项已安装完好，M 项需修复，K 项未安装`），执行操作后显示本次结果（如 `新增 2 项，修复 0 项，保持不变 0 项`），打开/关闭子窗口时显示对应提示。
- **快捷键**：`F5` 刷新右键菜单状态。
- **权限与范围**：主界面本身仍以 `fwcli.exe` 的 `requireAdministrator` 清单启动；右键菜单写入 `HKCU\Software\Classes`（仅当前提权账号生效），Windows 11 位于「显示更多选项」；监控窗口的 ETW 会话需要管理员权限。
- 界面使用系统 DPI 缩放与消息字体；未做暗色主题适配。退出码：正常关闭为 `0`，窗口创建失败为 `1`。

## `users`：查询文件 / 文件夹被哪些进程占用

```bat
fwcli.exe users "C:\temp\report.xlsx"
```

文本输出示例：

```text
path=C:\temp\report.xlsx type=file backend=restart_manager handle_fallback=false
pid=1234 app=EXCEL.EXE service=- image=C:\Program Files\Microsoft Office\root\Office16\EXCEL.EXE
found 1 process(es)
```

- `path`：查询的路径；`type`：`file` 或 `directory`；`backend`：实际使用的后端（`restart_manager` 或 `handle_enumeration`）；`handle_fallback`：是否执行过句柄枚举兜底。
- 可选 `note: ...` 行：兜底被跳过、目录扫描受限等说明，例如 `note: 未以管理员身份运行，跳过句柄枚举兜底`。
- 每个进程一行：`pid`、`app`（应用名）、`service`（服务短名；非服务显示 `-`）、`image`（映像全路径，取不到时为空）。
- 查询目录时多两行信息：`files_scanned=<文件数> truncated=<true|false>`。
- 每个进程下方若 `matched_paths` 非空，会逐行输出 `  hit: <路径>`（目录句柄枚举时命中的具体文件/子目录）。
- 最后一行是找到的进程数。

JSON 输出：

```bat
fwcli.exe users "C:\temp\report.xlsx" --json
```

```json
{"path":"C:\\temp\\report.xlsx","type":"file","backend":"restart_manager","handle_fallback":false,"is_directory":false,"files_scanned":0,"scan_truncated":false,"note":"","users":[{"pid":1234,"app":"EXCEL.EXE","image":"C:\\Program Files\\Microsoft Office\\root\\Office16\\EXCEL.EXE","service":"","is_service":false,"matched_paths":[]}]}
```

字段：`pid`、`app`、`image`（可能为空）、`service`（非服务为空字符串）、`is_service`（是否为服务进程）、`matched_paths`（该进程命中的具体路径列表，文件查询时为空）。

### 工作方式与限制

- **文件查询**：主路径是 Restart Manager（`RmStartSession` / `RmRegisterResources` / `RmGetList`），无需管理员权限，能识别打开文件的普通程序与 NT 服务。主路径失败或查不到任何进程时，会尝试句柄枚举兜底（`NtQuerySystemInformation` + 复制句柄 + 查询对象名）。兜底只会在管理员身份下执行：要遍历全系统句柄（本机实测约 9.7 万条），可能耗时数秒，且只能覆盖有权限打开的进程。非管理员身份会跳过并在 `note` 中说明。个别异常磁盘句柄可能让名称查询永久阻塞，因此单次对象名查询放在独立工作线程并设 200ms 超时，超时即跳过该句柄继续扫描。
- **目录查询（管理员）**：枚举全系统句柄，按目录的 NT 路径前缀匹配目录本身及其下任意文件/子目录，每个进程最多收集 64 条命中路径放入 `matched_paths`。
- **目录查询（非管理员）**：递归枚举目录内普通文件（不跟进符号链接/联接点），按每批 128 个文件注册进 Restart Manager 扫描，最多扫描 4000 个文件；超出时 `scan_truncated=true` 并在 `note` 中说明。此方式只能发现打开文件的进程，**不含仅打开目录句柄的进程**。
- `find_path_users` 支持文件与目录；`find_file_users` 仍只接受文件，传入目录报错 `find_file_users 只支持文件，不支持目录: <路径>`。
- 路径不存在或不可访问时返回错误；某路径没有被任何进程打开时正常输出 `found 0 process(es)`。
- 查询可被取消（`user_query_options::cancel`）；取消时返回错误 `查询已取消`。

### 图形界面（`--interface` / `--gui`）

```bat
fwcli.exe users --interface
fwcli.exe users "C:\temp" --interface
fwcli.exe users "C:\temp\report.xlsx" --gui
```

打开一个原生 Win32 窗口，支持文件和文件夹的占用情况展示与进程终止：

```text
+-------------------------------------------------------------------------+
| 路径: [ C:\temp                                    ] [选择文件...] [选择文件夹...] |
| [刷新(F5)] [终止进程(Del)]  状态：后端：Restart Manager | 进程数：2 | ...   |
+-------------------------------------------------------------------------+
| PID   | 进程       | 服务 | 映像路径                 | 命中路径             |
| 1234  | EXCEL.EXE  | -    | C:\...\EXCEL.EXE         | -                    |
| 5678  | explorer.exe | -  | C:\Windows\explorer.exe  | C:\temp\a.txt        |
+-------------------------------------------------------------------------+
```

界面与操作逻辑：

- **无路径启动**：不带路径时窗口照常打开，列表为空，状态栏提示「请选择要查询的文件或文件夹」，路径栏为空，「刷新」与「终止进程」置灰，等待用户选择文件或文件夹；带路径启动时立即开始查询。
- **路径栏**：只读编辑框显示当前路径；「选择文件...」用标准打开文件对话框，「选择文件夹...」用文件夹选择对话框。选中后立即开始查询。
- **刷新(F5)**：重新查询当前路径。查询在后台线程执行，期间按钮与终止操作禁用，状态栏显示「正在查询占用进程…」。
- **列表**：五列 `PID / 进程 / 服务 / 映像路径 / 命中路径`，单选整行。命中路径在目录查询时可能有多个，以 `; ` 分隔。
- **终止进程(Del)**：仅在选中列表行时可用。弹出确认框展示 PID、进程名、映像路径并提示数据丢失风险（默认焦点在「否」）；确认后调用 `OpenProcess(PROCESS_TERMINATE)` + `TerminateProcess` 结束进程，并提示结果（失败时附系统错误文本）。禁止终止本程序自身。终止完成后自动刷新列表。
- **双击详情**：双击列表中的任意进程行，弹出只读详情窗口，按行显示 `PID / 进程 / 服务 / 是否服务 / 映像路径 / 命中路径（逐条编号）/ 查询路径`；文本按窗口宽度自动折行、打开时默认不选中任何文字，点「复制全部」把整段文本复制到剪贴板。
- **右键菜单**：在列表上右键可「查看详情(&D)」/「终止进程(&K)」/「刷新(&R)」，按当前状态置灰。
- **状态栏**：显示后端、是否执行句柄枚举兜底、进程数、耗时；目录查询额外显示扫描文件数与 `note`。
- **窗口关闭**：关闭窗口时会取消正在进行的查询并等待后台线程退出，不会遗留挂起线程。
- 界面使用系统 DPI 缩放与消息字体；未做暗色主题适配。
- 退出码：关闭窗口正常退出为 `0`；窗口创建失败为 `1`。

## `manage`：管理资源管理器右键菜单

```bat
:: 添加（或修复）全部菜单项
fwcli.exe manage add

:: 移除全部菜单项
fwcli.exe manage remove

:: 查看当前状态（JSON 输出）
fwcli.exe manage status --json
```

| 动作 | 说明 |
|---|---|
| `add` | 写入全部菜单项；不存在则创建（`created`），已存在但显示名/命令不一致、指向旧程序或带禁用值时重写修复（`repaired`），已正确则不动（`unchanged`） |
| `remove` | 删除全部菜单项（`removed`）；不存在时视为成功（`absent`） |
| `status` | 只检查不改写：每项为 `ok` / `broken`（附 `issue` 原因）/ `absent` |

菜单项（共 10 条注册表键）：

| 菜单显示名 | 右键对象（文件类） | 写入位置（当前用户，无需管理员权限） | `command` 子键默认值 |
|---|---|---|---|
| 查看占用 | 文件 / 文件夹 / 盘符 | `HKCU\Software\Classes\*\shell\FileWatcherUsers`、`...\Directory\shell\FileWatcherUsers`、`...\Drive\shell\FileWatcherUsers` | `"<当前 fwcli.exe 全路径>" users "%1" --interface`（盘符类为 `users %1 --interface`，占位符不带引号） |
| 监控文件访问 | 文件 / 文件夹 / 盘符 | `HKCU\Software\Classes\*\shell\FileWatcherMonitor`、`...\Directory\shell\FileWatcherMonitor`、`...\Drive\shell\FileWatcherMonitor` | `"<当前 fwcli.exe 全路径>" monitor --path "%1" --interface`（盘符类为 `monitor --path %1 --interface`，占位符不带引号） |
| 启动并监视文件访问 | 可执行文件 / 快捷方式 | `HKCU\Software\Classes\exefile\shell\FileWatcherLaunchMonitor`、`...\lnkfile\shell\FileWatcherLaunchMonitor` | `"<当前 fwcli.exe 全路径>" monitor --launch "%1" --interface` |
| 监视现有进程文件访问 | 可执行文件 / 快捷方式 | `HKCU\Software\Classes\exefile\shell\FileWatcherExistingMonitor`、`...\lnkfile\shell\FileWatcherExistingMonitor` | `"<当前 fwcli.exe 全路径>" monitor --existing "%1" --interface` |

盘符类（`Drive`）单独不带引号：右键盘符时 `%1` 展开成 `D:\`，结尾反斜杠会转义右引号，`"%1"` 会被命令行解析吞掉后续参数（实测 `--path "D:\" --interface` 解析成一个坏参数）；盘符名不可能含空格，裸 `%1` 安全。盘符根目录（`D:\`）作为 `--path` 监控目标或 `users` 查询目标都已支持（前缀匹配对「以分隔符结尾的根目录」特判，句柄枚举同样处理）。

菜单显示名写在键默认值与 `MUIVerb`。点击菜单项会以管理员身份启动 `fwcli.exe`（因 `fwcli.exe` 内嵌 `requireAdministrator` 清单，会弹 UAC），分别打开占用查询窗口或对应模式的监控窗口（`--path` 监控该文件/目录上的所有文件访问，`--launch` 以挂起方式启动目标程序再恢复、从头监控其进程树，`--existing` 监控已在运行的同名进程）。`add` 会用**运行时的 fwcli.exe 路径**写入命令：移动或重新部署 `fwcli.exe` 后重新执行一次 `fwcli.exe manage add` 即可修复为最新路径。写入的 `HKCU` 是触发 UAC 提权的账号的注册表；如果当前用户与提权账号不同，菜单项会出现在提权账号下。也正因 `fwcli.exe` 带 UAC 清单，执行 `manage` 本身同样会弹 UAC（虽然写 HKCU 不需要管理员权限）。

文本输出示例：

```text
file (查看占用): created
  key: HKCU\Software\Classes\*\shell\FileWatcherUsers
  verb: FileWatcherUsers
  command: "C:\tools\fwcli.exe" users "%1" --interface
directory (查看占用): created
  key: HKCU\Software\Classes\Directory\shell\FileWatcherUsers
  verb: FileWatcherUsers
  command: "C:\tools\fwcli.exe" users "%1" --interface
file (监控文件访问): created
  key: HKCU\Software\Classes\*\shell\FileWatcherMonitor
  verb: FileWatcherMonitor
  command: "C:\tools\fwcli.exe" monitor --path "%1" --interface
...
```

`status` 时首行为状态（`ok` / `broken` / `absent`），`broken` 时多一行 `issue:` 说明原因（如显示名不一致、命令指向旧程序、存在 `LegacyDisable` 等）。

JSON 输出示例（每项含 `target`、`verb`、`label`、`key`、`state`、`action`、`command`、`issue`）：

```json
{"root":"HKCU","changed":true,"entries":[{"target":"file","verb":"FileWatcherUsers","label":"查看占用","key":"Software\\Classes\\*\\shell\\FileWatcherUsers","state":"ok","action":"created","command":"\"C:\\tools\\fwcli.exe\" users \"%1\" --interface","issue":""},{"target":"directory","verb":"FileWatcherUsers","label":"查看占用","key":"Software\\Classes\\Directory\\shell\\FileWatcherUsers","state":"ok","action":"created","command":"\"C:\\tools\\fwcli.exe\" users \"%1\" --interface","issue":""}]}
```

Windows 11 的经典 `shell` 动词位于「显示更多选项」（Shift+F10）二级菜单中。除命令行外，也可在不带参数运行 `fwcli.exe` 打开的主界面中按菜单项分项管理（见上文「主界面」）。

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

:: 监控某个文件或目录（含整棵子树）上的所有进程文件访问
fwcli.exe monitor --path "C:\temp\report.xlsx"
fwcli.exe monitor --path "C:\temp" --follow --events

:: 以挂起方式启动程序（支持 .lnk 快捷方式），先建好 ETW 会话再恢复运行
fwcli.exe monitor --launch "C:\Program Files\app\app.exe"

:: 监控已在运行的进程（按映像全路径匹配，支持 .lnk；多个实例全部作为根进程）
fwcli.exe monitor --existing "C:\Program Files\app\app.exe"
```

参数：

| 参数 | 说明 |
|---|---|
| `--pid <pid>` | 要监控的根进程 PID；加 `--interface` 时可省略，在窗口里输入 |
| `--path <file\|dir>` | 路径监控模式：忽略 `--pid`，统计**所有进程**触及该文件（精确匹配）或该目录下子树（含其下任意子路径）的文件操作；路径不存在也可以开始监控。与 `--pid`/`--launch`/`--existing` 互斥 |
| `--launch <exe\|lnk>` | 用 `CREATE_SUSPENDED` 启动目标程序（`.lnk` 会解析快捷方式的目标、参数与起始目录），先启动 ETW 会话再恢复运行，避免漏掉进程早期的文件操作；与 `--pid`/`--path`/`--existing` 互斥 |
| `--existing <exe\|lnk>` | 查找当前正在运行、映像路径与目标一致的其他进程（排除当前进程），每个匹配实例及其后代都纳入统计；找不到进程时报错 `error: 没有正在运行的进程: <路径>` |
| `--interface` / `--gui` | 打开 Win32 桌面窗口，用「事件」「路径」两个选项卡实时展示；与 `--duration` 同时传入时到时长后自动停止监控，与 `--pid`/`--path`/`--launch`/`--existing` 同时传入时立即开始监控 |
| `--duration <ms>` | 单次模式：监控时长（毫秒），默认 `2000`，传入 `0` 按 `1000` 处理；持续模式：到时长后自动停止（不配 `--follow` 时不生效；配 `--follow` 且为 `0` 表示不限时长）；`--interface` 下作用于自动停止计时 |
| `--follow` / `--continuous` | 持续模式：一直监控直到 `Ctrl+C` 或 `--duration` 到期 |
| `--interval <ms>` | 持续模式下的快照输出间隔，默认 `1000`；`0` 表示不打印周期快照，只在最终输出一次 |
| `--events` | 输出事件明细（每条 Create/Read/Write/Rename/Delete/Close 与进程启动事件） |
| `--paths` | 文本输出中在每个进程的行下列出它触及的全部去重路径及各自的操作计数（`[creates=.. reads=.. writes=.. renames=.. deletes=.. closes=.. read_bytes=.. write_bytes=..]`） |
| `--no-children` | 只监控目标进程本身，不纳入子进程（整树模式是默认行为） |
| `--json` | 输出 JSON；持续模式下为 NDJSON（每行一个 JSON 对象，带 `type` 字段）；`--interface` 下忽略 |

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

加 `--paths` 时，每个进程行下列出该进程触及的每条路径及其操作计数（按路径排序）：

```text
pid=1234 parent=1000 image=cmd.exe creates=2 reads=5 writes=1 renames=0 deletes=1 closes=2 read_bytes=4096 write_bytes=128 paths=1
  path: C:\temp\a.txt [creates=1 reads=2 writes=1 renames=0 deletes=0 closes=1 read_bytes=4096 write_bytes=128]
```

带 `--events` 时，事件明细在统计行之前逐条输出：

```text
event ts=133700000000000000 time=2026-12-20T08:00:00.000Z kind=file op=create pid=1234 tid=5678 image=cmd.exe size=0 offset=0 file_object=0xFFFFA10012345678 file_key=0x0 io_flags=0x0 extra_flags=0x0 info_class=0 extra_information=0x0 create_options=0x4020 share_access=0x7 create_attributes=0x20 path=C:\temp\a.txt
event ts=133700000000000100 time=2026-12-20T08:00:00.000Z kind=file op=write pid=1234 tid=5678 image=cmd.exe size=128 offset=0 file_object=0xFFFFA10012345678 file_key=0x1234 io_flags=0x18 extra_flags=0x0 info_class=0 extra_information=0x0 create_options=0x0 share_access=0x0 create_attributes=0x0 path=C:\temp\a.txt
event ts=133700000000000200 time=2026-12-20T08:00:00.001Z kind=process_start pid=5678 parent=1234 image=C:\Windows\System32\ping.exe
```

事件字段说明：
- `ts`：ETW 时间戳（FILETIME，100ns 单位）；`time`：同一时间戳的 UTC ISO-8601 形式（无法换算时显示 `-`）。
- `kind=file`：`op` 为 `create` / `read` / `write` / `rename` / `delete` / `set_delete` / `close`；`pid` 为发起进程，`tid` 为发起线程；`image` 为该进程映像名；`size` / `offset` 只对 read/write 有值（`IOSize` 与 `ByteOffset`）；`file_object` 是 Kernel-File 事件的 `FileObject` 句柄值（十六进制，用于把 Read/Write/Close 关联回 Create 的路径）；`path` 是通过 `FileObject` 关联到的路径（没看到对应 Create 时为空）。
- 其余字段只在对应事件类型上有值，其他类型为 `0`：`file_key`（除 create 外的 FileKey 十六进制值）、`io_flags` / `extra_flags`（read/write 的 `IOFlags` / `ExtraFlags`）、`info_class` / `extra_information`（set_delete / rename / delete 的 `InfoClass` / `ExtraInformation`）、`create_options` / `share_access` / `create_attributes`（create 的 `CreateOptions` / `ShareAccess` / `CreateAttributes`）。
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
{"root_pid":1234,"duration_ms":2000,"events_seen":81234,"processes":[{"pid":1234,"parent_pid":1000,"image":"cmd.exe","creates":2,"reads":5,"writes":1,"renames":0,"deletes":1,"closes":2,"read_bytes":4096,"write_bytes":128,"paths":[{"path":"C:\\temp\\a.txt","creates":1,"reads":2,"writes":1,"renames":0,"deletes":0,"closes":1,"read_bytes":4096,"write_bytes":128}]}],"tree_total":{"creates":2,"reads":5,"writes":1,"renames":0,"deletes":1,"closes":2,"read_bytes":4096,"write_bytes":128}}
```

- `processes` 按 PID 升序；每个进程的 `paths` 是该进程触及过的去重路径列表（按路径排序），每项为对象：`path`（UTF-8 字符串）与该路径上的操作计数 `creates` / `reads` / `writes` / `renames` / `deletes` / `closes` / `read_bytes` / `write_bytes`。
- `tree_total` 是根进程及其全部后代计数之和（包含根进程自己）。
- 单次模式加 `--events` 时，JSON 顶层多一个 `events` 数组，每项是一个事件对象（字段与下文「事件字段」一致：`kind`、`timestamp`、`time`、`pid`、`thread_id`/`parent_pid`、`image`、`op`/`size`/`offset`、`file_object`、`file_key`、`io_flags`、`extra_flags`、`info_class`、`extra_information`、`create_options`、`share_access`、`create_attributes`、`path`）。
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
| `file_object` | 仅 `file`：Kernel-File 事件的 `FileObject` 句柄值（十六进制字符串，如 `"0xFFFFA10012345678"`） |
| `file_key` | 仅 `file` 且非 create：Kernel-File 的 `FileKey`（十六进制字符串） |
| `io_flags` / `extra_flags` | 仅 read/write：`IOFlags` 与 `ExtraFlags`（十六进制字符串） |
| `info_class` / `extra_information` | 仅 set_delete / rename / delete：`InfoClass`（数值）与 `ExtraInformation`（十六进制字符串） |
| `create_options` / `share_access` / `create_attributes` | 仅 create：`CreateOptions` / `ShareAccess` / `CreateAttributes`（十六进制字符串） |
| `path` | 文件路径（`process_start` 时为映像路径）；未关联到路径时为空串 |

### 进程树与归因规则

- 监控开始时用系统进程快照（Toolhelp32）沿父进程关系找出根进程的全部后代。
- 监控期间新出现的进程，只有父进程已在树内才纳入；父进程不在树内的进程忽略；树外进程的文件操作不计入。
- 每个操作记到发起它的进程（ETW 事件头里的进程 ID）名下，所以子进程的操作计入子进程自己的统计，不会算到父进程头上；完整相加的结果见 `TOTAL` / `tree_total`。
- Kernel-File 的 Read / Write / Close 等事件本身不带文件名，路径通过 `FileObject` 与 `Create` / `Rename` / `Delete` 事件关联还原；NT 设备路径（如 `\Device\HarddiskVolume3\...`）会转成盘符路径（如 `C:\...`），映射不到时保留原样。
- 若只有读/写等事件而监控期间没有看到对应的 Create/打开事件，该操作仍然计数并计入字节数，但不会出现在 `paths` 列表里。
- 根进程不存在时报错 `error: 进程不存在: pid=<pid>`。
- `--path` 模式下只统计触及该路径的操作：进程列表只包含至少有一次匹配操作的进程，报告首行变为 `path=<路径> type=<directory|file> root_pid=0 ...`，`TOTAL` 行同样以 `path=` 开头。匹配忽略大小写，目录模式要求路径分隔处边界一致（`C:\data` 不会匹配 `C:\database\x.txt`）。
- `--existing` 匹配到多个进程时，第一个 PID 作为报告 `root_pid`，其余作为额外根进程，各自的后代都纳入统计。

### 权限错误示例

在非管理员进程中调用 `monitor` 会快速失败：

```text
error: StartTraceW 失败: err=5 —— 启用内核 ETW 会话需要管理员权限，请以管理员身份运行
```

（或在启用 Provider 阶段：`error: EnableTraceEx2 失败: file=5 process=5 —— 启用内核 ETW Provider 需要管理员权限，请以管理员身份运行`）

### 图形界面（`--interface` / `--gui`）

```bat
:: 不带 PID 打开窗口，在界面里输入 PID 后点击「开始监控」
fwcli.exe monitor --interface

:: 带 PID 打开窗口并立即开始监控；到 5000ms 后自动停止
fwcli.exe monitor --pid 1234 --duration 5000 --interface

:: 只监控目标进程本身（不纳入子进程）
fwcli.exe monitor --pid 1234 --no-children --gui

:: 启动即可用路径 / 启动 / 现有进程模式打开并自动开始监控
fwcli.exe monitor --path "C:\temp" --interface
fwcli.exe monitor --launch "C:\Program Files\app\app.exe" --interface
fwcli.exe monitor --existing "C:\Program Files\app\app.exe" --interface
```

打开一个原生 Win32 窗口，使用多选项卡分离展示事件明细与路径：

```text
+---------------------------------------------------------------------------------------+
| PID：[ 1234    ]  [x]包含子进程  [开始监控] [停止监控]        [x]自动滚动事件        |
| 状态：监控中 | PID：1234 | 耗时：1200 ms | 进程：3 | 事件：1869 | 创建 42 读取 15 …    |
| 筛选：[ temp____________ ]  忽略大小写，命中任意列即显示并标红；路径页只用一级关键字，事件页在页内再叠加条件… |
+---------------------------------------------------------------------------------------+
| [ 事件 (120 / 1869) ] [ 路径 (3 / 422) ]                                              |
| [收起筛选条件（1 条）]                                                                |
| [并且 v] [操作 v] [包含 v] [读取          v] [×]   [添加条件]                           |
| 时间 | 类型 | 操作 | PID | 线程/父PID | 文件句柄 | 文件键 | 进程 | 大小 | 偏移 | IO标志 | Extra标志 | 信息类 | 附加信息 | 创建选项 | 共享 | 属性 | 路径 | 说明 |
| 2026-12-20 15:54:47.855 | 文件 | 读取 | 1234 | 8400 | 0xFFFF.. | 0x1234 | powershell | 752 | 0 | 0x18 BUFFERED_IO\|... | 0x0 | - | - | - | - | - | C:\... | - |
| 2026-12-20 15:54:47.900 | 进程 | 启动 | 5678 | 父 1234 | - | - | ping.exe | - | - | - | - | - | - | - | - | - | C:\... | - |
+---------------------------------------------------------------------------------------+
| [ 路径 (3 / 422) ] 选项卡内容：PID | 进程 | 路径 | 操作 | 字节                    |
| 1234 | powershell.exe | C:\Windows\System32\... | 创2 读15 写3 关2 | 读 409600 B 写 128 B |
+---------------------------------------------------------------------------------------+
```

界面与操作逻辑：

- **顶部控制栏**：PID 输入框（仅允许数字）、「包含子进程」复选框（对应 `--no-children` 的反向，默认勾选）、「开始监控」「停止监控」按钮、「自动滚动事件」复选框（默认勾选）、状态栏。监控进行中 PID 输入框与「包含子进程」被禁用，只能点「停止监控」。
- **启动方式**：带 `--pid` / `--path` / `--launch` / `--existing` 打开时窗口建立后自动开始监控；不带任何模式时等待用户输入 PID 并点击「开始监控」。带 `--duration <ms>` 时开始监控后经过该毫秒数自动停止，状态栏与标题随之更新。
- **路径模式**：`--path` 下 PID 输入框改为显示被监控的路径并禁用，「包含子进程」禁用（路径模式统计所有进程），标题与状态栏显示路径；`--launch` 启动时 PID 输入框自动填入新进程 PID 并切回普通 PID 模式；`--existing` 匹配多个进程时全部作为根进程。
- **筛选**：两级都是展示侧筛选，不改变采集到的数据。一级速筛在控制区下方、两页共用；二级条件区在「事件」选项卡页面内部、事件列表上方。
  - **一级速筛**：`筛选：` 输入框，两个选项卡共用；忽略大小写，是「任意列包含关键字」的子串匹配，命中任意一列即保留该行，并在各列中以高亮色标出所有命中片段（`NM_CUSTOMDRAW` 自绘）。输入有 150ms 防抖。
  - **二级精筛**（在「事件」页内部；切到路径页整体隐藏）：条件区顶部是一行折叠按钮，展开时显示「收起筛选条件（N 条）」，收起后只剩这一行并变成「展开筛选条件（N 条，生效中）」——条件不会被清掉，照常参与筛选，事件列表随即拿回整页高度。折叠状态持久化到 `fwmonitor.ini` 的 `collapsed` 键，下次启动恢复；「编辑列」对话框的「恢复默认」只还原列，不动折叠状态。展开时每行条件为 `并且/或者` + `列` + `包含/不包含` + `关键字`，点「添加条件」最多加 6 条。关键字为空的条件视为未启用；多个有效条件按从上到下的顺序从左到右组合（第一个有效条件为基准，后续条件用各自的「并且/或者」合并）。关键字框是下拉框，展开时从当前已有事件里聚合所选列的取值（去重、最多 100 条）；切换列时也会刷新候选。每条条件末尾的 `×` 删除该条件。
  - 路径页只应用一级速筛（匹配 `PID / 进程 / 路径 / 操作 / 字节` 五列）；事件页应用一级速筛叠加二级条件。
  - 筛选生效时，速筛框右侧提示行实时显示「显示：事件 x / y，路径 a / b」（y 为当前 UI 侧保留的事件数，最多 5000）；为空时给出用法提示。
- **事件选项卡**：实时展示 `monitor_event` 明细，共 19 列：`时间 / 类型 / 操作 / PID / 线程(父PID) / 文件句柄 / 文件键 / 进程 / 大小 / 偏移 / IO标志 / Extra标志 / 信息类 / 附加信息 / 创建选项 / 共享 / 属性 / 路径 / 说明`。`进程启动` 事件在「线程/父PID」列显示 `父 <pid>`，文件句柄显示 `-`，大小/偏移为空；文件操作显示 Kernel-File 的 `FileObject` 十六进制句柄；读取/写入显示字节数、偏移与 `IOFlags`；`create` 显示 `CreateOptions` / `ShareAccess` / `CreateAttributes`（按位解码出标志名，如 `0x4020 OPEN_REPARSE_POINT|...`）；`set_delete`/`rename`/`delete` 显示 `InfoClass`（带 `File*Information` 名称）与 `ExtraInformation`。时间按本地时间显示，带毫秒。
- **「说明」列**：`路径` 为空时解释原因——Kernel-File 的 read/write/close/set_delete 等事件不带文件名，路径靠 `FileObject` 与监控期间看到的 Create/Rename/Delete 事件关联；若对应句柄在监控开始前就已打开（没看到 Create），就会给出「路径未知：句柄在监控开始前已打开…」之类的说明；路径能关联到时该列为 `-`。
- **路径选项卡**：按进程汇总去重后的路径（来自 `monitor_report.processes[].paths`，每条路径带自己的操作计数），列为 `PID / 进程 / 路径 / 操作 / 字节`，随每次 200ms 刷新同步更新。`操作` 列是紧凑摘要，如 `创2 读15 写3 关2`（依次为创建/读取/写入/重命名/删除/关闭，只列非零项，全零显示 `-`）；`字节` 列显示 `读 <n> B`、`写 <n> B`（均为零显示 `-`）。
- **路径列宽度**：事件与路径两个列表的「路径」列默认按当前内容用 `GetTextExtentPoint32W` 实测像素宽度自动撑开（上限 30000 px），超出屏幕时通过横向滚动条查看；列表本身不截断文本（Windows 公共控件 ListView 没有 259 字符限制，之前看到的截断只是固定列宽裁剪）。手动拖动「路径」列的列宽后自动撑开对该表关闭（`auto_path=0`），保留手动列宽；在「编辑列」对话框里点「恢复默认」可重新开启。
- **列管理**：两个列表的列都可自定义，偏好自动保存到程序同目录的 `fwmonitor.ini`（见下文「列偏好文件」）。
  - **显示 / 隐藏列**：右键任意列头弹出菜单「隐藏列」「编辑列」。「隐藏列」隐藏当前列；只剩一列可见时该项置灰（实现上隐藏最后一列会被拒绝，并在状态栏提示「至少保留一列显示」）。「编辑列」打开模态对话框（事件表标题「编辑事件列」，路径表标题「编辑路径列」）：带复选框的列表按当前列顺序列出全部列（含已隐藏的列），勾选要显示的列，双击行也可切换勾选；提示文字「勾选要显示的列；列顺序可在主窗口拖动列头调整」；按钮「确定」「取消」「恢复默认」。一列都不勾选点「确定」会弹框「至少保留一列显示。」并留在对话框；「恢复默认」把该表的列显隐、顺序、列宽、排序与自动撑开一并还原为默认值并刷新列表（仍需点「确定」才生效）。
  - **列顺序**：直接拖动列头调整位置（`LVS_EX_HEADERDRAGDROP`），松手后新顺序立即写回偏好。
  - **列宽**：拖动列头边界调整宽度，松开后以 96 DPI 基准像素（`MulDiv(px, 96, dpi)`）保存。
  - **排序**：点击列头按该列排序，列头显示箭头（升序 `▲` / 降序 `▼`）。首次点击某列按升序，再次点击同一列在升序 / 降序之间切换；点击另一列则改为该列升序并清除原箭头。排序作用于筛选后的可见行（事件页为可见事件下标，路径页为重算后的路径行），相等项保持原有相对顺序（稳定排序）。事件页中「进程」「路径」「说明」三列按不区分大小写的文本比较，其余列按底层字段数值比较：时间（时间戳）、类型/操作（枚举顺序，进程启动排在文件操作之后）、PID、线程/父PID（进程启动事件比较父 PID）、FileObject、FileKey、大小、偏移、IO标志、Extra标志、信息类、附加信息、创建选项、共享访问、创建属性（不适用该字段的事件按 0 参与排序）。路径页中 PID、操作（创建+读取+写入+重命名+删除+关闭的总次数）、字节（读字节+写字节）按数值比较，进程与路径按不区分大小写的文本比较。排序选择也会持久化。
- **双击详情**：双击事件或路径列表中的任意行，弹出只读详情窗口（事件按行显示时间、FILETIME、类型、操作、PID、线程/父PID、文件句柄、文件键、映像名、大小、偏移、IO标志、扩展标志、信息类、附加信息、创建选项、共享访问、创建属性、路径，路径为空时追加「路径说明」；路径行显示 PID、进程、路径、操作（`创.. 读.. 写.. 改.. 删.. 关..`）与字节摘要）。详情文本按窗口宽度自动折行、打开时默认不选中任何文字，点「复制全部」把整段文本复制到剪贴板。
- **选项卡标题**：无筛选时显示 `事件 (<累计收到事件数>)` 与 `路径 (<路径行数>)`；筛选生效时显示 `事件 (<显示条数> / <累计收到事件数>)` 与 `路径 (<显示行数> / <路径总行数>)`。事件列表在 UI 侧最多保留最近 5000 条（超出时从头部裁剪，避免长时间运行内存膨胀）；筛选后的显示索引随之维护。筛选把结果全部滤掉时，空列表居中提示分别为「没有符合当前筛选条件的事件」与「没有符合当前筛选条件的路径」，与「尚未开始监控」「监控中暂无数据」区分开。
- **刷新机制**：UI 线程用 `WM_TIMER`（200ms）调用 `monitor_session::drain_events()` 追加新事件、`snapshot()` 更新路径与状态栏；不另起线程，ETW 回调线程只写会话内部队列。详情框打开期间主窗口定时器仍会继续刷新。
- **停止与关闭**：点击「停止监控」或关闭窗口都会先排空事件再调用 `monitor_session::stop()` 停掉 ETW 会话并刷新最终统计；启动失败（缺少管理员权限、PID 不存在等）弹出错误框并在状态栏显示原因。
- **窗口关闭**：正常关闭返回 `0`；窗口创建失败返回 `1`。界面使用系统 DPI 缩放与消息字体，未做暗色主题适配。

#### 列偏好文件 `fwmonitor.ini`

与 `fwcli.exe` 同目录（通过 `GetModuleFileNameW` 定位），INI 风格文本，首次修改列设置时创建并自动写入，下次打开监控窗口时加载：

```ini
# filewatcher monitor column preferences
[events]
order=0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18
visible=1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1
widths=155,50,74,58,78,145,145,120,70,80,200,90,230,145,230,130,200,320,340
sort=-1
desc=0
auto_path=1
collapsed=0
[paths]
order=0,1,2,3,4
visible=1,1,1,1,1
widths=70,180,520,200,180
sort=-1
desc=0
auto_path=1
collapsed=0
```

- 两个节：`[events]`（事件页 19 列，逻辑列 id 0–18）与 `[paths]`（路径页 5 列，id 0–4）；`#` 或 `;` 开头的行是注释。
- 键：`order=` 逻辑列 id 的显示顺序（逗号分隔，必须是 0..N-1 的排列，隐藏列保留在原位置）；`visible=` 按逻辑列 id 索引的显示开关（`1`/`0`）；`widths=` 按逻辑列 id 索引的列宽（96 DPI 基准像素）；`sort=` 排序所依据的逻辑列 id（`-1` 表示不排序）；`desc=` 是否降序（`1`/`0`）；`auto_path=` 路径列是否随内容自动撑开（`1`/`0`）；`collapsed=` 事件页二级筛选条件区是否折叠（`1`/`0`，默认 `0` 展开；只有 `[events]` 的值参与界面，`[paths]` 节的同键随表写盘但界面不用）。布尔值也接受 `true/false/yes/no`。
- 加载时做归一化兜底：缺失或无法解析的键保留默认值（文件不存在时直接使用默认布局）；列宽钳制到 10–30000（小于等于 0 回退默认列宽）；`order` 去重并补齐为合法排列；`visible` 全为 0 时强制逻辑第一列（id 0）可见；非法的 `sort` 清成 `-1` 并清除降序标记；损坏的条目按上述规则修复，之后的修改会重新写出正常文件。
- 写入失败（如程序放在只读目录）时静默忽略，本次会话内的列设置仍然生效，只是不落盘。
- 删除 `fwmonitor.ini` 即可恢复默认列布局。

## 测试

```bat
:: VS 生成器
ctest --test-dir build-vs -C Release --output-on-failure

:: Ninja
scripts\msvc.bat ctest --test-dir build --output-on-failure
```

`fwtests` 覆盖目录变更监听占位实现；`fwfeature_tests` 覆盖文件/目录占用查询（含取消与目录扫描上限路径）、ETW 状态机统计与进程树规则、按路径分别统计的文件操作计数与 `format_op_summary` 紧凑摘要、路径监控/多根进程状态机、展示侧筛选纯逻辑 `monitor_filter`（大小写不敏感子串匹配、包含/不包含、从左到右的与/或组合、空关键字跳过、命中区间、候选值去重、`aggregate_values`）、列偏好纯逻辑 `monitor_columns`（默认列布局、显隐至少保留一列、拖动重排保留隐藏列、归一化修复非法顺序/宽度/排序、序列化与解析往返（含折叠键 `collapsed` 的往返、按表独立、垃圾值回退展开）、损坏文本回退默认、文本不区分大小写比较与稳定升降序）、`exec_target`（路径规范化、目录判断、挂起启动与运行进程查找）、非管理员有界失败路径；`fwmenu_tests` 覆盖右键菜单项的添加/幂等/修复/移除与按菜单项汇总（`summarize_shell_menu`，只写临时注册表键并在结束时清理）。ETW 的端到端采集需要管理员权限；`monitor --interface` 的界面启动、事件与路径选项卡数据接收、自动停止及关闭流程已在本机以管理员权限手动验证；列头右键菜单、列编辑对话框、拖动重排与列头排序、事件页内筛选条件区的折叠/展开与重启恢复等交互建议在界面上手动过一遍。
