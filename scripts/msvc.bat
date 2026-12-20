@echo off
rem Wrapper around vcvars64.bat. ASCII ONLY: cmd.exe reads .bat with the OEM
rem codepage (936 here), so CJK comments get byte-mangled and can break the
rem script itself (measured). Put Chinese notes in docs/environment.md instead.
rem
rem No hardcoded install path: the VS location is found at run time via vswhere,
rem so BuildTools / Community / Professional, any drive letter and any minor
rem version work without editing this script.
rem
rem Usage:  scripts\msvc.bat cmake -S . -B build -G Ninja
rem         scripts\msvc.bat cl /?
rem
rem NOTE on stderr noise: on this machine vcvars64.bat itself prints
rem "vswhere.exe is not recognized as an internal or external command".
rem Measured by calling vcvars64.bat directly with none of this script running;
rem nothing here causes it. vcvars still exits 0 and sets up the toolchain, so
rem we leave stderr visible instead of hiding possible real failures.
rem
rem vswhere output is read via a temp file + set /p rather than FOR /F: the path
rem holding vswhere contains "(x86)", and cmd extracts a FOR /F in-clause at
rem parse time, so that ")" truncates the clause. Not needed for correctness
rem here, but it avoids that whole class of bug.
setlocal EnableExtensions EnableDelayedExpansion

rem 1) Already inside a developer prompt? Then just run the command.
if defined VCToolsInstallDir goto :run

rem 2) Locate vswhere. It ships with the VS Installer; this is the only fixed
rem    path this script is allowed to know.
set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "!VSWHERE!" set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "!VSWHERE!" (
  echo [msvc.bat] vswhere.exe not found: install the Visual Studio Installer, 1>&2
  echo [msvc.bat] or run this from a "Developer Command Prompt" instead. 1>&2
  exit /b 2
)

set "PROBE=%TEMP%\fw_vsroot_%RANDOM%.txt"
"!VSWHERE!" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "!PROBE!" 2>nul
set /p VSROOT=<"!PROBE!"
del "!PROBE!" >nul 2>&1

if not defined VSROOT (
  echo [msvc.bat] no Visual Studio install with the C++ toolchain was found 1>&2
  echo [msvc.bat] install the "Desktop development with C++" workload. 1>&2
  exit /b 2
)

set "VCVARS=!VSROOT!\VC\Auxiliary\Build\vcvars64.bat"
if not exist "!VCVARS!" (
  echo [msvc.bat] vcvars64.bat not found under "!VSROOT!" 1>&2
  exit /b 2
)

call "!VCVARS!" >nul
if errorlevel 1 (
  echo [msvc.bat] vcvars64 initialization failed 1>&2
  exit /b 3
)

:run
%*
exit /b !ERRORLEVEL!
