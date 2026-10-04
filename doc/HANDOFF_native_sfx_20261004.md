# 原生特效后端交接（2026-10-04）

## 续接后的最新进展（下方原始交接保留为历史证据）

用户已明确继续，并确认没有 HD 对应源码。当前已接入原生工作进程，不再停留于加载检查。
生产后端见 `src/sfx_native.cpp`，协议与能力边界见 `doc/SFX_isolated_backend.md`。
用户随后要求只保留客户端引擎：已移除近似后端选择、CPU 模拟器和近似材质/绘制代码，
`render-sfx` 与 `--sfx` 截图也统一经原生工作进程渲染。下方历史章节的近似回退说明不再适用。
用户最新要求已改为“工具首帧后后台预热引擎并常驻到关闭，选中后准备素材”。现由 GUI 会话按
客户端目录持有引擎，播放/重播/停止/切换节点不再冷启动；引擎首次初始化约 2.7–3.0 秒，
预热后播放约十几到二十几毫秒。协议直接修改、不升级版本、不做兼容。详见独立后端文档。

- 确认参数 ABI 不匹配：当前客户端 `KG3D_Engine::Init` 的 RVA `0x9588e6` 指令
  `lea rcx, [r12 + 0xf84]` 将参数中的根目录交给文件系统；Classic SDK 却把目录放在 2860。
  HD 的目录偏移为 3972，初始化结构大小 4256，Option 大小 3880，Config 大小 68。
  这些大小与目录偏移由编辑器**匹配的** DLL/PDB 独立佐证，不能据此宣称全套 Classic SDK 兼容。
- 同版本编辑器符号位于 `G:/HD/sword3-products/EditorTool/QParticleSysEditorDX11/`，
  引擎 GUID `5de0f1cf-0cf6-41fa-afa0-301b0bc53528`、age=1。UGC 适配层匹配符号位于
  `G:/HD/sword3-products/EditorTool/UGCClient/bin64/`，GUID
  `6560c2c9-701a-4dcc-b3b1-07128981fb8a`、age=1。**它们不是当前客户端的匹配符号。**
- 成功路径是当前客户端自带的 `Get3DEngineInterface` + `SetEngineWorkingRootDirectory`，
  调用 HD 接口的首项 `Init`，让适配层自行构造初始化结构。HD 前三项是 `Init / Init2 / UnInit`，
  Classic 的 `SetDebugFlag / Init / UnInit` 不适用。
- 当前客户端适配层 GUID 为 `38c16504-941d-4aee-b4b4-b6e6de0a7013`、age=1；
  引擎仍为下文记录的 `d8e56e97-e48b-433b-b4b5-345df0e04a0d`、age=1。
  生产代码检查这两个身份，仅使用已验证入口；DLL 升级必须重新探针验证。
- 引擎内嵌 Python 重写 `Py_SetPath`，单设 `PYTHONPATH` 无效。需要在工作进程私有目录下提供
  `PythonLib.zip` 或 `data/rcdata/PythonLib`。生产代码复制客户端自带 `.py` 文件，不分发其运行库。
- 适配层需要真实 HWND 完成 UI 初始化；隐藏窗口即可。null HWND 会在底层引擎初始化成功后失败。
- 原生 `data/public/TagEditor/Default.pss` 已成功出图。实验日志位于
  `build/sfx_sdk/adapter/initialize-window.stdout.log`、`render-transparent.stdout.log`。
  集成测试图位于 `build/native-worker.png`。当前这些是简单粒子画面证据，尚未逐类验收复杂特效。
- 手动计时需关闭自动更新，在 `FrameMove` 后设置 elapsed，并显式增加帧编号。
  透明绘制顺序：窗口 BeginPaint → 清为透明 → DrawScreen3DSFX → RenderScene → EndPaint。
  GPU 读回仍是预乘 RGB，主界面使用既有 `ONE / INV_SRC_ALPHA` 合成。
- Actor 虚基类引用计数转换由 MSVC vbtable 完成，已验证 `+32` 的 vbtable 起项为 `-32`、
  次项指向 BaseActor，绑定屏幕特效后引用数为 2。交还创建引用后由屏幕特效管理，回拖可释放重建。
- `tests/sfx_abi_probe.cpp` 新增 `--dll`、`--symbols`、`--type`，并打印成员和方法参数类型。
  `tests/sfx_native_probe.cpp --initialize` 对已知不匹配的 Classic 布局返回 5，不再执行危险初始化。
- 新增 `tests/sfx_adapter_probe.cpp` / `sfx_adapter_render.h` 用于隔离的初始化与出图实验；
  `tests/sfx_native_worker_test.cpp` 用真实工作进程验证原生画面、透明度、前进/回拖、复用及重试。
- GUI 回归发现先请求早期空帧再跳到可见时刻时，会触发延迟贴图上传；已补上首次可见像素前的
  资源任务等待，并以 1600×900 的连续请求覆盖此问题。`tests/gui_sfx_native.py` 已验证真实 GUI
  暂停画面，默认粒子和中文路径 `data/source/other/新特效/其他/Pss/UI_长歌门蓝条01.pss` 均出图。
  CLI/GUI 默认输出目录构建通过；普通界面隔离回归通过，GUI 无游戏 DLL 静态导入。

当前边界：只接入已验证的正交屏幕特效，透视模式明确报错；背景/深度未传入，复杂材质、
Mesh/Trail/Beam/Meteor/Track 和后处理未逐项与游戏对比。不能宣称完全还原。

## 用户目标与暂停位置

用户希望复用 `G:\HD\sword3-products\client` 的游戏引擎 DLL，还原 Mesh、Trail、Beam、Meteor、
材质实例、Track、透视和后处理。特效必须独立、按需启动；缺 DLL、初始化失败或崩溃不能影响普通 Prefab 预览。
用户最新要求：完成当前验证后暂停，接下来进行交接。**目前停在原生初始化兼容性排查，尚未完成原生出图。**

## 已落地的产品功能

- 分支 `experiment/sfx-preview`；隔离后端已在 `74d21b8` 提交并推送。
- 同一个 EXE 的 `--sfx-worker <channel>` 模式承载特效，主界面使用共享内存异步收图。
- 工作进程按需启动、复用，有 15 秒超时、Job Object 清理和私有工作目录。
- 普通预览/仅选中特效节点不启动工作进程；播放、拖动时间轴才请求。
- 默认 `近似预览` 后端已在独立进程中可用。`客户端引擎` 目前仅加载 DLL、检查 `KG3D_CreateEngine` 导出，
  然后明确返回“当前构建尚未接入与该客户端匹配的引擎接口”。不能把此入口描述为原生渲染已完成。
- 播放、暂停、停止、重试、切换节点清理已接入 GUI。
- 故障注入和 GUI 回归已通过：未播放启动数为 0；缺 DLL 时普通预览像素一致；异常退出、超时、取消、重试隔离有效。
- 主 EXE 无游戏 DLL 静态导入。详细协议与测试见 `doc/SFX_isolated_backend.md`。

## 本轮新增的验证工具

- `tools/prepare_sfx_sdk.py`：把本地引擎公开头文件适配为 Clang 可编译的构建产物。
  输入默认 `J:/Sword3_Classic_Code/Sword3_Classic/Source/KG3DEngineDX11`，可用 `PREFAB_ENGINE_SOURCE` 覆盖。
  输出 `build/sfx_sdk/native_engine_api.h` 和 `flags.rsp`，不修改引擎源码、不随工具发布 SDK。
  仅移除未使用的声音接口 include（以指针前置声明替代）并补全 3 个 enum 前置声明的 `int` 类型。
  **可编译不等于 ABI 已匹配。该生成器尚未接入产品 build.cmd。**
- `tests/sfx_native_probe.cpp`：独立探针进程。默认只打印 SDK 类型大小；显式 `--initialize` 才尝试创建引擎。
- `tests/sfx_abi_probe.cpp`：通过 Windows DbgHelp 读取匹配 PDB 的类型布局。无法读取类型或符号不匹配时返回 3。
- `tools/inspect_sfx_client.py`：只读检查 DLL CodeView RSDS 与 PDB 信息流 GUID/age。
  返回 0 仅表示 PDB 身份匹配；不匹配返回 1，不代表 SDK ABI 已验证。

## 已确认的事实

客户端 DLL：`G:/HD/sword3-products/client/bin64/KG3DEngineDX11EX64.dll`

- PE 为 x64，有 `KG3D_CreateEngine` 导出，实际 LoadLibrary 成功。
- 文件大小：52,173,824 字节；最后写入时间：2026-10-04 11:36:41。
- SHA256：`C457A3C49C97A5F9EEB2FDDA3EBE5DEA85A81EB1A2945AAA70116D633C37F4B1`。
- RSDS GUID：`d8e56e97-e48b-433b-b4b5-345df0e04a0d`，age=1。
- 内嵌 PDB 路径指向构建机的 `JX3/hd_code/.../KG3DEngineDX11EX64.pdb`。

现有 PDB：`G:/HD/sword3-products/client/DebugFiles/bin64/KG3DEngineDX11EX64.pdb`

- GUID：`8fe7278f-ea49-41ab-9e6f-4fa9cd448a2a`，age=1。
- 与当前 DLL **不匹配**。DbgHelp 只加载了导出符号，未得到所需类型布局。

现有源码 SDK（J 盘 Classic 源码）的编译布局：

- `sizeof(KG3D_ENGINE_INIT_PARAM) = 3144`
- `sizeof(KG3D_ENGINE_OPTION) = 2784`
- `offsetof(KG3D_ENGINE_INIT_PARAM, szDirection) = 2860`

## 原生初始化实际结果

在独立探针进程中使用上述 SDK 调用了 `KG3D_CreateEngine`：

1. DLL 加载成功。
2. 引擎日志显示内存、对象池、字符串表、文件系统和 StreamingFileManager 初始化。
3. 成功选择 NVIDIA RTX 3060 并创建 D3D11 feature level 11_0 设备。
4. 随后读取 `data/material/Shader_DX11_HD/Base/FullScreenUtils.hlsl` 失败。
5. 该文件实际上存在于目标客户端。进程以代码 1 退出，未返回 `KG3D_CreateEngine` 调用结果。

日志保存在本机忽略目录：
`build/sfx_sdk/logs/KG3D_Engine/2026_10_04/KG3D_Engine_2026_10_04_21_37_45.log`。
尚不能据此确认 SDK 结构布局、虚函数表或根目录处理与当前 DLL 兼容；资源读取失败的准确原因尚未确定。

## 下一步应从这里继续

1. 先取得与 DLL GUID 匹配的 PDB/公开 SDK，或者确认同一客户端引擎适配层的稳定接口。
   当前 PDB 不能用于推导当前 DLL 的参数偏移和 vtable。
2. 核对 `KG3D_ENGINE_INIT_PARAM`、`KG3D_ENGINE_OPTION` 和文件系统根目录，解决存在资源却读取失败的问题。
   相关源码：`KG3D_EngineFactory.cpp`、`KG3D_Engine.cpp::Init`、`KG3D_StdFile.cpp::Init/OpenFile`。
3. 完整初始化成功后，再验证 `GetDevice`、创建输出窗口/场景、加载一个 PSS、推进时间、读回 RGBA。
4. 原生出图通过后，把持久的 native renderer 接入 `src/sfx_preview.cpp` 的 client 分支，
   替换当前 probe-only 提示；保持游戏 DLL 只在工作进程加载，保留超时和故障隔离。
5. 背景扭曲/软粒子还需传入匹配的背景与深度；不能只把透明特效层覆盖到 UI 就宣称这些效果正确。

## 复现命令（项目根目录，PowerShell）

```powershell
python tools/inspect_sfx_client.py
# 当前预期返回 1，pdb_matches_dll=false。

python tools/prepare_sfx_sdk.py
zig c++ -std=c++17 -O0 -g -Wno-everything -fms-extensions '@build/sfx_sdk/flags.rsp' tests/sfx_native_probe.cpp -o build/sfx_native_probe.exe
build/sfx_native_probe.exe

zig c++ -std=c++17 -O2 tests/sfx_abi_probe.cpp -ldbghelp -o build/sfx_abi_probe.exe
build/sfx_abi_probe.exe
# 当前预期返回 3，匹配的类型信息不可用。

# 仅独立探针执行初始化；使用私有目录收集日志：
Push-Location build/sfx_sdk
..\sfx_native_probe.exe --initialize
Pop-Location
```

本轮未改动产品预览逻辑，未将不兼容的初始化尝试接入 GUI。未跟踪的 `.zcode/`、`.zcodeignore`、
`perf_config.ini` 保留；探针和生成头文件的产物位于 Git 忽略的 `build/`。
每轮项目修改继续遵守中文 Git 提交及自动推送规则。构建默认 EXE 被运行工具锁定时先关闭该工具进程。
