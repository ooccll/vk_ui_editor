@echo off
rem gui/build.cmd - build the Qt GUI (route A: separate frontend driving the kernel CLI)
rem NOTE: keep this file ASCII-only.
setlocal
set QTDIR=C:\Qt\6.8.3\mingw_64
set MINGW=C:\Qt\Tools\mingw1310_64
set PATH=%QTDIR%\bin;%MINGW%\bin;%PATH%
cd /d "%~dp0"
if not exist build mkdir build
echo [1/1] compiling gui\main.cpp ...
g++ -std=c++17 -O2 -Wall -Wextra ^
    -I.. ^
    -I%QTDIR%\include -I%QTDIR%\include\QtWidgets -I%QTDIR%\include\QtGui -I%QTDIR%\include\QtCore ^
    main.cpp -o build\prefab_gui.exe ^
    -L%QTDIR%\lib -lQt6Widgets -lQt6Gui -lQt6Core -lQt6EntryPoint -mwindows
if errorlevel 1 (
    echo [FAIL] compile error
    exit /b 1
)
echo [OK] build done: gui\build\prefab_gui.exe
endlocal
