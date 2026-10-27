# 原生文字候选后端

用户要求以 `G:/HD/sword3-products/client` 的 Cocos/prefab 字体效果为方向，暂缓真实客户端输出对拍，
后续由用户手动验证。本阶段提供可运行的候选方案，**不声称游戏效果已经一致**。

## 当前实现

- GUI 默认 `native`。TTF 使用已静态链接的 FreeType，选择现有 Classic `KG3D_TextFormat.cpp`
  所示的 `FT_LOAD_TARGET_LIGHT` / `FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH`、`FT_Set_Char_Size` 和圆角 Stroker。
  这是有源码依据的候选参数，不是已确认的高清 Cocos 参数；现有 `KG_UIBase` 使用的默认 hinting 就不同。
- 系统字体使用 Windows GDI：`CreateFontIndirectW`、灰度抗锯齿、`DrawTextW`，再上传局部纹理供 GPU 合成。
  系统字体来源显式传到绘制层，不能仅凭最终字体文件位于 Windows 目录就判断为系统字体。
  系统字体描边目前使用灰度掩码的圆形扩张近似，整数字号与笔位，也需游戏端验证。
- BMFont 继续使用 `.fnt` 与图片图集。RichText 显式字体引用会用于字体解析，不再误判为系统字体。
- 候选后端沿用现有断行、字宽表、基线/行高布局、阴影和样式组装，尚未移植整个游戏的 `CreatorReader/CCLabel`。
  因此仅改用 FreeType/GDI 不代表已解决全部排版与像素差异。
- 默认预览、后台准备、文字事实测量与整图截图使用同一后端。CLI 默认和切图导出仍为原 `freetype` 后端；
  其历史模式不启用候选的 FreeType 参数。GPU/CPU 渲染切换保留。

## 分发与显式对照

GUI 不再内嵌 Skia DLL，也不再提取或修复 Skia 缓存。旧缓存不主动删除。
仓库中的 `third_party/skia/libSkiaSharp.dll` 保留供开发对照，不属于默认 EXE 的运行依赖。

```powershell
gui_imgui/build/vk_ui_editor.exe --preview-text-backend native
gui_imgui/build/vk_ui_editor.exe --preview-text-backend freetype
# 只有需要旧 Creator 对照时才指定外部库：
$env:PREFAB_PREVIEW_SKIA_DLL = (Resolve-Path third_party/skia/libSkiaSharp.dll).Path
gui_imgui/build/vk_ui_editor.exe --preview-text-backend cocos
```

## 本地检查与待验证项

```powershell
powershell.exe -NoProfile -File tools/build_gpu_tests.ps1
gui_imgui/build/native_text_raster_test.exe
gui_imgui/build/gpu_prepared_test.exe tests/out/gui_gpu_preview/project/assets/Prefab/Gpu.prefab native
python tests/gui_native_text.py
python tests/gui_ai_text_facts_regressions.py --text-backend native
```

本地检查覆盖字体来源选择、系统文字与 TTF 可绘制性、描边/透明度、位图字体、测量与实际预览一致性、
后台准备、独立 EXE 不加载/提取 Skia、GDI 资源释放。这些检查不能替代真实游戏对拍。

待用户后续验证：使用同一字体文件、字号、文字、界面缩放和节点变换，检查字宽、换行、基线、行高、字重、
抗锯齿、描边、阴影、系统字体回退及 BMFont。确认差异后再调整候选参数。
现有高清客户端 PDB 与 DLL 不匹配，KBaseUI 源码未取得；不能用旧 UI 源码直接证明高清 Cocos 的所有细节。

本轮本地验证：FreeType/GDI 路由与资源生命周期 2866 项、`native` 的 GPU 准备/即时绘制一致性约 2.34 万项、
独立 EXE 的系统字体/显式 TTF/RichText、文字事实四组回归、普通 GPU 预览及编辑撤销均通过。
发布版大小为 7,979,520 字节（约 7.98 MB / 7.61 MiB），之前内嵌 Skia 的版本为 21,383,680 字节。


## 字体源文件释放（2026-10-27）

FreeType/native 的显式字体统一使用 `FT_New_Memory_Face`，字体字节与 Face 同生命周期，销毁时先释放 Face。
可选 Skia 使用 `sk_data_new_with_copy` / `sk_fontmgr_create_from_data`，不再通过文件路径创建 Typeface。
读取后即关闭原文件，不生成字体磁盘副本，也不改变字号、字库索引或栅格化参数。

`native_text_raster_test.exe` 覆盖中文路径的字体读取、Face 存活期间源文件重命名/替换/删除，
以及随后使用新字号和新字形继续绘制。传入 `--skia` 额外验证外部 Skia 后端（需设置 DLL 路径）。
