# 预制关联文件 SVN 提交与更新

DX 的「Update」更新 `Tools/CocosCreator/project_hd`、`Tools/CocosCreator/engine` 和 `JX3Native/ui`。「Update All」更新整个 `JX3Client` 目录。「Commit」收集制作工程的 `assets`、已有图集源目录、`packages`、`Tools`、引擎源码目录与 `modules.json`，以及产品 UI 目录。单预制和多分页提交从工程的 `creator-luacpp-support.json` 读取二进制输出位置，按实际文件解析图集链接。

VK 的菜单栏「SVN」依次提供「Update」「Commit」以及「提交当前预制」「提交全部分页」。其中「Update」与 CocosCreator 的 Update 功能一致，悬停说明为：

```text
与 CocosCreator 的 Update 功能一致，更新以下目录：
/tools/CocosCreator/project
/tools/CocosCreator/engine
/client/mui
/client/ui/Scheme
/client/ui/Script/common
```

点击「Update」后，工具按当前预制目录推导游戏 SVN 工作副本根，将上述五个目录转换为绝对路径，用 `*` 连接后交给 TortoiseSVN：

```text
TortoiseProc /command:update /path:"<project>*<engine>*<client/mui>*<client/ui/Scheme>*<client/ui/Script/common>"
```

该动作只依赖 `TortoiseProc.exe`，不需要 `svn.exe`；异步打开更新窗口后立即返回，不弹本工具进度框、不保存预制、不触发 ccreator、不执行提交。没有打开预制时也可使用；无法定位游戏根目录或找不到 TortoiseProc 时只在状态栏和日志报错。`Update All` 在 DX 工程中提供。

「Commit」与本机 CocosCreator 插件 `creator-luacpp-support/bin/svn-commit.bat` 的功能一致，悬停说明为：

```text
与 CocosCreator 的 Commit 功能一致，提交以下目录及文件：
/tools/CocosCreator/project/assets
/tools/CocosCreator/project/UIAtlas
/tools/CocosCreator/project/UIAtlas2
/tools/CocosCreator/project/packages
/tools/CocosCreator/project/Tools
/tools/CocosCreator/engine/cocos2d
/tools/CocosCreator/engine/editor
/tools/CocosCreator/engine/modules.json
/client/mui
/client/ui/Script/common
/client/ui/Scheme
```

范围为 10 个目录及 `modules.json` 文件，按上述顺序解析为游戏根目录下的绝对路径，以 `*` 连接后直接异步打开 TortoiseSVN：

```text
TortoiseProc /command:commit /path:"<路径列表>" /logmsg:"" /closeonend:0
```

提交说明默认为空，文件选择和最终提交由用户在 TortoiseSVN 中确认。该入口与 Update 共用工程根目录解析和忙碌限制，只需要 `TortoiseProc.exe`；已定位工程时无需打开具体预制。它不保存预制、不触发 ccreator、不收集预制关联资源、不执行 SVN Add，也不显示本工具进度框。未保存的预制改动保留在编辑器中；定位或启动失败只在状态栏和日志报错。两个入口禁用时仍可悬停查看范围。

「提交当前预制」和「提交全部分页」的悬停说明为「保存并生成预制，收集关联文件后打开 SVN 提交窗口。」所有分页跳过空白页，按完整路径去重，恢复尚未加载的分页，并先提交每个视图的属性草稿。

流程：保存预制 → 逐个生成 ccreator → 后台收集资源 → 查询 SVN 状态 → 按需 SVN Add → 打开 TortoiseSVN。未命名预制使用现有保存对话框，取消或任一步失败均停止后续流程，已完成的保存和 Add 保留。最终提交由用户在 TortoiseSVN 窗口确认。

## 收集范围

- 根据实际预制路径定位 Cocos 工程和客户端 mui，不按预制名称模糊查找。
- 收集预制、元数据、客户端 ccreator 镜像、UUID 引用的图片/预制/动画及动画内部资源、图集配套文件和工程图集源目录。
- 读取绑定 Lua 的资源字面量，扩展 UISystemMenuTab、UINameCardTab；不递归 PREFAB_ID/AddPrefab 动态子预制。
- 固定附带 UISpriteNameToFileTab、PREFAB_ID、VIEW_ID、UIPrefabTab、UIViewTab 对应 Lua/Excel 文件及整个 mui/Resource 目录。
- UUID 优先从 assets 下实际资源的 META 和递归 subMetas 解析；子图片定位到所属图集后收集配套文件和源目录，动画引用使用同一索引。每个工程每次任务只扫描一次，支持目录联接，按实际路径去重并避免循环，扫描可取消。
- library/uuid-to-mtime.json 仅作兼容补充，支持 relativePath 对象和数组格式；缺少缓存不阻止 META 资源收集，损坏时记录具体路径。META 读取失败也记录路径；无法解析的 UUID 按引用文件去重提示，不推断其为内置资源。实际引用的 UUID 若对应多个不同资源，则报错列出来源和候选路径；无关资源的冲突不阻止本次收集。

## 运行依赖与边界

预制提交需要本机 svn.exe、TortoiseProc.exe，以及原有 ccreator 生成依赖；Update 和 Commit 只需要 TortoiseProc.exe。查找 SVN 工具时使用 PATH 和 Program Files 常见安装目录，不依赖参考 Python 项目。

SVN status/info 在本地工作副本执行，不主动访问远端提交。目录递归检查删除、丢失及属性变更；新文件使用 `add --parents --depth empty`，不递归添加无关父目录内容。不同仓库分别打开窗口。路径清单使用 UTF-16LE 无 BOM，说明使用 UTF-8；临时目录在提交窗口退出后清理。

TortoiseProc 使用自己的原始命令行解析规则，路径选项必须写成 `/pathfile:"路径"`、`/logmsgfile:"路径"` 和 `/path:"路径列表"`，不能把整个 `/参数名:值` 放进引号；否则可能把末尾引号读入文件名。路径值末尾的反斜杠也不按 Windows argv 规则翻倍。回归测试直接解析原始命令行，覆盖中文、空格、多路径、末尾目录分隔符及 WidgetEnemyPlayerCell.prefab 的报告路径。

准备期间暂停编辑器交互；AI、图集写入或 ccreator 生成任务进行中时菜单不可用。无改动、缺少工具、非工作副本、XML 解析错误、超时、保存/生成/启动失败均有明确提示及日志。

SVN 弹窗固定为 420 × 160 逻辑像素，随界面缩放；内容区域可滚动，底部按钮固定右对齐。运行时可点击「停止」，请求后显示禁用的「正在停止…」，结束后显示「关闭」。资源扫描和只读 SVN 查询可中止；已经开始的保存、ccreator 生成和 SVN Add 完成当前写入后停止，不回滚已完成操作。后台任务只返回候选结果，界面线程处理当帧停止按钮后才决定是否打开 TortoiseSVN。主动停止记录为「已停止」，不记为错误，也不关闭已经打开的 TortoiseSVN 窗口。

查询阶段显示「已检查 X / Y」：Y 是按规范路径去重后的候选数量，目录递归检查算一项；完成一项后递增 X，最多每 100 毫秒更新一次，开始和结束立即更新。其他扫描阶段仅显示阶段名称。最终日志只保留待提交路径、结果摘要和异常，不输出根预制、候选路径及逐项添加日志。

每次准备任务使用固定的 8 个工作线程，只读 SVN 查询最多同时执行 8 个；Add 串行执行。先查询状态，只为改动项查询仓库信息；`info --xml` 的 URL 同时用于提交说明。任务内缓存规范路径、状态和精确路径的 info，并让相同在途查询共享结果；祖先 info 只提供仓库归属，不冒充文件 URL。Add 后使文件和父目录相关缓存失效。用户停止或首个查询失败时回收所有在途只读进程；失败保留原始异常，与主动停止区分。

## 验证

```powershell
zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -DSVN_COMMIT_TEST_METRICS -I. tests/svn_commit_driver.cpp gui_imgui/svn_collect.cpp gui_imgui/svn_commit.cpp -lole32 -lshell32 -luser32 -o tests/out/svn_commit_driver.exe
python tests/svn_commit_test.py
python tests/svn_tortoise_real.py
python tests/svn_query_performance.py
bash tools/build_gui_imgui.sh debug
python tests/gui_svn.py
bash tools/build_gui_imgui.sh release
```

测试使用本机临时 SVN 仓库，GUI 测试仅在 debug 构建中替代提交窗口启动，不向真实仓库提交。GUI 测试默认使用 G 盘原有 ccreator 导出插件，可通过 `PREFAB_PREVIEW_CCREATOR_TEST_EXPORTER` 指定其他副本。测试驱动采用无窗口子进程，以兼容旧版 Windows SVN 的中文参数处理。

`svn_tortoise_real.py` 需要本机 TortoiseSVN 和 Windows 桌面环境：通过原生启动代码打开临时工作副本的提交窗口，读取真实列表和说明控件确认内容，然后只发送取消操作；断言仓库版本未变化、修改仍未提交。Update 和目录 Commit 用替身进程检查原始参数、目标顺序、空提交说明和启动失败，不操作用户工作副本。GUI 回归覆盖 Commit 保留未保存预制、空白分页、无效工程路径、忙碌禁用及三种缩放下的完整 TIP。

性能测试默认从 `97227c0` 构建优化前的独立驱动（仅输出到 `tests/out`），以相同 O2 编译选项、相同本地工作副本对比 100/1000 个候选、10% 修改项，各运行三次并输出中位数及实际 SVN 进程调用次数。结果写入 `tests/out/svn_query_performance.json`。进程统计仅存在于测试驱动，发布版不包含诊断采样。

2026-10-26 本机实测（SVN 1.9.2，临时本地工作副本，仅查询准备阶段，不包含保存/生成和人工提交）：

| 候选数 | 修改项 | 优化前中位数 | 优化后中位数 | SVN 调用次数 | 最大并发 |
| --- | --- | --- | --- | --- | --- |
| 100 | 10 | 9.324 秒 | 0.765 秒 | 220 → 110 | 8 |
| 1000 | 100 | 86.679 秒 | 5.861 秒 | 2200 → 1100 | 8 |

每轮均核对提交路径、仓库分组和 URL 完全一致。实际项目耗时仍受候选范围、工作副本存储及新增文件数量影响。
