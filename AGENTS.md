# 项目规则

- 每次对项目文件做出修改后，必须使用 Git 提交。
- Git 提交信息必须使用中文，并简要说明本次修改内容。
- 如果已关联的远端仓库，每次 Git 提交完成后，必须自动推送到已关联的远端仓库。
- 每次构建 GUI 可执行文件时，除测试用的 debug 版本外，必须同时构建发布版 `gui_imgui/build/vk_ui_editor.exe`（`bash tools/build_gui_imgui.sh release`）。
- 发布到共享库必须由用户主动指示，不得在构建后自动执行。只有在用户明确要求“发布到共享库”时，才把 `gui_imgui/build/vk_ui_editor.exe` 复制覆盖到 `\\10.11.8.239\剑网3ui共享库\共享软件\剑网三界面辅助工具\vk_ui_editor.exe`。只有 release 版本发布，`debug`、`small` 版本只保留在本地。
  - 复制统一使用 PowerShell，避免 Git Bash 对中文 UNC 路径处理不可靠：`powershell.exe -NoProfile -Command "Copy-Item -LiteralPath '<源文件>' -Destination '<目标文件>' -Force"`。
  - 如果共享库不可达、目标 exe 被占用或无写入权限，必须立即报错终止并明确报告，不重试、不静默跳过。
  - 复制后必须核对目标文件大小与源文件一致，不一致视为发布失败。
  - 共享库目录只用于分发，禁止直接从该路径启动工具。
- 如果本地正在运行的工具窗口锁住默认构建输出目录，必须强行关闭该工具进程后，再使用默认输出目录进行构建、测试或启动验证。
