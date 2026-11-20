#pragma once
// lua_analyzer.h — 分析 Lua 脚本中的动态子控件加载（对应参考实现的 lua_analyzer.py）
#include "prefab_cli.h"

namespace pr {

struct DynamicWidget {
    std::string prefabName;
    std::string parentVar;
    int lineNumber = 0;
    bool isConditional = false;
    std::string source;
};

struct LuaScriptCall {
    std::string targetVar;
    std::string methodName;
    std::map<int, std::vector<std::string>> prefabArgs;  // 参数位（1 起）→ PREFAB_ID 名
    int lineNumber = 0;
};

struct LuaAnalysis {
    std::vector<DynamicWidget> widgets;
    std::vector<LuaScriptCall> childCalls;
};

// 同一进程共享成功读取的脚本及按调用参数分析的结果。指针在进程内有效；
// 无动态控件的脚本返回空结果，读取失败返回 nullptr，后续调用可重试。
const LuaAnalysis* cachedLuaFileAnalysis(const fs::path& luaPath,
                                         const std::vector<LuaScriptCall>* callContexts = nullptr);

// 解析 Lua 文件，返回动态控件与子脚本调用（对应 analyze_lua_file_detailed）
LuaAnalysis analyzeLuaFileDetailed(const fs::path& luaPath,
                                   const std::vector<LuaScriptCall>* callContexts = nullptr);

// 仅返回动态控件（对应 analyze_lua_file）
std::vector<DynamicWidget> analyzeLuaFile(const fs::path& luaPath);

// LuaBind.scriptPath → 绝对路径（对应 resolve_lua_path）
fs::path resolveLuaPath(const std::string& scriptPath, const fs::path& clientMuiRoot);

} // namespace pr
