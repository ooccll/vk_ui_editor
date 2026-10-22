# 参考图登记与父子布局前置校验验收

日期：2026-10-22。实现提交：96abf9c；后续提交补充测试和本记录。包含既有游戏界面字体功能，不回退先前代码。

## 修复

1. 登记尝试失败仍保留按文档隔离的 pendingRegistration。成功登记前，直接编辑、property.apply、其他预制修改/剪切和文件写入均被阻断；正常结束入口也不能放行。失败批次不改变文档、revision 或撤销记录。
2. 登记错误提供具体 group/index、节点引用/名称/路径及原因，区分隐藏、无视觉内容、画布外、失效引用、范围不符和间距缺少两端。修正后可在同一轮重新登记。
3. 成功分组返回 layoutNodes。相关位置/尺寸/变换、Widget/Layout/文字编辑前，只认可当前版本和预览状态下实际交付的完整父子布局事实。包括中间父节点和可见子节点；部分页、属性/身份查询、旧收据不能补足未读事实。缺失时整批拒绝并返回 missing，允许续页或单独补读。

## 确定性回归

- gui_reference_prerequisites.py：6场景通过。覆盖用户此次失败序列、登记schema失败、空容器具体错误、所有修改/完成入口、保存和剪切、缺少中间父节点、部分分页、旧页重放、读回后修改、再次修改需刷新、登记收据与失败意图。
- gui_reference_review.py：原有11场景通过。涉及编辑的场景先通过生产 node.query 取得父子布局，不直接设置通过状态。
- gui_query_budget.py：5场景通过，精简/分页仍不绕过参考图复核。
- gui_ai_verification.py：7场景通过，普通编辑兼容。
- ai_editor_commands_test：474项通过；reference_review_state_test：待登记保留、文档隔离、失败后恢复、未知/非零、过期和轮次清理通过。

## 真实模型回归

相同 PanelMatch_3Pop 初始副本和参考 PNG、原始对齐提示词，gpt-6.1-sol / low 独立运行三次。正确范例仅供评估器读取。三轮全部完成局部复核，可见控件世界边界均与 PanelMatch_3Pop-1768102.prefab 一致（仅允许1e-4浮点误差），会话审计无截断。

第一轮实际触发布局未读齐拦截后补读继续；第二轮实际遇到空分组错误后修正登记并完成。没有要求用户回复“继续”来换轮恢复。此结果不意味着模型对任意图像永远精确，工具强制保证的是前置读取与复核流程。

本机详细报告：tests/out/reference_review_live/prereq_guard/summary.json；每个 run 目录含脚本、过程日志、完整报告及内存结果副本。业务 prefab、正确范例和原 PNG 未被修改。

## 交付

已构建 debug 测试版和默认 release：bash tools/build_gui_imgui.sh release。

- gui_imgui/build/vk_ui_editor.exe
- 大小：8202240 字节
- SHA256：bb550211fc705d9fb35d61405640e241ae89c90bf3bba1535dabba74186392c5

未发布到共享库。
