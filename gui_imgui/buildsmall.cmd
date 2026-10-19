@echo off
rem gui_imgui/buildsmall.cmd - build the small ImGui release
rem NOTE: keep this file ASCII-only. Actual work is done by tools\build_gui_imgui.sh
rem output: gui_imgui/build/vk_ui_editor_small.exe
bash "%~dp0..\tools\build_gui_imgui.sh" small
if errorlevel 1 exit /b 1
