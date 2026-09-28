# 阶段 2 进展（五）：slice_exporter 移植（进行中）

日期：2026-09-28
范围：`slice_exporter.py`（1697 行）→ C++。本文件记录**已完成片段**与**剩余子系统**，
避免进度丢失。

---

## 1. 已完成：富文本 runs 解析

`slice_exporter._parse_rich_text_runs` 及其辅助（颜色/字体信息规范化、属性/单值解析、
run 合并、`html.unescape`）已移植为 `src/rich_text_runs.{h,cpp}` + `runs` 子命令。

```cmd
prefab_render runs --input 用例.json          :: 每项 {raw, style} → {runs, unknownEntities}
```

### 1.1 明示边界（不静默降级）

- `html.unescape`：**数字实体**（`&#nn;` / `&#xhh;`）完整实现，含 Python 的非法码点
  （0 / >0x10FFFF / 代理区 → U+FFFD）与 Windows-1252 区间映射；**命名实体**覆盖常见集合。
  未覆盖的命名实体会出现在输出的 `unknownEntities` 中，**由调用方显式处理**。
- 已扫描语料库 23492 个 `cc.Label` + 1193 个 `cc.RichText` 组件：**不含任何 `&...;` 实体**，
  故本边界在现语料上不影响一致性；对拍脚本仍会检查「Python 能解出而 C++ 未覆盖」的缺口。

### 1.2 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 合成用例（color/size/b/i/u/s/font/br、闭合与嵌套、单值属性、实体、非法值） | 22 | 0 失败 |
| 语料 `cc.RichText` 组件 | 400 | 0 失败 |

工具：`tests/rich_runs_parity.py`（runs 结构性相等；实体按「Python 能否解出」判据）。

## 2. 已完成：像素去重签名（SHA-1）

`_rgba_signature` 依赖 `hashlib.sha1`（签名 = `sha1("{w}x{h}|" + RGBA字节)`），
C++ 侧此前只有 SHA-256。已新增 `src/sha1.{h,cpp}`（含 `rgbaSignatureHex`）与 `sig` 子命令：

```cmd
prefab_render sig --rgba 原始RGBA.bin --width W --height H
```

对拍工具 `tests/sig_parity.py`：覆盖 SHA-1 分组填充边界（消息长度 54/55/56/57/63/64/65/
118/119/120/121/127/128/129）与前缀位数组合，**150 例全部一致**。

## 3. 已完成：manifest 骨架字段

`_collect_node_info` 中不依赖文本/精灵导出的部分已移植为 `src/slice_manifest.{h,cpp}` +
`manifest` 子命令：

```cmd
prefab_render manifest <prefab> [--canvas-w N] [--canvas-h N]
```

覆盖：`id` / `name` / `type`（group/layer）/ `kind` / `visible` / `active` /
`effectiveVisible` / `opacity` / `effectiveOpacity` / `blendMode` / `bounds` /
`boundsNoEffects` / `pathIndices` / `stackIndexTopFirst` / `itemIndex` / `allLocked` /
`transform` / `placement` / `components`，以及递归的 `children` 结构。

要点：

- 与切片导出一致，布局用 `cocos_canvas=False`（`prepare_prefab_layout(root, w, h)` 默认值）。
- `round(x, n)` 用「正确舍入到 n 位小数」（`snprintf %.nf`），与 Python 的 `round` 一致；
  `transform` 的 scale/anchor 取 4 位，其余取 3 位。
- `kind` 判定顺序：`sprite`（enabled）→ `richtext`（**不**按 enabled）→ `label`（enabled）
  → `button` → `toggle` → `scrollview` → `children` 非空 → `group` → `node`。
- `type`：有子节点且无 sprite/label/richtext 才是 `group`，否则 `layer`。
- `effectiveOpacity` 沿父链相乘；`effectiveVisible` 需 `> 0.5`。

对拍工具 `tests/slice_skeleton_parity.py`：比较 Python `_collect_node_info` 的骨架字段
（递归逐字段），**40 个 prefab 全部一致**。

## 4. 已完成：文本组件的字体信息

`_collect_font_info` 已移植为 `src/slice_text_info.{h,cpp}` + `src/font_names.{h,cpp}`
（PowerShell 查询）+ `fontinfo` 子命令：

```cmd
prefab_render fontinfo <prefab>
```

- 复用已有的 `resolveFontRefPath`（= `_resolve_font_path`，`_isSystemFontUsed` 为真时返回空）。
- 字体显示名按参考实现的同一条 PowerShell + WPF `GlyphTypeface` 命令读取，按
  `normcase(abspath)` 缓存，超时 8s、非 0 退出或空输出 → 空结果（与参考同语义）。

### 4.1 明示差异：字体名的输出编码

参考实现**未设置** PowerShell 的输出编码，其 stdout 字节随宿主**控制台代码页**漂移
（控制台非 UTF-8 时 Python 按 `utf-8, errors="ignore"` 解码得到乱码）。而控制台代码页是
全局可变状态——本工具的 `main` 会 `SetConsoleOutputCP(UTF-8)`，因此参考实现的字体名结果
还受「是否已运行过本工具」影响。

本实现显式要求子进程以 UTF-8 输出，**结果为真实字体名**。对拍口径因此为：
`localizedName` / `displayName` / `family` / `localizedNameCandidate` 允许「乱码等价」
（Python 的值等于把 C++ 的真值按 GBK 编码后再按 utf-8 忽略解码的结果），并**计数上报**
而非静默通过；其余字段严格要求相等。

### 4.2 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 文本组件字体信息（15 个 prefab） | 365 | 0 失败 |
| 其中属「参考实现代码页乱码」 | 363 | 已显式计数 |

工具：`tests/fontinfo_parity.py`。

## 4b. 已完成：manifest 文本字段与精灵字段

`_collect_label_text_info` / `_collect_rich_text_info`（含 `_collect_outline_info`、
`_collect_shadow_info`）与 `_collect_sprite_info` 已移植；`manifest` 子命令在
`collectSliceSkeleton` 收到 `AssetIndex` 时追加每个节点的 `text` / `sprite` / `tint`：

```cmd
prefab_render manifest <prefab> [--canvas-w N] [--canvas-h N] [--skeleton-only]
```

- 文本字段：`type` / `contents`（richtext 另有 `rawContents` = 原始串、`contents` 为
  `_strip_rich_tags` 结果）/ `position` / `size` / `width` / `height` / `kind` /
  `justification` / `leading` / `tracking` / `*Scale` / `faux*` / `color` / `font` /
  `outline` / `shadow` / `overflow` / `enableWrapText` / `figmaAutoWidth` /
  `inferredFrame`；label 另有 `runs`（单 run 归一化），richtext 有 `segments` 与 `runs`。
- 精灵字段：`spriteFrameUuid` / `resolved`，解析成功时还有 `atlasPath` / `texturePath` /
  `spriteName` / `rawTextureUuid` / `spriteType` / `fillType` / `fillStart` / `fillRange` /
  `fillCenter`（原样透传）/ `flipX` / `flipY` / `borders` / `sourceRect` / `rawSize`；
  节点另有 `tint`。**不含** `exportFile`（除骨架已有的 null）、`slice9`、去重字段——
  它们需要落盘，属后续导出子系统。
- `--skeleton-only` 只出骨架字段（不做字体查询与精灵解析），骨架对拍脚本走此开关。

### 4b.1 取证：`_first_non_none` 默认值的 `or` 语义

Python 的字段读取普遍写作 `int(_first_non_none(comp, K1, K2, default=D) or 0)`：键**缺失**时
用 `D`，键**存在**时 `value or 0`。两者在 `D=0` 时等价，但对齐字段的
`default=1`（`_verticalAlign`）会因「键存在且值为 0」而分叉：Python 得 0（`left/top`），
若实现成 `value or 1` 则错得 1（`center`）。首轮 40 例对拍即因此暴露 6 例
`justification.vertical` 不一致；修正见 `src/py_semantics.h` 的 `intFieldOr`
（键缺失 → `D`；键存在 → `int(value or 0)`）。

### 4b.2 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 文本/精灵字段（120 个 prefab） | 6047 节点（text 1058、sprite 2143） | 0 失败 |
| 其中字体名属「参考实现代码页乱码」 | 2115 | 已显式计数 |

工具：`tests/nodeinfo_parity.py`（比较 `text`/`sprite`/`tint` 子树；字体名允许乱码等价）。

## 4c. 已完成：精灵 PNG / 九宫格导出、合成图、stale 清理、两个导出入口

`slice_exporter` 的导出子系统已移植为 `src/slice_exporter.{h,cpp}` + `export` / `node-export`
两个子命令：

```cmd
prefab_render export <prefab> --out-dir DIR [--canvas-w N] [--canvas-h N] [--no-sprites]
    [--no-text] [--text-backend NAME] [--sprite-sampler NAME]
prefab_render node-export <prefab> --node ID --out-dir DIR [--mode raw|stretched_9slice]
```

覆盖：`_get_raw_sprite_node_image`（复用已有 `AtlasCache::getSpriteImage`）、
`_export_sprite_image`（RGBA SHA-1 去重 + `_reserve_unique_file_name` 命名）、
`_collect_slice9_payload` / `_export_rendered_slice_asset`（复用 `renderNineSlice`）、
`_render_composite`（复用 `renderPreview`，cocos_canvas=False 视口）、
`_collect_referenced_export_files` / `_cleanup_stale_png_files` /
`_cleanup_stale_slice9_png_files`，以及 `export_prefab_slices` 的 manifest.json /
warnings.json 组装（含 `_utc_timestamp`）。单节点导出含 `_normalize_node_export_mode`、
`_map_static_nodes_by_id`、`_collect_node_export_entries`、
`_node_export_directory_name` / `_resolve_node_export_output_dir` /
`_clear_node_export_output_dir`。

### 4c.1 明示边界（不静默降级）

- `_build_slice_piece_specs` / `_export_slice_piece_assets` / `_clamp_slice_borders`
  在参考实现中**无任何调用点**（九宫格 pieces 特性未启用），故未移植；现网 slice9 只产出
  `renderedFile`。
- `show_wireframe` / `show_names` 属 GUI 预览绘制，未移植；`export` 收到即报错而非静默忽略。
- 图片写盘失败：参考实现在 `img.save` 失败时会抛异常；本实现记为
  `exportSkippedReason="sprite-save-failed"` 并计数（不静默）。

### 4c.2 取证：`fs::path(std::string)` 的中文路径陷阱

`std::filesystem::path` 由 `std::string` 构造时按 Windows 本地 ANSI 代码页解释，UTF-8 的
中文路径会被误读（建出乱码目录、写入 ENOENT）。全项目统一走 `u8path()`（本文件内封装为
`P()` / `absNativePath()`），`create_directories` 也必须传 `fs::path` 而非 `std::string`。
另：`os.path.join` 在 Windows 产出反斜杠，故 `fontPath`/`atlasPath`/`texturePath` 输出前
统一为本地分隔符（`nativePathSlashes`）。

### 4c.3 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 切片导出（manifest/warnings/精灵与九宫格 PNG 逐像素） | 20 个 prefab、229 个 PNG | 0 失败 |
| 合成图 | 20 例 | 17 例 0 残差；3 例文字栅格残差（diff_px 531~41074） |
| 单节点导出（raw / stretched_9slice） | 20 个 prefab、50 项 | 0 失败 |

工具：`tests/slice_export_parity.py`、`tests/node_export_parity.py`。合成图残差属渲染器
口径既有残差（与 PNG 二期同源），按报告不判定。

## 5. `slice_exporter` 移植完成度

`slice_exporter.py`（1697 行）已全部移植完毕：

| 项 | 状态 | 位置 |
|---|---|---|
| 富文本 runs 解析 | 已完成 | 第 1 节 |
| 像素去重签名（SHA-1） | 已完成 | 第 2 节 |
| manifest 骨架字段 | 已完成 | 第 3 节 |
| 字体显示名 | 已完成 | 第 4 节 |
| manifest 文本字段与精灵字段 | 已完成 | 第 4b 节 |
| 精灵 PNG / 九宫格导出、合成图、stale 清理、两个导出入口 | 已完成 | 第 4c 节 |
| `_build_slice_piece_specs` / `_export_slice_piece_assets` / `_clamp_slice_borders` | 参考实现中无调用点，未移植 | 第 4c.1 节 |
| `show_wireframe` / `show_names`（GUI 预览绘制） | 未移植，请求即报错 | 第 4c.1 节 |

## 3. 后续

阶段 2 另有 `cocos_clipboard`（属阶段 3 平台层）与 `screenshot_search` 的 OCR。