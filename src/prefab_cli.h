#pragma once
// prefab_cli.h — Cocos Creator 2.4.9 prefab 读写 CLI 公共定义
#include "third_party/nlohmann/json.hpp"
#include <filesystem>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <limits>

namespace fs = std::filesystem;
using nlohmann::ordered_json;

// ---------------- 命令行参数 ----------------
struct Args {
    std::vector<std::string> pos;                              // 子命令 + 位置参数
    std::vector<std::pair<std::string, std::string>> opts;     // --key value / --key=value
    std::set<std::string> flags;                               // 无值开关 --force 等
    bool has(const std::string& k) const { return flags.count(k) > 0; }
    bool optPresent(const std::string& k) const;             // --key 是否出现（值可为空）
    std::string get(const std::string& k, const std::string& def = "") const;
    std::vector<std::string> getAll(const std::string& k) const; // 同名多次出现（--set）
};
Args parseArgs(const std::vector<std::string>& argv);
bool parseIntStrict(const std::string& s, int& out, int minValue = std::numeric_limits<int>::min(),
                    int maxValue = std::numeric_limits<int>::max());
bool parseSizeStrict(const std::string& s, size_t& out, size_t maxValue);

// ---------------- 输出（UTF-8 JSON）----------------
void printJson(const ordered_json& j, bool pretty = false);
void printErr(const std::string& msg);

// ---------------- 文件/路径工具 ----------------
fs::path u8path(const std::string& s);                 // UTF-8 字符串 → fs::path（Windows 转宽字符）
bool readFileBin(const fs::path& p, std::string& out, std::string& err);
bool writeFileBin(const fs::path& p, const std::string& data, std::string& err);
bool writeFileAtomic(const fs::path& p, const std::string& data, std::string& err);
std::string genFileId();                               // 22 位 base64（Creator fileId 格式）
std::string genCreatorUuid();                          // Creator 压缩的 v4 UUID
std::string defaultRoot();                             // 可写白名单根目录（环境变量 PREFAB_CLI_ROOT 可覆盖）
// 用户级数据目录（%LOCALAPPDATA%\PrefabPreview；依次回退 APPDATA/TEMP，都取不到返回空串）。
// 缓存与界面状态文件的落点，保证 exe 旁边不产生任何自动文件。
std::string userDataDir();
bool underRoot(const fs::path& p, const std::string& root);
fs::path resolvePrefabPath(const std::string& raw);

namespace pr {
// Finds the HD Creator project owning a path, including a destination that does not yet exist.
std::string hdProjectRoot(const std::string& path);
bool decodeDxTableText(std::string& bytes, std::string& error);
bool readDxTableText(const fs::path& file, std::string& text, std::string& error);
std::string hdProductUiRoot(const std::string& projectRoot);
}

// ---------------- Prefab 文档模型 ----------------
struct PrefabDoc {
    fs::path path;
    ordered_json arr;          // JSON 数组，下标即 __id__
    bool crlf = false;         // 原文件换行风格
    std::string load(const fs::path& p);   // 成功返回 ""
    // 从已读入的字节解析（供调用方一次性读取、避免二次读盘与二次解析）；成功返回 ""
    std::string loadBytes(const std::string& raw, const fs::path& p);
    std::string serialize() const;
    std::string save();                    // 成功返回 ""
};

bool isNode(const ordered_json& o);
bool isComponent(const ordered_json& o);
int  refId(const ordered_json& v);                     // {"__id__":n} → n，否则 -1
ordered_json mkRef(int id);
std::vector<int> childIds(const ordered_json& arr, int nodeId);
std::vector<int> compIds(const ordered_json& arr, int nodeId);
int  rootId(const ordered_json& arr);                  // 根节点 id（元素0 data 指向）
int  parentNodeId(const ordered_json& arr, int nodeId);
int  nodeOfComponent(const ordered_json& arr, int compId);
int  findNodeByPath(const ordered_json& arr, const std::string& path);  // "A/B/C" → id，-1 未找到
std::string nodePath(const ordered_json& arr, int nodeId);              // id → "A/B/C"
std::string nodeLabelText(const ordered_json& arr, int nodeId);         // cc.Label._string，无则 ""
// 解析 --parent/--node 等：纯数字=ID；否则=节点路径
int  resolveNodeRef(const ordered_json& arr, const std::string& s, std::string& err);
bool validateNodeGraph(const ordered_json& arr, std::string& err);

// 深拷贝/删除支持
std::vector<int> collectSubtree(const ordered_json& arr, int nodeId);   // 节点+组件+PrefabInfo+递归子节点（按此顺序）
void rewriteRefsMap(ordered_json& j, const std::map<int,int>& m, bool nullOutside);
ordered_json compactAndRemap(const ordered_json& arr, const std::vector<int>& keep);

// 保真序列化：2 空格缩进、UTF-8 原样、浮点用 to_chars 最短表示（与 JS 一致）
std::string dumpPrefab(const ordered_json& j);

// 模板
ordered_json nodeTemplate(const std::string& name, int parentId, int prefabInfoId);
ordered_json prefabInfoTemplate(int root, const std::string& fileId);
ordered_json componentTemplate(const std::string& type, int nodeId, std::string& err);

// 属性路径（点分隔，数组段为下标）
std::string setAttrByPath(ordered_json& obj, const std::vector<std::string>& segs,
                          const ordered_json& val, ordered_json& oldOut);
ordered_json parseValueOrString(const std::string& s);  // 先按 JSON 解析，失败则当作字符串

// 写命令公共：加载 + 路径白名单校验（--force 跳过），失败已打印错误
bool loadDocForWrite(const Args& a, PrefabDoc& doc);

// ---------------- 子命令（返回进程退出码）----------------
int cmdTree(const Args& a);
int cmdInfo(const Args& a);
int cmdFind(const Args& a);
int cmdUuid(const Args& a);
int cmdValidate(const Args& a);
int cmdSet(const Args& a);
int cmdDelAttr(const Args& a);
int cmdText(const Args& a);
int cmdAddNode(const Args& a);
int cmdAddComponent(const Args& a);
int cmdRemove(const Args& a);
int cmdMove(const Args& a);
