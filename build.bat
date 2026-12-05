@echo off
setlocal EnableExtensions
pushd "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto :novs

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 goto :fail

if not exist obj mkdir obj

rem Drop orphan obj files: if the .cpp is gone but the .obj remains, the linker
rem reports LNK2005 (symbol defined twice). Keep an obj only if src still has it.
for %%F in (obj\*.obj) do call :pruneobj "%%~nF" "%%F"

if not defined FE_VCPKG set "FE_VCPKG=E:\Programs\vcpkg"
if not exist "%FE_VCPKG%\installed\x64-windows-static\include\sqlite3.h" goto :nosqlite
if not exist "%FE_VCPKG%\installed\x64-windows-static\lib\sqlite3.lib" goto :nosqlite

rc /nologo /I src /fo obj\fileexplorer.res FileExplorer.rc
if errorlevel 1 goto :fail

cl /nologo /c /O2 /MT /EHsc /std:c++17 /utf-8 /W3 /DUNICODE /D_UNICODE /I src /I "%FE_VCPKG%\installed\x64-windows-static\include" /Fo:obj\ ^
 src\app\main.cpp src\app\application.cpp ^
 src\app\window_input.cpp src\app\marquee.cpp src\app\tab_drag.cpp src\app\window_frame.cpp ^
 src\app\commands.cpp src\app\file_ops.cpp src\app\clip_commands.cpp src\app\shell_commands.cpp src\app\archive_commands.cpp ^
 src\core\state.cpp ^
 src\platform\geometry.cpp src\platform\graphics.cpp src\platform\theme.cpp ^
 src\platform\paths.cpp src\platform\settings.cpp src\platform\clock.cpp ^
 src\platform\clipboard.cpp src\platform\qr_image.cpp src\platform\shell_change_notify.cpp src\platform\recycle_bin.cpp ^
 src\filesystem\directory.cpp src\filesystem\folder_size.cpp src\filesystem\icons.cpp src\filesystem\worker.cpp src\filesystem\worker_scan.cpp src\filesystem\worker_thumb.cpp src\filesystem\worker_search.cpp src\filesystem\thumb_cache.cpp src\filesystem\dir_cache.cpp ^
 src\navigation\tabs.cpp src\navigation\tree.cpp src\navigation\history.cpp ^
 src\navigation\selection.cpp src\navigation\session.cpp ^
 src\ui\chrome.cpp src\ui\chrome_glyphs.cpp src\ui\title_bar.cpp ^
 src\ui\pane.cpp src\ui\hover_tip.cpp ^
 src\ui\menu_bar.cpp src\ui\toolbar.cpp src\ui\address_bar.cpp src\ui\sidebar.cpp src\ui\sidebar_ops.cpp src\ui\sidebar_input.cpp src\ui\ui_event.cpp src\ui\status_bar.cpp src\ui\list_layout.cpp src\ui\list_paint.cpp src\ui\list_thumb.cpp ^
 src\ui\popup_state.cpp src\ui\popup_dispatch.cpp src\ui\menu_popup.cpp ^
 src\ui\settings_panel.cpp src\ui\author_panel.cpp src\ui\inline_editor.cpp src\ui\inline_layout.cpp ^
src\ui\confirm_dialog.cpp ^
 src\shell\drag_source.cpp src\shell\drop_target.cpp src\vendor\qr_code.cpp
if errorlevel 1 goto :fail

link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OUT:"FileExplorer.exe" ^
 obj\*.obj obj\fileexplorer.res ^
 "%FE_VCPKG%\installed\x64-windows-static\lib\sqlite3.lib" ^
 user32.lib gdi32.lib shell32.lib shlwapi.lib comdlg32.lib ole32.lib comctl32.lib imm32.lib uuid.lib msimg32.lib advapi32.lib windowscodecs.lib propsys.lib urlmon.lib
if errorlevel 1 goto :fail

echo Build OK: %~dp0FileExplorer.exe
popd
exit /b 0

:novs
echo Visual Studio 2022 with MSVC x64 was not found.
goto :fail

:nosqlite
echo vcpkg sqlite3:x64-windows-static was not found.
echo Set VCPKG_ROOT or install: vcpkg install sqlite3:x64-windows-static
goto :fail

:fail
popd
exit /b 1

:pruneobj
rem %1 = obj base name, %2 = obj path
for /f "delims=" %%S in ('dir /b /s "src\%~1.cpp" 2^>nul') do exit /b 0
if exist "%~2" del /q "%~2"
exit /b 0

