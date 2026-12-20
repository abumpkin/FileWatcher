# 本仓库的开发环境结论

这些是实测出来的环境事实与踩坑记录，**不随会话自动加载**——换机器、装不上东西、
或 IntelliSense 报红时先读这里。硬结论摘要在 `CLAUDE.md`。

## MSVC 工具链（实测：编译→链接→运行全通过）

- 实例：Visual Studio 生成工具 2026 `18.7.3+11925.98`，`isComplete: true`，装在默认位置。
  **本仓库任何文件都不写死它的安装路径**——`scripts/msvc.bat` 在运行期用 vswhere 发现，
  所以 BuildTools / Community / Professional、任意盘符、任意小版本都能用。
- 编译器 `19.51.36248 for x64`，工具集 `14.51.36231`（v145）；Windows SDK `10.0.26100.0`
- 可用：`cl` `link` `nmake` `msbuild` `mt` `rc`；外围 CMake `4.2.0-rc3`、Ninja `1.13.1`
- **缺失**：ATL、MFC 头（`VC/Atl/Include`、`.../atlmfc/include` 均不存在）；
  交叉目标只有 x64+x86，**无 arm/arm64**
- 文件监听本身不需要上面缺的东西：`FindFirstChangeNotificationW` / `ReadDirectoryChangesW`
  都在已装的 um SDK 里，均已链接验证

### 手工定位安装位置（调试用）

```sh
# vswhere 随 VS Installer 安装，路径固定在 Program Files (x86) 下。
# ⚠ Git Bash 里写 `$ProgramFiles(x86)` 取不到值（实测展开成 `(x86)`；
# `${ProgramFiles(x86)}` 直接 bad substitution），必须用 printenv + 引号：
VSW="$(printenv 'ProgramFiles(x86)')/Microsoft Visual Studio/Installer/vswhere.exe"
"$VSW" \
  -latest -prerelease -products '*' \
  -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 \
  -property installationPath
```

## vcvars64 的一条假报错（实测：不是本仓库脚本造成的）

`scripts\msvc.bat` 每次运行都会看到一行

```
'vswhere.exe' 不是内部或外部命令，也不是可运行的程序或批处理文件。
```

**来源是 vcvars64.bat 自己，不是这个仓库。** 实测办法：绕开 `msvc.bat`，只 `call vcvars64.bat`，
这行照样出现，而 `ERRORLEVEL` 仍是 0、`cl` 仍可用。判定只能用 ASCII 片段 `'vswhere.exe'` 去 grep：
cmd.exe 按 GBK 输出，用中文去匹配会**静默命中 0 行**（我一开始就是这么误判成"没有这行"的）。

`msvc.bat` 只把 vcvars 的 stdout 丢掉（`>nul`），stderr 保留，所以这行会透出来。
刻意不用 `2>nul` 全吞——那会连 vcvars 的真实故障一起藏掉。看到它不必处理。

## ⚠ vcvars64 的五个坑

1. **裸 Git Bash 里没有编译器**：`cl` / `msbuild` / `nmake` / `mt` / `rc` 全部 not in PATH，
   必须先 `call ...\VC\Auxiliary\Build\vcvars64.bat`。从 bash 调它要用批处理包一层——
   `cmd //c "call \"<带空格的绝对路径>\""` 会断在 `Program Files` 的空格上。
   仓库内已包好：`scripts\msvc.bat <命令>`（用法见 `CLAUDE.md` 的「常用命令」）。
2. **`link` 被抢占**：裸 shell 里 `which link` 命中的是 Git 自带的 coreutils 硬链接命令，
   PATH 上还可能有别的发行版提供同名 `link.exe`。vcvars 内 MSVC 的排第一，
   但脚本在 bash 下裸调 `link` 会静默走错程序 → 要么保证在 vcvars 环境内，要么写全路径。
3. **`__cplusplus` 默认是 `199711L`**：即使加了 `/std:c++latest` 也一样，实测：
   不加开关 `cxx=199711`，加 `/Zc:__cplusplus` 才变 `cxx=202400`。
   任何依赖该宏的第三方头都必须补 `/Zc:__cplusplus`。
4. **`.bat` 里不能写中文**：cmd.exe 按 OEM 代码页(936)读批处理，CJK 注释会把后续行切坏
   （实测：带中文注释的 .bat 把下一行截成 `'ining' 不是内部或外部命令`）。
   `scripts\msvc.bat` 因此刻意纯 ASCII；`.gitattributes` 已把 `*.bat` 钉成 CRLF，改它时别引入 CJK。
5. **CMake 里 `/utf-8` 不是可选项**：没有它，含中文的源文件不只是 C4819 警告，宽字符串字面量
   会被 cp936 截断成语法错误（实测 `error C2065`）。本仓库注释一律中文，`fw_flags` 已全局带上。
   配套：MSVC 的 `<print>` **只有窄 `format_string` 重载**，`std::println(L"...", wstring)` 直接 C2665；
   `std::format(L"...", ...)` 则有宽重载可用。宽字符只能在打印边界先转 UTF-8（见 `src/cli_main.cpp`）。

## IntelliSense / clangd

- **clangd `21.1.0`**（装在 Windows PATH 上，插件 `llvm-vs-code-extensions.vscode-clangd@0.6.0`）：
  **不需要 vcvars**，它自己发现了 MSVC 的 include 和 SDK 的 ucrt/um/shared/winrt 路径，
  `<windows.h>` `<filesystem>` `<format>` `<expected>` 全解析，0 错。
- **但没有标准标志时它退回 `-std=c++14`**，同一个 C++20/23 文件报 6 个错
  （`no member named 'filesystem'/'format' in namespace 'std'`）。
- ⚠ **光靠 `.clangd` 的 `-std=c++23` 修不好头文件**：一旦 `build/compile_commands.json` 存在，
  clangd 给头文件**推断** CDB 条目时会丢掉 `/std:c++latest` 和 `/TP` → cc1 落到 `-std=c++14`，
  于是 `<expected>` 的 `#if !_HAS_CXX23` 门控生效，`src/watcher.hpp` 上 `std::expected` 报红
  （`no template named 'expected' in namespace 'std'`，实测 1 错）。
  推断路径跑在 `--driver-mode=cl` 下，**GCC 拼法的 `-std=` 被静默忽略**，只有 `-Xclang -std=c++23` 能穿过去。
  `.clangd` 里已用 `If/PathMatch: .*\.h(pp)?` 把它限定在头文件——`.cpp` 保留 CDB 给的 c++26，
  否则会被降级。实测矩阵写在 `.clangd` 注释里。
- **不要给 clangd 传 `/Zc:__cplusplus` 或 `-Zc:__cplusplus`**：那是 cl.exe 专属开关，
  clang 报 `drv_unknown_argument`；clangd 自己就喂正确的 `__cplusplus=202302L`，不需要它。
- `ms-vscode.cpp-devtools@0.9.3`（显示名「C/C++ DevTools」）**当前不提供 IntelliSense**：
  整个插件目录内 exe/dll 数量 = 0，`mscppls` 引擎（`cpp-language-server`）从未下载，
  且它的符号工具硬依赖**未安装**的 `ms-vscode.cpptools`。
  它是给 Agent 用的 MCP 工具壳（`Build_CMakeTools`、`GetSymbolInfo_CppTools` 等），不是引擎。
- 想要 MSVC 原生 IntelliSense + 调试：得另装 `ms-vscode.cpptools`（Marketplace v1.36.0，未装）。
  没有插件叫「C++ IntelliSense for MSVC」（Marketplace 全文检索零命中）。

## Node 侧的坑（配置层用到）

- 本机没有 `jq`：任何 hook 若用 `jq` 解析 stdin 会静默失败，改用 Node 单行脚本。
- `node -I`（isolated mode）在本机的 Node 上报 `bad option`，别照搬带 `-I` 的写法。
