# 参考图局部复核验收记录

日期：2026-10-22。生产代码提交：7492675（后续提交仅补充测试与本记录）。

## 实现

按本轮需求登记参考图和完整 scope；独立离屏返回同文档坐标的界面/参考图；逐组提交 AI 判断。文字必须具备紧凑四倍最近邻细节图。所有正常完成入口检查独立的 referenceReview 状态；普通读取、全图或过期证据不能替代。判断属于 AI，不是自动像素一致证明。

## 验证结果

- `tests/gui_reference_review.py`：11 个 GUI 场景通过，包括逐像素坐标验证、MCP 双图片实际传输、全部完成入口、显隐/透明度隔离、参考图及父级变换、撤销重做、资源刷新、文字细节、多参考图身份。
- `tests/reference_review_state_test.cpp`：跨文档隔离、未知/非零判断、连续未解决结果、资源失效、轮次清理通过。
- `tests/gui_ai_verification.py`：7 个原有 GUI 验收场景通过，普通编辑兼容。
- `tests/gui_reference_review_live.py --tag textdetail`：gpt-6.1-sol / low、原始提示词、同一初始副本独立执行三次，3/3 通过。
- 真实用例是 PanelMatch_3Pop；参考 PNG 不变；正确范例 PanelMatch_3Pop-1768102.prefab 仅在三轮模型结束后供评估器读取。比较所有可见 Sprite/Label/RichText 的实际世界边界，允许等效父子坐标组合，仅容许 1e-4 浮点误差；三轮均无偏差且宿主明确记录完成局部复核。
- 原始业务 prefab、正确范例、参考 PNG 的 SHA256 在测试前后一致。模型仅修改隔离副本的内存文档，结果另存 tests/out 供评估。

本机详细结果：`tests/out/reference_review_live/textdetail/summary.json`；各 run 目录保存脚本、进程日志、完整报告及结果副本。输出目录不纳入 Git。

## 发布产物

已执行 `bash tools/build_gui_imgui.sh release`。

- 路径：`gui_imgui/build/vk_ui_editor.exe`
- 大小：8089088 字节
- SHA256：`c7133dd5d1c7215406e653f34200ac79f90f78b52db41231c79fb1ce3c10b21a`

未发布到共享库。第二项“缩小批量查询输出”未实施，等待用户实际验证第一项后再规划。
