# 独立特效后端

普通 Prefab 预览不启动特效工作进程，也不加载游戏 DLL 或解析 PSS。
选中特效节点只显示属性面板；点击播放或拖动时间轴才请求特效画面。

## 进程边界

- 主进程使用原有界面渲染管线，提交节点、客户端根目录、PSS 路径、时间和变换。
- 同一个 EXE 以内部参数 `--sfx-worker <channel>` 进入工作进程模式，不创建工具窗口或索引任务。
- 通信使用有版本号、请求编号和容量校验的共享内存，以及请求/响应/停止事件。
- 工作进程按需启动并复用；待处理请求只保留最新一个，播放中可以显示最近完成的帧。
- 资源、节点、变换或后端切换时清理旧进程和画面，避免旧帧进入新节点。
- 工作进程纳入 Windows Job Object，主进程退出时自动清理，不遗留后台进程。
- 工作进程使用私有临时工作目录，DLL 加载阶段生成的 `perf_config.ini` 不会写入工具目录。
- 响应超时为 15 秒，在后台线程等待；异常退出、通信失败和渲染失败只停止特效。
- 点击播放可以重试。错误不写入 Prefab，普通界面预览和编辑继续工作。
- 暂停保留当前帧，停止清空特效画面并释放工作进程。

## 后端状态

`客户端引擎` 为当前默认后端。只在工作进程中通过 `KG3DEngineAdapterX64.dll`
初始化同目录的 `KG3DEngineDX11EX64.dll`，由适配层构造 HD 初始化参数，避免传入
布局不兼容的 Classic SDK 结构体。已验证真实 PSS 加载、原生屏幕特效绘制、透明 RGBA 读回、
手动推进时间、回拖后重建粒子对象和工作进程复用。主程序没有游戏 DLL 静态导入。

`src/sfx_native.cpp` 仅接受验证过的引擎/适配层 RSDS GUID 和 age；更新客户端后如身份不同，
明确报告版本未验证，不猜测新接口。当前支持的身份及排查依据见
`doc/HANDOFF_native_sfx_20261004.md` 的最新进展。

引擎把 Python 路径写死为相对路径，因此工作进程将客户端 `data/rcdata/PythonLib` 的 `.py`
文件复制到自己的临时目录。首次加载/回拖，以及首次可见像素出现前，在目标时间暂停模拟 500ms，给异步资源任务完成的机会；
这不是所有素材都已加载完成的保证。退出后主进程核对临时目录父路径和生成名称再递归清理。

当前仅验证正交屏幕特效；透视请求明确报错。尚未传入界面背景和场景深度，因此背景扭曲、
软粒子及完整后处理一致性未验收。时间轴上限仍由既有 PSS 分析估算，不能当作引擎精确时长。
过长或过重的时间跳转仍受工作进程 15 秒超时约束。

`近似预览` 将既有 PSS 解析、模拟、材质加载、时长计算和绘制全部移到工作进程。
它是显式选择的回退后端，不依赖客户端引擎 DLL，仍具有现有二维近似的限制。

CLI 的 `render-sfx` 和 GUI 的开发参数 `--sfx` 保留既有近似导出行为；
交互式播放使用新的进程边界。GUI 支持 `--sfx-backend client|approximate`，
`--sfx-root` 可以单独覆盖客户端根目录，无需同时开启 `--sfx`。

## 验证

```powershell
zig c++ -std=c++17 -O2 -I. -Isrc tests/sfx_preview_test.cpp src/sfx_preview.cpp src/sfx_native.cpp src/win_process.cpp -luser32 -o build/sfx_preview_test.exe
build/sfx_preview_test.exe
python tests/gui_sfx_isolation.py

# 可选集成验证，要求本机已验证版本的 G:/HD/sword3-products/client：
zig c++ -std=c++17 -O2 -I. -Isrc tests/sfx_native_worker_test.cpp src/sfx_preview.cpp src/sfx_native.cpp src/win_process.cpp -luser32 -o build/sfx_native_worker_test.exe
build/sfx_native_worker_test.exe
python tests/gui_sfx_native.py
python tests/gui_sfx_native.py --pss 'data/source/other/新特效/其他/Pss/UI_长歌门蓝条01.pss'
```

进程测试使用独立测试工作进程验证首次请求启动、帧传输、进程复用、渲染错误、
异常退出、重启、超时、取消、缺 DLL 和请求校验。故障注入只存在于测试程序。
GUI 测试验证未播放时不启动、缺 DLL 时普通界面像素一致、独立近似渲染以及切换节点后的清理。
原生集成测试验证可见像素和透明区域、时间前进、回拖、进程复用、缺 PSS 和停止后重试；
图像输出到忽略目录 `build/native-worker.png`（原生预乘 RGBA）。
GUI 原生回归从早期播放时间拖到固定时间并暂停，验证实际合成像素变化、单进程复用及 Prefab 未改写；
已通过默认粒子和中文路径 `UI_长歌门蓝条01.pss`，截图位于 `tests/out/gui_sfx_native/native.png`。
2026-10-04 已完成默认目录的 CLI 与 ImGui GUI 构建，上述隔离和原生回归均通过。
