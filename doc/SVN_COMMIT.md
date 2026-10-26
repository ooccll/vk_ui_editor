# 预制关联文件 SVN 提交

菜单栏「SVN」提供当前分页和所有分页两个入口。所有分页跳过空白页，按完整路径去重，恢复尚未加载的分页，并先提交每个视图的属性草稿。

流程：保存预制 → 逐个生成 ccreator → 后台收集资源 → 查询 SVN 状态 → 按需 SVN Add → 打开 TortoiseSVN。未命名预制使用现有保存对话框，取消或任一步失败均停止后续流程，已完成的保存和 Add 保留。最终提交由用户在 TortoiseSVN 窗口确认。

## 收集范围

- 根据实际预制路径定位 Cocos 工程和客户端 mui，不按预制名称模糊查找。
- 收集预制、元数据、客户端 ccreator 镜像、UUID 引用的图片/预制/动画及动画内部资源、图集配套文件和工程图集源目录。
- 读取绑定 Lua 的资源字面量，扩展 UISystemMenuTab、UINameCardTab；不递归 PREFAB_ID/AddPrefab 动态子预制。
- 固定附带 UISpriteNameToFileTab、PREFAB_ID、VIEW_ID、UIPrefabTab、UIViewTab 对应 Lua/Excel 文件及整个 mui/Resource 目录。
- UUID 映射读取 library/uuid-to-mtime.json，兼容 relativePath 对象和数组格式；缺失或损坏时报错，未收录 UUID（例如内置资源）记入日志。

## 运行依赖与边界

需要本机 svn.exe、TortoiseProc.exe，以及原有 ccreator 生成依赖。查找 SVN 工具时使用 PATH 和 Program Files 常见安装目录，不依赖参考 Python 项目。

SVN status/info 在本地工作副本执行，不主动访问远端提交。目录递归检查删除、丢失及属性变更；新文件使用 `add --parents --depth empty`，不递归添加无关父目录内容。不同仓库分别打开窗口。路径清单使用 UTF-16LE 无 BOM，说明使用 UTF-8；临时目录在提交窗口退出后清理。

准备期间暂停编辑器交互；AI、图集写入或 ccreator 生成任务进行中时菜单不可用。无改动、缺少工具、非工作副本、XML 解析错误、超时、保存/生成/启动失败均有明确提示及日志。

## 验证

```powershell
zig c++ -target x86_64-windows-gnu -std=c++17 -O0 -I. tests/svn_commit_driver.cpp gui_imgui/svn_collect.cpp gui_imgui/svn_commit.cpp -lole32 -lshell32 -luser32 -o tests/out/svn_commit_driver.exe
python tests/svn_commit_test.py
bash tools/build_gui_imgui.sh debug
python tests/gui_svn.py
bash tools/build_gui_imgui.sh release
```

测试使用本机临时 SVN 仓库，GUI 测试仅在 debug 构建中替代提交窗口启动，不向真实仓库提交。GUI 测试默认使用 G 盘原有 ccreator 导出插件，可通过 `PREFAB_PREVIEW_CCREATOR_TEST_EXPORTER` 指定其他副本。测试驱动采用无窗口子进程，以兼容旧版 Windows SVN 的中文参数处理。
