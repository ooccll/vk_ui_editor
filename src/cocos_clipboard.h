#pragma once
// cocos_clipboard.h — Cocos Creator 节点剪贴板桥（对应 cocos_clipboard.py）
//
// 分两层：
//   * 纯逻辑（可全量对拍）：buildNodeSubtreePayload / writeNodeSubtreeBridgePayload
//     及风格化 JSON 的容器替换与编码（replaceSampleJson / encodeLikeSample）。
//   * Win32 平台层：读写剪贴板（sampleCocosClipboard / describeClipboardFormats /
//     copyNodeSubtreeToCocos）。写剪贴板需先由用户在 Cocos Creator 中复制节点以提供
//     Cocos 专有格式样本；无样本时明确报错（与参考实现同语义）。
#include "prefab_cli.h"

namespace pr {

// 对应 cocos_clipboard.ClipboardFormat
struct ClipboardFormat {
    unsigned int fmt = 0;
    std::string name;
    std::string data;          // 原始字节
    std::string text;          // _decode_text
    ordered_json jsonPayload;  // 解析出的 Cocos 对象容器（无则为 null）
    std::string jsonContainerKey;
    bool hasJson = false;
};

// 读取当前剪贴板的所有格式（对应 sample_cocos_clipboard；本函数不缓存）
std::vector<ClipboardFormat> sampleCocosClipboard();

// 对应 describe_clipboard_formats：每格式一行
std::vector<std::string> describeClipboardFormats(const std::vector<ClipboardFormat>& entries);

// 对应 build_node_subtree_payload：prefab 数组 → 可直接粘贴进 Cocos 的对象列表
std::vector<ordered_json> buildNodeSubtreePayload(const std::string& prefabPath,
                                                  const std::string& nodeId);
std::vector<ordered_json> buildNodeSubtreePayloadFromDocument(const ordered_json& document, const std::string& nodeId);

// 对应 get_bridge_runtime_dir / get_bridge_payload_path
std::string bridgeRuntimeDir();
std::string bridgePayloadPath();

// 对应 write_node_subtree_bridge_payload：写入桥接 payload，返回落盘路径
std::string writeNodeSubtreeBridgePayload(const std::string& prefabPath, const std::string& nodeId,
                                          const std::string& nodeName);
std::string writeNodeSubtreeBridgePayload(const std::string& prefabPath, const std::string& nodeId,
                                          const std::string& nodeName, const ordered_json* document);
// Publish an already captured snapshot using the same version-1 bridge envelope.
std::string writeNodeSubtreeBridgePayload(const ordered_json& payload);

// 对应 _replace_sample_json：把样本 JSON 的对象容器替换为 objects，返回紧凑 JSON 文本
std::string replaceSampleJson(const ClipboardFormat& sample,
                              const std::vector<ordered_json>& objects);
// 对应 _encode_like_sample：按样本格式把文本编码为字节
std::string encodeLikeSample(const ClipboardFormat& sample, const std::string& text);

// 对应 copy_node_subtree_to_cocos：成功返回 true 并给出所用格式名
bool copyNodeSubtreeToCocos(const std::string& prefabPath, const std::string& nodeId,
                            std::string& usedFormatName, std::string& err);

} // namespace pr
