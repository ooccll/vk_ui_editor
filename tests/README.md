# tests/ — 开发期验证与对拍

本目录只放开发期脚本，不进入产品构建。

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
- 不覆盖参考集；参考 PNG 只读。
- 指标：`rgba_exact`、可见并集的 RGB MAE、差异像素数与差异包围盒等；
  blank 匹配与可见内容匹配分开计数。

判定口径：这里的「与引擎一致」是**事实记录**，不是自动通过/不通过结论；
是否可接受由调用方判断。
