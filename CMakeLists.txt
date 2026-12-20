cmake_minimum_required(VERSION 3.25)
project(filewatcher LANGUAGES CXX)

# ------------------------------------------------------------------ 平台守卫
# 只做 Windows（已确认的范围决定）。这里不搭跨后端抽象层。
if(NOT WIN32)
  message(FATAL_ERROR
    "filewatcher 只支持 Windows：目录变化读取走 FindFirstChangeNotificationW。")
endif()

# 编译器守卫。这条不是装饰：实测在裸 shell 里 `cmake -G Ninja` 会「配置成功」，
# 但选中的是 PATH 上的 LLVM clang++.exe —— 一派绿灯，产物却不是 MSVC 编的。
# 把它变成 configure 期硬错误，而不是让人事后发现。
if(NOT MSVC)
  message(FATAL_ERROR
    "本项目要求 MSVC cl.exe，当前是 ${CMAKE_CXX_COMPILER_ID}: ${CMAKE_CXX_COMPILER}\n"
    "  两个修法：\n"
    "    1) 先 call vcvars64.bat 再配 Ninja —— 仓库内已包好：scripts\\msvc.bat cmake -S . -B build -G Ninja\n"
    "    2) 改用 -G \"Visual Studio 18 2026\"（CMake 自己找得到 cl.exe，不需要 vcvars64）")
endif()

# ------------------------------------------------------------------ 选项
option(FW_BUILD_TESTS "构建并注册 ctest 测试" ON)

# ------------------------------------------------------------------ 公共编译开关
# 每条都是实测结论，删掉任何一条都会以具体方式坏掉：
#   cxx_std_23        实测发出 -std:c++latest，<format> <print> <expected> 齐备
#                     （cxx_std_20 只给 <format>，<print>/<expected> 为 NO）
#   /utf-8           没有它，含中文的源文件直接 error C2065（cp936 截断字符串），
#                     不只是 C4819 警告 —— 本仓库注释一律中文，所以是必需项
#   /Zc:__cplusplus  没有它 __cplusplus == 199711L，即使已经发了 -std:c++latest
#   /W4              不开 /WX：SDK 头在 /W4 下已有噪音，升级会连带弄挂构建
add_library(fw_flags INTERFACE)
target_compile_features(fw_flags INTERFACE cxx_std_23)
target_compile_options(fw_flags INTERFACE /utf-8 /Zc:__cplusplus /W4 /EHsc)
target_compile_definitions(fw_flags INTERFACE
  UNICODE _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
  _WIN32_WINNT=0x0A00
  WINVER=0x0A00)

add_subdirectory(src)

if(FW_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
