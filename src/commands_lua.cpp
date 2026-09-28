// commands_lua.cpp — lua 子命令：Lua 脚本动态子控件分析（lua_analyzer 移植）
//
// 对应参考实现 analyze_lua_file_detailed / analyze_lua_file：
//   lua --script PATH [--client-mui R] [--context 上下文.json] [--pretty]
//   lua --dir DIR [--client-mui R] [--limit N] [--pretty]     # 批量（无上下文）
#include "json_util.h"
#include "lua_analyzer.h"
#include "render_cli.h"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace {

ordered_json widgetsToJson(const std::vector<pr::DynamicWidget>& widgets) {
    ordered_json arr = ordered_json::array();
    for (const pr::DynamicWidget& w : widgets) {
        ordered_json o = ordered_json::object();
        o["prefab_name"] = w.prefabName;
        o["parent_var"] = w.parentVar;
        o["line_number"] = w.lineNumber;
        o["is_conditional"] = w.isConditional;
        o["source"] = w.source;
        arr.push_back(std::move(o));
    }
    return arr;
}

ordered_json childCallsToJson(const std::vector<pr::LuaScriptCall>& calls) {
    ordered_json arr = ordered_json::array();
    for (const pr::LuaScriptCall& c : calls) {
        ordered_json o = ordered_json::object();
        o["target_var"] = c.targetVar;
        o["method_name"] = c.methodName;
        o["line_number"] = c.lineNumber;
        ordered_json args = ordered_json::object();
        for (const auto& kv : c.prefabArgs) args[std::to_string(kv.first)] = kv.second;
        o["prefab_args"] = std::move(args);
        arr.push_back(std::move(o));
    }
    return arr;
}

bool parseContexts(const fs::path& path, std::vector<pr::LuaScriptCall>& out, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { err = "无法打开上下文文件: " + path.u8string(); return false; }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ordered_json doc;
    try {
        doc = ordered_json::parse(text);
    } catch (const std::exception& e) {
        err = std::string("上下文 JSON 解析失败: ") + e.what();
        return false;
    }
    if (doc.is_object()) doc = ordered_json::array({doc});
    if (!doc.is_array()) { err = "上下文需为对象或对象数组"; return false; }
    for (const ordered_json& e : doc) {
        pr::LuaScriptCall call;
        call.targetVar = pr::strOr(pr::member(e, "target_var"), "");
        call.methodName = pr::strOr(pr::member(e, "method_name"), "");
        call.lineNumber = pr::intOr(pr::member(e, "line_number"), 0);
        const ordered_json& args = pr::member(e, "prefab_args");
        if (args.is_object()) {
            for (auto it = args.begin(); it != args.end(); ++it) {
                int pos = 0;
                try { pos = std::stoi(it.key()); } catch (const std::exception&) { continue; }
                std::vector<std::string> names;
                if (it.value().is_array()) {
                    for (const ordered_json& n : it.value()) {
                        if (n.is_string()) names.push_back(n.get<std::string>());
                    }
                }
                call.prefabArgs[pos] = names;
            }
        }
        out.push_back(std::move(call));
    }
    return true;
}

} // namespace

int cmdLua(const Args& a) {
    const std::string clientMui = a.optPresent("client-mui") ? a.get("client-mui") : "";
    std::vector<pr::LuaScriptCall> contexts;
    if (a.optPresent("context")) {
        std::string err;
        if (!parseContexts(u8path(a.get("context")), contexts, err)) {
            printErr(err);
            return 2;
        }
    }
    const std::vector<pr::LuaScriptCall>* ctxPtr = contexts.empty() ? nullptr : &contexts;

    if (a.optPresent("script")) {
        std::string script = a.get("script");
        fs::path luaPath;
        std::error_code ec;
        if (fs::exists(u8path(script), ec)) {
            luaPath = u8path(script);
        } else if (!clientMui.empty()) {
            luaPath = pr::resolveLuaPath(script, u8path(clientMui));
        } else {
            printErr("--script 路径不存在，且未提供 --client-mui 以解析相对路径: " + script);
            return 2;
        }
        const pr::LuaAnalysis analysis = pr::analyzeLuaFileDetailed(luaPath, ctxPtr);
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["script"] = luaPath.u8string();
        out["widgets"] = widgetsToJson(analysis.widgets);
        out["child_calls"] = childCallsToJson(analysis.childCalls);
        printJson(out, a.has("pretty"));
        return 0;
    }

    if (a.optPresent("dir")) {
        const fs::path dir = u8path(a.get("dir"));
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            printErr("--dir 不是目录: " + a.get("dir"));
            return 2;
        }
        int limit = 0;
        if (a.optPresent("limit") && !parseIntStrict(a.get("limit"), limit, 0, 1000000)) {
            printErr("--limit 需要 0..1000000 的整数");
            return 2;
        }
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            std::string name = it->path().filename().u8string();
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".lua") == 0) files.push_back(it->path());
        }
        std::sort(files.begin(), files.end(),
                  [](const fs::path& x, const fs::path& y) { return x.u8string() < y.u8string(); });
        if (limit > 0 && static_cast<size_t>(limit) < files.size()) files.resize(static_cast<size_t>(limit));

        ordered_json results = ordered_json::array();
        for (const fs::path& f : files) {
            const pr::LuaAnalysis analysis = pr::analyzeLuaFileDetailed(f, nullptr);
            ordered_json e = ordered_json::object();
            e["script"] = fs::relative(f, dir, ec).generic_string();
            e["widgets"] = widgetsToJson(analysis.widgets);
            e["child_calls"] = childCallsToJson(analysis.childCalls);
            results.push_back(std::move(e));
        }
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["dir"] = dir.u8string();
        out["count"] = results.size();
        out["results"] = std::move(results);
        printJson(out, a.has("pretty"));
        return 0;
    }

    printErr("用法: prefab_render lua (--script PATH | --dir DIR) [--client-mui R] "
             "[--context 上下文.json] [--limit N] [--pretty]");
    return 2;
}