#include "editor_commands.h"
#include "editor_capabilities.h"
#include "ai_property_info.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace prefab_ai {
namespace {
struct CommandError : std::runtime_error {
    std::string code;
    ordered_json details;
    CommandError(std::string code, std::string message, ordered_json details = ordered_json()) : std::runtime_error(message), code(std::move(code)), details(std::move(details)) {}
};
void require(bool condition, const std::string& code, const std::string& message) {
    if (!condition) throw CommandError(code, message);
}
std::string stringField(const ordered_json& object, const char* key) {
    require(object.contains(key) && object[key].is_string(), "invalid_arguments", std::string("缺少字符串字段：") + key);
    return object[key].get<std::string>();
}
uint64_t unsignedField(const ordered_json& object, const char* key) {
    require(object.contains(key) && (object[key].is_number_unsigned() ||
        (object[key].is_number_integer() && object[key].get<int64_t>() >= 0)), "invalid_arguments", std::string("需要非负整数：") + key);
    return object[key].get<uint64_t>();
}
std::string escaped(std::string value) {
    std::string result;
    for (char c : value) result += c == '~' ? "~0" : c == '/' ? "~1" : std::string(1, c);
    return result;
}
ordered_json reference(const inspector::EditDocument& document, int id) {
    return {{"id", id}, {"token", document.objectToken(id)}};
}
int resolve(const inspector::EditDocument& document, const ordered_json& ref,
            const std::map<std::string, int>* aliases = nullptr) {
    require(ref.is_object(), "invalid_arguments", "对象引用必须为 {id,token} 或本批次 {alias}");
    int id = -1;
    if (ref.contains("alias")) {
        const auto alias = stringField(ref, "alias");
        require(aliases && aliases->count(alias), "invalid_reference", "本批次对象别名不存在：" + alias);
        id = aliases->at(alias);
    } else {
        const auto value = unsignedField(ref, "id");
        require(value <= uint64_t(std::numeric_limits<int>::max()), "invalid_reference", "对象编号超出范围");
        id = int(value);
        require(unsignedField(ref, "token") != 0 && document.objectToken(id) == unsignedField(ref, "token"),
            "stale_object", "对象令牌已失效，请重新读取节点或属性");
    }
    require(document.validObject(id), "invalid_reference", "对象不存在或已被删除");
    return id;
}
ordered_json objectSummary(const inspector::EditDocument& document, int id) {
    auto result = reference(document, id);
    const auto& object = document.doc.arr[id];
    result["type"] = inspector::objectType(object);
    result["name"] = object.value("_name", "");
    if (isNode(object)) {
        result["path"] = nodePath(document.doc.arr, id);
        result["parent"] = parentNodeId(document.doc.arr, id);
        result["components"] = ordered_json::array();
        for (int component : compIds(document.doc.arr, id)) if (document.validObject(component))
            result["components"].push_back({{"id", component}, {"token", document.objectToken(component)},
                {"type", inspector::objectType(document.doc.arr[component])}});
    }
    return result;
}

// Compare the staged batch with the live document before committing it. This
// includes implicit edits (aliases, widget linkage, parent/component arrays).
ordered_json batchChanges(const inspector::EditDocument& before, const inspector::EditDocument& after) {
    ordered_json changes = ordered_json::array();
    auto describe = [](const inspector::EditDocument& document, int id) {
        const auto& value = document.doc.arr[id];
        int node = isNode(value) ? id : -1;
        if (node < 0 && value.contains("node") && value["node"].is_object()) node = value["node"].value("__id__", -1);
        if (!document.validObject(node) || !isNode(document.doc.arr[node])) node = -1;
        return ordered_json{{"id", id}, {"token", document.objectToken(id)}, {"type", inspector::objectType(value)},
            {"nodeId", node}, {"nodeToken", document.objectToken(node)},
            {"nodePath", node >= 0 ? nodePath(document.doc.arr, node) : std::string("内部对象 #") + std::to_string(id)}};
    };
    for (int id = 0; id < int(std::max(before.doc.arr.size(), after.doc.arr.size())); ++id) {
        const bool oldValid = before.validObject(id), newValid = after.validObject(id);
        const bool same = oldValid && newValid && before.objectToken(id) == after.objectToken(id);
        if (oldValid && !same) {
            auto row = describe(before, id); row["kind"] = "removed";
            changes.push_back(std::move(row));
        }
        if (newValid && !same) {
            auto row = describe(after, id); row["kind"] = "added";
            changes.push_back(std::move(row));
        }
        if (!same || before.doc.arr[id] == after.doc.arr[id]) continue;
        const auto& oldValue = before.doc.arr[id]; const auto& newValue = after.doc.arr[id];
        std::set<std::string> keys;
        for (auto it = oldValue.begin(); it != oldValue.end(); ++it) keys.insert(it.key());
        for (auto it = newValue.begin(); it != newValue.end(); ++it) keys.insert(it.key());
        for (const auto& key : keys) {
            const bool oldHas = oldValue.contains(key), newHas = newValue.contains(key);
            if (oldHas && newHas && oldValue[key] == newValue[key]) continue;
            auto row = describe(after, id); row["kind"] = "property"; row["property"] = "/" + escaped(key);
            row["beforePresent"] = oldHas; row["afterPresent"] = newHas;
            row["before"] = oldHas ? oldValue[key] : ordered_json();
            row["after"] = newHas ? newValue[key] : ordered_json();
            row["beforeNodePath"] = describe(before, id)["nodePath"];
            changes.push_back(std::move(row));
        }
    }
    return changes;
}
uint64_t tokenField(const ordered_json& value) {
    if (!value.is_object() || !value.contains("token")) return 0;
    const auto& token = value["token"];
    if (token.is_number_unsigned()) return token.get<uint64_t>();
    if (token.is_number_integer()) return static_cast<uint64_t>(token.get<int64_t>());
    // AI 客户端可能把 token 变成 double 或字符串，按精确可表示范围接受。
    if (token.is_number_float()) {
        const auto number = token.get<double>();
        return number >= 0 && number <= 9007199254740991.0 ? static_cast<uint64_t>(number) : 0;
    }
    if (token.is_string()) {
        const auto text = token.get<std::string>();
        try {
            size_t used = 0;
            const auto parsed = std::stoull(text, &used, 10);
            return used == text.size() ? parsed : 0;
        } catch (const std::exception&) { return 0; }
    }
    return 0;
}
ordered_json referenceNodeList(const std::function<ordered_json(const std::string&)>& provider, const std::string& documentId) {
    if (!provider) return ordered_json::array();
    auto list = provider(documentId);
    return list.is_array() ? list : ordered_json::array();
}
const ordered_json* findReferenceNode(const ordered_json& list, int id) {
    for (const auto& entry : list)
        if (entry.is_object() && entry.value("id", 0) == id) return &entry;
    return nullptr;
}
ordered_json referenceNodeSummary(const ordered_json& node) {
    ordered_json result = ordered_json::object();
    for (const char* key : {"id", "token", "parent", "parentToken", "name", "path",
                            "imageWidth", "imageHeight", "x", "y", "width", "height", "opacity", "visible"})
        if (node.contains(key)) result[key] = node[key];
    result["type"] = "ReferenceImageNode";
    result["kind"] = "referenceImage";
    result["readOnly"] = true;
    return result;
}
inspector::Property checkedProperty(const inspector::EditDocument& document, int id, const std::string& path) {
    ordered_json::json_pointer pointer(path);
    require(!path.empty(), "invalid_property", "不允许替换整个对象");
    while (!pointer.parent_pointer().empty()) pointer = pointer.parent_pointer();
    const auto key = pointer.back();
    const auto property = document.describeProperty(id, key);
    bool known = key == "_name" || key == "_active" || key == "_enabled";
    for (const auto& candidate : document.listProperties(id))
        known |= candidate.key == property.key;
    require(known && !property.readOnly, "invalid_property", "属性不存在或只读，请使用 get_properties 返回的路径");
    return property;
}
ordered_json objectSchema(ordered_json properties = ordered_json::object(), ordered_json required = ordered_json::array()) {
    return {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}, {"additionalProperties", false}};
}
namespace fs = std::filesystem;
struct BoundScript { std::string path; int node = -1; };
int refId(const ordered_json& value) {
    return value.is_object() && value.contains("__id__") && value["__id__"].is_number_integer() ? value["__id__"].get<int>() : -1;
}
std::string scriptKey(std::string value) {
    std::replace(value.begin(), value.end(), '/', '\\');
#ifdef _WIN32
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return value;
}
std::vector<BoundScript> boundScripts(const inspector::EditDocument& document) {
    std::vector<BoundScript> result; std::set<std::string> seen;
    for (const auto& object : document.doc.arr) if (object.is_object() && object.value("__type__", "") == "cc.LuaBind") {
        const auto path = object.value("scriptPath", std::string());
        const int node = refId(object.value("node", ordered_json()));
        if (!path.empty() && seen.insert(scriptKey(path)).second) result.push_back({path, node});
    }
    return result;
}
bool samePathPart(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
    return a == b;
#endif
}
bool pathWithin(const fs::path& root, const fs::path& target) {
    auto a = root.begin(), b = target.begin();
    for (; a != root.end(); ++a, ++b) if (b == target.end() || !samePathPart(*a, *b)) return false;
    return b != target.end();
}

// Only locate the product-owned guide on demand. The native CLI follows its
// current instructions off the GUI thread, including status/cache handling.
ordered_json locateUiQuery(const fs::path& target) {
    ordered_json result = {{"ok", true}, {"available", false}};
    auto unavailable = [&](const char* reason) {
        result["reason"] = reason;
        return result;
    };
    if (target.empty()) return unavailable("没有目标工程目录");
    std::error_code ec;
    auto project = fs::absolute(target, ec).lexically_normal();
    if (ec) return unavailable("无法定位目标工程");
    for (; !project.empty() && project != project.root_path(); project = project.parent_path()) {
        if (fs::is_regular_file(project / "project.json", ec) && fs::is_directory(project / "assets" / "Prefab", ec)) break;
        if (samePathPart(project.parent_path().filename(), "CocosCreator"))
            return unavailable("目标工程缺少 project.json 或 assets/Prefab");
    }
    if (project.empty() || project == project.root_path()) return unavailable("未找到目标 Creator 工程");
    std::string bytes, error;
    if (!readFileBin(project / "project.json", bytes, error)) return unavailable("无法读取目标工程 project.json");
    const auto profile = ordered_json::parse(bytes, nullptr, false);
    if (!profile.is_object() || !profile.contains("version") || profile["version"] != "2.4.9")
        return unavailable("无法确认 Creator 工程版本为 2.4.9");
    const bool dx = profile.contains("ui_solution") && profile["ui_solution"] == "hd";
    if (!dx && profile.contains("ui_solution") && profile["ui_solution"] != "vk")
        return unavailable("无法识别目标工程 ui_solution");
    result["project"] = dx ? "DX" : "VK";
    if (!dx) result["platform"] = "MUI";

    // Do not stop at tools/项目大脑 or walk above the product into another checkout.
    const auto creator = project.parent_path(), tools = creator.parent_path();
    auto product = tools.parent_path();
    if (!samePathPart(creator.filename(), "CocosCreator") || !samePathPart(tools.filename(), dx ? "Tools" : "tools") ||
        (dx && !samePathPart(product.filename(), "JX3Client")))
        return unavailable("无法确认目标工程所属的产品根目录");
    if (dx) product = product.parent_path();
    product = fs::canonical(product, ec);
    if (ec || product == product.root_path()) return unavailable("目标产品根目录不可用");
    const auto entry = (product / u8path("项目大脑/项目智能体/实习生/UI查询/SKILL.md")).lexically_normal();
    if (!fs::is_regular_file(entry, ec)) return unavailable("目标产品缺少 UI 查询入口或无法访问");
    const auto actual = fs::canonical(entry, ec);
    if (ec || !pathWithin(product, actual)) return unavailable("无法确认 UI 查询入口属于目标产品");
    result["available"] = true;
    result["skillPath"] = entry.u8string();
    result["workingDirectory"] = entry.parent_path().u8string();
    return result;
}

bool validUtf8Text(const std::string& bytes) {
    size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i++]);
        if (c < 0x80) { if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n') || c == 0x7f) return false; continue; }
        unsigned count = 0, value = 0, minimum = 0;
        if (c >= 0xc2 && c <= 0xdf) { count = 1; value = c & 31; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { count = 2; value = c & 15; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { count = 3; value = c & 7; minimum = 0x10000; }
        else return false;
        if (i + count > bytes.size()) return false;
        while (count--) { const auto next = static_cast<unsigned char>(bytes[i++]); if ((next & 0xc0) != 0x80) return false; value = (value << 6) | (next & 63); }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    }
    return true;
}
void requireRelativeScriptPath(const std::string& path) {
    const auto relative = fs::u8path(path);
    require(!path.empty() && !relative.is_absolute() && !relative.has_root_path() && path.find(':') == std::string::npos,
            "script_resource_denied", "脚本路径必须是绑定 Lua 目录内的相对路径");
    for (const auto& part : relative) require(part != fs::path(".."), "script_resource_denied", "脚本路径不能越过绑定 Lua 目录");
}
fs::path resolveBoundScript(const std::string& cwd, const std::string& scriptPath) {
    requireRelativeScriptPath(scriptPath);
    const auto relative = fs::u8path(scriptPath); std::error_code error;
    auto cursor = fs::absolute(fs::u8path(cwd), error).lexically_normal();
    require(!error && fs::is_directory(cursor, error), "script_resource_denied", "当前 Prefab 根目录不可用");
    for (int depth = 0; depth < 10 && !cursor.empty(); ++depth) {
        const std::array<fs::path, 3> bases = {cursor / "client" / "mui", cursor / "client", cursor};
        for (const auto& base : bases) {
            const auto rootCandidate = base / "Lua";
            error.clear();
            if (!fs::is_directory(rootCandidate, error)) continue;
            error.clear();
            const auto root = fs::canonical(rootCandidate, error);
            if (error) continue;
            const auto first = relative.begin();
            const auto candidate = ((first != relative.end() && samePathPart(*first, fs::path("Lua"))) ? base / relative : root / relative).lexically_normal();
            error.clear();
            if (!pathWithin(root, candidate) || !fs::is_regular_file(candidate, error)) continue;
            error.clear();
            const auto actual = fs::canonical(candidate, error);
            if (!error && pathWithin(root, actual)) return actual;
        }
        const auto parent = cursor.parent_path(); if (parent == cursor) break; cursor = parent;
    }
    throw CommandError("script_resource_denied", "找不到当前 Prefab 绑定脚本，或脚本越过允许的 Lua 目录");
}
std::string readBoundScript(const std::string& cwd, const std::string& scriptPath) {
    const auto path = resolveBoundScript(cwd, scriptPath); std::error_code error;
    const auto size = fs::file_size(path, error);
    require(!error && size <= 256 * 1024, "script_resource_denied", "绑定脚本必须是 256 KiB 以内的普通文件");
    std::ifstream file(path, std::ios::binary); require(file.good(), "script_resource_denied", "无法读取绑定脚本");
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    require(validUtf8Text(text), "script_resource_denied", "绑定脚本必须是 UTF-8 文本");
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
    return text;
}
std::string shortenLine(const std::string& line) { return line.size() <= 2000 ? line : line.substr(0, 2000) + "…"; }
ordered_json boundScriptInfo(const inspector::EditDocument& document, const std::vector<BoundScript>& scripts) {
    ordered_json result = ordered_json::array();
    for (const auto& script : scripts) {
        ordered_json item = {{"scriptPath", script.path}};
        if (document.validObject(script.node)) { item["node"] = reference(document, script.node); item["nodePath"] = nodePath(document.doc.arr, script.node); }
        result.push_back(std::move(item));
    }
    return result;
}
ordered_json searchBoundScripts(const inspector::EditDocument& document, const std::string& cwd, const ordered_json& args) {
    const auto query = stringField(args, "query");
    require(!query.empty() && query.size() <= 256, "invalid_arguments", "query 必须为 1 到 256 字节的字符串");
    require(!args.contains("contextLines") || args["contextLines"].is_number_integer(), "invalid_arguments", "contextLines 必须是整数");
    require(!args.contains("maxMatches") || args["maxMatches"].is_number_integer(), "invalid_arguments", "maxMatches 必须是整数");
    const int contextLines = args.value("contextLines", 2), maxMatches = args.value("maxMatches", 50);
    require(contextLines >= 0 && contextLines <= 4, "invalid_arguments", "contextLines 必须在 0 到 4 之间");
    require(maxMatches >= 1 && maxMatches <= 100, "invalid_arguments", "maxMatches 必须在 1 到 100 之间");
    const auto all = boundScripts(document); std::vector<BoundScript> targets;
    if (args.contains("scriptPath")) {
        const auto requested = stringField(args, "scriptPath");
        const auto found = std::find_if(all.begin(), all.end(), [&](const BoundScript& script) { return scriptKey(script.path) == scriptKey(requested); });
        require(found != all.end(), "script_not_bound", "scriptPath 不是当前 Prefab 的绑定脚本"); targets.push_back(*found);
    } else targets = all;
    ordered_json result = {{"ok", true}, {"query", query}, {"searchedScripts", ordered_json::array()}, {"scripts", ordered_json::array()}, {"matchCount", 0}};
    for (const auto& script : targets) {
        const auto text = readBoundScript(cwd, script.path); std::vector<std::string> lines; std::istringstream input(text); std::string line;
        while (std::getline(input, line)) { if (!line.empty() && line.back() == '\r') line.pop_back(); lines.push_back(line); }
        result["searchedScripts"].push_back(script.path); ordered_json item = {{"scriptPath", script.path}, {"matches", ordered_json::array()}};
        for (size_t lineIndex = 0; lineIndex < lines.size() && result["matchCount"].get<int>() < maxMatches; ++lineIndex) {
            if (lines[lineIndex].find(query) == std::string::npos) continue;
            ordered_json match = {{"line", lineIndex + 1}, {"text", shortenLine(lines[lineIndex])}, {"before", ordered_json::array()}, {"after", ordered_json::array()}};
            const size_t first = lineIndex > size_t(contextLines) ? lineIndex - size_t(contextLines) : 0;
            for (size_t i = first; i < lineIndex; ++i) match["before"].push_back(shortenLine(lines[i]));
            for (size_t i = lineIndex + 1; i < lines.size() && i <= lineIndex + size_t(contextLines); ++i) match["after"].push_back(shortenLine(lines[i]));
            item["matches"].push_back(std::move(match)); result["matchCount"] = result["matchCount"].get<int>() + 1;
        }
        if (!item["matches"].empty()) result["scripts"].push_back(std::move(item));
    }
    return result;
}
}

ordered_json editorToolSchemas() {
    const ordered_json text = {{"type", "string"}}, integer = {{"type", "integer"}, {"minimum", 0}};
    const auto ref = objectSchema({{"id", integer}, {"token", integer}}, {"id", "token"});
    const ordered_json mutationRef = {{"oneOf", {ref, objectSchema({{"alias", text}}, {"alias"})}}};
    auto operation = [&](const char* name, ordered_json fields, ordered_json required) {
        fields["op"] = {{"type", "string"}, {"enum", {name}}}; required.push_back("op");
        return objectSchema(std::move(fields), std::move(required));
    };
    auto alternatives = ordered_json::array();
    auto propertyOperation = operation("set_property", {{"object", mutationRef}, {"path", text}, {"value", ordered_json::object()}}, {"object", "path", "value"});
    propertyOperation["properties"]["op"]["enum"].push_back("setProperty");
    propertyOperation["description"] = "Set a property using object, path and value. Always generate op=set_property; setProperty is accepted only as a compatibility alias with identical parameters.";
    alternatives.push_back(std::move(propertyOperation));
    alternatives.push_back(operation("set_resource", {{"object", mutationRef}, {"path", text}, {"uuid", {{"type", {"string", "null"}}}}}, {"object", "path", "uuid"}));
    alternatives.push_back(operation("array_add", {{"object", mutationRef}, {"path", text}, {"elementType", text}}, {"object", "path", "elementType"}));
    alternatives.push_back(operation("array_remove", {{"object", mutationRef}, {"path", text}, {"index", integer}}, {"object", "path", "index"}));
    alternatives.push_back(operation("create_node", {{"parent", mutationRef}, {"name", text}, {"alias", text}}, {"parent"}));
    alternatives.push_back(operation("duplicate_node", {{"node", mutationRef}, {"alias", text}}, {"node"}));
    alternatives.push_back(operation("delete_node", {{"node", mutationRef}}, {"node"}));
    alternatives.push_back(operation("move_node", {{"node", mutationRef}, {"target", mutationRef},
        {"placement", {{"type", "string"}, {"enum", {"before", "after", "child"}}}}}, {"node", "target", "placement"}));
    alternatives.push_back(operation("add_component", {{"node", mutationRef}, {"type", text}, {"alias", text}}, {"node", "type"}));
    alternatives.push_back(operation("remove_component", {{"node", mutationRef}, {"component", mutationRef}}, {"node", "component"}));
    auto tools = ordered_json::array();
    auto add = [&](const char* name, const char* description, ordered_json schema) {
        schema["properties"]["turnId"] = {{"type", "string"}, {"description", "Copy turnId from the current prefab_get_context result; required for every other tool in a configured turn."}};
        const std::string tool = name;
        if (tool == "prefab_execute_command" || tool == "prefab_apply_operations" || tool == "prefab_finish_editing") {
            schema["properties"]["documentId"] = {{"type", "string"}, {"minLength", 1},
                {"description", "Target Prefab identity at the top level, outside parameters. Required for document-scoped calls, including reads/views. Omission is accepted only when exactly one document is bound, loaded, unchanged in identity and not finished, and no workspaceId is supplied; otherwise provide an explicit ID from context or document listing. Never use null or an empty string."}};
            auto& required = schema["required"];
            required.erase(std::remove(required.begin(), required.end(), ordered_json("documentId")), required.end());
        }
        tools.push_back({{"name", name}, {"description", description}, {"inputSchema", std::move(schema)}});
    };
    add("prefab_list_documents", "List Prefab documents currently bound to this turn and documents known by the host. Use documentId from the result for cross-Prefab reads and edits.",
        objectSchema());
    add("prefab_open_document", "Open a Prefab only by passing an exact path previously returned by prefab_search_resources with type=cc.Prefab. Never guess or concatenate directory names. Opening may be asynchronous; keep the returned requestId and call prefab_wait_document.",
        objectSchema({{"path", text}, {"documentId", text}}, {"path"}));
    add("prefab_wait_document", "Wait for an asynchronous Prefab open request. The host waits locally without blocking the UI (default 10000 ms, max 30000); timeoutMs=0 polls immediately. Returns ready or failed when known, otherwise pending at the deadline. Reuse requestId; do not open duplicate pages.",
        objectSchema({{"requestId", text}, {"timeoutMs", {{"type", "integer"}, {"minimum", 0}, {"maximum", 30000}, {"default", 10000}}}}, {"requestId"}));
    add("prefab_get_context", "Read the bound in-memory prefab, revision and selected nodes. Pass documentId to inspect another open Prefab. Selection is context, not a hard edit boundary. Selected temporary reference-image nodes are returned with kind=referenceImage and negative ids. Never edit the prefab file directly; use apply_operations.", objectSchema({{"documentId", text}}));
    add("prefab_locate_ui_query", "Locate the target product's read-only UI query skill for design examples, assets and behavior. Pass documentId for a bound document or omit for the current workspace. Read skillPath and follow it in workingDirectory using native tools. If unavailable, continue with local editor tools.", objectSchema({{"documentId", text}}));
    add("prefab_get_tree", "Read nodes, component IDs and stable tokens from the in-memory tree. Omit root for the prefab root; depth defaults to 8 (max 64). Temporary reference-image nodes (negative ids, kind=referenceImage, readOnly) are listed alongside document nodes; pass their id/token to read their properties or image.", objectSchema({{"documentId", text}, {"root", ref}, {"depth", {{"type", "integer"}, {"minimum", 0}, {"maximum", 64}}}}));
    add("prefab_get_properties", "Read editable property paths, values, types and constraints. Include the object id and token from get_tree or the references returned by this tool. references lists valid objects referenced by property values, including Lua variables and tables. Query those objects to edit their exposed properties. positionControl describes the owning node and per-axis Layout/Widget controllers, including when querying a Label or other component. Inspect it before answering position questions or editing. Synthetic /@position, /@scale, /@rotation use {x,y,z}. For reference-image nodes it returns read-only metadata such as the source path and image size.", objectSchema({{"documentId", text}, {"object", ref}}, {"object"}));
    add("prefab_get_component_catalog", "List component types that can be added, their categories and defaults.", objectSchema());
    add("prefab_search_resources", "Search project assets to obtain valid UUIDs or exact file paths. To open an unopened Prefab, this tool must be called first with type=cc.Prefab; pass the returned items[].path unchanged to prefab_open_document. If loading=true, wait and retry. Resource types use Cocos names, e.g. cc.Prefab and cc.SpriteFrame.", objectSchema({{"documentId", text}, {"query", text}, {"type", text}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}}}}, {"query"}));
    add("prefab_capture_screenshot", "Capture the latest rendered preview of the bound prefab as a standard MCP image content block. Use this early for visual questions about visible colors, buttons, labels, positions or layout; combine it with the tree and properties when identifying a node.", objectSchema({{"documentId", text}}));
    add("prefab_capture_node_screenshot", "Capture the rendered pixels of one node as a cropped standard MCP PNG image. Large rendered areas may be returned as a bounded overview with sent-size metadata. Supports any visible renderable node, including temporary reference-image nodes whose id/token come from get_tree, and is read-only.",
        objectSchema({{"documentId", text}, {"object", ref}, {"scale", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 4.0}}}}, {"object"}));
    const ordered_json sample = objectSchema({{"x", {{"type", "number"}, {"minimum", 0.0}, {"maximum", 1.0}}},
                                                {"y", {{"type", "number"}, {"minimum", 0.0}, {"maximum", 1.0}}}}, {"x", "y"});
    const ordered_json region = objectSchema({{"x", integer}, {"y", integer},
                                               {"width", {{"type", "integer"}, {"minimum", 1}}},
                                               {"height", {{"type", "integer"}, {"minimum", 1}}}},
                                              {"x", "y", "width", "height"});
    add("prefab_inspect_node_visual", "Inspect one node's rendered and source visual data. Returns deterministic RGB/HEX samples, geometry and source metadata. The returned image is an original-size image when it fits the transport budget, otherwise a bounded overview. For reference-image nodes, pass region={x,y,width,height} in original image pixels to read a native-resolution detail crop; keep each side at most 2048 pixels and request smaller regions when needed. Use structured geometry for layout and the image for visual details.",
        objectSchema({{"documentId", text}, {"object", ref}, {"sample", sample}, {"region", region},
            {"includeImage", {{"type", "boolean"}, {"default", true}, {"description", "Set false for exact colors/metadata only; omit PNG encoding and transfer. Use true for reference image/region visual details."}}}}, {"object"}));

    add("prefab_search_bound_script", "Search literal text in Lua scripts bound by the current Prefab. Omit scriptPath to search all bound scripts. This is read-only and never executes code; use it to verify runtime behavior before reporting static component fields as errors.",
        objectSchema({{"documentId", text}, {"scriptPath", text}, {"query", text}, {"contextLines", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4}, {"default", 2}}},
            {"maxMatches", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 50}}}}, {"query"}));
    add("prefab_ask_user", "Ask the user a question and wait for their answer. Provide optional concise choices.",
        objectSchema({{"question", text}, {"options", {{"type", "array"}, {"maxItems", 8}, {"items", text}}}}, {"question"}));
    add("prefab_apply_operations", "Atomically edit the in-memory prefab; one call is one undo step. For property edits always use op=set_property with object, path and value from the schema. setProperty is a compatibility alias only; do not generate it or invent parameter names. Read context first and send its documentId/revision as expectedRevision, a unique requestId, and objects with id/token. Newly created nodes/components may define alias and later operations use {alias}. All operations succeed together or nothing changes. Reusing a successful requestId with identical arguments returns the original result without editing. Changes remain unsaved and appear in the GUI. Use small batches for visible progress. Every edit requires post-edit verification. Read verification.pending and inspect the affected properties/tree and current rendered geometry/images; compare them with the user request and correct errors. finishEditing=true commits edits but does not finish while verification is pending. Finish only after checks using prefab_finish_editing or prefab_finish_task. Continue remaining external work and give a final response.",
        objectSchema({{"documentId", text}, {"expectedRevision", integer}, {"requestId", text}, {"finishEditing", {{"type", "boolean"}, {"default", false}}},
            {"operations", {{"type", "array"}, {"minItems", 1}, {"maxItems", 256}, {"items", {{"oneOf", alternatives}}}}}},
            {"documentId", "expectedRevision", "requestId", "operations"}));
    add("prefab_finish_editing", "Finish an editing task after all edits and checks (also valid when the requested edit needs no changes). Returns verification_required while current target evidence is missing. Releases the editor; no further document operations are allowed. The host displays its local summary without stopping the AI turn. Continue remaining external work and complete your answer normally. For questions or explanations, read the context and answer fully without calling this tool.",
        objectSchema({{"documentId", text}, {"expectedRevision", integer}}, {"documentId", "expectedRevision"}));
    add("prefab_get_capabilities", "Discover ALL editor commands by category or exact command, including parameter schemas and preconditions. Prefer complete commands over rebuilding nodes/properties. node.copy_to copies complete subtrees across Prefabs. Query this before using execute_command. AI configuration is human-managed.",
        objectSchema({{"category",text},{"command",text}}));
    add("prefab_execute_command", "Execute a discovered editor command with schema-validated parameters. Every scope=document command, including reads and views, needs top-level documentId outside parameters; only a single valid bound document permits omission. Commands whose effect is neither read nor view also need top-level expectedRevision; it is never filled automatically. Every execution requires a unique requestId (identical successful retries are replayed). Changes stay in memory unless the user requested save/export. Use node.copy_to for cross-Prefab copying; never reconstruct its subtree manually. Finish ALL edits, saves, exports and jobs before prefab_finish_task.",
        objectSchema({{"command",text},{"parameters",{{"type","object"}}},{"documentId",text},{"workspaceId",integer},{"expectedRevision",integer},{"requestId",text}}, {"command","parameters","requestId"}));
    add("prefab_wait_job", "Wait locally for an editor background job. Returns its actual progress, result and artifacts; pending is not success. timeoutMs defaults to 10000, max 30000, zero polls. Do not repeatedly restart a pending job.",
        objectSchema({{"jobId",text},{"timeoutMs",{{"type","integer"},{"minimum",0},{"maximum",30000}}}}, {"jobId"}));
    add("prefab_cancel_job", "Request cancellation of a cancellable editor job; completed writes remain completed. Non-cancellable work reports its real status.",objectSchema({{"jobId",text}},{"jobId"}));
    add("prefab_finish_task", "Finish the entire workspace task only after all editing, requested saving, exports and background jobs have completed. Also works without an open Prefab. Does not save automatically.",objectSchema());
    return tools;
}

void EditorCommands::bind(std::shared_ptr<inspector::EditDocument> document, std::vector<int> selectedNodes, std::string cwd) {
    resolvedTargets_.clear();
    extendedTask_ = taskFinished_ = false;
    changes_ = ordered_json::array();
    verification_.clear(); referenceReviews_.clear();
    turnId_.clear(); permission_ = Permission::AutoEdit;
    pendingApproval_ = ordered_json(); approvedArguments_ = ordered_json();
    if (finished_ || document_ != document || (document && boundDocumentId_ != document->identity())) {
        receipts_.clear(); counts_.clear(); propertyTargets_.clear();
    }
    finished_ = false; completion_ = ordered_json(); finishArguments_ = ordered_json();
    finishedDocuments_.clear(); completionByDocument_.clear(); finishArgumentsByDocument_.clear();
    document_ = std::move(document); selectedNodes_ = std::move(selectedNodes); cwd_ = std::move(cwd);
    boundDocumentId_ = document_ ? document_->identity() : "";
    const auto references = referenceNodeList(referenceNodes, boundDocumentId_);
    selectedTokens_.clear();
    for (int id : selectedNodes_) {
        if (id < 0) {
            const auto* node = findReferenceNode(references, id);
            selectedTokens_.push_back(node ? tokenField(*node) : 0);
        } else selectedTokens_.push_back(document_ ? document_->objectToken(id) : 0);
    }
    documentBindings_.clear();
    attachDocument(document_, selectedNodes_, cwd_);
}

void EditorCommands::attachDocument(std::shared_ptr<inspector::EditDocument> document,
                                     std::vector<int> selectedNodes, std::string cwd) {
    if (!document) return;
    const auto id = document->identity();
    if (id.empty()) return;
    DocumentBinding binding;
    binding.document = std::move(document);
    binding.selectedNodes = std::move(selectedNodes);
    binding.cwd = std::move(cwd);
    const auto references = referenceNodeList(referenceNodes, id);
    for (const int node : binding.selectedNodes) {
        if (node < 0) {
            const auto* entry = findReferenceNode(references, node);
            binding.selectedTokens.push_back(entry ? tokenField(*entry) : 0);
        } else binding.selectedTokens.push_back(binding.document->objectToken(node));
    }
    // The blank tab acquired its first document in place. Preserve this turn's
    // receipts, permissions and any reference documents already opened.
    if (binding.document == document_ && boundDocumentId_.empty()) {
        boundDocumentId_ = id;
        selectedNodes_ = binding.selectedNodes;
        selectedTokens_ = binding.selectedTokens;
    }
    documentBindings_[id] = std::move(binding);
    if (!finishedDocuments_.count(id)) finished_ = false;
}

void EditorCommands::detachDocument(const std::string& documentId) {
    if (documentId.empty())return;
    if(documentId == boundDocumentId_) {
        if(!extendedTask_)return;
        document_.reset();boundDocumentId_.clear();selectedNodes_.clear();selectedTokens_.clear();
    }
    documentBindings_.erase(documentId);
}
void EditorCommands::externalDocumentChanged(const std::string& id) {
    auto found=documentBindings_.find(id);
    if(found==documentBindings_.end() || !found->second.document) return;
    found->second.selectedNodes.clear(); found->second.selectedTokens.clear();
    if(id==boundDocumentId_) {selectedNodes_.clear();selectedTokens_.clear();}
    verification_.externalChanged(found->second.document);
    referenceReviews_.externalChanged(id);
    finishedDocuments_.erase(id); completionByDocument_.erase(id); finishArgumentsByDocument_.erase(id);
    finished_=taskFinished_=false; completion_=ordered_json(); finishArguments_=ordered_json();
    receipts_.clear(); resolvedTargets_.clear(); pendingApproval_=ordered_json(); approvedArguments_=ordered_json();
}

void EditorCommands::setDocumentCallbacks(DocumentCallback list, DocumentCallback open, DocumentCallback wait) {
    listDocumentsCallback = std::move(list);
    openDocumentCallback = std::move(open);
    waitDocumentCallback = std::move(wait);
}
void EditorCommands::configureTurn(std::string turnId, Permission permission) {
    if (turnId.empty()) throw std::invalid_argument("生产 AI 轮次标识不能为空");
    turnId_ = std::move(turnId); permission_ = permission;
    resolvedTargets_.clear();
    extendedTask_ = taskFinished_ = false;
    changes_ = ordered_json::array();
    verification_.clear(); referenceReviews_.clear();
    pendingApproval_ = ordered_json(); approvedArguments_ = ordered_json(); receipts_.clear(); counts_.clear(); propertyTargets_.clear();
    finished_ = false; completion_ = ordered_json(); finishArguments_ = ordered_json();
    finishedDocuments_.clear(); completionByDocument_.clear(); finishArgumentsByDocument_.clear();
}
ordered_json EditorCommands::approve(const ordered_json& args) {
    if (pendingApproval_.is_null() || nlohmann::json(pendingApproval_) != nlohmann::json(args))
        return {{"ok", false}, {"error", {{"code", "approval_mismatch"}, {"message", "审批请求已失效或与原请求不一致"}}}};
    pendingApproval_ = ordered_json(); approvedArguments_ = args;
    auto result = call(pendingCommand_ ? "prefab_execute_command" : "prefab_apply_operations", args);
    approvedArguments_ = ordered_json(); return result;
}
void EditorCommands::clear() {
    resolvedTargets_.clear();
    extendedTask_ = taskFinished_ = false;
    changes_ = ordered_json::array();
    verification_.clear(); referenceReviews_.clear();
    turnId_.clear(); pendingApproval_ = ordered_json(); approvedArguments_ = ordered_json();
    permission_ = Permission::AutoEdit;
    finished_ = false; completion_ = ordered_json(); finishArguments_ = ordered_json();
    finishedDocuments_.clear(); completionByDocument_.clear(); finishArgumentsByDocument_.clear(); counts_.clear(); propertyTargets_.clear();
    document_.reset(); selectedNodes_.clear(); selectedTokens_.clear(); receipts_.clear(); cwd_.clear(); boundDocumentId_.clear(); documentBindings_.clear();
}
bool EditorCommands::hasEdits() const {
    if (!propertyTargets_.empty()) return true;
    for (const auto& count : counts_) if (count.second != 0) return true;
    return false;
}
ordered_json EditorCommands::summary() const {
    ordered_json result = ordered_json::object();
    for (const char* key : {"nodesAdded", "nodesRemoved", "nodesMoved", "componentsAdded", "componentsRemoved", "arrayEdits"}) {
        auto found = counts_.find(key); result[key] = found == counts_.end() ? 0 : found->second;
    }
    result["propertiesChanged"] = propertyTargets_.size();
    return result;
}
void EditorCommands::seal() {
    completion_ = {{"ok", true}, {"documentId", boundDocumentId_}, {"revision", document_->revision},
        {"editingFinished", true}, {"summary", summary()}};
    if (!hasEdits()) completion_["message"] = "No edits were made this turn. The editor is unlocked, but your response is not finished. Answer the user's question fully using the context already obtained, or explain why no changes were needed. Do not call more document tools.";
    finishArguments_ = {{"documentId", boundDocumentId_}, {"expectedRevision", document_->revision}};
    if (!turnId_.empty()) { completion_["turnId"] = turnId_; finishArguments_["turnId"] = turnId_; }
    pendingApproval_ = ordered_json();
    finishedDocuments_.insert(boundDocumentId_);
    completionByDocument_[boundDocumentId_] = completion_;
    finishArgumentsByDocument_[boundDocumentId_] = finishArguments_;
    finished_ = !documentBindings_.empty() && std::all_of(documentBindings_.begin(), documentBindings_.end(),
        [&](const auto& item) { return finishedDocuments_.count(item.first) != 0; });
}
ordered_json EditorCommands::finish(const ordered_json& args) {
    require(stringField(args, "documentId") == boundDocumentId_, "wrong_document", "目标文档不匹配");
    require(unsignedField(args, "expectedRevision") == document_->revision, "stale_revision", "文档已修改，请重新读取上下文");
    require(!document_->historyBusy(), "editor_busy", "正在编辑，请等待当前操作完成");
    if (verificationStatus(boundDocumentId_).value("required",false))
        throw CommandError("verification_required","修改后尚未取得完整验收证据，请按 verification.pending 读取属性、结构、实际布局或截图后再完成",verificationStatus(boundDocumentId_));
    seal(); completion_["verification"] = verificationStatus(boundDocumentId_); completionByDocument_[boundDocumentId_] = completion_;
    return completionByDocument_[boundDocumentId_];
}
ordered_json EditorCommands::context() const {
    if (!document_ || !document_->hasDocument()) return {{"ok",true},{"documentId",nullptr},{"revision",0},{"cwd",cwd_},{"turnId",turnId_},{"mode",permission_==Permission::ReadOnly?"plan":"execute"},{"permission",permissionName(permission_)},{"selectedNodes",ordered_json::array()},{"hasDocument",false}};
    ordered_json result = {{"ok", true}, {"documentId", document_->identity()}, {"revision", document_->revision},
        {"path", document_->isUntitled() ? "" : document_->doc.path.u8string()}, {"cwd", cwd_},
        {"untitled", document_->isUntitled()}, {"modified", document_->dirty()},
        {"root", reference(*document_, rootId(document_->doc.arr))}, {"selectedNodes", ordered_json::array()}};
    result["turnId"] = turnId_; result["mode"] = permission_==Permission::ReadOnly?"plan":"execute"; result["permission"] = permissionName(permission_);
    result["boundScripts"] = boundScriptInfo(*document_, boundScripts(*document_));
    result["verification"] = verificationStatus(boundDocumentId_);
    const auto references = referenceNodeList(referenceNodes, document_->identity());
    for (size_t i = 0; i < selectedNodes_.size(); ++i) {
        const int id = selectedNodes_[i];
        if (id < 0) {
            const auto* node = findReferenceNode(references, id);
            if (node && tokenField(*node) == selectedTokens_[i]) result["selectedNodes"].push_back(referenceNodeSummary(*node));
        }
        else if (document_->validObject(id) && document_->objectToken(id) == selectedTokens_[i]) {
            auto node = objectSummary(*document_, id); node["positionControl"] = validation::positionControl(*document_, id);
            result["selectedNodes"].push_back(std::move(node));
        }
    }
    return result;
}

void EditorCommands::requireReferenceRegistration(const std::string& documentId) const {
    if(referenceReviews_.registrationPending(documentId))throw CommandError("reference_registration_required",
        "参考图任务仍待登记：先修正 reference.review.register 并取得 ok=true/reviewId，当前修改未执行",referenceReviews_.status(referenceReviewStamp,documentId));
}

ordered_json EditorCommands::apply(const ordered_json& args) {
    require(stringField(args, "documentId") == document_->identity(), "wrong_document", "目标文档不匹配");
    require(!args.contains("finishEditing") || args["finishEditing"].is_boolean(), "invalid_arguments", "finishEditing 必须为布尔值");
    const bool finishEditing = args.value("finishEditing", false);
    const auto requestId = stringField(args, "requestId");
    require(!requestId.empty() && requestId.size() <= 200, "invalid_arguments", "requestId 长度必须为 1 到 200 字节");
    const auto receipt = receipts_.find(requestId);
    if (receipt != receipts_.end()) {
        require(nlohmann::json(receipt->second.arguments) == nlohmann::json(args), "duplicate_request", "requestId 已用于不同请求，请使用新的 requestId");
        auto result = receipt->second.result; result["replayed"] = true; result["currentRevision"] = document_->revision; result["verification"] = verificationStatus(boundDocumentId_); return result;
    }
    require(receipts_.size() < 4096, "session_limit", "本会话操作记录已满，请开始新会话");
    requireReferenceRegistration(document_->identity());
    require(unsignedField(args, "expectedRevision") == document_->revision, "stale_revision", "文档已修改，请重新读取上下文");
    require(!document_->historyBusy(), "editor_busy", "正在编辑，请等待当前操作完成");
    require(args.contains("operations") && args["operations"].is_array() && !args["operations"].empty() && args["operations"].size() <= 256,
        "invalid_arguments", "operations 必须包含 1 到 256 项操作");
    require(args.dump().size() <= 1024 * 1024, "invalid_arguments", "单批操作不能超过 1 MB");
    require(permission_ != Permission::ReadOnly, "read_only", "当前只读权限禁止修改预制");
    if (permission_ == Permission::Confirm && (approvedArguments_.is_null() || nlohmann::json(approvedArguments_) != nlohmann::json(args))) {
        pendingCommand_ = false;
        pendingApproval_ = args;
        return {{"ok", false}, {"documentId", boundDocumentId_}, {"revision", document_->revision}, {"turnId", turnId_},
            {"error", {{"code", "approval_required"}, {"message", "请确认本批预制修改"}}}, {"arguments", args}};
    }
    approvedArguments_ = ordered_json();
    std::map<std::string, int> aliases;
    ordered_json results = ordered_json::array();
    std::string errorCode = "operation_failed";
    size_t operationIndex = 0;
    const auto beforeRevision = document_->revision;
    const auto beforeSnapshot = document_->previewSnapshot();
    std::map<std::pair<int,uint64_t>, ordered_json> positionWrites;
    ordered_json failureDetails;
    ordered_json pendingChanges = ordered_json::array();
    const auto error = document_->applyAtomic([&](inspector::EditDocument& staged) -> std::string {
        for (const auto& op : args["operations"]) {
            try {
                const auto operationRevision = staged.revision;
                auto kind = stringField(op, "op");
                // Normalize dispatch/results only; keep args intact for approval and replay checks.
                if (kind == "setProperty") kind = "set_property";
                auto nodeCount = [&] { size_t n = 0; for (const auto& value : staged.doc.arr) if (isNode(value)) ++n; return n; };
                const bool structural = kind == "create_node" || kind == "duplicate_node" || kind == "delete_node";
                const auto beforeNodes = structural ? nodeCount() : 0;
                auto object = [&](const char* field) { return resolve(staged, op.at(field), &aliases); };
                int created = -1;
                std::string failure;
                ordered_json result = {{"op", kind}};
                if (kind == "set_property" || kind == "set_resource" || kind == "array_add" || kind == "array_remove") {
                    const int id = object("object");
                    const auto path = stringField(op, "path");
                    const auto property = checkedProperty(staged, id, path);
                    if (kind == "set_property") {
                        // 属性的结构、枚举和类型校验统一由 EditDocument 执行；这里
                        // 只负责解析对象引用与协议字段，避免 AI 与 GUI 规则漂移。
                        if (isNode(staged.doc.arr[id]) && property.key == "@position" && !positionWrites.count({id,staged.objectToken(id)}))
                            positionWrites[{id,staged.objectToken(id)}] = validation::position(staged,id);
                        failure = staged.set(id, path, op.at("value"));
                    }
                    else if (kind == "set_resource") {
                        require(inspector::isAssetType(property.type) && path == "/" + escaped(inspector::storageKey(staged.doc.arr[id], property)),
                            "invalid_property", "资源只能设置到资源引用属性");
                        const auto& uuid = op.at("uuid");
                        require(uuid.is_null() || (uuid.is_string() && !uuid.get<std::string>().empty()), "invalid_arguments", "资源 UUID 必须为非空字符串或 null");
                        failure = staged.set(id, path, uuid.is_null() ? ordered_json() : ordered_json{{"__uuid__", uuid}});
                    } else {
                        require(property.array, "invalid_property", "目标属性不是数组");
                        int index = -1;
                        if (kind == "array_remove") {
                            const auto requested = unsignedField(op, "index");
                            require(requested <= uint64_t(std::numeric_limits<int>::max()), "invalid_arguments", "数组下标超出范围"); index = int(requested);
                        }
                        failure = staged.resizeArray(id, path, index, kind == "array_add" ? stringField(op, "elementType") : "");
                    }
                    result["object"] = reference(staged, id); result["path"] = path;
                } else if (kind == "create_node") {
                    const auto createdNode = staged.createNode(object("parent")); failure = createdNode.error; created = createdNode.nodeId;
                    if (failure.empty() && op.contains("name")) failure = staged.set(created, "/_name", stringField(op, "name"));
                } else if (kind == "duplicate_node") {
                    const auto duplicated = staged.duplicateNode(object("node")); failure = duplicated.error;
                    if (failure.empty() && !duplicated.roots.empty()) created = duplicated.roots.front();
                } else if (kind == "delete_node") failure = staged.removeNode(object("node")).error;
                else if (kind == "move_node") {
                    const auto placement = stringField(op, "placement");
                    require(placement == "before" || placement == "after" || placement == "child", "invalid_arguments", "placement 必须为 before/after/child");
                    failure = staged.moveNode(object("node"), object("target"), placement == "before" ? inspector::NodeMovePlacement::Before :
                        placement == "after" ? inspector::NodeMovePlacement::After : inspector::NodeMovePlacement::AsChild).error;
                } else if (kind == "add_component") failure = staged.addComponent(object("node"), stringField(op, "type"), &created);
                else if (kind == "remove_component") failure = staged.removeComponent(object("node"), object("component")).error;
                else throw CommandError("unknown_operation", "不支持的编辑操作：" + kind);
                if (!failure.empty()) return failure;
                if (created >= 0) {
                    result["created"] = reference(staged, created);
                    if (op.contains("alias")) {
                        const auto alias = stringField(op, "alias");
                        require(!alias.empty() && alias.size() <= 100 && !aliases.count(alias), "invalid_arguments", "对象别名为空、过长或重复");
                        aliases[alias] = created; result["alias"] = alias;
                    }
                }
                result["changed"] = staged.revision != operationRevision;
                if (structural) {
                    const auto afterNodes = nodeCount();
                    result["nodesAdded"] = afterNodes > beforeNodes ? afterNodes - beforeNodes : 0;
                    result["nodesRemoved"] = beforeNodes > afterNodes ? beforeNodes - afterNodes : 0;
                }
                results.push_back(std::move(result)); ++operationIndex;
            } catch (const CommandError& e) { errorCode = e.code; return e.what(); }
              catch (const std::exception& e) { errorCode = "invalid_arguments"; return std::string("操作参数无效：") + e.what(); }
        }
        for (const auto& write : positionWrites) if (staged.validObject(write.first.first) && staged.objectToken(write.first.first)==write.first.second) {
            const auto next = validation::position(staged,write.first.first);
            const auto control = validation::positionControl(staged,write.first.first);
            for (const char* axis : {"x","y"}) if (next[axis] != write.second[axis] && !control[axis]["directEditable"].get<bool>()) {
                errorCode = "position_controlled"; failureDetails = control;
                return std::string("节点 ") + nodePath(staged.doc.arr,write.first.first) + " 的 " + axis + " 由布局/挂靠控制，请修改 positionControl 中的参数，或保留布局项容器后调整内部节点";
            }
        }
        pendingChanges = batchChanges(*document_, staged);
        const auto missing=referenceReviews_.missingLayout(*beforeSnapshot,pendingChanges,referenceReviewStamp);
        if(missing.value("required",false)){errorCode="reference_layout_required";failureDetails=missing;return "参考图位置调整前尚未读齐相关父子布局；本批修改未执行";}
        return {};
    });
    if (!error.empty()) throw CommandError(errorCode, "操作失败：" + error, failureDetails);
    if (document_->revision != beforeRevision && !pendingChanges.empty())
        verification_.changed(document_, *beforeSnapshot, pendingChanges);
    if (document_->revision != beforeRevision && !pendingChanges.empty())
        changes_.push_back({{"documentId", boundDocumentId_}, {"requestId", requestId}, {"changes", std::move(pendingChanges)}});
    if (document_->revision != beforeRevision) for (const auto& operation : results) if (operation.value("changed", false)) {
        const auto kind = operation.value("op", "");
        if (kind == "set_property" || kind == "set_resource")
            propertyTargets_.insert({operation["object"]["token"].get<uint64_t>(), operation["path"].get<std::string>()});
        else if (kind == "array_add" || kind == "array_remove") ++counts_["arrayEdits"];
        else if (kind == "move_node") ++counts_["nodesMoved"];
        else if (kind == "add_component") ++counts_["componentsAdded"];
        else if (kind == "remove_component") ++counts_["componentsRemoved"];
        counts_["nodesAdded"] += operation.value("nodesAdded", uint64_t(0));
        counts_["nodesRemoved"] += operation.value("nodesRemoved", uint64_t(0));
    }
    if (finishEditing && !verificationStatus(boundDocumentId_).value("required",false)) seal();
    auto result = context(); result["editingFinished"] = finishedDocuments_.count(boundDocumentId_) != 0; result["summary"] = summary(); result["requestId"] = requestId; result["changed"] = document_->revision != beforeRevision;
    result["results"] = std::move(results); result["aliases"] = ordered_json::object();
    for (const auto& alias : aliases) if (document_->validObject(alias.second)) result["aliases"][alias.first] = reference(*document_, alias.second);
    receipts_.emplace(requestId, Receipt{args, result});
    return result;
}

ordered_json EditorCommands::prepareQueryResponse(const ordered_json& args,ordered_json result,bool observe) const {
    const auto& p=args.at("parameters");
    const auto id=stringField(args,"documentId"),request=stringField(args,"requestId");
    result["command"]="node.query";result["commandRequestId"]=request;result["requestId"]=request;
    const auto found=documentBindings_.find(id);
    if(found!=documentBindings_.end()&&found->second.document) {
        result["documentId"]=id;
        if(!result.contains("revision"))result["revision"]=found->second.document->revision;
        auto verification=verification_;
        if(observe&&result.value("ok",false))verification.observed(*found->second.document,"node.query",p,result);
        auto state=verification.status(id);state["referenceReview"]=referenceReviews_.status(referenceReviewStamp,id);
        if(state["referenceReview"].value("required",false)){state["required"]=true;state["status"]="pending";}
        result["verification"]=std::move(state);
    }
    if(!result.value("ok",false)&&result.contains("verification"))result["verification"]=query::compactVerification(result["verification"]);
    auto out=query::formatResponse(result,p);
    if(out["responseBytes"].get<size_t>()>query::responseBudget(p)) {
        auto error=query::budgetError(p,result);
        error["requestId"]=request;error["command"]="node.query";
        error["verification"]=query::compactVerification(result.value("verification",ordered_json::object()));
        out=query::formatResponse(std::move(error),p);
    }
    return out;
}

ordered_json EditorCommands::executeCommand(const ordered_json& args) {
    const auto command=stringField(args,"command");
    const ordered_json* definition=nullptr;
    for(const auto& item:editorCapabilities())if(item["command"]==command){definition=&item;break;}
    require(definition,"unknown_command","未知命令，请先查询能力清单："+command);
    const auto registrationDocument=args.contains("documentId")&&args["documentId"].is_string()?args["documentId"].get<std::string>():std::string();
    const bool registrationAttempt=command=="reference.review.register"&&documentBindings_.count(registrationDocument)&&
        !receipts_.count("command:"+(args.contains("requestId")&&args["requestId"].is_string()?args["requestId"].get<std::string>():std::string()));
    if(registrationAttempt)referenceReviews_.beginRegistration(registrationDocument);
    require(args.contains("parameters"),"invalid_arguments","缺少 parameters");
    auto commandSchema=(*definition)["inputSchema"];
    if(command=="property.apply")for(const auto& tool:editorToolSchemas())if(tool["name"]=="prefab_apply_operations")commandSchema["properties"]["operations"]=tool["inputSchema"]["properties"]["operations"];
    try { validateCommandValue(args["parameters"],commandSchema); }
    catch(const std::exception& e){
        if(registrationAttempt)referenceReviews_.registrationError(registrationDocument,{{"code","invalid_arguments"},{"message",e.what()}});
        throw CommandError("invalid_arguments",e.what());
    }
    const auto& p=args["parameters"];
    const auto request=stringField(args,"requestId");
    require(!request.empty()&&request.size()<=200&&args.dump().size()<=1024*1024,"invalid_arguments","requestId 或命令大小越界");
    const auto key="command:"+request;
    const auto cached=receipts_.find(key);
    if(cached!=receipts_.end()) {
        require(nlohmann::json(cached->second.arguments)==nlohmann::json(args),"duplicate_request","requestId 已用于不同命令");
        auto out=cached->second.result; out["replayed"]=true;
        if(command=="node.query")return prepareQueryResponse(args,std::move(out),false);
        out["verification"]=verificationStatus(); return out;
    }
    require(receipts_.size()<4096,"session_limit","本轮操作过多，请开始新轮次");
    const auto effect=definition->value("effect","");
    require(permission_!=Permission::ReadOnly || effect=="read","read_only","只读轮次禁止执行修改命令");
    if(permission_==Permission::Confirm&&effect!="read"&&effect!="view"&&(approvedArguments_.is_null()||nlohmann::json(approvedArguments_)!=nlohmann::json(args))) {
        pendingCommand_=true;pendingApproval_=args;return {{"ok",false},{"error",{{"code","approval_required"},{"message","请确认本批工具操作"}}},{"arguments",args}};
    }
    std::shared_ptr<inspector::EditDocument> target;
    if((*definition)["scope"]=="document") {
        const auto id=stringField(args,"documentId"); const auto found=documentBindings_.find(id);
        require(found!=documentBindings_.end()&&found->second.document&&found->second.document->hasDocument(),"unknown_document","目标文档未打开或未绑定");
        require(!finishedDocuments_.count(id),"editing_finished","目标文档已结束编辑");
        target=found->second.document;
        if(effect=="edit"||effect=="file"||command=="node.cut")requireReferenceRegistration(id);
        if(effect!="read"&&effect!="view")require(unsignedField(args,"expectedRevision")==target->revision,"stale_revision","目标版本已变化，请读取上下文");
        require(!target->historyBusy(),"editor_busy","文档正在编辑");
    }
    if(target&&effect=="edit"&&command!="property.apply"&&command!="node.create"&&command!="document.undo"&&command!="document.redo") {
        auto targets=ordered_json::array();
        auto add=[&](const ordered_json& ref){const int id=resolve(*target,ref);const int owner=validation::owner(*target,id);if(owner>=0)targets.push_back({{"type","cc.Node"},{"property","/_trs"},{"nodeId",owner}});};
        if(command!="node.copy_to"&&p.contains("nodes"))for(const auto& ref:p["nodes"])add(ref);
        for(const char* key:{"node","parent","target"})if(p.contains(key))add(p[key]);
        const auto missing=referenceReviews_.missingLayout(*target,targets,referenceReviewStamp);
        if(missing.value("required",false))throw CommandError("reference_layout_required","修改前尚未读齐相关父子布局",missing);
    }
    auto before=target ? target->previewSnapshot() : nullptr;
    ordered_json result;
    if(command=="property.apply" || command=="node.create") {
        auto batch=args; batch.erase("command"); batch.erase("parameters"); batch.erase("workspaceId");
        batch["requestId"]="command-operation:"+request;
        batch["operations"]=command=="property.apply" ? p["operations"] : ordered_json::array({{{"op","create_node"},{"parent",p["parent"]},{"name",p.value("name","New Node")}}});
        const auto approved=approvedArguments_;if(permission_==Permission::Confirm)approvedArguments_=batch;
        result=call("prefab_apply_operations",batch);
        approvedArguments_=approved;
        if(result.value("ok",false))receipts_.emplace(key,Receipt{args,result});
        return result;
    } else if(command.rfind("reference.review.",0)==0) {
        if(command=="reference.review.register")
            for(const auto& change:changes_)require(change.value("documentId","")!=target->identity(),
                "review_registration_late","参考图复核必须在本轮第一次修改前登记");
        result=referenceReviews_.execute(target->identity(),command,p,referenceReview,referenceReviewStamp);
    } else if(command=="node.copy_to") {
        const auto src=documentBindings_.find(stringField(p,"sourceDocumentId"));
        require(src!=documentBindings_.end()&&src->second.document&&src->second.document->hasDocument(),"unknown_document","源文档尚未绑定");
        require(unsignedField(p,"sourceRevision")==src->second.document->revision,"stale_revision","源文档已变化，请重新读取");
        std::vector<int> nodes; for(const auto& ref:p["nodes"])nodes.push_back(resolve(*src->second.document,ref));
        const int parent=resolve(*target,p["parent"]);
        std::vector<inspector::NodeSnapshot> snapshots;
        auto error=src->second.document->copyNodes(nodes,snapshots);
        require(error.empty(),"operation_failed",error);
        inspector::NodePasteResult pasted;
        error=target->applyAtomic([&](inspector::EditDocument& staged){pasted=staged.pasteNodes(parent,snapshots);return pasted.error;});
        require(error.empty(),"operation_failed",error);
        result={{"ok",true},{"roots",ordered_json::array()}};
        for(int id:pasted.roots)result["roots"].push_back(objectSummary(*target,id));
    } else {
        require(bool(executeCommandCallback),"unavailable","宿主命令服务未连接");
        result=executeCommandCallback(args);
    }
    if(command=="node.query") {
        auto response=prepareQueryResponse(args,result);
        if(response.value("ok",false)) {
            verification_.observed(*target,"node.query",p,result);
            referenceReviews_.observeLayout(*target,result,referenceReviewStamp);
            receipts_.emplace(key,Receipt{args,response});
        }
        return response;
    }
    if(result.value("ok",false)) {
        result["command"]=command; result["commandRequestId"]=request;if(!result.contains("requestId"))result["requestId"]=request;
        if(target) {
            result["documentId"]=target->identity(); result["revision"]=target->revision;
            if(before->revision!=target->revision) {
                auto differences=batchChanges(*before,*target);
                verification_.changed(target,*before,differences);
                changes_.push_back({{"requestId",request},{"documentId",target->identity()},{"beforeRevision",before->revision},{"revision",target->revision},{"changes",differences}});
                for(const auto& row:differences) {
                    if(row["kind"]=="property")propertyTargets_.insert({row["token"].get<uint64_t>(),row.value("property","")});
                    else if(row["type"]=="cc.Node")++counts_[row["kind"]=="added"?"nodesAdded":"nodesRemoved"];
                    else ++counts_[row["kind"]=="added"?"componentsAdded":"componentsRemoved"];
                }
                result["changed"]=true;
            }
        }
        result["verification"]=verificationStatus(target ? target->identity() : "");
        if(!(result.contains("data")&&result["data"].is_object()&&result["data"].value("loading",false)))receipts_.emplace(key,Receipt{args,result});
    }
    return result;
}

ordered_json EditorCommands::call(const std::string& tool, const ordered_json& args) {
    // Dispatch owns the ordinary protocol checks. Never resolve or replay an old turn.
    if (!args.is_object() || (!turnId_.empty() &&
        (!args.contains("turnId") || !args["turnId"].is_string() || args["turnId"] != turnId_)) ||
        (tool == "prefab_execute_command" && taskFinished_)) return dispatch(tool, args);
    const bool execute = tool == "prefab_execute_command";
    const bool apply = tool == "prefab_apply_operations";
    const bool finish = tool == "prefab_finish_editing";
    if (!execute && !apply && !finish) return dispatch(tool, args);

    std::string key, receiptKey;
    if (finish) key = tool + ":" + nlohmann::json(args).dump();
    else if (args.contains("requestId") && args["requestId"].is_string()) {
        receiptKey = (execute ? "command:" : "") + args["requestId"].get<std::string>();
        key = tool + ":" + args["requestId"].get<std::string>();
    }
    if(execute&&args.contains("command")&&args["command"]=="reference.review.register") {
        const auto pinned=resolvedTargets_.find(key);const auto receipt=receipts_.find(receiptKey);
        const bool replay=receipt!=receipts_.end()&&((pinned!=resolvedTargets_.end()&&nlohmann::json(pinned->second.arguments)==nlohmann::json(args))||nlohmann::json(receipt->second.arguments)==nlohmann::json(args));
        if(!replay) {
            std::string id;
            if(args.contains("documentId")&&args["documentId"].is_string())id=args["documentId"].get<std::string>();
            else if(pinned!=resolvedTargets_.end())id=pinned->second.documentId;
            else if(documentBindings_.size()==1)id=documentBindings_.begin()->first;
            if(documentBindings_.count(id)&&!finishedDocuments_.count(id))referenceReviews_.beginRegistration(id);
        }
    }
    try {
        auto effective = args;
        const auto pinned = resolvedTargets_.find(key);
        if (pinned != resolvedTargets_.end()) {
            require(nlohmann::json(args) == nlohmann::json(pinned->second.arguments), "duplicate_request", "requestId 已用于不同请求，请使用新的 requestId");
            effective["documentId"] = pinned->second.documentId;
            // Successful retries use their original receipt even after the binding changes.
            const auto receipt = receipts_.find(receiptKey);
            if (receipt != receipts_.end() && nlohmann::json(effective) == nlohmann::json(receipt->second.arguments)) {
                auto result = receipt->second.result; result["replayed"] = true;
                if(execute&&effective.value("command",std::string())=="node.query")return prepareQueryResponse(effective,std::move(result),false);
                result["verification"] = verificationStatus(execute ? "" : pinned->second.documentId);
                const auto current = documentBindings_.find(pinned->second.documentId);
                if (apply && !finishedDocuments_.count(pinned->second.documentId) && current != documentBindings_.end() &&
                    current->second.document && current->second.document->identity() == pinned->second.documentId)
                    result["currentRevision"] = current->second.document->revision;
                return result;
            }
            if (finish && !pinned->second.completion.is_null()) return pinned->second.completion;
        }
        bool documentCommand = apply || finish;
        if (execute && args.contains("command") && args["command"].is_string())
            for (const auto& definition : editorCapabilities()) if (definition["command"] == args["command"])
                documentCommand = definition["scope"] == "document";
        if (!documentCommand) return dispatch(tool, args);
        // Explicit successful requests keep the existing receipt and sealed-turn behavior.
        const auto receipt = receipts_.find(receiptKey);
        if (receipt != receipts_.end() && nlohmann::json(effective) == nlohmann::json(receipt->second.arguments)) return dispatch(tool, effective);
        if (finish && effective.contains("documentId") && effective["documentId"].is_string()) {
            const auto done = finishArgumentsByDocument_.find(effective["documentId"].get<std::string>());
            if (done != finishArgumentsByDocument_.end() && nlohmann::json(done->second) == nlohmann::json(effective)) return dispatch(tool, effective);
        }
        auto reject = [&](const std::string& code, const std::string& message) -> void {
            auto documents = ordered_json::array();
            for (const auto& entry : documentBindings_) {
                const auto& document = entry.second.document;
                if (!document || !document->hasDocument() || document->identity() != entry.first || finishedDocuments_.count(entry.first)) continue;
                documents.push_back({{"documentId", entry.first}, {"name", document->isUntitled() ? "未命名预制" : document->doc.path.filename().u8string()}, {"revision", document->revision}});
            }
            auto details = ordered_json{{"tool", tool}, {"field", "documentId"}, {"documents", documents},
                {"hint", "从 documents 选择目标，在工具参数最外层传入 documentId；修改还需提供读取到的 expectedRevision。"}};
            const auto command = execute && args.contains("command") && args["command"].is_string() ? args["command"].get<std::string>() : tool;
            if (execute) details["command"] = command;
            throw CommandError(code, command + "：" + message, std::move(details));
        };
        if (!effective.contains("documentId")) {
            if (effective.contains("workspaceId")) reject("invalid_arguments", "已指定 workspaceId，文档级命令仍需明确的 documentId，不能根据分页猜测目标。");
            if (boundDocumentId_.empty() && documentBindings_.size() == 1)
                reject("invalid_arguments", "当前分页没有目标预制，请新建预制或明确指定目标 documentId。");
            if (documentBindings_.size() != 1) reject("invalid_arguments", documentBindings_.empty()
                ? "缺少 documentId，当前没有绑定的目标预制，请先打开或新建预制。"
                : "缺少 documentId，本轮绑定了多个预制，请明确指定目标。可用目标见 error.details.documents。");
            effective["documentId"] = documentBindings_.begin()->first;
        }
        if (!effective["documentId"].is_string() || effective["documentId"].get<std::string>().empty())
            reject("invalid_arguments", "documentId 必须为非空字符串，请使用工具返回的文档标识。");
        const auto id = effective["documentId"].get<std::string>();
        const auto binding = documentBindings_.find(id);
        if (binding == documentBindings_.end()) reject(!execute && documentBindings_.size() <= 1 ? "wrong_document" : "unknown_document", "documentId 未绑定到本轮，请从可用目标中选择或先打开目标预制。");
        if (!binding->second.document || !binding->second.document->hasDocument() || binding->second.document->identity() != id)
            reject("document_closed", "目标预制已关闭、尚未加载或身份已变化，请重新读取可用文档。");
        if (finishedDocuments_.count(id)) reject("editing_finished", "目标预制本轮编辑已结束，请开始新轮次。");
        if (!key.empty() && pinned == resolvedTargets_.end())
            require(resolvedTargets_.size() < 4096, "session_limit", "本轮操作过多，请开始新轮次");
        if (!approvedArguments_.is_null() && nlohmann::json(approvedArguments_) == nlohmann::json(args)) approvedArguments_ = effective;
        auto result = dispatch(tool, effective);
        const bool approval = result.contains("error") && result["error"].value("code", "") == "approval_required";
        const bool question = result.contains("error") && result["error"].value("code", "") == "user_input_required";
        if (!key.empty() && (result.value("ok", false) || approval || question))
            resolvedTargets_[key] = {args, id, finish && result.value("ok", false) ? result : ordered_json()};
        if (approval) {
            // The UI approves exactly the original request; only execution uses the pinned target.
            pendingApproval_ = args; result["arguments"] = args;
        }
        return result;
    } catch (const CommandError& e) {
        return {{"ok", false}, {"turnId", turnId_}, {"verification", verificationStatus()},
            {"error", {{"code", e.code}, {"message", e.what()}, {"details", e.details}}}};
    }
}

ordered_json EditorCommands::dispatch(const std::string& tool, const ordered_json& args) {
    struct RouteScope {
        EditorCommands* owner = nullptr;
        bool active = false;
        std::shared_ptr<inspector::EditDocument> document;
        std::vector<int> selectedNodes;
        std::vector<uint64_t> selectedTokens;
        std::string cwd, boundDocumentId;
        ~RouteScope() {
            if (!active) return;
            owner->document_ = std::move(document);
            owner->selectedNodes_ = std::move(selectedNodes);
            owner->selectedTokens_ = std::move(selectedTokens);
            owner->cwd_ = std::move(cwd);
            owner->boundDocumentId_ = std::move(boundDocumentId);
        }
    } route{this};
    try {
        require(args.is_object(), "invalid_arguments", "参数必须为 JSON 对象");
        if (!turnId_.empty() && (tool != "prefab_get_context" || args.contains("turnId")))
            require(args.contains("turnId") && args["turnId"].is_string() && args["turnId"] == turnId_, "stale_turn", "轮次已失效，请读取当前上下文");
        if (tool == "prefab_get_capabilities") {
            require(!taskFinished_,"editing_finished","本轮任务已结束"); extendedTask_ = true;
            auto list=ordered_json::array();
            for(auto item:editorCapabilities()) {
                if(args.contains("category") && item["category"]!=stringField(args,"category"))continue;
                if(args.contains("command") && item["command"]!=stringField(args,"command"))continue;
                item["available"]=item.value("core",false)||bool(executeCommandCallback);
                item["requiresDocument"]=item["scope"]=="document";
                if(item["requiresDocument"].get<bool>()&&!std::any_of(documentBindings_.begin(),documentBindings_.end(),[](const auto& entry){return entry.second.document&&entry.second.document->hasDocument();})) {
                    item["available"]=false;item["unavailableReason"]="需要先打开或新建目标预制";
                }
                if(item["command"]=="property.apply")for(const auto& tool:editorToolSchemas())if(tool["name"]=="prefab_apply_operations")item["inputSchema"]["properties"]["operations"]=tool["inputSchema"]["properties"]["operations"];
                if(!args.contains("category")&&!args.contains("command"))item.erase("inputSchema");
                list.push_back(std::move(item));
            }
            return {{"ok",true},{"turnId",turnId_},{"commands",list},{"saving","Only when requested; ordinary edits remain in memory"}};
        }
        if (tool == "prefab_wait_job" || tool == "prefab_cancel_job" || tool == "prefab_finish_task") {
            if(taskFinished_&&tool=="prefab_finish_task")return completion_;
            require(!taskFinished_,"editing_finished","本轮任务已结束"); extendedTask_=true;
            if(tool!="prefab_finish_task")require(!stringField(args,"jobId").empty(),"invalid_arguments","jobId 不能为空");
            if(args.contains("timeoutMs"))require(args["timeoutMs"].is_number_integer()&&args["timeoutMs"].get<int64_t>()>=0&&args["timeoutMs"].get<int64_t>()<=30000,"invalid_arguments","timeoutMs 必须在 0 到 30000 之间");
            if(tool=="prefab_finish_task" && verificationStatus().value("required",false))
                throw CommandError("verification_required","修改后尚未完成验收，请读取 verification 中的待检查项后重试",verificationStatus());
            require(bool(taskCallback),"unavailable","任务服务未连接");
            auto result=taskCallback({{"tool",tool},{"arguments",args}});
            if(tool=="prefab_finish_task" && result.value("ok",false)) {
                taskFinished_=finished_=true;
                completion_={{"ok",true},{"editingFinished",true},{"turnId",turnId_},{"summary",summary()}};
            }
            return result;
        }
        if (tool == "prefab_execute_command") { require(!taskFinished_,"editing_finished","本轮任务已结束"); extendedTask_=true; return executeCommand(args); }
        const bool hostDocumentTool = tool == "prefab_list_documents" || tool == "prefab_open_document" || tool == "prefab_wait_document";
        if (!hostDocumentTool && args.contains("documentId")) {
            require(args["documentId"].is_string() && !args["documentId"].get<std::string>().empty(), "invalid_arguments", "documentId 必须是非空字符串");
            const auto requested = args["documentId"].get<std::string>();
            if (requested != boundDocumentId_) {
                const auto found = documentBindings_.find(requested);
                const bool legacyUnknown = found == documentBindings_.end() && documentBindings_.size() <= 1;
                if (!legacyUnknown)
                    require(found != documentBindings_.end(), "unknown_document", "documentId 未绑定到当前轮次，请先调用 prefab_open_document 并等待完成");
                if (found == documentBindings_.end()) {
                    // Leave the primary binding selected so apply()/finish() reports wrong_document.
                } else {
                require(found->second.document && found->second.document->hasDocument(), "document_closed", "目标文档已关闭或尚未加载");
                route.document = document_;
                route.selectedNodes = selectedNodes_;
                route.selectedTokens = selectedTokens_;
                route.cwd = cwd_;
                route.boundDocumentId = boundDocumentId_;
                route.active = true;
                document_ = found->second.document;
                selectedNodes_ = found->second.selectedNodes;
                selectedTokens_ = found->second.selectedTokens;
                cwd_ = found->second.cwd;
                boundDocumentId_ = requested;
                }
            }
        }
        if (finishedDocuments_.count(boundDocumentId_)) {
            if (tool == "prefab_finish_editing" && finishArgumentsByDocument_.count(boundDocumentId_) &&
                nlohmann::json(args) == nlohmann::json(finishArgumentsByDocument_.at(boundDocumentId_)))
                return completionByDocument_.at(boundDocumentId_);
            if (tool == "prefab_apply_operations" && args.contains("requestId") && args["requestId"].is_string()) {
                const auto receipt = receipts_.find(args["requestId"].get<std::string>());
                if (receipt != receipts_.end() && nlohmann::json(receipt->second.arguments) == nlohmann::json(args)) {
                    auto result = receipt->second.result; result["replayed"] = true; return result;
                }
            }
            throw CommandError("editing_finished", "该预制本轮编辑已结束，请操作其它目标或开始新一轮");
        }
        // A sealed turn must not consult the now editable document, even after Save As.
        if (finished_) {
            if (tool == "prefab_finish_editing" && nlohmann::json(args) == nlohmann::json(finishArguments_)) return completion_;
            if (tool == "prefab_apply_operations" && args.contains("requestId") && args["requestId"].is_string()) {
                const auto receipt = receipts_.find(args["requestId"].get<std::string>());
                if (receipt != receipts_.end() && nlohmann::json(receipt->second.arguments) == nlohmann::json(args)) {
                    auto result = receipt->second.result; result["replayed"] = true; return result;
                }
            }
            throw CommandError("editing_finished", "本轮编辑已结束，不再接受文档操作；请在下一轮提出新的修改");
        }
        if (tool == "prefab_list_documents") {
            require(bool(listDocumentsCallback), "unavailable", "文档列表尚未连接");
            return listDocumentsCallback(args);
        }
        if (tool == "prefab_open_document") {
            require(bool(openDocumentCallback), "unavailable", "文档打开尚未连接");
            stringField(args, "path");
            return openDocumentCallback(args);
        }
        if (tool == "prefab_wait_document") {
            require(bool(waitDocumentCallback), "unavailable", "文档等待尚未连接");
            stringField(args, "requestId");
            if (args.contains("timeoutMs")) {
                require(args["timeoutMs"].is_number_integer(), "invalid_arguments", "timeoutMs 必须为整数");
                require(args["timeoutMs"].get<int>() >= 0 && args["timeoutMs"].get<int>() <= 30000, "invalid_arguments", "timeoutMs 必须在 0 到 30000 之间");
            }
            return waitDocumentCallback(args);
        }
        if (tool == "prefab_locate_ui_query" || tool == "prefab_search_resources") {
            const bool loaded = document_ && document_->hasDocument();
            require(!args.contains("documentId") || (loaded && args["documentId"] == boundDocumentId_),
                    "unknown_document", "目标文档未绑定到当前轮次");
            require(loaded ? document_->identity() == boundDocumentId_ : !turnId_.empty() && boundDocumentId_.empty(),
                    "document_closed", "目标文档已替换或没有工作区轮次");
            if (tool == "prefab_locate_ui_query") {
                if (loaded && !document_->projectContextPath().empty()) return locateUiQuery(document_->projectContextPath());
                return locateUiQuery(u8path(cwd_));
            }
            stringField(args, "query"); const auto limit = args.value("limit", 30);
            require(limit >= 1 && limit <= 100, "invalid_arguments", "limit 必须在 1 到 100 之间");
            if (args.contains("type")) stringField(args, "type");
            require(bool(searchResources), "unavailable", "资源搜索尚未连接");
            auto result = context();
            result["data"] = searchResources(args);
            return result;
        }
        if(tool=="prefab_get_context" && (!document_ || !document_->hasDocument())) {
            require(!turnId_.empty(),"document_closed","没有活动文档或工作区轮次"); return context();
        }
        auto result = context();
        if (tool == "prefab_get_context") return result;
        if (tool == "prefab_ask_user") {
            const auto question = stringField(args, "question");
            require(!question.empty() && question.size() <= 8000, "invalid_arguments", "问题必须为 1 到 8000 字节");
            auto options = args.value("options", ordered_json::array());
            require(options.is_array() && options.size() <= 8, "invalid_arguments", "选项必须为最多 8 项的数组");
            for (const auto& option : options) require(option.is_string() && !option.get<std::string>().empty() && option.get<std::string>().size() <= 1000, "invalid_arguments", "选项必须为 1 到 1000 字节的字符串");
            return {{"ok", false}, {"turnId", turnId_}, {"error", {{"code", "user_input_required"}, {"message", question}}}, {"question", question}, {"options", options}};
        }
        require(document_ && document_->hasDocument() && document_->identity() == boundDocumentId_, "document_closed", "目标文档已关闭或替换");
        if (tool == "prefab_search_bound_script") return searchBoundScripts(*document_, cwd_, args);
        if (tool == "prefab_apply_operations") return apply(args);
        if (tool == "prefab_finish_editing") return finish(args);
        if (tool == "prefab_get_tree") {
            const auto references = referenceNodeList(referenceNodes, document_->identity());
            std::map<int, std::vector<const ordered_json*>> referenceChildren;
            for (const auto& entry : references) if (entry.is_object())
                referenceChildren[entry.value("parent", -1)].push_back(&entry);
            int root = rootId(document_->doc.arr);
            bool referenceRoot = false;
            if (args.contains("root")) {
                const auto& value = args["root"];
                const int requested = value.is_object() && value.contains("id") && value["id"].is_number_integer()
                    ? value["id"].get<int>() : 0;
                if (requested < 0) {
                    const auto* node = findReferenceNode(references, requested);
                    require(node && tokenField(*node) == tokenField(value), "invalid_reference", "参考图节点引用已失效，请重新读取节点树");
                    root = requested; referenceRoot = true;
                } else root = resolve(*document_, value);
            }
            if (!referenceRoot) require(isNode(document_->doc.arr[root]), "invalid_reference", "树根必须为节点");
            const int depth = args.value("depth", 8);
            require(depth >= 0 && depth <= 64, "invalid_arguments", "depth 必须在 0 到 64 之间");
            result["nodes"] = ordered_json::array();
            std::vector<std::pair<int, int>> pending{{root, 0}};
            std::set<int> emitted;
            while (!pending.empty()) {
                const auto entry = pending.back(); pending.pop_back();
                if (!emitted.insert(entry.first).second) continue;
                ordered_json node, children = ordered_json::array();
                if (entry.first < 0) {
                    const auto* nodeRef = findReferenceNode(references, entry.first);
                    if (!nodeRef) continue;
                    node = referenceNodeSummary(*nodeRef);
                } else {
                    node = objectSummary(*document_, entry.first);
                    for (int child : childIds(document_->doc.arr, entry.first)) children.push_back(child);
                }
                const auto extra = referenceChildren.find(entry.first);
                if (extra != referenceChildren.end())
                    for (const auto* child : extra->second) children.push_back(child->value("id", 0));
                node["children"] = children; node["depth"] = entry.second;
                result["nodes"].push_back(std::move(node));
                if (entry.second < depth)
                    for (auto it = children.rbegin(); it != children.rend(); ++it) pending.push_back({it->get<int>(), entry.second + 1});
            }
        } else if (tool == "prefab_get_properties") {
            const auto& objectRef = args.at("object");
            const int requested = objectRef.is_object() && objectRef.contains("id") && objectRef["id"].is_number_integer()
                ? objectRef["id"].get<int>() : 0;
            if (requested < 0) {
                const auto references = referenceNodeList(referenceNodes, document_->identity());
                const auto* node = findReferenceNode(references, requested);
                require(node && tokenField(*node) == tokenField(objectRef), "invalid_reference", "参考图节点引用已失效，请重新读取节点树");
                result["object"] = referenceNodeSummary(*node);
                result["properties"] = ordered_json::array();
                auto addProperty = [&](const char* key, const char* label, const char* type) {
                    ordered_json property = {{"name", key}, {"label", label}, {"path", std::string("/") + key}, {"type", type},
                        {"readOnly", true}, {"array", false}, {"integer", std::string(type) == "integer"}};
                    if (node->contains(key)) property["value"] = (*node)[key];
                    result["properties"].push_back(std::move(property));
                };
                addProperty("name", "名称", "string");
                addProperty("path", "参考图文件", "string");
                addProperty("imageWidth", "图像宽度", "integer");
                addProperty("imageHeight", "图像高度", "integer");
                addProperty("x", "X", "number");
                addProperty("y", "Y", "number");
                addProperty("width", "宽度", "number");
                addProperty("height", "高度", "number");
                addProperty("opacity", "不透明度", "number");
                addProperty("visible", "可见", "boolean");
                result["references"] = ordered_json::array();
                return result;
            }
            const int id = resolve(*document_, objectRef);
            const auto& object = document_->doc.arr[id];
            result["positionControl"] = validation::positionControl(*document_,id);
            result["object"] = objectSummary(*document_, id); result["properties"] = ordered_json::array();
            for (const char* key : {"_name", isNode(object) ? "_active" : "_enabled"})
                result["properties"].push_back(propertyInfo(object, inspector::propertyFor(object, key)));
            for (const auto& property : document_->listProperties(id)) result["properties"].push_back(propertyInfo(object, property));
            result["references"] = ordered_json::array();
            std::set<int> seen;
            auto collect = [&](auto&& self, const ordered_json& value) -> void {
                const int referenced = refId(value);
                if (document_->validObject(referenced) && seen.insert(referenced).second)
                    result["references"].push_back(objectSummary(*document_, referenced));
                if (value.is_structured()) for (const auto& child : value) self(self, child);
            };
            for (const auto& property : result["properties"]) collect(collect, property["value"]);
        } else if (tool == "prefab_get_component_catalog") {
            result["components"] = ordered_json::array();
            for (const auto& component : inspector::componentCatalog(document_->isDxProject())) result["components"].push_back({{"type", component.type},
                {"name", component.name}, {"category", component.category}, {"defaults", component.defaults}});
        } else if (tool == "prefab_capture_screenshot") {
            require(bool(captureScreenshot), "unavailable", "截图尚未连接"); result["data"] = captureScreenshot(args);
        } else if (tool == "prefab_capture_node_screenshot") {
            require(bool(captureNodeScreenshot), "unavailable", "节点截图尚未连接"); result["data"] = captureNodeScreenshot(args);
        } else if (tool == "prefab_inspect_node_visual") {
            require(!args.contains("includeImage") || args["includeImage"].is_boolean(), "invalid_arguments", "includeImage 必须为布尔值");
            require(bool(inspectNodeVisual), "unavailable", "节点视觉分析尚未连接"); result["data"] = inspectNodeVisual(args);
        } else throw CommandError("unknown_tool", "未知工具：" + tool);
        verification_.observed(*document_,tool,args,result);
        referenceReviews_.observeLayout(*document_,result,referenceReviewStamp);
        result["verification"] = verificationStatus(boundDocumentId_);
        return result;
    } catch (const CommandError& e) {
        return {{"ok", false}, {"documentId", document_ ? document_->identity() : ""}, {"revision", document_ ? document_->revision : 0},
            {"verification",verificationStatus()}, {"error", {{"code", e.code}, {"message", e.what()}, {"details",e.details}}}};
    } catch (const std::exception& e) {
        return {{"ok", false}, {"error", {{"code", "invalid_arguments"}, {"message", e.what()}}}};
    }
}
} // namespace prefab_ai
