# Prefab AI 编辑

左侧“预制列表 / AI编辑”分页共用原来的可调宽度。打开 Prefab、选择需要调整的节点，切换到 AI，选择 kscc、Codex 或 Grok，输入需求并发送。Enter 换行，Ctrl+Enter 发送。

“刷新模型”从本机 CLI 获取模型与支持的推理档位；“CLI 默认（自动）”保留 CLI 自身的默认模型。“连接设置”允许输入原生 exe 路径和模型 ID。工具复用 CLI 的登录状态；登录失败时需先在对应 CLI 完成登录。

## 工作目录和编辑范围

- 工作目录固定为发送时所在分页的**预制列表根目录**，显示在 AI 页中。打开子目录中的 Prefab 不改变该根目录。
- 每轮绑定当时的文档身份、节点选择和工作目录。切换分页或选择其他节点不会改变正在执行的任务。
- 所选节点是操作重点；AI 可按需求调整当前 Prefab 中的相关节点。未选择节点时使用整份 Prefab。
- 同一窗口一次执行一个任务。编辑阶段，目标文档的所有分页暂停手工修改、保存和撤销，仍能浏览、缩放和选择；其他文档可照常编辑。
- AI 修改内存文档并即时刷新画布。每次成功的批量编辑对应一步撤销，整批验证失败不留下部分修改。
- AI 明确结束编辑后立即解锁，由工具显示实际修改的本地摘要，不生成 AI 完成报告。后续连接回收在后台进行，期间可以编辑、保存和撤销；连接释放后可发送下一轮。
- 停止任务后保留已完成修改；检查后手动保存，或使用 Ctrl+Z 撤销。关闭最后一个目标分页会先停止任务，再处理未保存修改。
- 会话按文档、CLI 和工作目录区分，仅在本次工具运行内提供续聊。“新对话”清除当前会话；模型和连接偏好遵守现有状态文件及 `--no-state` 设置。

## 接入结构

GUI 主线程持有文档。后台 CLI 会话只处理 UTF-8 JSON 流，所有编辑请求经实例独立的本机命名管道排队回到主线程。相同 exe 的 `--ai-mcp-stdio --ai-pipe <name> --ai-token <token>` 模式提供 MCP，不创建 GUI。管道验证会话令牌并拒绝远程连接；停止后关闭当轮桥接。

| CLI | 通信协议 | 模型目录 |
|---|---|---|
| kscc | 双向 stream-json | initialize / list_models |
| Codex | app-server stdio | model/list |
| Grok | agent stdio / ACP | 会话模型与配置选项 |

CLI 以隐藏的原生子进程运行，使用 Windows Job Object 管理进程树。任务先尝试协议中断，再终止未退出的子进程。每轮配置临时注入 Prefab 工具，不改写用户的全局 CLI 设置。

kscc 仅加载本次编辑器 MCP；Codex 关闭 shell、使用只读文件沙箱，并仅自动批准编辑器工具。Grok 关闭兼容导入其他客户端 MCP，在发送需求前核验实际工具清单；若仍发现其他 MCP，当前版本会拒绝启动编辑并显示原因，不会自动修改用户配置。

## 编辑工具

| MCP 工具 | 用途 |
|---|---|
| `prefab_get_context` | 读取绑定文档、当前版本及发送时选中节点 |
| `prefab_get_tree` | 读取节点树及稳定对象令牌 |
| `prefab_get_properties` | 读取对象属性、字段类型和校验规则 |
| `prefab_get_component_catalog` | 列出可添加组件 |
| `prefab_search_resources` | 从现有资源目录查找 UUID、图片帧、字体等 |
| `prefab_capture_screenshot` | 返回目标文档最新渲染的 PNG |
| `prefab_apply_operations` | 原子修改属性、数组、节点和组件；最后一批可同时结束编辑 |
| `prefab_finish_editing` | 完成检查后或无需修改时明确结束编辑 |

写请求携带 `documentId`、`expectedRevision`、唯一 `requestId` 和 `operations`。对象引用包含 `id` 和 `token`，同批新建对象可通过 `alias` 引用。版本过期、身份不符和非法字段返回结构化错误；成功请求的重试不会重复执行。具体参数由 `editorToolSchemas()` 提供。

最后一批 `prefab_apply_operations` 设置 `finishEditing: true`，仅在批量提交成功后关闭修改权限并立即解锁。需要修改后检查时，检查结束再调用 `prefab_finish_editing(documentId, expectedRevision)`。结束后文档工具拒绝新操作，已成功请求的重试只返回缓存结果。本地统计排除失败、重放和无变化操作，同一属性的多次修改只计一项。

结束响应已转发给 CLI 后，后台中断后续生成并回收进程；正常完成与用户取消分别记录。不会因连接回收缓慢而继续锁定文档，也不再固定声称修改“尚未保存”。未收到明确结束信号时仍保持原有保护，支持手动停止。

资源搜索复用属性面板的异步资源目录；等待扫描时保持 GUI 响应。截图按目标文档版本刷新，渲染失败不会返回旧图冒充新结果。

## 验证

- `tests/ai_editor_commands_test.cpp`：原子性、身份与版本、去重、结构操作及历史。
- `tests/ai_transport_test.cpp`：中文路径、行分包、stderr、进程树、MCP、鉴权及取消。
- `tests/ai_session_test.cpp`：CLI 协议夹具与模型会话。
- `tests/ai_editor_live_test.cpp`：真实模型两轮修改文字、位置及子节点，核对源文件未写入及撤销/重做。
- `python tests/ai_codex_probe.py --boundaries`：Codex 实际 MCP 清单及文件操作边界。
- `python tests/gui_ai_panel.py`：分页、编辑锁、跨文档、资源、截图、停止与保存。

真实模型验收使用隔离测试 Prefab，检查两轮工具调用和保存前源文件不变。模型能否使用取决于本机 CLI 的登录状态、模型权限和后端可用性；故障会显示在 AI 操作记录中。
