# ImGui 前端模块说明

本页说明 `gui_imgui/` 当前代码结构；构建与运行选项见 [前端 README](../gui_imgui/README.md)。
模块使用独立 `.cpp/.h` 编译，业务实现不再通过 `.inl` 并入入口。

## 入口与职责

`main.cpp` 调用 `editor_runtime.cpp` 的 `runApplication()`；后者创建应用对象，
分发 MCP/SFX worker、自检、截图或交互模式，并协调主循环和退出。
下表文件名省略 `gui_imgui/` 路径及 `.cpp/.h` 后缀。

| 职责 | 主要入口 |
| --- | --- |
| 参数与启动 | `editor_options`、`editor_startup` |
| Windows、D3D、窗口生命周期 | `editor_platform`、`editor_window_runtime` |
| 字体、主题、DPI、分隔条 | `editor_theme`、`editor_layout` |
| 分页、共享文档、配置 | `editor_workspace`、`editor_persistence` |
| 搜索、索引任务、目录列表 | `editor_search`、`editor_index_jobs`、`editor_search_panel`、`editor_list_panel` |
| 编辑与快捷键 | `editor_edit_actions`、`editor_shortcuts`；复用 `prefab_edit`、`editor_commands` |
| 节点树、选择、属性接入 | `editor_tree_panel`、`editor_selection`、`editor_inspector_panel`；复用 `inspector` |
| 预览与播放 | `editor_preview`、`editor_playback`；复用 `gpu_preview` |
| 画布、参考图、辅助工具 | `editor_canvas`、`editor_overlay`、`editor_canvas_gizmo`、`editor_measurement`、`editor_reference` |
| 界面协调、菜单、日志 | `editor_ui`、`editor_menu`、`editor_log_panel`、`editor_log` |
| AI 会话与界面 | `editor_ai_controller`、`editor_ai_panel`；复用 `ai_session`、`ai_transport`、`ai_skills` |
| 导出调度 | `editor_export`；复用 `ccreator_export`、`atlas_jobs` |
| 自动化入口与动作 | `editor_automation`、`editor_screenshot`、`editor_test_driver` |

`drawUi()` 负责布局和面板调用；菜单、画布、树、日志各自绘制。
`renderPrefab()` 按文档、动画、布局、资源、SFX、脏区、渲染和结果发布分阶段执行。

## 状态归属与调用边界

- `editor_context.h` 的 `Application` 持有平台、主题、会话、AI、后台任务及拖放、测试请求队列。
  需要这些服务的函数显式接收 `Application&`；只依赖分页的函数接收 `WorkspaceState&`。
- `editor_workspace_state.h` 的 `WorkspaceState` 组合 `search`、`selection`、`panels`、
  `editing`、`canvas`、`preview`、`reference`、`automation`、`playback` 和 `logging` 状态。
  分组定义位于对应的 `editor_*_state.h`；`editor_types.h` 仅聚合公共类型。
- `SessionState::workspaces` 拥有分页，`documents` 通过规范化路径登记共享 `EditDocument`。
  同一文件的分页共用编辑数据与撤销历史，各自保存选择、缩放、属性草稿和临时参考图；
  辅助线通过 `SessionState::prefabGuides` 按文件共享。修改文档仍走既有编辑接口。
- `CreateWindowExW` 传入应用地址，`wndProc` 在 `WM_NCCREATE` 时写入 `GWLP_USERDATA`，
  后续消息从窗口取回应用上下文；不依赖进程级应用指针。
- GPU 画布绘制回调通过 `ImDrawCmd::UserCallbackData` 接收所属 `GpuPreview*`，
  设置预乘透明度混合后，由 `ImDrawCallback_ResetRenderState` 恢复 ImGui 状态。
  对应预览对象须存活到本帧绘制命令执行结束。

## 帧顺序与后台任务

面板绘制、属性编辑之后，`editor_ui.cpp` 的 `applyUiActions()` 处理快捷键及延迟操作。
必须保持 **保存 → 保存并生成 Ccreator → 节点移动 → 撤销/重做** 的顺序，
让操作读取本帧已提交的属性；不能在提取面板时提前执行这些请求或改变 ImGui ID 栈。

`Application::jobs` 拥有索引、切图、字体预热任务状态及工作线程，并保存 Ccreator future。
`launch()` 登记线程，`reap()` 回收已完成任务，`finish()` 等待线程与导出 future。
后台线程持有结果状态，不直接持有分页；GUI 轮询时按任务原有的工作区、文档身份、
对象 token 或代次校验目标。AI、SFX 和图集任务仍由各自服务管理。

交互、自检、截图和 probe 模式统一由运行层清理：停止 AI，等待应用后台任务，
关闭图集任务，按需保存配置，结束拖动并释放工作区资源，最后销毁 ImGui、D3D 和窗口。
自动化入口只返回退出码，不能自行重复销毁图形上下文。

## 构建与验证入口

在项目根目录执行：

```powershell
.\gui_imgui\build.cmd
```

也可在 Git Bash 中运行 `bash tools/build_gui_imgui.sh`。
默认产物为 `gui_imgui/build/vk_ui_editor.exe`，编译目标保持
`x86_64-windows-gnu -mcpu=baseline`。新增编译单元须加入该脚本的显式源文件清单。
默认输出被运行中的工具锁定时，按项目规则强制关闭对应进程，再在默认目录构建。

自动化模块始终随默认程序编译；保留 `--selftest`、`--shot`、`--edit-script`、
`--edit-report` 等入口和既有动作、控件标识、报告字段及退出码。
现有回归位于 `tests/`，例如 `gui_workspace_tabs.py`、`gui_gpu_preview.py`、
`gui_reference_drop.py`、`gui_ai_panel.py`；x64 审计入口为 `windows_x64_compatibility.py`。
运行测试时按各脚本要求准备资源；特效真实客户端、IME 和不同 DPI 仍需相应环境验证。
