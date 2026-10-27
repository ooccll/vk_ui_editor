# GitHub 发布与工具更新

源码仓库 `ooccll/prefab_preview_c-` 保持私有，发布仓库
`ooccll/vk-ui-editor-releases` 公开提供 exe、版本信息和校验文件。

## 发布新版

先完成任务、测试并用中文提交和推送，确保工作区干净。在项目根目录执行：

```powershell
.\tools\publish_github_release.ps1 -Version 1.0.2
```

需要 Python、Git、GitHub CLI、Git Bash 和本项目的 Zig 构建环境。
`gh` 必须登录有发布仓库写入权限的账号；当前源码分支必须跟踪 origin 同名分支。
版本为三段数字，必须大于公开仓库 Latest，且不能覆盖已有标签或草稿。

脚本读取上一版 `update.json` 的 `sourceCommit`，提取到当前 HEAD 的非合并提交标题，
按提交顺序生成更新说明。仅修改版本头文件且标题为“发布版本 vX.Y.Z”的脚本提交被排除。
首次从 v1.0.0 迁移时使用源码基线 `8c469569f7a22e74c31c6828a65a16872d397187`。
未知、缺失或不在当前历史中的基线会阻止发布；没有新提交也不发布。

AI 整理过或人工编写的说明可放在文件中，通过以下参数覆盖默认说明：

```powershell
.\tools\publish_github_release.ps1 -Version 1.0.2 -NotesFile C:\Temp\更新说明.md
```

说明文件使用 UTF-8。脚本不依赖 AI 服务；公开说明不会自动附带源码、差异或私有仓库链接。
放在仓库里的说明文件需要先提交，或改用仓库外的临时文件，避免工作区不干净。

脚本更新 `gui_imgui/app_version.h`，在默认目录构建 release，运行更新专项验证，
然后用中文提交版本变更并推送。只关闭锁定默认输出 exe 的本机实例。
构建/测试失败时恢复脚本修改的版本文件；提交成功但推送失败时保留提交并报错。

上传采用草稿：三个附件全部上传、回下载逐字节核对后，才正式发布并设为 Latest。
失败会保留草稿和临时产物目录，并输出原因。不要另建同版本覆盖；先检查草稿、
源码提交与远端状态，确认一致后再处理。发布期间 Latest 被其他人修改时也会停止。
脚本不复制到共享库。

## 客户端行为

- 正常 release 启动后后台检查，运行中每 10 分钟再检查；最小化时仍检查。
- 发现新版才显示金黄色“更新”菜单，可选择更新或在子菜单阅读说明；无通知弹窗。
- “关于”显示内嵌版本并提供手动检查。debug、small、测试和后台进程不自动更新。
- 每次打开“关于”先显示“检查更新”；本次手动检查成功且发现新版后，原位置改为等宽的“更新”按钮。
  点击后开始下载并关闭弹窗，后续进度、取消和失败重试沿用菜单栏更新入口；仅有缓存的新版信息或本次检查失败时不切换按钮。
- 下载中可取消；校验通过后处理现有未保存文档，再退出安装。取消保存/退出会停止安装。
- 更新助手保留原启动参数、工作目录，并在安装期间备份旧 exe。占用、权限或启动失败时保留或恢复旧版。
- 新版正常显示首帧后清理本次及历史旧版本备份；回滚时由更新助手在旧版恢复并重新启动成功后清理，不要求旧版支持清理功能。
- 网络失败不影响工具使用，不绕过 TLS 校验、不使用个人 GitHub token。

检查地址为公开仓库的 `/releases/latest/download/update.json`；程序文件采用清单中的
固定版本地址，避免 Latest 在下载时变化。`update.json` 包含 `schemaVersion`、`version`、
`sourceCommit`、`size`、`sha256`、`notes`、`downloadUrl`、`releaseUrl`。
每个版本须由发布脚本生成完整附件；只手动上传 exe 不会形成有效的自动更新版本。
单个 exe 上限 256 MiB，更新说明上限 128 KiB。

临时更新和结果位于 `%LOCALAPPDATA%\PrefabPreview\updates\<安装路径摘要>`，
旧 exe 备份在安装目录的 `.vk-previous-*.exe`。助手失败原因将在下次启动后显示于菜单和日志。
备份只在更新或恢复尚未确认成功时保留；恢复失败、旧版重新启动失败时保留恢复来源。
清理只处理安装目录中名称严格匹配 `.vk-previous-数字-数字.exe` 且版本资源确认为本工具的普通文件，
不递归、不处理符号链接、目录联接或硬链接，不删除其他程序和用户文件。
对应进程仍运行、文件被占用或无删除权限时暂时保留，原因记入日志及本机更新目录的 `backup-cleanup.json`，
下次正常启动重试；清理失败不影响已安装或已恢复的程序。待清理记录独立于更新结果，兼容旧版读取结果后删除结果文件的行为。
更新结果中的 `rollbackSucceeded` 区分成功恢复并重启与恢复失败，失败记录不会触发备份清理。

旧 v1.0.0 没有 GitHub 更新功能，需先手动安装 v1.0.1 或更高版本一次。

## 验证

```powershell
bash tools/build_gui_imgui.sh release
python tests/app_update.py --release gui_imgui/build/vk_ui_editor.exe
python tests/publish_release.py
bash tools/build_gui_imgui.sh debug
python tests/gui_app_update.py
```

测试使用隔离 exe、临时 Git 仓库及 UI fixture，不创建或发布测试 Release。
