# tests/ — 开发期验证与对拍

本目录只放开发期脚本，不进入产品构建。

## 加载完成后显示工作区

构建 debug 后运行 `python tests/gui_startup_loading.py`。使用 `--startup-shot` 复用
交互启动入口，验证当前工作区就绪时窗口仍隐藏，随后首次呈现的工作区已加载完成，
目录仅加载一次，并检查按路径恢复选中行及硬链接回退。交换两张贴图的资源标识后重新启动，
对比首屏、后台校正和再次启动后的预览像素，同时检查未保存编辑与撤销记录。覆盖旧版状态、
显式打开文件、首帧保存会话、空目录、不可用目录、已删除或损坏的恢复文件。
启用自动索引时，另行验证已有 PBIX 只检查一次且不回写、缺失时创建，以及启动前后新增的预制件能被搜索到。
状态、剪贴板及工程资源均使用 `tests/out/gui_startup_loading` 内的隔离副本，
不使用固定毫秒阈值，也不清空操作系统缓存。分页切换回归使用 `python tests/gui_workspace_loading.py`。
本机已配置游戏客户端时，`python tests/gui_sfx_startup.py` 同时验证同步与异步恢复后
的特效立即预热，以及启动期间播放复用同一个引擎。

## AI 文件附件

`python tests/gui_ai_files.py` 使用真实 Win32 文件剪贴板、路径粘贴和拖放消息，以及 ImGui 文件选择入口（只替换原生选择对话框返回值），验证图片与文本混合发送、全文预览、快照复用、编码、预算、失败恢复和会话隔离。若 Downloads 中存在用户报告的 `feedback.png` 与配套中文 JSON，则复制到 `tests/out/gui_ai_files` 验证，源文件只读。`--case` 可筛选场景。发送内容通过 debug 观测点核对，CLI 回复模拟；实际三通道的协议消息由 `ai_session_test.cpp` 检查。

```powershell
zig c++ -std=c++17 -O0 -Igui_imgui -Ithird_party/nlohmann tests/ai_attachment_files_test.cpp -o tests/out/ai_attachment_files_test.exe
tests/out/ai_attachment_files_test.exe
python tests/gui_ai_files.py
python tests/gui_ai_images.py
```

解析单测覆盖中文／空格／引号／多路径、普通文字、UTF-8／UTF-16／GB18030、二进制拒绝、有界文件读取和正文无损编码。图片专项继续验证原尺寸预览、截图粘贴、历史复用及纹理生命周期。

## GitHub 自动更新与发布

`python tests/app_update.py --release gui_imgui/build/vk_ui_editor.exe` 验证版本、清单、
大小/哈希/内嵌版本、定时检查与取消，并使用隔离 exe 测试真实替换、参数保留、占用、
只读目标和启动失败时恢复旧版。`python tests/publish_release.py` 使用临时 Git 仓库验证
更新说明范围、版本提交排除及连续发布去重。构建 debug 后执行 `python tests/gui_app_update.py`
验证金色菜单、运行中出现更新、三个 DPI 的说明子菜单、下载取消/重试及未保存文档处理，
并覆盖“关于 → 更新历史”的完整版本记录、滚动、关闭返回、加载/失败重试和窄窗口布局。
发布操作与清单约定见 `doc/GITHUB_RELEASES.md`。

## 网络启动保护

运行 `python tests/network_launch_guard.py --release gui_imgui/build/vk_ui_editor.exe`。
脚本用 Zig 编译隔离测试程序，覆盖 UNC／扩展路径、中文长路径、本地旧目录名、失败时退出、
实际路径返回 UNC、独立提示的自动／手动关闭、句柄不继承及提示显示期间覆盖原 EXE。
还验证本地 release 在网络工作目录和网络项目参数下可通过启动保护。

真实网络验证只使用 `tests/out/network_launch_guard/` 下的副本和现有的 localhost 管理共享，
不创建服务器共享、不接触生产分发目录。可用时创建临时映射盘并在 finally 中断开，
尝试创建网络符号链接；没有对应权限的真实场景会在报告中明确标为 skipped。
报告位于每次独立输出目录中的 `report.json`。生产 EXE 没有测试绕过参数。

## BMFont NONE 溢出显示

构建 debug GUI 后运行 `python tests/gui_bmfont_overflow.py`。测试使用独立的实心位图字形，
按已知像素尺寸检查超高、超宽、负偏移、多行、九种对齐、缩放、旋转、反射和祖先 Mask，
并验证其他 Overflow 模式仍裁剪、文字事实与实际 GPU 截图一致、查询不修改预制。
其中字号 38、节点 `106.88×32` 的用例还与增加节点高度的对照图逐像素比较，
确保 NONE 下扩展局部纹理不会移动文字。产物保存在 `tests/out/gui_bmfont_overflow/`。

## 原生文字后端

原生文字候选后端：`tools/build_gpu_tests.ps1` 同时构建 `native_text_raster_test.exe`；
`python tests/gui_native_text.py` 验证单独复制 EXE 后的系统字体/TTF/RichText 和无 Skia 依赖，
替代原内嵌运行库提取测试。`python tests/gui_ai_text_facts_regressions.py --text-backend native`
检查实际 GPU 输出与文字测量。真实游戏客户端对拍由用户明确暂缓，详见 `doc/NATIVE_TEXT_BACKEND.md`。

## 重开时恢复预览相对大小

默认 GUI 构建后运行 `python tests/gui_preview_restore.py`，使用隔离工程与状态文件，
通过真实 Win32 窗口尺寸变化验证 140% 缩放和平移在重开后的等比换算、相同尺寸及重复重开、
不同界面缩放、后台分页首次切入与切回、未就绪分页记录保留、旧配置和损坏的可选尺寸字段。
`minimize-window` 测试动作调用 Win32 最小化并检查成功，用于验证最小化后保存、关闭和重开。
报告和截图保存在 `tests/out/gui_preview_zoom/relative_*`，不修改真实会话或预制。
相关回归：`gui_preview_zoom.py`、`gui_workspace_tabs.py`、`gui_workspace_loading.py`。

运行 `python tests/gui_canvas_resolution.py` 验证工具栏修改预览画布宽高、不同分页的临时设置、
非法输入处理，以及保存会话后重启仍恢复默认 `1600×900`。

## 拖拽节点另存 prefab

默认 GUI 构建后运行 `python tests/gui_node_drop_prefab.py`。测试通过真实按下、移动和松开鼠标，
验证目录/文件行/根目录空白处保存、中文文件名、多选仅导出拖起节点、同名改名/覆盖/取消、
已打开目标与文件占用保护、拖拽取消和节点失效、悬停展开、边缘滚动及不同界面缩放。
每轮使用 `tests/out/gui_node_drop_prefab/<运行标识>/` 下的独立工程，保留操作脚本、截图、报告和进程日志，
检查导出子树及组件引用、源文件和源文档保持不变，并等待真实目录刷新确认结果。
相关回归：`gui_node_save_prefab.py`、`gui_node_move.py`、`gui_node_multiselect.py`、
`gui_node_reference.py`、`gui_list_view.py`、`gui_directory_refresh.py`。

## ImGui 模块与后台任务生命周期

模块职责、状态所有权和帧内执行顺序见 [ImGui 模块结构](../doc/IMGUI_MODULES.md)。
`editor_background_jobs_test.cpp` 使用 promise 闸门检查任务结果的所有权、已完成线程的回收、
退出时同时等待线程与 Ccreator 任务，以及重复清理；不依赖固定睡眠。

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O0 -w -I. -Isrc -Igui_imgui -Ithird_party/nlohmann -Ithird_party/stb -Ithird_party/skia-capi -Ithird_party/freetype/include -Ithird_party/imgui -Ithird_party/imgui/backends tests/editor_background_jobs_test.cpp gui_imgui/editor_context.cpp -o gui_imgui/build/editor_background_jobs_test.exe
gui_imgui/build/editor_background_jobs_test.exe
```

GUI 模块继续通过下文既有的真实控件、脚本动作、截图和报告测试验证；默认构建保留全部自动化入口。

## 预制目录自动刷新

完成默认 GUI 构建后，顺序运行：

```powershell
python tests/gui_directory_refresh.py
```

底层监听测试使用真实临时目录，覆盖批量 200 文件、持续变化的最长合并等待、70 个根目录、
目录身份替换、故障恢复、重复订阅与退出取消，可独立构建运行：

```powershell
$env:PATH = 'C:\Qt\Tools\mingw1310_64\bin;' + $env:PATH
g++ -std=c++17 -Wall -Wextra -Werror -Igui_imgui tests/directory_monitor_test.cpp gui_imgui/directory_monitor.cpp -o gui_imgui/build/directory_monitor_test.exe
gui_imgui/build/directory_monitor_test.exe
```

测试在 `tests/out/gui_directory_refresh/<运行标识>/` 创建独立中文工程、状态、索引和剪贴板，
运行中的文件增删改名直接执行文件系统操作，不主动调用列表刷新。覆盖文件及目录改名、
递归新增和复制、批量合并、多分页同步、选中项删除后保留未保存文档、目录展开与滚动位置、
已打开右键菜单的目标保持、首次保存、节点另存、搜索索引更新与输入草稿、缺失索引自动生成、
关闭自动索引、切换根目录、恢复激活补查，
以及根目录暂时不可访问时保留旧列表并自动恢复。
每个场景保留脚本、截图、报告和进程日志，汇总在 `runs.json`。

`wait-directory-refresh` 根据指定分页的 `contains`、`excludes` 和 `expectedCount` 等待真实结果，
等待期间继续绘制和处理后台任务；`idle: true` 用于初始监听与扫描就绪。
变化后的等待必须指定结果条件，不能仅用空闲状态推断系统通知已经到达。
`directory-checkpoint` 保存扫描计数与分页列表状态，用于检查批量合并和刷新前后状态保持。
测试帧号只控制输入顺序，不依赖固定睡眠判断刷新完成。

## 分页后台加载与性能测量

在项目根目录、完成默认 GUI 构建后运行以下命令。GUI 脚本应顺序执行，避免窗口和剪贴板互相干扰。

```powershell
python tests/gui_workspace_loading.py
python tests/gui_workspace_loading.py --benchmark --repeats 3
python tests/gui_workspace_loading.py --benchmark --repeats 3 --real-state "$env:LOCALAPPDATA\PrefabPreview\gui_state.json"
```

`--real-state` 需要含至少两个分页的会话配置，所有非空 `current` 路径必须存在。
脚本只读取该文件和所引用的预制，并检查源状态及预制哈希不变；各次运行使用
`tests/out/gui_workspace_loading/<case>/state.json` 与独立 `node_clipboard.json`，不使用真实状态作为写入目标。
合成测试工程也位于该输出目录。`--prepare-only` 只生成样例；`--benchmark-only` 只执行测量；
`--exe <path>` 可指定待测二进制，`--baseline <directory>` 指定基线产物目录，默认
`tests/out/tab_loading_baseline/`。基线首屏数据取其中 `results.json` / `large_results.json`，
大工程状态存在时使用 `large_session.original.json`，不存在则使用合成大工程。

功能场景覆盖首次切入、后台未激活即就绪、快速切换/关闭、共享文档修改、磁盘文件修改、
资源代次失效、文件缺失/修复重试、纯目录、恢复搜索/显隐/选择、共享辅助线、临时参考图隔离及 CPU/GPU 结果。
性能测试先记录首次切换，再等待所有页就绪，重复切换测 P95；输出
`runs.json`、各场景 `report.json`、`benchmark_*_summary.json` 及 `performance_summary.json`。
目标为首次切换反馈、预热后反馈和呈现 P95 ≤50 ms；有可用基线时，首屏中位耗时不超过基线的 110%。
缺基线时不评估首屏比值，不能把空比值当作已通过首屏回归。
截图循环采用 `Present(0)`，测量的是应用调度时间，不能等同于交互窗口的显示器扫描输出；
不强制清理磁盘缓存，首次切换 P95 的样本数仅为 `--repeats`。

异步脚本新增显式等待动作：

```json
{"frame": 3, "op": "wait-workspace-ready", "tab": 2}
```

`tab` 省略时等待活动分页。动作请求/提高目标加载优先级，不改变活动分页；等待时继续绘制和轮询任务，
暂停后续脚本帧推进，默认最多等待 30 秒。目标不存在、失败或超时均返回失败退出码 3。
截图驱动也会在活动页加载时暂停普通交互脚本帧，切换/关闭/失效等控制动作仍可用于覆盖加载中的竞态。
`retry-workspace-load` 与 `workspace-load-invalidate` 分别用于重试和资源失效测试。
这些等待只调整异步完成时机，原有文档、选择、撤销、截图和像素断言不应放宽。

新增报告字段：

| 字段 | 含义 |
| --- | --- |
| `workspaces[].ready / loadStatus / loadGeneration / loadError` | 每页加载状态、任务代次与错误 |
| `workspaces[].synchronousRenders` | 该页调用同步 `renderPrefab()` 的次数；未编辑的预热页应为 0，主动编辑/播放后可增长 |
| `workspaceLoads` | 按分页/代次记录文档、目录搜索、布局、资源、解码栅格和 UI 上传绘制的耗时；GPU 准备另列精灵解码与文字栅格耗时 |
| `workspaceSwitches` | 切换请求到首次反馈 `feedback` 和完整预览呈现 `visible` 的时间 |
| `workspaceFrames` | 帧循环耗时样本，用于识别预热期间的长帧 |
| `workspaceLoadBytes` | 尚在加载器保留的准备结果与共享快照计量，不是 RSS 或 GPU 显存占用 |

`PREFAB_PROFILE=1` 还会输出 `gpu.compileShaders`、`gpu.preparedCreateTexture` 等细分打点。
4 ms 是上传/绘制步骤的调度预算，不能抢占单次驱动资源创建。256 MiB 是预热包及快照预算，
不是进程硬内存限制；前台打开超大页仍可继续。共享目录/索引快照缓存另限 64 MiB。

资源索引并发专测使用闸门验证同项目任务合并、跨项目互不阻塞、失效代次、旧磁盘写入阻断及失败重试：

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O0 -w -DPREFAB_ASSET_INDEX_TESTING -I. -Isrc -Ithird_party/nlohmann tests/asset_index_concurrency_test.cpp src/asset_index.cpp src/util.cpp -o gui_imgui/build/asset_index_concurrency_test.exe
gui_imgui/build/asset_index_concurrency_test.exe
```

GPU 准备专测复用 `gui_gpu_preview.py` 的隔离合成资源，并使用 D3D WARP 检查分片输出与原同步 GPU
逐像素相等、4 MiB 参考图分块上传、取消/重试、旧画面不被半帧替换、缓存复用和超预算返回。
先完成 GUI 构建，以生成内核源码清单和通用 x64 FreeType 静态库；下面只生成测试程序：

```powershell
python -c "import sys; sys.path.insert(0, 'tests'); import gui_gpu_preview as t; t.fixture()"
$kernelSources = Get-Content gui_imgui/build/lists/kernel.txt
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O2 -w -ffp-contract=off `
    -I. -Isrc -Igui_imgui -Ithird_party/nlohmann -Ithird_party/stb -Ithird_party/skia-capi -Ithird_party/freetype/include `
    tests/gpu_prepared_test.cpp gui_imgui/gpu_preview.cpp @kernelSources gui_imgui/build/libfreetype.a `
    -LC:/Qt/Tools/mingw1310_64/x86_64-w64-mingw32/lib -ld3dcompiler -ld3d11 -ldxgi -lole32 -luser32 -lgdi32 -lshell32 -ladvapi32 `
    -o gui_imgui/build/gpu_prepared_test.exe
gui_imgui/build/gpu_prepared_test.exe
```

新增专项测试不能代替既有 GUI、动画、SFX、AI 与导出回归。历史模块化阶段的已知失败及剪贴板波动见
[当时的验证记录](out/modular_validation/README.md)；它是对照依据，不代表当前构建的测试结论。
新一轮结果以对应二进制哈希、日志和报告为准，不把未执行或仍失败的用例记为通过。

## 临时参考图属性与菜单

`python tests/gui_reference_properties.py` 使用隔离图片和真实 ImGui 控件验证菜单顺序、
Node 分组、中英文标签、X/Y 与 W/H 布局、百分比透明度滑块、Ctrl+单击输入、滚轮和 Shift 步长、
非法输入与边界、失焦/弹窗滚轮隔离，以及不同 DPI 下普通/并排面板。
所有场景断言 prefab 内容和撤销历史不变；文件对话框通过测试脚本
`reference-file-choice` 注入路径，图片仍走实际解码和创建流程。
共享输入控件回归使用 `python tests/gui_inspector_edit.py --wheel-only`。

`python tests/gui_reference_drop.py` 通过真实 `WM_DROPFILES` 窗口消息检查根节点挂载、
画布居中、多文件、坏文件、画布外落点、弹窗、文档/工作区切换、空文档及不同 DPI；
同时验证普通/渐进式 JPEG、中文路径、大写扩展名、PNG/TGA 的文件选择与拖入入口。

`python tests/gui_reference_scene.py` 检查实际参考图菜单、快捷键、树拖拽和移动手柄，
并在 CPU/GPU 两种路径读取像素验证遮挡顺序、显隐、祖先透明度、遮罩、旋转/镜像、
导出排除参考图、工作区隔离与切换、父节点删除和不可逆变换。
`--interactions-only` 可只执行交互场景。纯场景模型测试构建/运行：

```powershell
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/reference_scene_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/reference_scene_test.exe
gui_imgui/build/reference_scene_test.exe
```

## 引用选择与搜索历史

`python tests/gui_reference_search.py` 使用隔离资源和真实 ImGui 输入，验证普通引用弹窗的全宽列表、
每次打开都从空搜索开始（不再恢复上次内容）、搜索行最左侧历史下拉的记录与取回、按引用类型隔离、
搜索被清空后再关闭不记入历史、同进程分页共享，以及历史随 `gui_state.json` 跨进程保留。
同时检查 SpriteFrame 和字体预览保留；截图与报告位于 `tests/out/gui_reference_search/`。
配套回归：`python tests/gui_reference_picker.py`、`python tests/gui_font_picker.py`。

`python tests/gui_node_reference.py` 验证节点/组件引用的只读复制输入框、选择按钮、节点树拖入、
根节点与多选起拖、组件匹配候选、Widget 祖先限制、取消及撤销/重做/保存，并用按下与松开之间的
检查点核对选择不提前变化。结果位于 `tests/out/gui_node_reference/`；配套回归为
`gui_node_multiselect.py`、`gui_node_move.py`、`gui_inspector_panel.py` 和 `gui_inspector_edit.py --widget-only`。
若 Windows 拒绝访问系统剪贴板，`gui_node_reference.py` 和 `gui_node_multiselect.py` 可加
`--skip-system-clipboard`，仅跳过系统文本剪贴板读回断言，其余交互与文档检查照常执行。

## GPU 预览与动画

`python tests/gui_gpu_preview.py` 使用隔离资源核对 GPU 混合、图集、九宫格、平铺、填充、
嵌套/反向遮罩、文字、真实画布的 alpha 合成、PNG 导出、编辑/撤销和 CPU 回退恢复。
需要 Pillow 和 NumPy；结果写到 `tests/out/gui_gpu_preview/`。

加 `--achievement` 会使用本机 HD 工程的 `PanelAchievementMian.prefab`，在可见窗口中测量真实时间
播放帧间隔（预热后 P95 ≤20 ms），核验重复播放缓存稳定、五个关键画面与 CPU 对比及源资源哈希。
该性能测试应单独运行，避免并行测试的窗口和负载干扰。详情见 `doc/ANIMATION_CLIP_PREVIEW.md`。

回归还包括 `gui_animation_clip_list.py`、`gui_workspace_tabs.py`、`gui_move_gizmo.py`、
`gui_preview_zoom.py`、`gui_active_visibility.py`、`gui_atlas_refresh.py` 和 `gui_sfx_native.py`。

## AI 编辑：会话、权限、技能与交互

完整制作命令回归：先构建 debug，然后运行 `python tests/gui_ai_commands.py` 和 `python tests/ai_capability_coverage.py`。覆盖能力发现、跨预制保真复制、批量组件、撤销重做、连续保存导出、空白工作区、路径授权取消、图集文件操作、参考图、九宫格、搜索与分页任务。真实 CLI 验收为 `python tests/gui_ai_commands_live.py --provider kscc`，也可选择 `codex` 或 `grok`；测试仅使用隔离 fixture，核对源文件不变和整次复制一步撤销。功能清单见 `doc/AI_COMMANDS.md`。

上下文占用验证：`zig c++ -std=c++17 -O0 -w -Igui_imgui -Ithird_party/nlohmann tests/ai_context_usage_test.cpp -o tests/out/ai_context_usage_test.exe` 后运行生成的 exe；覆盖三种计数口径、重复消息、缓存、缺失/异常字段和模型切换。`ai_session_test.cpp` 同时检查真实协议事件的会话/轮次隔离、压缩回落和停止时的尾部统计。`python tests/gui_ai_context_usage.py` 检查圆环、悬停提示、对话独立性、失败/停止保留以及多档缩放和窄面板布局，产物位于 `tests/out/gui_ai_context_usage/`。

从项目根目录执行以下命令。GUI 回归使用默认 `gui_imgui/build/vk_ui_editor_debug.exe`，也可通过 `--exe` 指定；需要更新 GUI 时先执行 `gui_imgui\build.cmd debug`。若运行中的工具锁住默认构建输出，先关闭该工具进程，再使用默认目录构建。发布版 `vk_ui_editor.exe` 不包含这些测试入口。

```cmd
if not exist tests\out mkdir tests\out
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/ai_editor_commands_test.cpp gui_imgui/editor_commands.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o tests/out/ai_editor_commands_test.exe
tests\out\ai_editor_commands_test.exe
zig c++ -std=c++17 -O0 -w -I. -Igui_imgui tests/ai_transport_test.cpp gui_imgui/ai_transport.cpp -luser32 -lshell32 -ladvapi32 -o tests/out/ai_transport_test.exe
tests\out\ai_transport_test.exe
zig c++ -std=c++17 -O0 -w -I. -Igui_imgui -Ithird_party/nlohmann tests/ai_session_test.cpp gui_imgui/ai_session.cpp gui_imgui/ai_transport.cpp -luser32 -lshell32 -ladvapi32 -o tests/out/ai_session_test.exe
tests\out\ai_session_test.exe
zig c++ -std=c++17 -O0 -Igui_imgui tests/ai_progress_test.cpp -o tests/out/ai_progress_test.exe
tests\out\ai_progress_test.exe
python tests/gui_ai_panel.py
python tests/gui_ai_experience.py
python tests/gui_ai_input_history.py
python tests/gui_ai_review_fixes.py
python tests/gui_ai_images.py
python tests/gui_ai_progress.py
python tests/gui_ai_performance.py
```

编辑命令测试除原子修改、对象 token、版本检查、去重、撤销/重做之外，还覆盖只读权限禁止修改、精确请求审批、过期审批和 turnId、追问参数和轮次隔离。

`gui_ai_performance.py` 验证相同画面的图片缓存、文档 revision 和预览重绘失效、参考图原尺寸像素及精确色值、无图片的颜色查询、本地搜索/分页等待、重复打开去重和取消。`tests/out/gui_ai_performance/performance.json` 保存冷/热工具耗时，仅比较本地工具，不包含真实模型请求。`ai_session_test.cpp` 还验证预注入上下文提示及 CLI 冷/热连接的耗时字段。

会话协议测试同时检查三种 CLI 的 Full Access/免审批设置、恢复会话、编辑器工具（包括新增工具）的自动批准，以及范围外工具拒绝。Codex 对整个编辑器 MCP 默认自动批准，避免节点截图、参考图原图及跨分页工具遗漏；同时验证原生补丁工具移除、其余模型信息保留、临时模型目录清理及未知模型拒绝。

`python tests/gui_ai_permissions_live.py --provider codex --effort low` 是可选真实 GUI/CLI 验收：创建隔离参考图与 Prefab，实际读取原图和局部图、截图、列出/打开/等待分页，再把标题对齐到参考图黄色框，核对撤销、重做及源文件未保存。也可选择 `--provider kscc|grok`，需要对应 CLI 登录和模型服务。`ai-wait` 测试动作暂停脚本帧，继续渲染和处理真实 CLI 请求，默认最多等待 180 秒。

技能测试覆盖 SKILL.md 元信息扫描、选中指令加载、UTF-8 文本读取、脚本文本不执行、未选中技能、父级和绝对路径、Windows junction 越界、数据流、二进制和大小上限。只使用临时目录，不会扫描或执行用户技能。

传输测试覆盖中文与特殊字符、流分包、stderr/输出上限、进程树回收、MCP、鉴权、人工等待、取消和断线。以下额外构建将普通请求超时缩短到 700 ms，让审批等待跨越三倍普通超时，验证人类等待不会误超时，普通无响应请求仍会及时失败；宏仅用于测试构建。

```cmd
zig c++ -std=c++17 -O0 -w -DPREFAB_AI_TEST_BRIDGE_TIMEOUT_MS=700 -I. -Igui_imgui tests/ai_transport_test.cpp gui_imgui/ai_transport.cpp -luser32 -lshell32 -ladvapi32 -o tests/out/ai_transport_wait_test.exe
tests\out\ai_transport_wait_test.exe
```

会话测试默认使用当前测试 exe 充当三家 CLI 的协议夹具，无需登录或调用模型，检查模型列表、连续多轮复用进程、连接重建后 resume、设置切换、追问回答、停止和错误处理。

Grok 夹具复现 1.0.46 的空 `command`、省略 `args` 和异步 MCP 就绪清单；覆盖参数明确不匹配、字段异常、禁用、连接不可用、缺少工具、外部 MCP 和 40 秒连接超时，并检查失败时未发送模型请求。完整会话回归因此包含约 40 秒的超时等待。

`gui_ai_panel.py` 验证左侧分页、文档锁、目标/选择冻结、共享与跨文档分页、资源、截图、停止、保存及执行结束立即解锁。`gui_ai_experience.py` 验证默认 Enter 发送/Shift+Enter 换行、失败保留草稿、IME 组字状态保护、模式控件移除、正文选中复制及消息复制按钮已移除、执行中输入草稿、下轮设置冻结、审批允许与拒绝以及多档 DPI 的换行和自适应高度。两者模拟 CLI 轮次，修改只落在隔离内存文档，并核对保存前源文件不变；报告和截图分别位于 `tests/out/gui_ai_panel/`、`tests/out/gui_ai_experience/`。

`python tests/gui_ai_text_selection.py` 通过实际鼠标事件验证跨操作日志、提问、AI 回复和完成提示的正反拖选、中文局部选取、换行与缩放、边缘自动滚动、右键复制选区、键盘扩选、流式冻结以及输入框和对话切换后的焦点隔离。核对系统剪贴板并检查未保存的源文件不变，产物位于 `tests/out/gui_ai_text_selection/`。

`python tests/gui_ai_history_navigation.py` 验证“回到最新”的显隐与实际内容可见性一致，覆盖三档缩放下的点击/拖选、流式文字冻结和刷新、滚轮与原生滚动条回到底部、自动跟随无闪现、导航行布局稳定，以及窗口和面板尺寸变化。使用实际鼠标/键盘事件并核对源文件未被保存，产物位于 `tests/out/gui_ai_history_navigation/`。

`python tests/gui_ai_input_history.py` 通过真实键盘事件验证输入框空白时的上下键历史切换、首尾边界、三档缩放、中文多行及长文本扩容、编辑后退出、草稿保护、修饰键和 IME 保护、附件与技能保留、执行中调出历史，以及跨对话、预制和服务商共用。使用隔离 `--state-file` 验证重启恢复、最近 100 条截断、重复提交、失败语义、旧配置兼容和 `--no-state`；不调用真实模型，产物位于 `tests/out/gui_ai_input_history/`。

涉及系统剪贴板的 GUI 回归顺序执行。IME 测试注入的是窗口消息跟踪状态，不能替代真实中文输入法验收；人工检查组字、候选确认、取消输入及失焦后再发送。

可选的真实模型验收会实际调用本机已登录 CLI，单独执行，不属于默认离线回归：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui -Ithird_party/nlohmann tests/ai_editor_live_test.cpp gui_imgui/ai_session.cpp gui_imgui/ai_transport.cpp gui_imgui/editor_commands.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -ladvapi32 -o tests/out/ai_editor_live_test.exe
tests\out\ai_editor_live_test.exe --provider kscc
python tests/ai_codex_probe.py --boundaries
```

真实编辑验收可用 `--provider kscc|codex|grok`、`--model ID`、`--effort LEVEL`、`--exe PATH` 选择配置；使用 `tests/out/ai_editor_live/` 下的隔离 Prefab，验证两轮编辑、保存前文件不变和撤销/重做。功能与接口说明见 [AI_cli_editor.md](../doc/AI_cli_editor.md)。

## gui_active_visibility.py — 激活状态单向同步预览显隐

`python tests/gui_active_visibility.py` 使用隔离预制和真实 ImGui 控件，验证激活变化覆盖手动显隐、
树上显隐不修改文档或历史、隐藏父节点保持隐藏、其他节点覆盖保留，以及撤销重做和共享分页同步。
通过画布哈希及节点树状态共同检查结果；特效用例使用缺失客户端下的播放请求和附加标签，
验证强制显示不能抵消取消激活，无需安装客户端 DLL。截图与报告位于 `tests/out/gui_active_visibility/`。
测试报告 `nodeTree` / `node_tree` 新增 `previewVisible`（含父级影响）、`hiddenPreviewNodes`、
`forcedVisiblePreviewNodes`，不改变产品保存格式。

`python tests/gui_layout_visibility.py` 验证强制显示参与 Layout、隐藏退出布局，以及节点树回转箭头还原按钮。
覆盖四种 Layout、嵌套容器、尺寸与文本编辑、空容器、禁用组件、当前 Active、搜索期间完整还原、分页隔离及临时参考图保留。
真实控件在三档 UI 缩放下验证位置与尺寸，同时核对文档、历史和恢复后的激活状态；
`tree-checkpoint` 附带 `skeleton` 用于比较各阶段实际几何，截图和报告位于 `tests/out/gui_layout_visibility/`。

## gui_nine_slice.py — 图片选择器九宫格交互回归

`python tests/gui_nine_slice.py` 使用隔离图片、元数据和预制，通过真实 ImGui 输入验证四边拖动、
焦点且悬停时的滚轮调整（每格 1 像素，Shift 每格 10 像素）、细分滚轮、键盘回车与失焦提交、
应用/还原及元数据持久化。覆盖各预览倍率、大图滚动后的坐标换算、边界和 1 像素图片，
并检查界面缩放 1/1.5/2 下的标题同行及窄窗口布局。截图和报告位于 `tests/out/gui_nine_slice/`。
配套回归：`python tests/gui_reference_picker.py`、`python tests/gui_inspector_edit.py --wheel-only`。

## bmfont_wrap_parity.py — BMFont 换行与溢出回归

```cmd
python tests/bmfont_wrap_parity.py
```

在临时工程中生成 BMFont 贴图、字体描述和 prefab，验证显式换行、自动换行、
CLAMP 裁剪以及 RESIZE_HEIGHT 对节点尺寸的刷新。测试结束后自动清理临时工程。

## engine_baseline.py — 引擎像素对拍基线（阶段 0）

把每个 `.prefab` 用 `prefab_preview_c++.exe` 渲染，再与 Cocos Creator 引擎参考集
逐像素比较（不缩放、不对齐、不加容差遮罩）。

参考集布局（`M:/png`）：`<reference-root>/<相对路径>.png` 与同名 `.state.json`，
与 `<prefab-root>` 下的 prefab 树一一对应。

```cmd
python tests/engine_baseline.py ^
  --prefab-root  G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab ^
  --reference-root M:/png ^
  --output-root  M:/prefab_cpp_baseline/<新目录> ^
  [--limit N] [--jobs N] [--only 相对路径.prefab]...
```

- `--output-root` 必须是新目录或空目录；每次运行写 `report.json` 与 `summary.md`。
- `--only-from FILE` 从文件读取用例相对路径列表，用于快速 A/B 子集。
- `--render-arg=...` 透传附加渲染参数（值以 `--` 开头时必须用 `=` 形式），
  例如 `--render-arg=--sprite-sampler --render-arg=engine`。
- 不覆盖参考集；参考 PNG 只读。
- 指标：`rgba_exact`、可见并集的 RGB MAE、差异像素数与差异包围盒等；
  blank 匹配与可见内容匹配分开计数。

判定口径：这里的「与引擎一致」是**事实记录**，不是自动通过/不通过结论；
是否可接受由调用方判断。

## compare_baselines.py — 两次基线的 A/B 门槛

```cmd
python tests/compare_baselines.py --before <旧>/report.json --after <新>/report.json ^
  [--top N] [--json 输出.json]
```

按可见并集 RGB MAE 逐例比较（仅 1e-7 epsilon），输出改善/回归/不变计数、
MAE 总和变化、完全一致数变化，以及回归与改善的排行。
缺例只作为覆盖变化报告，不计入胜负。

## incr-selftest — 增量重绘（脏矩形局部重绘）正确性自检（内核子命令）

```cmd
prefab_preview_c++.exe incr-selftest <prefab> [--canvas-w N] [--canvas-h N] [--rects N] [--pretty]
```

开发期验证工具，用于确认 GUI 预览的「脏矩形局部重绘」与全量重绘逐字节一致：

1. **裁剪精确性**：对同一棵树用 `--rects`（默认 40）个随机矩形裁剪重渲染，
   结果必须与全量渲染逐字节相同（矩形外保持原值、矩形内数值一致），
   直接验证渲染器 `ClipRect` 的正确性。
2. **增量等价性**：自动挑一个「非根、叶子、尺寸较小」的带精灵帧节点与一个标签节点，
   依次施加 move / size / rotate / color / text 编辑，按 GUI 的脏区算法
   （脏节点子树包围盒 ∪ 所有包围盒变化节点的旧盒∪新盒）做局部重绘，
   结果必须与全量重绘逐字节相同。

输出 JSON：`clip_exactness`、`incremental`（cases/failed/skipped）与逐例明细
`incremental_cases`（含 `dirty_area_pct`，即脏区占画布比例）。
脏区为空或接近整幅（≥90%）时该用例标记 `skip-degenerate`（GUI 会退回全量）。
退出码：全部通过 0，任一不一致 1，参数错误 2。

```cmd
prefab_preview_c++.exe incr-selftest ^
  G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab/Achievement/PanelAchievementMian.prefab --pretty
```

GUI 侧的对拍：`PREFAB_FORCE_FULL_PREVIEW=1` 是诊断环境变量（不改默认行为），
置位后属性编辑也走全量重绘。用同一份 `--edit-script` 分别带/不带该变量跑两次 GUI 截图，
可验证「增量局部重绘（脏矩形 + 子树裁剪 + 表面缓存）」与全量重绘的显示结果一致。

## state_survey.py — 全量状态普查

```cmd
python tests/state_survey.py --baseline <基线目录>/report.json [--jobs N] [--limit N] ^
  [--report 输出.json]
```

对每个用例跑 `compare --cocos-state M:/png/<rel>.state.json <prefab>`，统计与引擎态
逐字段不一致的用例数与类别，并按像素 MAE 分档交叉，用于区分：
A 类（状态一致、纯绘制残差）与 B 类（参考态含 prefab 未表达的状态）。
参考态只读。

## skia_ceiling.py — Skia 天花板测量

```cmd
python tests/skia_ceiling.py --baseline <基线>/report.json --python-tool <prefab_preview 目录> ^
  [--top 12] [--min-mae 1.0] [--jobs 4] [--out 输出.json]
```

在状态与引擎一致（A 类）的文本用例上，对照 Python+Skia、Python+Pillow 回退、
本工具三者对引擎参考 PNG 的可见并集 RGB/alpha MAE。
B 类用例（状态不一致）会被自动排除——它们的残差与栅格化无关。
需要 `tests/out/state_survey.json` 作为 B 类清单（由 `state_survey.py --report` 生成）。

## search_parity.py — 检索打分 Python↔C++ 对拍（阶段 2）

```cmd
python tests/search_parity.py --exe prefab_preview_c++.exe ^
  --index ../prefab_preview/prefab_search_index.json [--limit 30] [--jobs 8] ^
  [--analyze-samples 40] [--skip-analyze]
```

对 `search_index.py` 的四个入口逐一比较：
`--query`（关键词）、`--sprite`（精灵名）、`--similar`（相似度）、`--analyze`（结构条目）。
判定口径：

- 结果集合与顺序必须完全一致；每条 `score` 必须逐值相同。
- `reasons` 作为**多重集**比较——Python 对 `set` 的迭代顺序依赖 `PYTHONHASHSEED`，
  顺序不具可比性（排名与分数不受影响）。
- `analyze` 逐字段比较结构指纹/标签/tokens；`search_text` 按分词多重集比较
  （Python 用 `set` 拼接，token 顺序不确定）。
- 排除 `path`/`mtime` 等环境相关字段。

## index_build_parity.py — 索引构建 Python↔C++ 对拍（阶段 2）

```cmd
python tests/index_build_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--samples 60] [--jobs 12]
```

先调用 `search --build-index` 生成 C++ 索引，再以 Python 现场分析
（含 `_build_sprite_aliases_by_uuid` 与 `load_tab_descriptions`）逐字段比较
（`sprite_refs`、`tab_descs` 全覆盖）。两边都读当前语料库，天然规避索引历史漂移。

## prefab_id_parity.py — PrefabID 名解析 Python↔C++ 对拍（阶段 2）

```cmd
python tests/prefab_id_parity.py --exe prefab_preview_c++.exe ^
  --client-mui G:/HD/sword3-products/client/mui ^
  --prefab-root G:/HD/.../assets/Prefab [--export 输出.json]
```

比较 `PREFAB_ID.lua` / `UIPrefabTab.lua` 解析出的 `name→id`、`id→info` 两张映射表，
以及每个名字 `resolve_prefab_name` 的路径（按 `normpath` 比较）。
`--export` 另存 C++ `resolve --all` 的完整输出，便于取证。

## lua_parity.py — Lua 动态控件分析 Python↔C++ 对拍（阶段 2）

```cmd
python tests/lua_parity.py --exe prefab_preview_c++.exe ^
  --client-mui G:/HD/sword3-products/client/mui [--limit 600] [--cases-only]
```

两部分：① 复刻 `test_lua_analyzer.py` 的用例（含 `call_contexts` 传播、表映射、
条件父变量）；② 扫描 `client/mui/Lua` 下的一批 `.lua` 文件。
`widgets` 与 `child_calls` 均按**有序列表逐字段**比较（`prefab_args` 按位比较）。

注意：全量扫描（3011 文件）C++ 侧约 2 分钟，Python 侧另需时间；日常可先 `--cases-only`
或给较小 `--limit`。

## dynamic_parity.py — 动态子控件注入 Python↔C++ 对拍（阶段 2）

```cmd
python tests/dynamic_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 40] [--cocos-canvas] [--only rel.prefab]...
```

默认从 `prefab_search_index.json` 取含 `cc.LuaBind` 的 prefab 均匀采样，比较
Python `core.collect_preview_metadata` 与 C++ `dynamic` 的 `dynamic_widgets` 记录
（有序、逐字段；路径按 `normpath`）与 `dynamic_widget_names`。

## dynamic_render_parity.py — 动态子控件渲染像素对拍（阶段 2）

```cmd
python tests/dynamic_render_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 8] [--only rel.prefab]...
```

Python 基准 `core._render_prefab_image(no_lua=False, show_background=False, cocos_canvas=True)`；
C++ 用 `render --lua --text-backend freetype --sprite-sampler pillow`（Pillow 同口径）。
输出三行：`no_lua` 整体残差、`with_lua` 整体残差，以及**动态净贡献**
（Python 的 lua−no_lua 与 C++ 的 lua−no_lua 逐字节之差）——后者才是本次渲染集成的
验收指标，可把既有的 Pillow 路径残差完全抵消。

## rich_runs_parity.py — 富文本 runs 解析对拍（阶段 2，slice_exporter 片段）

```cmd
python tests/rich_runs_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 300]
```

合成用例（标签/嵌套/单值属性/实体/非法值） + 语料 `cc.RichText` 组件，比较
Python `slice_exporter._parse_rich_text_runs` 与 C++ `runs` 的 runs 列表（结构性相等）。
命名实体未覆盖时 C++ 会报 `unknownEntities`；脚本按「Python 能解出而 C++ 未覆盖」
判为真实缺口。

## sig_parity.py — RGBA 去重签名对拍（阶段 2，slice_exporter 片段）

```cmd
python tests/sig_parity.py --exe prefab_preview_c++.exe
```

比较 C++ `sig` 与 `hashlib.sha1("{w}x{h}|" + RGBA)`；覆盖 SHA-1 分组填充边界
（消息长度 54/55/56/57/63/64/65/118/119/120/121/127/128/129）与前缀位数组合。

## slice_skeleton_parity.py — 切片 manifest 骨架对拍（阶段 2，slice_exporter 片段）

```cmd
python tests/slice_skeleton_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 40]
```

比较 C++ `manifest --skeleton-only` 与 Python `slice_exporter._collect_node_info` 的骨架字段
（id/kind/bounds/placement/transform/pathIndices/有效可见性与不透明度/components，
递归逐字段）；文本、精灵与导出相关字段不在比较范围内。

## nodeinfo_parity.py — manifest 文本/精灵字段对拍（阶段 2，slice_exporter 片段）

```cmd
python tests/nodeinfo_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 120]
```

比较 C++ `manifest` 与 Python `slice_exporter._collect_node_info` 的每个节点
`text`（label/richtext，含 outline/shadow/font/runs）、`sprite`（`_collect_sprite_info`）
与 `tint` 子树；导出相关字段（exportFile 的 PNG、slice9、去重）不在比较范围内。
字体名沿用 fontinfo 的「乱码等价」口径并计数上报；`atlasPath`/`texturePath` 按
`normcase(normpath)` 比较。

规模（2026-09-28）：120 个 prefab、6047 个节点（text 1058、sprite 2143），0 失败。

## slice_export_parity.py — 切片导出对拍（阶段 2，slice_exporter）

```cmd
python tests/slice_export_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 20]
```

对每个 prefab 比较 Python `slice_exporter.export_prefab_slices` 与 C++ `export` 的整个输出目录：
manifest.json（忽略 `exportedAt` 与 `exports.folderName`，逐字段）、warnings.json（忽略
`generatedAt`）、被引用的精灵 PNG 与九宫格 PNG（逐像素 RGBA + 尺寸严格相等）。合成图
`_full_composite.png` 报告像素残差（渲染器口径的既有残差，见 PNG 二期），仅要求尺寸一致。
C++ 侧用 `--text-backend freetype --sprite-sampler pillow` 与 Python Pillow 同口径，字体名
沿用「乱码等价」计数口径。

规模（2026-09-28）：20 个 prefab、精灵/九宫格 PNG 逐像素校验 229 个，0 失败；合成图 17/20
为 0 残差，3 例为文字栅格残差（diff_px 531~41074 / 144 万像素）。

## node_export_parity.py — 单节点导出对拍（阶段 2，slice_exporter）

```cmd
python tests/node_export_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 20]
```

比较 Python `slice_exporter.export_prefab_node_slices` 与 C++ `node-export`（`raw` 与
`stretched_9slice` 两模式）：结果 JSON 的 ok/node_id/node_name/mode/计数，以及导出 PNG
逐像素与尺寸。

规模（2026-09-28）：20 个 prefab、校验 50 项，0 失败。

## cocos_clipboard_parity.py — Cocos 剪贴板桥对拍（阶段 2，cocos_clipboard）

```cmd
python tests/cocos_clipboard_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 30]
```

比较 Python `cocos_clipboard` 与 C++ `clipboard`：`--payload` 的节点子树对象列表、
`--bridge` 的 payload 文件（忽略 `createdAt`）、`--encode-sample` 的
`_replace_sample_json` / `_encode_like_sample`（5 个合成样本）、`--formats` 在同一剪贴板
状态下的逐行描述，以及 `--copy` 无 Cocos 样本时的报错。`--formats` / `--copy` 读取的是
**本机实时剪贴板**，故这两项结果随当时剪贴板内容而变。

规模（2026-09-28）：30 个 prefab、115 个节点 + 5 个合成样本，0 失败。

## ocr_parity.py — 截图 OCR 对拍（阶段 2，screenshot_search）

```cmd
python tests/ocr_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 8]
```

先用 C++ `render` 生成 PNG，再比较 Python `screenshot_search.extract_ocr_text` 与 C++
`ocr` 的文本（均为 `_normalize_spaces` 之后）。两侧走同一 Windows WinRT OCR 引擎
（Python 经 `winrt` 投影、C++ 经 PowerShell），无 OCR 语言包时脚本会跳过并说明。

规模（2026-09-28）：8 张渲染图（7 张有文字），0 失败。

## imsearch_text_parity.py — 截图搜图文本侧对拍（阶段 2，screenshot_search）

```cmd
python tests/imsearch_text_parity.py --exe prefab_preview_c++.exe [--index 索引.json]
```

比较 C++ `imsearch` 与 Python `screenshot_search` 的 `_build_ocr_signature`、逐 item 的
`_score_text_signature_against_item`、`_collect_text_score_map`、`_make_structure_terms`。
`score` 严格相等；`reasons` 按多重集比较且不截断（Python set 迭代顺序不可对齐，沿用
`search_parity` 口径）。

规模（2026-09-28）：签名 50 项、打分 9 组、structure-terms 3 组，0 失败。

## imsearch_structure_parity.py — 截图搜图结构侧与总入口对拍（阶段 2，screenshot_search）

```cmd
python tests/imsearch_structure_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--index 索引.json] [--limit 8]
```

比较 C++ `imsearch --structure` 与 Python `_infer_structure_from_image` /
`_apply_structure_keyword_override`（逐字段），以及 `imsearch --search-image` 与
`search_prefabs_by_image`（index_only）的排序、`score`/`score_float` 与 meta。
`reasons` 按「Python 多重集 ⊆ C++ 多重集」校验（参考实现截断且顺序受 set 迭代影响）。

规模（2026-09-28）：8 个 prefab、结构签名 32 项、总入口 24 项，0 失败。

## fontinfo_parity.py — 文本组件字体信息对拍（阶段 2，slice_exporter 片段）

```cmd
python tests/fontinfo_parity.py --exe prefab_preview_c++.exe ^
  --prefab-root G:/HD/.../assets/Prefab [--limit 15]
```

比较 C++ `fontinfo` 与 Python `slice_exporter._collect_font_info`。
`localizedName`/`displayName`/`family` 允许「乱码等价」（参考实现的 PowerShell 输出编码
随控制台代码页漂移，见 `doc/archive/STAGE2_slice_exporter.md` 第 4.1 节），该情况会**计数上报**。

## gui_kwfilter_parity.py — 阶段 4 GUI 结构/功能关键词过滤对拍

```cmd
python tests/gui_kwfilter_parity.py
```

比较 **ImGui 前端**（`gui_imgui/build/vk_ui_editor_debug.exe --selftest --search/--struct-kw/--func-kw`）
与 Python 侧独立复算的「应有结果」：口径取自 `gui.py` 的
`STRUCTURE_FILTER_RULES` / `FUNCTION_FILTER_RULES` / `_item_matches_keyword_filters` /
`_compose_search_query` / `_result_type_priority`，检索用 `search_index.search_prefabs`
（`search_prefabs_by_sprite_name` 命中即不套过滤）。覆盖 8 个用例（单一/组合关键词、精灵名模式、
无过滤），逐例比对 `mode`、条数与前 3 条名称。

注：Windows 下命令行 argv 按 ANSI 代码页解释，**中文参数会乱码**，因此脚本把中文取值写入
`C:/tmp/prefab_gui_kwfilter/` 下的 UTF-8 文件并以 `@文件` 形式传入（GUI 支持 `@file` 读参数；
临时目录刻意用 ASCII 路径，因为 `@` 后面的路径本身也走 argv）。

## gui_overlay_stats_parity.py — 阶段 4 GUI 线框/名称叠加的选取逻辑对拍

```cmd
python tests/gui_overlay_stats_parity.py [prefab ...]
```

GUI 的「显示线框 / 显示节点名」是**画布叠加（近似）**——不进入渲染图、不影响导出，
因此本脚本**不比对像素**，只比对「哪些节点该画什么」：把 `renderer.py._render_node` 的
相关条件（`depth>0` 且屏幕宽高>4 → 描边；无精灵纹理 → 按 `OVERLAY_COLORS` 铺底；
`show_text && show_names && sw>30 && sh>12 && 非文本节点` → 组件徽标/节点名）用 Python
独立复算，与 GUI `--selftest --wireframe --names` 打印的 overlay 统计比对。
默认跑 3 个 prefab × 3 种开关 = 9 个用例。

基准骨架用 `prefab_preview_c++.exe manifest --skeleton-only --with-index`
（`--with-index` 让骨架也带 `sprite`/`text` 字段，判定需要）。

## ccreator_export — 保存与原导出器对拍

```powershell
node tests/ccreator_export_test.js
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/ccreator_process_test.cpp gui_imgui/ccreator_export.cpp src/util.cpp src/sha256.cpp -luser32 -lshell32 -o gui_imgui/build/ccreator_process_test.exe
./gui_imgui/build/ccreator_process_test.exe
python tests/gui_ccreator_export.py
node tests/ccreator_export_parity.js --project <Creator工程> --reference <原导出器基准目录>
```

基准目录保存由原转换器补齐 Creator 缺省值后生成的 `json/Prefab/*.prefab.json`，以及原版 flatc 编译的
`binary/Prefab/*.prefab.ccreator`，保留相对目录。历史导出可能晚于或早于资源修改，不可统一作为当前源的基准。
资源测试默认复制本机工程原转换器到隔离中文路径，可设置 `PREFAB_PREVIEW_CCREATOR_TEST_EXPORTER` 改变来源。

后端验证离线图片/图集帧、TTF/BMFont、动画改名、Spine、TiledMap、缺省字段、UUID 保留、临时生成、
外部修改冲突、原编译器报错和输出发布失败回滚。进程测试覆盖返回数据完整读取、非零退出、非法结果、
超时和输出上限。GUI 测试使用实际菜单与输入事件验证快捷键、输入框焦点、无效草稿、首次保存/取消、
重新生成、跨页与关闭页、依赖缺失和三档 DPI。所有界面保存入口（菜单、属性／节点面板、Ctrl+S、
兼容 Ctrl+Alt+S、关闭／切换提示）均验证自动生成；另覆盖生成期间禁用重复保存、退出时收取结果、
生成失败仍继续关闭／切换以及内部纯保存保持兼容。

全量对拍产物在 `tests/out/ccreator_parity/report.json`：2,657 个预制中，2,602 个有效预制的 JSON 与
二进制逐字节一致；55 个源数据缺失引用用例均报错，无其他失败。缺失 UUID 通过独立扫描原资源和 `.meta`
确认，不能仅凭导出器报错将测试判为通过。

## gui_inspector_edit.py — 节点属性编辑、保存与界面回归

新建与保存专项验证：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/new_prefab_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/new_prefab_test.exe
gui_imgui\build\new_prefab_test.exe
python tests/gui_new_prefab.py
python tests/gui_new_prefab_native.py
```

模型验证空根节点及引用、未命名身份、首次保存前的编辑/撤销/复制、失败和覆盖保护、保存重载及外部冲突。
GUI 验证真实菜单、Ctrl+N/Ctrl+S、属性输入焦点、分页独立和共享、原保存按钮、面板收起、关闭/退出及不同 DPI。
系统保存窗口专项通过 Win32 消息操作本次测试进程的窗口，验证取消、默认扩展名和覆盖确认，不注入全局键鼠。
夹具、截图和报告仅位于 `tests/out/new_prefab/`、`tests/out/gui_new_prefab/` 和 `tests/out/gui_new_prefab_native/`。

组件添加专项验证：

```cmd
python tests/inspector_component_schema.py
python tests/gui_add_component.py
```

元数据测试覆盖模块导入、枚举、继承与依赖、mixins、装饰器、私有及 notify 默认值、不可序列化字段、
静态解析失败和完整菜单覆盖。组件模型检查也合入下方 `inspector_edit_test.cpp`，逐项添加全部 71 个组件，
验证引用/索引、序列化、原子失败、重复冲突、依赖复用，以及 Spine 的解析、编辑、复制、保存和放弃。
GUI 专项通过实际鼠标和键盘操作验证分类/搜索、自动依赖、无效草稿、菜单关闭、保存冲突、共享分页、
放弃新增以及不同 DPI/窄面板布局；截图和 JSON 位于 `tests/out/gui_add_component/`。
使用系统剪贴板的 GUI 回归应顺序运行，避免不同测试进程互相覆盖复制内容。

节点复制、粘贴与共享历史专项验证：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_clipboard_test.cpp gui_imgui/prefab_edit.cpp gui_imgui/node_clipboard.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_clipboard_test.exe
gui_imgui\build\node_clipboard_test.exe
python tests/gui_node_clipboard.py
```

模型测试覆盖子树、内部/外部引用、未知组件和 Lua 数据、身份与 PrefabInfo、批量失败原子性、保存与放弃、
历史去重、旧桥接迁移、清空保留最近节点、损坏文件保护，以及六个实际进程的并发写入。
GUI 测试覆盖右键菜单和 Ctrl+C/Ctrl+V、未保存编辑、多选/取消、共享历史与重启、跨分页、
无效草稿、文字输入让位、三档 DPI 布局，以及两个同时运行的工具实例。
历史和桥接文件均隔离在 `tests/out/node_clipboard/`、`tests/out/gui_node_clipboard/`，不会改写用户复制记录。

节点删除专项验证：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_delete_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_delete_test.exe
gui_imgui\build\node_delete_test.exe
python tests/gui_node_delete.py
```

模型测试覆盖完整子树、未列在组件数组中的自定义组件、内部数据回收和共享保留、失效引用清理、索引与资源 UUID、
根节点保护、无效目标/结构的原子失败、保存/放弃，以及删除后重新粘贴历史快照。
GUI 测试覆盖右键菜单顺序、Del、首/中/末同级及唯一子节点的转选、连续删除、隐藏和未激活同级、焦点及滚动位置保留、
根节点禁用、文字输入让位、无效草稿、未保存预览、共享分页及被删后代的选择同步和三档 DPI。
测试仅操作 `tests/out/node_delete/` 与 `tests/out/gui_node_delete/` 的隔离文件。

撤销、重做专项验证：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/undo_redo_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/undo_redo_test.exe
gui_imgui\build\undo_redo_test.exe
python tests/gui_undo_redo.py
python tests/gui_inspector_edit.py --text-only
```

文字实时编辑专项覆盖 Label/RichText 保持焦点时逐次写回和预览刷新、旧字符串别名、删除到空串、换行、
连续输入合并撤销/重做，以及保存和失焦划分编辑会话；其他文本和数值仍延迟提交。
模型测试覆盖连续历史、失败及无变化操作、重做分支、100 步上限、别名/变换/Widget 联动、嵌套事务、
组件与节点增删/批量粘贴、完整对象身份和引用恢复，以及跨保存基准恢复尾部对象、放弃和重载。
GUI 测试通过实际菜单、Ctrl+Z/Ctrl+Y、文字输入、Sprite 尺寸联动与分页切换，验证输入框优先、无效及冲突草稿保留、
共享文档历史、不同文档隔离、保存状态、节点选择和三档 DPI。产物位于 `tests/out/undo_redo/` 和 `tests/out/gui_undo_redo/`。

组件复制、粘贴与删除专项验证：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/component_clipboard_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/component_clipboard_test.exe
gui_imgui\build\component_clipboard_test.exe
python tests/gui_component_clipboard.py
```

模型测试覆盖快照更新、独立内部数据、同类型覆盖与身份保留、依赖数据优先、冲突跳过、引用映射与失效保护、
递归删除及共享数据回收、未知组件、保存重载和放弃恢复。GUI 测试覆盖标题操作、多选互斥、清空及右键删除、
跨预制/分页、关闭来源页、确认/取消、输入校验及三档 DPI 的窄面板布局；产物位于 `tests/out/gui_component_clipboard/`。

```cmd
python tests/gui_inspector_edit.py
python tests/gui_inspector_edit.py --widget-only
python tests/gui_inspector_edit.py --panel-only
python tests/gui_inspector_edit.py --wheel-only
python tests/gui_inspector_edit.py --lua-only
python tests/gui_lua_bindings.py
python tests/gui_label_font_presets.py
python tests/gui_label_color_presets.py
python tests/inspector_display_order.py
python tests/gui_inspector_order.py
python tests/gui_inspector_label_ext.py
python tests/layout_component_parity.py
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/inspector_edit_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/inspector_edit_test.exe
gui_imgui\build\inspector_edit_test.exe
```

```cmd
python tests/gui_animation_clip_list.py
```

动画片段列表回归覆盖 `cc.Animation` 与 `cc.SkeletonAnimation` 的 `_clips` 默认展开、行内播放按钮、
片段切换、单次播放自动停止、手动停止归零及源 Prefab 不落盘。

GUI 脚本只修改 `tests/out/gui_inspector/` 内的隔离 prefab；通过实际 ImGui 鼠标和键盘输入验证
双击进入、返回、中文输入、保存按钮、输入校验、隐藏节点、切换/关闭提示、引用选择、Lua 数组、
未保存导出和 DPI 布局。SpriteFrame 场景还覆盖待选不落盘、图像预览、确定提交、关闭放弃、清空待确认
以及测试 PNG/帧元数据；另验证引用信息在底部日志中保留、可选中复制、路径统一为反斜杠和关闭/确定按钮顺序。

Label / RichText 字号预设专项验证：`gui_label_font_presets.py` 对两种组件覆盖五档字号与行高联动、取消、一步撤销/重做、
重复选择不增加历史或清除重做、保存重载、无效草稿替换、字段别名、手动输入/滚轮，以及三档 DPI 的窄面板菜单布局。
另检查 RichText 正文及样式标签保持不变；截图和报告位于 `tests/out/gui_{label,richtext}_font_presets/`。

Label / RichText 节点颜色预设专项验证：`gui_label_color_presets.py` 对两种组件覆盖全部 14 项的 RGBA、置灰恢复、Opacity 保留、
实时预览、取消、一步撤销/重做、重复选择、保存重载、文字组件范围、原颜色选择器及 RichText 标签保持不变。
另检查三档 DPI 的窄面板布局及矮窗口中滚动选择最后一项；产物位于 `tests/out/gui_{label,richtext}_color_presets/`。

属性顺序专项验证：`inspector_display_order.py` 用本机 Creator 自带加载器重新采集 40 个 Vue 面板定义，
核对已提交的字段顺序及来源哈希，覆盖 71 种可添加组件、3 种仅从已有预制读取的组件和 Node，其中 38 项使用专用面板规则。
另验证通用面板的继承、mixins、私有可见字段、专用面板继承/覆盖和生成稳定性，确保序列化元数据逐字节不变。
可用 `--creator`、`--engine`、`--project` 指定本机路径。采集只读取安装目录及工程模板，不执行编辑操作。
`gui_inspector_order.py` 在 `tests/out/inspector_order/gui/` 创建隔离预制，核对 Node、Label、Sprite、
Button、Layout、LuaBind、ScrollView、Widget 的实际控件位置；覆盖横排/竖排、按钮变色/缩放、填充精灵、
已知面板隐藏的扩展及未知字段，以及 1/1.5/2 倍 DPI。只读场景检查无未保存状态、无撤销记录且源文件字节不变。
`gui_inspector_label_ext.py` 验证排版设置跟随同节点 Label 的值，覆盖编辑、保存、撤销和缺少 Label 的情况。
Layout 覆盖四种 Type × 三种 Resize Mode 的精确显隐、Padding 分组、实际下拉切换、隐藏值保留及撤销/重做。
`layout_component_parity.py` 通过 CLI 状态管线核对四种布局、GRID 换行与双轴方向、三种 Resize Mode、
缩放和非活动子节点；特别检查带 `_layoutSize` 缓存的 GRID + CONTAINER 仍会重算交叉轴尺寸。
布局用例位于 `tests/out/layout_component/`，运行前使用根目录 `build.cmd` 更新 CLI。
属性模型回归也包含顺序、旧存储别名、Animation Clips、PageView 覆盖父类、Joint 混合模板和未知组件保序检查。

`--wheel-only` 验证聚焦且悬停时数值滚轮调整、Shift 十倍步长、锚点/Scale/比例的 `0.1` 步长、
Widget 单位、输入校验、边界与整数溢出、细分滚轮累积、面板滚动互斥、保存重载及三档 DPI 的窄面板。
截图和 JSON 报告位于 `tests/out/gui_numeric_wheel/`；完整属性编辑回归也运行这些场景。
每个场景留下 PNG 和 JSON 报告，并比较源文件及预览内容。

节点面板回归覆盖整列收起/展开、原宽度和树/属性滚动恢复、隐藏期间画布选择/取消与 prefab 切换、
有效输入和无效草稿保留、恢复后保存、未加载 prefab 及三档 DPI/窄面板布局。
`--panel-only` 单独运行这些场景，截图和 JSON 位于 `tests/out/gui_node_panel/`。

模型测试覆盖别名、位置与旋转、Widget 位标志、只读结构、数组对象 ID、保存/恢复、
外部修改冲突、写入失败、未知字段和后台快照；测试输出位于 `tests/out/inspector_model/`。

Lua 绑定专项验证：`gui_inspector_edit.py --lua-only` 回归原有绑定变量交互；
`gui_lua_bindings.py` 覆盖绑定数组和常量的默认展开、行内编辑、分组独立折叠、增删、
成员选择/拖入/定位、首次绑定初始化名称、后续换绑及旧名称保留、清空、撤销/重做、保存重载及异常引用删除；
数组成员不显示 Name 表头或名称编辑框，节点框利用剩余列宽；另检查各列表底部的数量和新增按钮、
底部行按“+ 数量”显示、新增按钮与同级删除按钮左对齐、成员缩进、组间边界、折叠隐藏、空值列表新增，以及长列表滚动后连续增删。
布局检查覆盖 1/1.5/2 倍缩放和窄面板，截图及报告位于 `tests/out/gui_lua_bindings/`。

Widget 专用面板还覆盖四方向图示、居中互斥、负数/百分比及单位保留、无效输入、原值恢复、祖先 Target 和 Align Mode
下拉框、保存后重载及未知字段。三档 DPI 和窄面板的截图检查方向布局、输入框及图示边界；模型测试校验边距和单位一次提交。

中文属性提示验证：`python tests/inspector_tooltip_schema.py` 在隔离目录构造引擎声明、中文语言包和 ASAR，
验证原文、拼接、多行、国际化引用、私有存储别名及缺失键处理，不回写随包元数据。
`python tests/gui_inspector_tooltips.py` 通过实际悬停验证进入首帧立即显示、移开消失、三档 DPI 和窄面板换行，
覆盖 Node、Label、SpriteFrame、Lua 和 Widget 的方向、边距、Target、Align Mode；同时检查源文件和文档不变。
截图和 JSON 位于 `tests/out/gui_tooltips/`，`property-tooltip` 控件矩形对应当帧实际显示的提示文字。

## progress_bar_test.cpp — cc.ProgressBar 进度几何

`cc.ProgressBar` 原先只被当普通节点树渲染（没有任何代码读组件的 `_N$progress`），因此在 Inspector 里
改 Progress 画面毫无变化。现按引擎 `CCProgressBar._updateBarStatus`（`CCProgressBar.js` 126-192 行）
在布局定稿后把进度换算到 `_N$barSprite`：水平/垂直模式改写该节点的尺寸/锚点/位置，填充模式改写其
`_fillRange`。只改内存树，序列化文档与 Inspector 显示不变。

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc tests/progress_bar_test.cpp src/progress_bar.cpp src/prefab_tree.cpp src/prefab_model.cpp src/util.cpp src/layout_trace.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o tests/out/progress_bar_test.exe
tests\out\progress_bar_test.exe
```

用内联 prefab 逐值核对水平（progress=0/0.5/1 与越界夹取）、反向水平（锚点翻到 1、位置补偿一次）、
垂直（锚点 Y 取 0/1、X/Y 双向补偿）、填充模式（`_fillRange` 取值与反向取负、非 FILLED 的 barSprite
不改动）以及幂等性（预览每帧重建后重跑结果必须稳定）。

端到端核对（以 `WidgetSliderOtherDescribe.prefab` 为例，`_N$totalLength=244`，barSprite 节点宽 294）：

```cmd
prefab_preview_c++.exe state <prefab> --out tests\out\wso_state.json
prefab_preview_c++.exe render <prefab> --out tests\out\p100.png --scale 1
```

`state` 里 `TargetBar` 的 `contentSize.width` 应为 244（文档里是 294）；`render` 出图后条宽 =
`244*progress` 像素，progress=0 时不可见，reverse=true 时从右往左填充。

## gui_reference_picker.py — SpriteFrame 图片浏览器回归

```cmd
python tests/gui_reference_picker.py
```

在隔离工程中生成透明小图、旋转裁剪图集、90 个同名资源和缺图条目，通过实际 ImGui 输入验证网格/列表、
缩略图大小、当前帧定位、三列布局（左侧图集文件树 / 中间缩略图 / 右侧预览）、「全部」与目录/图集筛选、
打开窗口时默认定位当前引用所在图集（含嵌套目录时自动展开全部父目录并把树滚到该节点；
定位不到时退回「全部」且不展开）、
目录展开/收起与递归筛选、叶子图集精确筛选、名称/路径/UUID 全图集搜索、搜索结果联动图集树、点击树节点取消搜索、搜索清除、复制、
搜索框内回车只刷新结果（焦点留在搜索框，连续回车也不提交）、弹窗级方向键/回车/双击和取消。
三档 DPI 检查控件布局和后台按需加载；截图像素检查透明棋盘格、放大预览及旋转裁剪颜色。
缩略图悬停不再弹 TIP：比较「悬停缩略图」与「悬停图集项」两张截图，差异必须只落在两个被悬停的控件矩形内
（旧版的两行 TIP 会画出缩略图矩形之外，从而失败）。
树节点的自动化定位用控件记录 `atlas-toggle:<相对路径>`（展开箭头）与 `atlas-choice:<相对路径>`（目录/叶子行），
`atlas-choice:all` 仍是「全部」；报告里的 `picker.expanded` 给出当前展开的目录列表，
`picker.atlasScrollY` 给出左侧图集树当前滚动位置（引用排在首屏之外时打开即为正，验证自动滚动定位）。
输出位于 `tests/out/gui_reference_picker/`，源 prefab 在选择/取消过程中保持不变。

## gui_font_picker.py — 字体列表及文字试样回归

```cmd
python tests/gui_font_picker.py
```

在隔离工程中生成彩色数字位图字体、缺页/二进制 FNT、损坏/缺失字体和同名矢量字体，复制 Windows 的
Arial、Arial Bold、微软雅黑 TTC，验证中文路径加载及真实字形像素。覆盖三档 DPI、当前项定位、类型和路径筛选、
试样预设、自定义文本保留、字号上下限、背景原色、缺字提示、路径/UUID 复制、快捷选择及确认/取消语义。
搜索框内回车只刷新结果、不提交也不关窗（连续回车同样如此）；弹窗级回车仍然确认。
另验证快速切换不显示旧试样、RichText 纯文本及 TTFFont 类型限制；测试中预览设置不修改组件，确认前源文件不变。
输出位于 `tests/out/gui_font_picker/`；需要 Pillow 及上述 Windows 系统字体。

## gui_hover_pick_parity.py — 阶段 4 GUI 默认悬停项（点击将选中的节点）对拍

```cmd
    python tests/gui_hover_pick_parity.py [prefab ...]
```

口径照抄 `gui.py`：`priority = 3（有启用可渲染组件）/ 2（有启用可交互组件）/ 1（其他）`，
候选元组 `(priority, 绘制顺序, -面积, 深度, node_id)`，**默认悬停项 = max(候选元组)**
（`_preferred_preview_hit_candidate`）。做法：GUI 侧 `--hover-batch "x,y;x,y;…"` 在**当前视图**下
把屏幕点换算成文档坐标并按同一规则算出默认悬停项打印；本脚本用 manifest 骨架独立复算同一
doc 坐标下的结果比对。默认 2 个 prefab × 72 个点。

已知近似：骨架 `components` 含**未启用**组件（`Mask`/`Graphics`/`Button` 等优先级可能高估；
精灵/文本以 `sprite`/`text` 字段为准），绘制顺序用前序序号近似 `layout_rects` 下标。


## gui_workspace_tabs.py — 工作区分页、共享文档与会话恢复

```cmd
python tests/gui_workspace_tabs.py
```

使用隔离工程和实际 ImGui 输入验证新建/切换/关闭、Ctrl 和中键打开、快捷键、拖动排序、共享编辑与保存、
无效草稿及字段冲突、退出保存/取消、搜索隔离与恢复、不同目录的后台索引、切图导出归属、关闭任务发起页、
动态 Widget 新分页、损坏记录跳过、文件缺失、旧状态迁移和三档 DPI 下的多标签布局。
截图和 JSON 位于 `tests/out/gui_workspace_tabs/`；索引夹具使用内核 exe 的 `search --build-index` 创建。
报告保留原活动页字段，并增加 `activeWorkspace` 和 `workspaces`；脚本新增 `new-tab`、`activate-tab`、`close-tab`、
`reorder-tabs`、`save-session`、`directory`、`rebuild-index` 和 `export-slices`，既有操作仍针对活动页。

## gui_shared_guides.py — 同一 prefab 共享辅助线

```cmd
python tests/gui_shared_guides.py
```

通过实际标尺拖动、菜单和快捷键验证辅助线增删移动、清空和显隐跨分页同步，以及路径归一化、同名文件隔离、
独立缩放平移、关闭全部分页后重开、重启、显式打开、旧配置迁移、惰性分页恢复、损坏记录和 `--no-state`。
另覆盖拖动中切页/关闭与未命名 prefab 首次保存。截图和 JSON 位于 `tests/out/gui_shared_guides/`。

## gui_recent_modified.py — 最近修改菜单与历史恢复

```cmd
python tests/gui_recent_modified.py
```

使用隔离 prefab 和状态文件，通过实际 ImGui 输入验证空菜单、三档 DPI、属性/数组/资源/组件编辑记录、
无效与同值提交、修改排序及路径去重、未保存/放弃后保留、分页复用、跨目录新页、重启及显式打开恢复、
失效文件移除、20 条上限和损坏状态兼容。截图和报告位于 `tests/out/gui_recent_modified/`。
属性模型测试另验证编辑通知，以及加载、保存、放弃不触发通知。

## node_move_test.cpp / gui_node_move.py — 节点排序与跨父级拖拽

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_move_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_move_test.exe
gui_imgui\build\node_move_test.exe
python tests/gui_node_move.py
```

文档层覆盖同级及跨父级前插/后插/追加、完整子树和引用保留、无效目标/循环/根节点拒绝、原位置无变化、
对象身份、通知与撤销/重做、保存重载和放弃修改。GUI 使用实际按下、移动、松开事件验证菜单和方向键焦点隔离、
三种落点、跨父级本地属性、取消/切页/源对象失效、500 毫秒展开和边缘滚动、无效草稿、分页选择与独立展开状态，
并覆盖三档 DPI；逐次确认未保存操作不会修改源文件。截图和报告位于 `tests/out/gui_node_move/`。
测试报告增加 `nodeTree`（分页为 `node_tree`）及 `node-row:<id>` 整行矩形，`tree-checkpoint` 可记录拖拽中的状态。

## gui_node_rename.py — 节点树 F2 光标与选字

运行 `python tests/gui_node_rename.py`，使用实际 ImGui 键鼠输入验证 F2 全选、方向键与 Home/End 移动、
Shift 选字、鼠标定位后继续键盘编辑、双击及拖选，覆盖中文名称和带子节点的树行。
同时检查 Enter/Esc/失焦提交、空名称、撤销重做与保存、退出编辑后的树导航；拖选期间不得产生节点拖拽。
截图和报告位于 `tests/out/gui_node_rename/`，可用 `--case mouse_middle` 等单独运行场景。

## gui_node_search.py — 节点树名称搜索

运行 `python tests/gui_node_search.py`，使用实际 ImGui 输入验证中文与英文大小写匹配、仅命中节点的平铺结果、
折叠/隐藏/未激活节点、无结果、框内 × 及手动清空、清空后展开祖先并滚动定位当前选择（多层折叠、长树、多选及无选择）、键盘和范围选择、属性联动、
改名及撤销重做、删除/复制/拖拽后的刷新、分页隔离与切换预制清空。
三档 DPI 下检查框内 × 的命中区域、窄面板按钮换行与长文本；每次确认源文件未被搜索或未保存的编辑改写。
截图和报告位于 `tests/out/gui_node_search/`。报告 `nodeTree`（分页内为 `node_tree`）增加 `query`、`visibleNodes`，
测试控件增加 `node-search` 与有搜索词时的 `node-search-clear`。

## node_multiselect_test.cpp / gui_node_multiselect.py — 节点树多选和批量操作

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_multiselect_test.cpp gui_imgui/prefab_edit.cpp gui_imgui/node_clipboard.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_multiselect_test.exe
gui_imgui\build\node_multiselect_test.exe
python tests/gui_node_multiselect.py
```

文档层覆盖树顺序、父子去重、原子批量修改、一次通知与一步撤销、边界与循环保护、跨父级移动、
连续块排序、副本插入、保存重载、批次剪贴板和旧历史兼容。剪贴板检查整批快照、清空保留最近批次、
损坏批次拒绝、其他读取端刷新及多节点复制清除旧单节点桥接。

GUI 注入真实 ImGui 键盘和鼠标事件，覆盖 Ctrl 增减、Shift 正反范围与键盘扩选、折叠锚点、
跨可视区域选择、普通点击收束、右键保留、拖拽三种落点及取消、批量菜单和快捷键、另一个进程粘贴、
分页独立选择和共享删除、无效草稿与输入框焦点隔离、保存及三档 DPI。
每个未保存场景均确认源文件字节不变；截图和报告位于 `tests/out/gui_node_multiselect/`。
报告 `nodeTree`（分页内为 `node_tree`）新增 `selectedNodes`、`anchor`，`nodeClipboard` 新增 `latestBatch`。
若 Windows 因锁屏等环境原因拒绝访问系统剪贴板，可显式加 `--skip-system-clipboard`，仅跳过节点名称文本的系统剪贴板断言；本工具批次存储与跨进程粘贴仍完整验证。

## gui_node_cut.py — 节点剪切、粘贴与快捷键

```cmd
python tests/gui_node_cut.py
```

通过实际 ImGui 输入验证节点树/画布右键“剪切”、`Ctrl+X`、同级转选与连续剪切、剪切后粘贴、撤销/重做、根节点保护、无效草稿阻止、
文字输入框优先、保存与放弃以及三档 DPI。测试逐次使用隔离的节点剪贴板历史，确认未保存剪切不会修改源 prefab，
剪切快照仍可粘贴。报告位于 `tests/out/gui_node_cut/`。

## gui_list_panel.py — 左侧预制列表收起与恢复

```cmd
python tests/gui_list_panel.py
```

通过实际 ImGui 输入验证整列收起、反复展开、原宽度和两张列表的滚动恢复、隐藏期间的选择定位与搜索回顶部、
空列表、画布选择、预制切换、未保存修改和无效草稿，以及左右面板独立收起、三档 DPI 和最窄列表布局。
另覆盖每分页独立状态、重启恢复、旧会话默认展开、无效字段跳过和隐藏时后台索引完成。
仅使用 `tests/out/gui_list_panel/` 的隔离预制，逐次检查源文件未改变，并留下截图与 JSON 报告。
报告新增 `listPanelCollapsed`、`listPanelWidth`、`listScroll`、`listSelection`、`dynamicSelection` 和滚动请求状态；
脚本新增 `list-panel`（展开宽度）与 `list-scroll`（结果及动态列表滚动位置）。

## gui_log_resize.py — 日志拖动高度与分页恢复

```cmd
python tests/gui_log_resize.py
```

通过实际 ImGui 鼠标输入验证上下拖动、松开停止、最小一行与最大高度限制、左右面板收起及三档 DPI。
另覆盖调整后复制日志、运行中缩放、分页独立高度、新分页和最后一页继承、拖动结束立即保存、重启恢复、
旧会话默认值、损坏记录跳过、小窗口夹取不覆盖偏好，以及动态 Widget 列表在日志最大高度下仍可操作。
仅使用 `tests/out/gui_log_resize/` 内的隔离夹具，检查预制文件未修改；该目录保留截图和 JSON 报告。
报告增加 `logPanelHeight`（本帧实际底部预留高度）和 `log-splitter` / `log-panel` 控件矩形；
分页会话增加 `log_height`（96 DPI 基准高度）。涉及系统剪贴板的 GUI 回归应顺序运行。

## gui_list_view.py — 预制列表平铺/目录视图

```cmd
python tests/gui_list_view.py
```

使用嵌套目录夹具和实际 ImGui 输入验证平铺视图、目录树切换、默认收起、当前预制目录链展开与滚动定位、目录折叠、
搜索结果过滤，以及工作区状态保存和恢复。另验证文件名、描述及整行点击、右键菜单、Ctrl/中键打开分页，
覆盖三档 DPI、最窄列表、长名称裁剪及滚动后的点击；截图像素检查文字和选中背景同处一行，连续文件无额外空行。
另检查三层目录中的父子名称缩进、同级文件与目录名称对齐，以及根目录文件与顶层目录名称对齐。
覆盖无当前文件、同名文件精确定位、长目录文件居中、短目录标题与文件同时可见、定位后手动滚动、新建分页、
普通切页保持展开和滚动、重新进入树视图、会话恢复、列表隐藏期间保留定位请求，以及文件不在结果集或恢复失败。
逐次检查源预制未改变，截图和 JSON 位于 `tests/out/gui_list_view/`。

## 创建空子节点

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_create_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_create_test.exe
gui_imgui\build\node_create_test.exe
python tests/gui_node_create.py
```

模型验证节点默认属性、父子引用、独立 PrefabInfo、末尾追加、连续及嵌套创建、单步撤销重做、失败原子性、保存重载和放弃。
GUI 使用实际节点树/画布菜单验证首项及分隔线、展开与选中、无效草稿、共享分页和三档 DPI，确认保存前源文件不变且损坏剪贴板历史不阻止创建。
测试仅使用 `tests/out/node_create/` 和 `tests/out/gui_node_create/` 的隔离文件。

## 节点创建副本

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_duplicate_test.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o gui_imgui/build/node_duplicate_test.exe
gui_imgui\build\node_duplicate_test.exe
python tests/gui_node_duplicate.py
```

模型验证完整子树、组件和 Lua 引用、资源 UUID、新身份、紧接原节点插入、连续创建、未保存编辑、
失败原子性、单步撤销重做及保存重载。GUI 使用实际菜单与 Ctrl+D 验证菜单顺序、原选择保持、按住不重复、
剪贴板/复制历史/桥接文件不变、损坏历史不阻止操作、根节点保护、输入框与弹窗让位、无效草稿及共享分页选择。
测试仅使用 `tests/out/node_duplicate/` 与 `tests/out/gui_node_duplicate/` 的隔离文件，涉及系统剪贴板的 GUI 回归顺序运行。

## 图片资源自动热刷新

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -Wall -Wextra -Werror -Igui_imgui tests/directory_monitor_test.cpp gui_imgui/directory_monitor.cpp -o gui_imgui/build/directory_monitor_test.exe
gui_imgui/build/directory_monitor_test.exe
python tests/gui_resource_refresh.py
python tests/gui_external_atlas_sync.py
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi -Ithird_party/freetype/include tests/atlas_meta_sync_test.cpp src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp -lole32 -o gui_imgui/build/atlas_meta_sync_test.exe
gui_imgui/build/atlas_meta_sync_test.exe
```

监听单测同时覆盖原有 prefab 模式和资源模式，包括增删改名、大小写后缀、无关文件过滤、批量合并、缺失目录恢复和取消监听。
GUI 通过外部文件操作触发真实监听，不调用手动刷新接口；条件等待持续绘制，覆盖 PNG 与元数据分批到达、选择器实时选用、删除恢复、
目录联接目标中的图集元数据和像素替换、CPU/GPU 预览、已打开的后台分页、未保存编辑与缩放位置保留，以及打开中的九宫格元数据与草稿。
夹具、截图和报告位于 `tests/out/gui_resource_refresh/`，每次使用独立子目录。

外部打包专项 `gui_external_atlas_sync.py` 只写隔离工程，验证启动补同步、运行中 PLIST/PNG 更新、打开中的选择器、删除帧、后台分页、CPU/GPU 预览、未保存编辑、二次启动不重写及无通知循环。可传 `--cangyun <图集基路径>` 将真实图集复制到夹具验证，原图集不被该脚本改动。`wait-directory-refresh` 支持 `atlasMetaSyncs` 条件，等待指定同步次数及资源队列空闲，避免以固定帧数猜测导入完成。

`atlas_meta_sync_test` 验证 500ms 稳定期、UUID/九宫格/支持字段保留及未知字段移除、旋转帧、缺失 META、帧删除与重建、源文件和 META 并发修改、真实文件占用、图集互斥锁、第二份 META 发布失败回滚及批量失败隔离。故障注入仅编译进测试程序；所有自动同步测试同时确认游戏 JSON 和名称映射表未变。隔离结果位于 `tests/out/atlas_meta_sync/`、`tests/out/gui_external_atlas_sync/`。

图集检查缓存保存于 `%LOCALAPPDATA%\PrefabPreview\atlas_sync\<规范化项目路径的 SHA256>.json`。
缓存只记录成功条目的 PNG、PLIST、两份 META 的存在状态、大小及精确修改时间，不记录进程计时值；
缓存格式或检查规则版本不匹配时重新检查。未变化的图集不再解析，META 同步获取尺寸时只读取 PNG 的 IHDR 并校验，
完整像素数据仍由实际预览/打包时解码。缓存每完成 32 项或间隔 1 秒在后台保存，任务结束补存，使用唯一临时文件原子替换。
缓存写入失败不阻止同步；多实例覆盖可能使部分条目下次重新检查，不允许跳过文件签名比对。

专项单测另外覆盖磁盘缓存重启命中、四个文件各自失效、缺失 META、版本变化、损坏/不可写缓存、并发保存、
取消前不写 META、写入中的成对提交、取消后的部分进度恢复、删除清理及 PNG 头校验。
GUI 重启回归断言 `atlasCacheHits >= 1` 且 `atlasChecked == 0`；目录检查报告同时提供
`atlasVisited`、`atlasCheckMs` 和 `resourceCancelMs`。

真实退出基准使用交互启动流程和 `WM_CLOSE`，不使用截图测试模式。会复制会话设置，但仍执行正常资源同步，
需要无副作用夹具时请传隔离工程的状态文件。默认每组测 5 次，交替运行基准版和新版，启动可响应后分别停留 0.3、8、20 秒。

```powershell
python tests/gui_shutdown_benchmark.py --state "$env:LOCALAPPDATA/PrefabPreview/gui_state.json" --baseline '<修改前exe路径>'
```

结果保存在 `tests/out/gui_shutdown/`。`measurements.json` 记录进程退出和窗口销毁耗时，`summary.json` 记录中位数和最大值。
设置 `PREFAB_PREVIEW_SHUTDOWN_TRACE` 为输出文件路径可记录 AI、工作区加载、后台任务、目录监听、图集工具、
状态保存、工作区释放、窗口销毁阶段的耗时与资源检查统计；此追踪截至窗口销毁，进程最终退出耗时由外部基准记录。
关闭时先通知资源任务取消，再回收线程；已经开始的成对 META 发布必须完成或回滚，其他图集留到下次检查。

## 移动变换工具

```powershell
python tests/gui_move_gizmo.py
```

使用隔离的 Prefab 与真实 ImGui 鼠标事件，覆盖默认开启/无快捷键、新分页与旧配置缺省开启、显式关闭后的每页状态恢复、三档 DPI、X/Y/XY 拖动、
父级旋转/镜像/缩放、根节点坐标自动生效、固定居中偏移、Widget 绝对/百分比/双边对齐/祖先 Target、
Layout 和不可逆变换禁用、零尺寸百分比目标、无效草稿、移出画布、失焦与拖动中切换共享分页、
单步撤销重做、零位移不记历史及保存重载。截图与报告位于 `tests/out/gui_move_gizmo/`。
移动后的局部 X/Y 四舍五入为整数（正负半值远离零）；单轴拖动也校正另一轴原有小数，
Widget 边距按实际取整位移更新。另覆盖半值两侧、多帧小位移累计，以及小数起点的点击、回退和撤销重做。
原子位置/Widget 更新及非有限数校验也由 `undo_redo_test.cpp` 检查。

## gui_inspector_panel.py — 节点树右侧并排属性栏

```cmd
python tests/gui_inspector_panel.py
```

通过实际 ImGui 输入验证标题切换、双击打开、树/画布单击更新属性、空选择、右键不关闭、
节点拖拽、有效及无效草稿、撤销重做、独立滚动、面板收起恢复、预制切换与分页隔离。
覆盖三档 DPI、分隔条拖宽与最小宽度、窄窗口、会话恢复及旧记录缺省值。
会话新增 `inspector_width`（96 DPI 基准宽度）；测试报告新增模式 `inspectorDocked`、实际宽度 `inspectorPanelWidth`
和偏好宽度 `inspectorWidth`，控件记录新增 `inspector-toggle`、`inspector-splitter`、
`inspector-panel`、`node-tree` 与 `inspector-content`。测试输入 `viewport-size` 调整原生窗口客户区，
`inspector-panel` 设置属性栏测试宽度。会话另存 `inspector_docked`，旧记录默认不启用并排显示；
未启用时验证双击切换属性页、`back` 和右键返回，启用时验证双击仍保持并排。
快捷键回归覆盖画布主键盘/小键盘回车、属性页及画布 Backspace 返回、并排模式保留属性栏、
收起后展开、空选择、返回后连续导航、输入框删除与重命名、无效草稿保留、焦点隔离、修饰键、弹窗、拖拽和长按不重复。
夹具、截图和报告位于 `tests/out/gui_inspector_panel/`，不修改项目源预制。


## gui_panel_resize.py — 窗口缩放与面板比例

```cmd
python tests/gui_panel_resize.py
```

通过原生 `viewport-size`、真实分隔条输入及 `layout-checkpoint` 检查预制列表、预览、节点树和并排属性栏。
覆盖三档 DPI 下的窗口放大、缩小及往返、极小窗口约束后恢复、三条分隔条的新比例及松开即保存、
收起时缩放再展开、并排属性栏切换、分页独立/继承、关闭最后分页、重启恢复、旧会话与无效比例回退。
会话可选字段 `left_ratio`、`right_ratio`、`inspector_ratio` 优先于兼容宽度字段；
报告的 `layoutReferenceWidth`、`layoutWidths` 和 `panelRatios` 分别表示比例基准、实际四栏宽度和用户偏好比例。
同时核对实际控件矩形及预制内容未修改；截图和报告保存在 `tests/out/gui_panel_resize/`。

## AI 尺寸控制与静态布局来源

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/layout_sources_test.cpp gui_imgui/layout_sources.cpp gui_imgui/prefab_edit.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp src/layout_trace.cpp -luser32 -lshell32 -o tests/out/layout_sources_test.exe
tests\out\layout_sources_test.exe
python tests/gui_ai_layout_sources.py
```

单测覆盖 Widget、各类 Layout/resize、图片和文字尺寸模式、BMFont、ProgressBar、顺序/未变化写入、默认与未知来源、失效快照，以及线程隔离、嵌套和异常恢复。GUI 专项对比采集前后的像素，检查按需采集、缓存、未保存修改、尺寸说明不新增拦截、字体/资源缺失、Basic Layout、世界变换、动画前后对照、参考图、多文档和资源失效；输出位于 `tests/out/gui_ai_layout_sources/`。`preview-checkpoint` 增加 `layoutSourcesCaptured/layoutSourceWrites`。

## AI 多条件节点查询

`node_query_test.cpp` 使用内存文档验证组合条件、同名中文节点、子树分页、属性别名、重复组件、自定义组件、参考图、按需事实和参数校验。构建：

```cmd
zig c++ -std=c++17 -O0 -w -I. -Isrc -Igui_imgui tests/node_query_test.cpp gui_imgui/node_query.cpp gui_imgui/spatial_query.cpp gui_imgui/prefab_edit.cpp src/query_request.cpp src/prefab_model.cpp src/util.cpp src/prefab_tree.cpp src/cocos_clipboard.cpp -luser32 -lshell32 -o tests/out/node_query_test.exe
tests\out\node_query_test.exe
```

`python tests/gui_ai_node_query.py` 通过生产 `node.query` 命令验证未保存修改、最新有效布局、字段投影、懒重绘、参考图缓存、多文档/视图隔离及属性/几何验收，确认身份、无关读取和旧收据不会解除待验收项，文字配置不能替代图片验收。报告和截图位于 `tests/out/gui_ai_node_query/`。`preview-checkpoint` 记录 `renderedRevision/frameSerial/synchronousRenders/previewInvalidated`，用于核对声明查询没有触发重绘。

## AI 显式双节点测距

`python tests/gui_ai_measurement.py` 使用隔离工程和生产 `measure.get` 命令，覆盖无选择／悬停、关闭间距显示、控件与透明像素边界、分离／包含／重叠、隐藏／裁剪节点、临时参考图、同帧修改后重测、Layout 重算、收据重放及无效引用。核对测量前后的选择、显示状态、revision 和脏状态；报告与截图位于 `tests/out/gui_ai_measurement/`。

`ai_editor_commands_test.cpp` 覆盖能力 schema 和参数校验，`python tests/gui_measurement.py` 对照原有鼠标测距与显式 AI 测距结果。GUI 测试使用 `gui_imgui/build/vk_ui_editor_debug.exe`。

## AI 像素边界与语义测距

```powershell
zig c++ -std=c++17 -O0 -w -I. -Isrc tests/measurement_geometry_test.cpp -o tests/out/measurement_geometry_test.exe
tests/out/measurement_geometry_test.exe
python tests/gui_ai_visual_facts.py
```

几何测试验证关系、符号、交换端点、包含和越界。GUI 专项覆盖各类 Mask 的真实像素、内部裁剪但边界不变、
文字字形/效果、Label/富文本/BMFont、批量部分失败、显式回退、同帧修改和缓存。
debug 专用 `bounds-pixel-oracle` 从节点及祖先遮罩独立整画布渲染，不调用边界探测实现，用来核对边界和像素数。
同时比较查询前后预览像素、文档脏状态和撤销状态。输出位于 `tests/out/gui_ai_visual_facts/`。

## AI 区域与像素关系查询

`python tests/gui_ai_text_facts_regressions.py` 使用实际 GPU 预览导出 PNG（而非 CPU oracle）核对文字事实。
覆盖 BMFont 的缩放、旋转、父级非均匀变换、反射、SHRINK 和 Mask；同时检查新边界、旧测距字段及像素空间查询，
并验证查询不改变预览像素、文档和撤销历史。
还覆盖 Label、BMFont、RichText 的颜色 alpha 与节点/祖先透明度叠加、alpha=32 阈值附近、cacheMode、文字效果及 CPU 回退。
富文本完整视觉层使用 `bounds-pixel-oracle renderer=gpu` 核对真实局部纹理裁剪，避免以 CPU 路径的额外绘制区域作为正确答案。
`--group bitmap|alpha|overflow` 可分别验证三项修复；overflow 覆盖超宽字形、内嵌图片、多行、正常适配及自动宽度，并区分内容宽度和排版框。

```powershell
zig c++ -std=c++17 -O0 -w -I. -Isrc tests/spatial_query_test.cpp gui_imgui/spatial_query.cpp -o tests/out/spatial_query_test.exe
tests/out/spatial_query_test.exe
python tests/gui_ai_spatial.py
```

单测覆盖几何关系、稀疏像素集合的平移对照、透明空洞、像素并集、浮点矩形、数值条件、稳定排序、
预算拒绝、未知与空形状，以及 64 MiB 掩码 LRU 淘汰和请求中的参照持有。
GUI 覆盖生产空间接口、像素交集/越界独立渲染对照、分页、缓存、同帧修改、动画、遮罩、参考图、多视图。
`spatial-pixel-oracle` 仅在 debug 中使用整画布渲染逐像素比较，不调用查询关系或掩码实现。

## AI 布局控制与完成前验收

`ai_layout_verification_test.cpp` 与 `ai_editor_commands_test.cpp` 使用相同链接命令构建（替换测试源码和输出名）。专项覆盖按轴识别父级 Layout/自身 Widget、字段别名、禁用与隐藏、组件查询、批内套壳与新对象、原子回滚、撤销/重做，以及跨文档、过期/无关证据、最新几何与图片、无变化操作和验收后完成。

`python tests/gui_ai_verification.py` 通过真实工具验证先读属性再看最新渲染、位置修改后的几何、Layout 间距重算、结构修改后的节点树及停止/提前结束时的未验收提示。`gui_ai_panel.py`、`gui_ai_commands.py`、`gui_ai_progress.py` 的完成场景均在封口前执行真实读取；测试动作 `ai-test-verify` 只编排生产工具，不直接写入验收状态。用 `gui_imgui/build/vk_ui_editor_debug.exe` 运行，报告和截图保存在 `tests/out/gui_ai_verification/`。

独立的 `ai_editor_live_test.cpp` 不带 GUI 渲染器，使用隐藏模板检查真实模型的配置/结构验收和两轮编辑；可见画面的验收由上述 GUI 专项覆盖。

### 参考图局部复核

`python tests/gui_reference_review.py` 验证生产命令的登记覆盖、局部像素坐标、MCP 图片传输、显隐/透明度隔离、平移缩放及父级变换、紧凑文字细节、旧证据/撤销重做/资源刷新失效和所有完成入口。测试只写 tests/out。

`zig c++ -std=c++17 -O0 -I. -Isrc -Ithird_party/nlohmann tests/reference_review_state_test.cpp -o tests/out/reference_review_state_test.exe` 后运行该 exe，验证跨文档隔离、unknown/非零判断、连续未解决结果及轮次清理。

真实模型回归：`python tests/gui_reference_review_live.py --project <Creator工程> --source <初始prefab> --golden <正确范例> --reference <参考PNG> --tag <独立输出名>`。默认 gpt-6.1-sol/low 独立执行三次，提示词保持“将界面的控件位置与参考图的对齐”。隔离副本只通过 junction 读取工程资源；正确范例仅在三轮模型结束后供评估器读取。检查可见 Sprite/Label/RichText 的最终世界边界与范例一致（浮点误差1e-4），同时要求宿主记录局部复核完成，不以“模型已结束”替代通过。


## 右键转换一致性与按需安装

Texture 增量筛选的隔离 SVN / 转换记录验证（只在测试仓库提交）：

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi -Ithird_party/freetype/include tests/texture_changes_driver.cpp gui_imgui/texture_changes.cpp gui_imgui/svn_commit.cpp gui_imgui/svn_collect.cpp src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/texture_changes_driver.exe
python tests/texture_changes_test.py
python tests/gui_texture_incremental.py
```

覆盖本地 SVN 干净、新增、未版本化、忽略、修改、产物缺失、冲突、阻塞、计划删除、不递归和取消；以及 SVN 优先于转换记录、无 SVN 时跨进程内容指纹、同时间戳修改和损坏记录。

```powershell
zig c++ -std=c++17 -O1 -I. tests/atlas_tool_install_test.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/atlas_tool_install_test.exe
gui_imgui/build/atlas_tool_install_test.exe
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi -Ithird_party/freetype/include tests/atlas_ktx_wrapper_test.cpp src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/atlas_ktx_wrapper_test.exe
gui_imgui/build/atlas_ktx_wrapper_test.exe
python tests/gui_rightclick_ktx.py
python tests/gui_texture_meta.py
python tests/gui_texture_editor.py
python tests/gui_atlas_pack_meta.py
python tests/gui_atlas_tools.py
```

安装测试使用内存注册服务和模拟安装器，覆盖已安装、未安装、失效或不完整注册、显式工具目录、跨工程注册隔离、授权取消、验证失败及缺失文件；不修改本机注册表。
控制台测试覆盖结束按键和取消整个子进程树；包装程序测试覆盖退出码为零却没有输出、截断 KTX、尺寸错误及线性/sRGB 格式。
一致性测试用真实右键 `PNGToKTX.exe`，比较 `Img18Congratulation.png` 和透明中文 PNG 在右键、Texture 导入、独立转换三个入口的完整 KTX SHA-256。
可以用 `--source` 指定另一张 PNG；原文件只读，测试文件保存在 `tests/out/gui_rightclick_ktx`，并检查运行前后右键注册内容一致。


`gui_texture_editor.py` 覆盖 Texture 添加、目录导入、拖放仅复制 PNG，点击「转KTX」才处理当前目录直属图片；
覆盖弹窗打开前后手动复制 PNG、空目录缓存、已有 KTX 重转、源与目标相同、批内冲突、源 PNG 与转换产物分别确认覆盖，
以及缺少编码器不影响添加、转换失败或取消保留已添加 PNG、产物回滚、目录切换和 AI 导入后台任务。

`gui_texture_meta.py` 通过 AI `atlas.import` 覆盖 Texture 导入四文件、不同目录 UUID 独立、重复导入稳定、已有 UUID/九宫格/支持字段保留、未知字段移除、尺寸与裁剪更新、
原位补齐缺失 META、坏 META 备份重建、数值 UUID 拒绝、META 单独存在时确认覆盖、最后一个 META 写入失败时恢复四文件或删除本次新建 META、取消回滚，
并通过生产 `asset.preview` 按新 SpriteFrame UUID 解析和解码图片。Texture 目标目录缺少 Creator folder META 时会自动补齐；
新建、改名、删除目录时目录 META 同步创建、跟随和移除；改名后重建原目录必须获得不同的随机 UUID。
Texture 与 UIAtlas2 多级目录补齐 META 时分别生成随机 UUID，已有目录的 UUID 和支持字段保留；符合 Creator 字段规则的 META 不重写。
独立 Resource 转换仍不生成 META；一致性测试只要求 PNG/KTX 与右键相同，
Texture 额外产生两个文件 META。

`gui_atlas_pack_meta.py` 覆盖 UIAtlas2 打包的四份文件 META（PNG 默认导入参数、PLIST 纹理/帧/UUID 关系、JSON/KTX importer）、
重复打包 UUID 与九宫格保留、未知字段移除、由 PLIST META 重建 JSON `centerRect`、META 发布失败回滚及坏 META 重新导入、
新输出目录 folder META，以及 Resource 不生成 META。右键兼容打包使用隔离的 `RightClickTools`（复制真实 `AtlasPacker.exe`，
联接 TexturePacker/Astcenc），等待目录扫描完成后验证 8 个成品文件和目录 META，不写真实工程。
真实 AtlasPacker 会自注册右键菜单：`atlas_registry.py` 在测试前保存 Atlas 菜单及 TexturePacker 文件关联值，临时切换到隔离工具，在 `finally` 中逐值恢复并验证。注册写入通过有界的提权 PowerShell 操作（可能出现系统授权窗口），不再启动会等待许可证窗口的安装器。
普通与右键打包通过仅 debug 可用的阶段取消注入，验证 META 生成时取消能正常返回、恢复旧图集及索引，
并在取消后继续操作界面和重新打包；元数据自动同步仍由 `atlas_meta_sync_test` 验证专用取消状态。


## 预览日志降噪

运行 `python tests/gui_preview_logging.py`（默认使用 debug GUI）。测试通过真实打开、属性编辑和动画控制，
分别验证 GPU/CPU 的打开摘要、重新打开和切换、正常重绘静默、缺失数量及 UUID 集合变化、恢复仅提示一次、
脏区外缺失不误报恢复、纯动画静默且不消耗告警基准，以及后台分页加载的摘要和去重。
隔离工程和报告写入 `tests/out/gui_preview_logging/`，测试不保存对预制的编辑。
日志复制回归使用 `python tests/gui_log_copy.py`。

## 真实 Creator 与正式客户端 META 对照

详见 [META 一致性报告](../doc/CREATOR_META_PARITY.md)。`cocos_meta_parity.py` 运行真实 Creator 2.4.9 的冷/热数据库、重启和生命周期测试，`--verify` 对比 C++ 导入器并执行真实 Creator 回导。`gui_atlas_client_parity.py` 使用受 SVN 管理的正式切图在隔离工程打包，对比客户端产物和右键程序，实验目录 `UIAtlas2/1/2` 不作为基准。
`--verify` 同时验证目录及资源 META 回导后的逐字节一致；正式图集测试对 PNG、PLIST、KTX、JSON 及四份 META 全部断言字节相同。`atlas_meta_sync_test` 验证仅有格式差异时规范化一次，后续同步不会产生重写循环。

## 刷新全部 Atlas 与 Cocos 产物对照

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi -Ithird_party/freetype/include tests/atlas_refresh_driver.cpp src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/atlas_refresh_driver.exe
python tests/atlas_refresh_parity.py --creator
python tests/gui_atlas_refresh.py
python tests/gui_external_atlas_sync.py
```

`atlas_refresh_parity.py` 默认验证原映射程序、重复刷新、帧删除与重建、旧 META、缺失字段、数字帧名顺序、目录与文件占用、JSON/META 成对恢复、部分失败仍生成映射、空工程、映射程序失败/超时/取消及跨进程互斥；`--creator` 增加真实 Creator 2.4.9 对照。
正式样本 `RevivePanel` 与 `Achievement/Achievement` 复制到独立工程，两端分别运行完整刷新。Cocos 侧使用原始 `API.js` 的实际查询、导出及映射函数，只由测试等待异步查询完成后再启动映射。覆盖现有 META 和 JSON/META 全部缺失的首次生成；JSON/Lua 逐字节比较，已有 UUID 强制保留，新增 UUID 按身份对应替换后比较 META 字节。工具产物再次导入 Creator 必须逐字节不变。另用原 JS 导出函数对照缺失值、null、小数、科学记数法、反斜杠及九宫格兼容行为。
结果写入 `tests/out/atlas_refresh_parity/<运行编号>/`，原始项目文件只读并核对哈希。测试进程故障注入仅编译进专用 driver，不进入发布版。
`gui_atlas_refresh.py` 同时验证菜单与 AI `atlas.refresh` 入口产物一致、映射状态、多分页预览、未保存编辑和缩放布局。热刷新测试按实际新增帧名等待选择器，不预计算随机 UUID；其 `spriteNames` 等待条件只用于 debug GUI。

## 原生 AI 能力与外部重载

`ai_session_test.cpp` 验证原生工具开放、三通道候选列表、权限、外部 MCP 共存及连接恢复；`ai_native_tools_test.cpp` 按编辑命令测试的链接方式构建，验证补全解析、外部快照、连续撤销重做、保存基准和旧 MCP 请求拒绝。

构建 debug 后运行 `python tests/gui_external_reload.py`，使用真实外部文件写入和条件等待验证共享分页更新、未保存修改恢复、重复通知及无效文件恢复；`python tests/gui_ai_experience.py --case skill` 检查补全选择不发送。文件附件测试的“选择文件”入口已改为直接点击“＋”。

实际模型集成：按 `ai_session_test.cpp` 的链接命令将测试源替换为 `ai_native_live_test.cpp`，输出 `tests/out/ai_native_live_test.exe`，再执行 `python tests/ai_native_live.py`。该测试实际调用 Codex 模型，在隔离工作区执行原生 Skill 脚本并读取外部 MCP 的随机标记；临时 CLI home 复用本机认证与配置，测试退出时删除，不修改全局配置。


### `/` 补全、Skill 分组与持续计划模式

- `zig c++ -std=c++17 -O0 -w -Igui_imgui -Ithird_party/nlohmann tests/ai_slash_test.cpp -o tests/out/ai_slash_test.exe`，运行输出 exe，检查分组、筛选、别名、同名来源及原生调用转换。
- `python tests/gui_ai_experience.py --case slash`：长列表手动滚动后筛选、无匹配与恢复、三通道本地命令、计划轮次只读保护和新对话默认模式。`--case skill` 保留旧补全交互回归。
- 按上文编译 `ai_session_test.exe`，`--mode-tests` 单独运行持续多轮、恢复连接、原生权限拒绝和不支持模式的协议检查。无参数运行完整协议回归。
- 真实模型测试需显式运行：按 `ai_session_test.cpp` 的链接命令将测试源替换为 `ai_slash_live_test.cpp`，输出 `tests/out/ai_slash_live_test.exe`；然后 `python tests/ai_slash_live.py [--provider kscc|codex|grok]`。每个通道在隔离目录发送三轮 Skill 标记请求，验证计划→执行→计划。Grok 临时 home 仅复制现有配置以使用当前认证，退出时清理，不修改全局信任或配置。
