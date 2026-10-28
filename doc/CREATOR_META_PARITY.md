# Creator META 行为对照（2026-10-26～27）

## 基准和方法

基准为本机 Cocos Creator 2.4.9 的实际编辑器进程及工程配置的定制引擎，未用模拟导入器代替。
启动使用 [Creator 2.4 官方命令行入口](https://docs.cocos.com/creator/2.4/manual/en/publish/publish-in-command-line.html)。
测试建立独立 Creator 工程，通过正常启动完成资源数据库导入，再在 `build-start` 阶段读取结果并退出；不需要发布游戏。
热数据库场景通过真实 `Editor.assetdb.refresh`、`Editor.assetdb.move` 执行。随后重新启动 Creator 检查持久化结果。

正式样本为 SVN 管理且本地无修改的 `RevivePanel`（2 张切图）、`Achievement/Achievement`（14 张切图），以及
`Texture/18Congratulation/Img18Congratulation`。切图目录和客户端产物均检查 `svn info/status`，保存 SVN 来源、SHA-256 清单。
`UIAtlas2/1/2` 是用户实验目录，不作为正式参照或验收样本。

源切图、打包参数、客户端图集和 META 都复制到 `tests/out`；测试前后核对原文件哈希。
真实打包程序的 Atlas 菜单及 TexturePacker 文件关联在测试后逐值恢复，不从共享库启动程序。

## 实测规则

- 首次导入没有身份的新资源时，生成随机 UUID v4；有效的现有 META 保留顶层和图素身份。
- 冷数据库中删除 PNG META、删除或清空其 UUID、损坏 JSON：重新生成纹理身份，修正图集及 SpriteFrame 引用。
  **不会通过残留的 `rawTextureUuid` 反向恢复纹理 UUID。**
- 热数据库中同样的操作会复用数据库中的顶层身份。工具维护独立身份数据库，也可只读恢复当前 Creator 工程
  `library/uuid-to-mtime.json` 中的身份；已有有效 META 仍是首要依据。
- 顶层 META 无有效身份时，其旧图素记录和其他导入设置会重置。图集 META 自身缺少 UUID 时，实测 importer 为
  `sprite-atlas`；完全没有该 META 的新导入为 `asset`，不能强行统一这两种结果。
- 单个图素缺少 UUID时只生成该图素的新身份；`subMetas: []` 按无现存图素处理。
- 纹理 UUID 与引用不一致时，以纹理的身份更新引用，保留仍存在的图素 UUID。
- 资源及目录通过编辑器改名时保留身份；Texture 文件改名同步更新 SpriteFrame 名称；原位置重建资源获得新身份。
- 图素删除并完成同步后，再添加同名图素会产生新 UUID，不能用路径哈希恢复旧身份。
- Creator 保留其导入器支持的参数，包括九宫格、过滤及裁剪设置；不认识的自定义字段会被移除。
- Texture 裁剪按 `custom/auto/none` 处理；custom 保留原裁剪尺寸并夹到新图范围内，auto 按透明度阈值计算，none 使用整图。
  偏移按最终裁剪区域重算，九宫格边距夹到图素范围内。额外 9 个真实 Creator 场景覆盖扩图、缩图、裁剪越界、坐标越界、
  自动裁剪、透明度阈值、全透明图、整图模式和九宫格越界，工具结果全部一致。
- 数值类型 UUID（如 `42`）使 Creator 发生 `substring is not a function` 未捕获异常，无法完成导入。
  工具同样拒绝此类身份，但明确报错并保留资源，不复制编辑器的崩溃行为。

## 验证结果

48 个冷/热数据库场景覆盖 Texture 和图集的完整 META、缺失 META、缺失/空/null UUID、缺失图素 UUID、
引用冲突、损坏 JSON、数组形式 subMetas、全部 META 缺失、不支持的自定义字段以及图集自身 META 缺失。
工具与真实 Creator 的字段语义和身份保留/重建结果一致，差异计数为 0。

工具产物再次交给真实 Creator 导入，字段语义和身份变化计数为 0。序列化进一步对齐 Creator 的构造字段顺序：
`ver`、`uuid`、`importer` 在前，导入器字段居中，`subMetas` 在末尾；使用 UTF-8 无 BOM、LF、两空格缩进、无末尾换行，
整数值输出 `0` 而不是 `0.0`，非整数保留小数。包含目录 META 的 202 份文件在真实 Creator 回导后逐字节不变。
新生成身份只要求合法 UUID v4、正确的保留/更新行为及引用关系，不要求两次随机数相等。
另行验证了 Creator 数据库身份恢复，以及改名、原位置重建、目录移动、删除图素后再添加的行为。

两套正式图集重新打包后，PNG、PLIST、KTX、JSON 与客户端原文件逐字节相同；PNG、PLIST、KTX 也与实际右键程序
重新打包结果逐字节相同。两套样本的四份 META（共 8 份）在保留原 UUID 的重打包中也与客户端原文件逐字节相同。

本次证据：

- `tests/out/cocos_meta_parity/matrix03/identity-matrix.json`：真实 Creator 操作快照。
- 同目录 `restart.json`、`lifecycle.json`、`numeric-uuid.json`：重启、生命周期和非法身份结果。
- 同目录 `tool-differences.json`、`tool-roundtrip-differences.json`、`tool-roundtrip-text-differences.json`：均为空。
- `tests/out/gui_atlas_client_parity/dbd3900d/comparison.json`：正式客户端及右键程序对照，所有产物（包括 META）字节比较通过。

以上结论限定于当前安装的 Creator/定制引擎和已列出的场景，不代表任意版本、任意损坏数据都已验证。
工具保留发布事务、取消回滚和原文件备份；这些运行保障不要求复现 Creator 的界面或进程异常。

## 刷新所有 Atlas 的完整产物（2026-10-28）

刷新入口现在在 META 同步及 JSON 导出后，调用当前工程原 `SpriteNameToFile.exe` 生成映射表；补齐 JSON、已有 KTX 及目录 META。GUI 菜单与 AI `atlas.refresh` 共用该入口，运行时不启动 Creator。

`tests/atlas_refresh_parity.py --creator` 在隔离工程执行真实 Creator 导入，并调用项目原始 `API.js` 的 `RefreshAltas`、`RefreshAtlasAsset`、`SpriteNameToFile`。测试等待两次 AssetDB 查询回调完成后才生成映射，不复现原菜单的异步竞态。

正式样本 `RevivePanel` 与 `Achievement/Achievement` 覆盖保留已有 META、缺少 JSON META、JSON/META 全部缺失三种输入状态。JSON 和 Lua 映射表逐字节一致；已有顶层和图素 UUID 保留，新增 UUID 按对应关系替换后 META 字节一致。独立工具输出再次交给 Creator 导入，所有图集及目录 META 和 JSON 逐字节不变。原 JS 导出的额外用例覆盖缺失值、null、整数/小数、科学记数法、数字帧名顺序、全局反斜杠替换及 `borderRgith` 兼容条件。

证据：`tests/out/atlas_refresh_parity/09494fe8/creator-comparison.json`，同目录包含实际 Creator 输出、每次独立刷新结果和进度。原始样本与插件、映射程序哈希在测试前后保持不变。

运行保障有意与原插件不同：等待 JSON 结束再生成映射；JSON 与其 META 成对恢复；单图集失败继续处理并生成映射；映射程序失败、超时或取消恢复旧映射表。成功图集保留，整体状态和映射状态分别报告。此对照仍限定于上述版本及已测场景。

## 复现

```powershell
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi -Ithird_party/freetype/include tests/atlas_meta_parity_driver.cpp src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/atlas_meta_parity_driver.exe
python tests/cocos_meta_parity.py --out tests/out/cocos_meta_parity/new-run
python tests/cocos_meta_parity.py --out tests/out/cocos_meta_parity/new-run --verify
python tests/gui_atlas_client_parity.py
```

每次捕获使用新的输出目录。Creator 安装路径和正式样本路径定义在 `tests/cocos_meta_parity.py`；
`gui_atlas_client_parity.py` 还需要已经构建的 debug GUI 和 `atlas_tool_install_test.exe`。
