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
| 分页、共享文档、后台恢复、配置 | `editor_workspace`、`editor_workspace_load`、`editor_persistence` |
| 搜索、索引任务、目录列表 | `editor_search`、`editor_index_jobs`、`editor_search_panel`、`editor_list_panel` |
| 编辑与快捷键 | `editor_edit_actions`、`editor_shortcuts`；复用 `prefab_edit`、`editor_commands` |
| 节点树、选择、属性接入 | `editor_tree_panel`、`editor_selection`、`editor_inspector_panel`；复用 `inspector` |
| 预览与播放 | `editor_preview`、`editor_playback`；复用 `gpu_preview` |
| 画布、参考图、辅助工具 | `editor_canvas`、`editor_overlay`、`editor_canvas_gizmo`、`editor_measurement`、`editor_reference` |
| 界面协调、菜单、日志 | `editor_ui`、`editor_menu`、`editor_log_panel`、`editor_log` |
| AI 会话与界面 | `editor_ai_controller`、`editor_ai_panel`；复用 `ai_session`、`ai_transport`、`ai_completion` |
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

交互、自检、截图和 probe 模式统一由运行层清理：停止 AI，停止并等待分页加载器，再等待应用后台任务，
关闭图集任务，按需保存配置，结束拖动并释放工作区资源，最后销毁 ImGui、D3D 和窗口。
自动化入口只返回退出码，不能自行重复销毁图形上下文。

## 首屏后的分页加载

`Application::workspaceLoader` 持有一个后台线程。当前页先完成首屏呈现，随后从当前页之后的
分页开始逐个预热；上一页的结果被 UI 消费后才接收下一项后台预热，避免一次复制所有文档。
点击未就绪页立即切换分页，显示“正在加载…”，可以继续切换、关闭；失败显示原因和“重试”。
加载期间暂停编辑、保存和 AI 文档操作，关闭和未保存事务仍可处理。

`WorkspaceLoader::request()` 请求加载，`prioritize()` 调整活动页优先级，`cancel()` 取消目标，
`poll()` 在 UI 线程接收结果和上传资源，`presented()` 在呈现后接收下一项预热，
`shutdown()` 在释放 D3D 前结束任务。任务在文档、搜索、布局、资源和像素阶段之间让出，
前台请求优先；已经进入的单个阶段不会被强制中断。

后台只操作独占 `WorkspaceState`、文档快照、AtlasCache 和文字后端。共享编辑文档按身份和
版本复用只读预览快照，不复制每页的撤销历史。发布核验分页 ID、加载代次、根目录与索引路径、
文档身份/版本、资源和搜索代次；磁盘读取的文档还检查时间戳和大小。失效结果丢弃并重新排队。
最终在 UI 线程登记共享 `EditDocument`、绑定辅助线与参考图归属、恢复选择和视图状态。
动画列表和所选 SFX 的静态元数据提前准备，未激活分页不启动 SFX 播放服务。

`GpuPreview::prepare()` 在后台复用原遍历逻辑，生成独立的 `PreparedFrame`；它不访问 D3D 或 ImGui。
UI 调用 `beginPrepared()` 和 `stepPrepared()`，每帧默认使用 4 ms 调度预算，纹理按最多
256 KiB 的扫描行块上传，绘制命令也可跨帧恢复；完成前不发布半帧。资源创建等单次驱动调用
不可抢占，4 ms 是调度预算，不是单帧时长保证。三个固定着色器字节码只编译一次，设备资源仍各自持有。
GPU 准备或上传失败后，CPU 渲染仍交给后台线程，再分片上传；后续编辑继续使用原 `render()` 接口。

预热包及共享文档快照按 256 MiB 预算接收，`preparedBytes()` 计量像素包，
`retainedBytes()` 报告等待发布的资源与快照。超预算的后台页释放像素准备结果、延后到主动选择时继续；
前台打开超大页可超过该预算。共享目录/搜索索引快照另有 64 MiB 缓存预算。
这些是缓存保留策略，**不是进程 RSS 硬上限**：布局/解码中的临时分配、已发布工作区、字体后端、
GPU 纹理和仍被使用的共享索引不等同于等待发布缓存。GPU 包准备完成后释放重复的解码图集，
CPU 回退可保留受计量的较小图集缓存供后续编辑使用。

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
分页加载专项、并发索引与 GPU 分片专测命令见 [测试说明](../tests/README.md#分页后台加载与性能测量)。
脚本可用 `wait-workspace-ready` 等待异步结果，不需要降低原有文档、交互或像素断言标准。
