# 显式列源文件，不用 file(GLOB)：GLOB 在配置期求值，新增文件不 re-run 就不会进构建。
add_library(fw STATIC
  watcher.cpp
  win_util.cpp
  file_users.cpp
  etw_monitor.cpp
  exec_target.cpp
  shell_menu.cpp
  detail_dialog.cpp
  column_dialog.cpp
  users_ui.cpp
  monitor_ui.cpp
  main_ui.cpp)
target_link_libraries(fw PUBLIC fw_flags rstrtmgr tdh advapi32 ntdll
  comctl32 user32 gdi32 shell32 comdlg32 ole32)
target_include_directories(fw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(fwcli
  cli_main.cpp)
target_link_libraries(fwcli PRIVATE fw)

# UAC 清单要求提升权限（启动时系统弹 UAC）：monitor 子命令需要管理员权限
# （ETW 内核会话）。副作用是 users 也要以管理员身份启动。
# 第二条依赖启用 Common Controls v6（ListView / 按钮的现代外观），由链接器
# 合进自动生成的清单里。
target_link_options(fwcli PRIVATE
  "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'"
  "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'")
