@echo off
setlocal EnableExtensions EnableDelayedExpansion
rem ===========================================================================
rem  Sir Mich Vocal Strip - build + install for Windows (VST3 + Standalone)
rem  Double-click this file, or run it from a Command Prompt.
rem  Everything is logged to build_win.log next to this file.
rem ===========================================================================
cd /d "%~dp0"
set "LOG=%~dp0build_win.log"
echo === Sir Mich Vocal Strip Windows build - %DATE% %TIME% === > "%LOG%"

echo Building Sir Mich Vocal Strip... the first build takes several minutes (JUCE download + compile).
echo Progress is written to build_win.log.
call :main >> "%LOG%" 2>&1
set "RC=%ERRORLEVEL%"
type "%LOG%"
echo.
if "%RC%"=="0" (echo BUILD OK - details in build_win.log) else (echo BUILD FAILED - see build_win.log)
pause
exit /b %RC%

:main
rem --- Visual Studio (C++ workload) --------------------------------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo ### Visual Studio not found. Install "Visual Studio Community" or "Build Tools for Visual Studio"
  echo ### with the workload "Desktop development with C++": https://visualstudio.microsoft.com/downloads/
  exit /b 1
)
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo ### Visual Studio found, but without C++ tools. Open "Visual Studio Installer" - Modify -
  echo ### tick "Desktop development with C++".
  exit /b 1
)
echo Visual Studio: %VSDIR%

rem --- CMake: from PATH, else the copy bundled with Visual Studio ---------------
where cmake >nul 2>nul
if errorlevel 1 (
  set "VSCMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
  if exist "!VSCMAKE!\cmake.exe" (set "PATH=!VSCMAKE!;%PATH%") else (
    echo ### CMake not found. Install it from https://cmake.org/download/ ^(tick "Add CMake to PATH"^)
    exit /b 1
  )
)
cmake --version

rem --- JUCE: local folder if present, else CMake downloads JUCE 8 (needs Git) ---
set "JUCEARG="
for %%d in ("%JUCE_DIR%" "%~dp0JUCE" "%~dp0..\JUCE" "%USERPROFILE%\JUCE" "C:\JUCE") do (
  if not defined JUCEARG if exist "%%~d\CMakeLists.txt" if exist "%%~d\modules\juce_core" set "JUCEARG=-DJUCE_DIR=%%~d"
)
if defined JUCEARG (echo JUCE: !JUCEARG!) else (
  where git >nul 2>nul
  if errorlevel 1 (
    echo ### Git not found ^(needed to download JUCE^). Install from https://git-scm.com/download/win
    echo ### or put a JUCE 8 folder next to this file, named JUCE.
    exit /b 1
  )
  echo JUCE: downloading JUCE 8.0.4 from GitHub
)

rem --- configure + build -------------------------------------------------------
cmake -S . -B build-win -A x64 %JUCEARG%
if errorlevel 1 exit /b 1
cmake --build build-win --config Release --parallel --target SirMichVocalStrip_VST3 SirMichVocalStrip_Standalone
if errorlevel 1 exit /b 1

set "ART=%~dp0build-win\SirMichVocalStrip_artefacts\Release"
set "VST=%ART%\VST3\Sir Mich Vocal Strip.vst3"
if not exist "%VST%" (echo ### VST3 not found in %ART%\VST3 & exit /b 1)

rem --- install VST3: system folder (needs admin), else the per-user VST3 folder --
set "DEST=%CommonProgramFiles%\VST3"
call :copyvst "%DEST%"
if errorlevel 1 (
  set "DEST=%LOCALAPPDATA%\Programs\Common\VST3"
  call :copyvst "!DEST!"
  if errorlevel 1 (echo ### could not copy the VST3 & exit /b 1)
  echo NOTE: installed for this user only. If your DAW does not see it, add this folder to its
  echo       VST3 scan paths, or run this file as administrator to install system-wide.
)
echo INSTALLED: !DEST!\Sir Mich Vocal Strip.vst3
echo STANDALONE: %ART%\Standalone\Sir Mich Vocal Strip.exe
exit /b 0

:copyvst
if not exist "%~1" mkdir "%~1" 2>nul
if exist "%~1\Sir Mich Vocal Strip.vst3" rmdir /s /q "%~1\Sir Mich Vocal Strip.vst3" 2>nul
xcopy "%VST%" "%~1\Sir Mich Vocal Strip.vst3\" /E /I /Q /Y >nul 2>nul
if not exist "%~1\Sir Mich Vocal Strip.vst3\Contents" exit /b 1
exit /b 0
