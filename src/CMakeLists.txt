# 显式列源文件，不用 file(GLOB)：GLOB 在配置期求值，新增文件不 re-run 就不会进构建。
add_library(fw STATIC
  watcher.cpp
  win_util.cpp
  file_users.cpp
  etw_monitor.cpp)
target_link_libraries(fw PUBLIC fw_flags rstrtmgr tdh advapi32 ntdll)
target_include_directories(fw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(fwcli
  cli_main.cpp)
target_link_libraries(fwcli PRIVATE fw)

# UAC 清单要求提升权限（启动时系统弹 UAC）：monitor 子命令需要管理员权限
# （ETW 内核会话）。副作用是 users 也要以管理员身份启动。
target_link_options(fwcli PRIVATE
  "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
