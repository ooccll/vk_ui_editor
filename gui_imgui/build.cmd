@echo off
rem gui_imgui/build.cmd - build the ImGui frontend (probe for the no-Qt route)
rem NOTE: keep this file ASCII-only. Actual work is done by tools\build_gui_imgui.sh
rem output: gui_imgui/build/vk_ui_editor.exe (release) or vk_ui_editor_debug.exe (debug)
bash "%~dp0..\tools\build_gui_imgui.sh" %*
if errorlevel 1 exit /b 1
