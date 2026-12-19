// lua_analyzer.cpp — 对应参考实现的 lua_analyzer.py
//
// 端口策略：Python 侧全部基于 re 模块，这里用标准库 std::regex（ECMAScript 方言，
// 无外部依赖）。已逐条核对并对齐的差异：
//   * 命名组 (?P<x>...) → 改为编号组（ECMAScript 不支持命名组）。
//   * \w/\b 为 ASCII 语义（Python 为 Unicode）；Lua 标识符为 ASCII，CJK 只出现在
//     字符串/注释中，不影响这些模式。
//   * 行为对齐点：content.split("\n")（**保留** \r，CRLF 文件每行尾带 \r）、
//     BOM 不被 strip（U+FEFF 非空白）、`--` 单行注释截断、\b 词边界。
//   * str.strip() 按 Python 的 Unicode 空白集实现。
#include "lua_analyzer.h"

#include "font_tables.h"
#include "lua_file_cache.h"
#include "prof.h"

#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <tuple>

namespace pr {
namespace {

using Candidate = std::pair<std::string, bool>;

// ------------------------------------------------------------------ 基础工具

bool isPySpace(uint32_t cp) {
    switch (cp) {
        case 0x20: case 0x09: case 0x0A: case 0x0D: case 0x0C: case 0x0B:
        case 0x85: case 0xA0: case 0x1680:
        case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            return cp >= 0x2000 && cp <= 0x200A;
    }
}

// Python str.strip()
std::string pyStrip(const std::string& s) {
    const std::vector<uint32_t> cps = utf8ToCodepoints(s);
    size_t b = 0, e = cps.size();
    while (b < e && isPySpace(cps[b])) b++;
    while (e > b && isPySpace(cps[e - 1])) e--;
    return codepointsToUtf8(std::vector<uint32_t>(cps.begin() + b, cps.begin() + e));
}

// line.split("--", 1)[0]
std::string stripComment(const std::string& line) {
    const size_t p = line.find("--");
    return p == std::string::npos ? line : line.substr(0, p);
}

std::vector<std::smatch> findAll(const std::regex& re, const std::string& s) {
    std::vector<std::smatch> out;
    for (std::sregex_iterator it(s.begin(), s.end(), re), end; it != end; ++it) out.push_back(*it);
    return out;
}

// 字面量前置过滤：正则所需的子串不存在时必然不匹配，可安全跳过（纯提速，不改行为）
inline bool hasLiteral(const std::string& s, const char* lit) {
    return s.find(lit) != std::string::npos;
}

// 模拟 Python re.match（要求匹配从串首开始；模式内的 $ 自行锚定串尾）
bool matchAtStart(const std::regex& re, const std::string& s, std::smatch& m) {
    if (!std::regex_search(s, m, re)) return false;
    return m.prefix().length() == 0;
}

// ------------------------------------------------------------------ 正则表

const std::regex kAddPrefabDirect(R"re((?:UIHelper|UIMgr)[\.:]+AddPrefab\s*\(\s*PREFAB_ID\.(\w+)\s*,\s*self\.(\w+))re");
const std::regex kAddPrefabVar(R"re((?:UIHelper|UIMgr)[\.:]+AddPrefab\s*\(\s*(\w+(?:\.\w+)*(?:\[.*?\])*)\s*,\s*(\w+(?:\.\w+)*(?:\[.*?\])*))re");
const std::regex kPrefabVarAssign(R"re(\b(?:local\s+)?(\w+)\s*=\s*PREFAB_ID\.(\w+))re");
const std::regex kSelfFieldAssign(R"re(\bself\.(\w+)\s*=\s*(.+))re");
const std::regex kLocalAssign(R"re(\b(?:local\s+)?(\w+)\s*=\s*(.+))re");
const std::regex kPrefabPoolNew(R"re(PrefabPool\.New\s*\(([^)]*)\))re");
const std::regex kPoolAllocate(R"re((self\.\w+|\w+)\s*:\s*Allocate\s*\((.*)\))re");
const std::regex kGetBindScript(R"re((?:local\s+)?(self\.\w+|\w+)\s*=\s*UIHelper\.GetBindScript\s*\(\s*self\.(\w+)\s*\))re");
const std::regex kUiPrefabComponentCreate(R"re((?:local\s+)?(self\.\w+|\w+)\s*=\s*require\s*\(\s*["']Lua[\\/]+UI[\\/]+Map[\\/]+Component[\\/]+UIPrefabComponent["']\s*\)\s*:\s*CreateInstance\s*\(\s*\))re");
const std::regex kUiPrefabComponentInit(R"re((self\.\w+|\w+)\s*:\s*Init\s*\((.*)\))re");
const std::regex kScriptMethodCall(R"re((self\.\w+|\w+)\s*:\s*(\w+)\s*\((.*)\))re");
const std::regex kDirectBindCall(R"re(UIHelper\.GetBindScript\s*\(\s*self\.(\w+)\s*\)\s*:\s*(\w+)\s*\((.*)\))re");
const std::regex kMethodDef(R"re(^\s*function\s+\w+\s*:\s*(\w+)\s*\(([^)]*)\))re");
const std::regex kSelfMethodCall(R"re(\bself\s*:\s*(\w+)\s*\((.*)\))re");
const std::regex kTableEntry(R"re(\[\s*PREFAB_ID\.(\w+)\s*\]\s*=\s*PREFAB_ID\.(\w+))re");
const std::regex kScrollListCreate(R"re(UIScrollList\s*\.\s*Create\s*\()re");
const std::regex kScrollListNew(R"re(UIScrollList\s*\.\s*New\s*\()re");
const std::regex kListNode(R"re(listNode\s*=\s*self\.(\w+))re");
const std::regex kReturnPrefabId(R"re(return\s+PREFAB_ID\.(\w+))re");
const std::regex kSelfField(R"re(self\.(\w+))re");
const std::regex kTableValue(R"re(PREFAB_ID\.(\w+))re");
const std::regex kScanTableBody(R"re((?:local\s+)?(\w+)\s*=\s*\{)re");
const std::regex kBracketIndex(R"re((\w+)\s*\[\s*(.+?)\s*\]$)re");
const std::regex kDotField(R"re((\w+)\.\w+$)re");
const std::regex kSimpleWord(R"re(^\w+$)re");
const std::regex kParentSelfField(R"re(self\.(\w+)\s*$)re");
const std::regex kParentSelfBracket(R"re(self\.(\w+)\s*\[)re");
const std::regex kExtractPoolLhs(R"re((?:local\s+)?([\w.]+)\s*=\s*(?:.*\bor\s*)?$)re");
const std::regex kCondEnd(R"re(^(end|until)\b)re");
const std::regex kCondIf(R"re(^(if|elseif)\b)re");
const std::regex kWordEnd(R"re(\bend\b)re");
const std::regex kPrefabIdSearch(R"re(PREFAB_ID\.(\w+))re");

// ------------------------------------------------------------------ 容器工具

using VarMap = std::map<std::string, std::vector<Candidate>>;
// 参数桶：参数名 → PREFAB_ID 名列表（对应 Python 的 Dict[str, List[str]]）
using ParamBucket = std::map<std::string, std::vector<std::string>>;
// 方法参数表：方法名 → 参数桶（对应 Python 的 Dict[str, Dict[str, List[str]]]）
using MethodParamMap = std::map<std::string, ParamBucket>;

bool appendName(ParamBucket& mapping, const std::string& varName, const std::string& prefabName) {
    std::vector<std::string>& bucket = mapping[varName];
    if (std::find(bucket.begin(), bucket.end(), prefabName) != bucket.end()) return false;
    bucket.push_back(prefabName);
    return true;
}

std::vector<Candidate> uniqueCandidates(const std::vector<Candidate>& candidates) {
    std::set<std::pair<std::string, bool>> seen;
    std::vector<Candidate> result;
    for (const Candidate& c : candidates) {
        const auto key = std::make_pair(c.first, c.second);
        if (seen.count(key)) continue;
        seen.insert(key);
        result.push_back(c);
    }
    return result;
}

std::vector<std::string> candidateNames(const std::vector<Candidate>& candidates) {
    std::vector<std::string> names;
    for (const Candidate& c : candidates) {
        if (std::find(names.begin(), names.end(), c.first) == names.end()) names.push_back(c.first);
    }
    return names;
}

std::vector<std::string> splitByComma(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        const size_t p = s.find(sep, start);
        if (p == std::string::npos) { out.push_back(s.substr(start)); break; }
        out.push_back(s.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

// ------------------------------------------------------------------ 参数切分

std::vector<std::string> splitArgs(const std::string& argsText) {
    std::vector<std::string> args;
    std::string cur;
    int depth = 0;
    char quote = 0;
    size_t i = 0;
    while (i < argsText.size()) {
        const char ch = argsText[i];
        if (quote) {
            cur.push_back(ch);
            if (ch == quote && (i == 0 || argsText[i - 1] != '\\')) quote = 0;
        } else {
            if (ch == '"' || ch == '\'') { quote = ch; cur.push_back(ch); }
            else if (ch == '(' || ch == '[' || ch == '{') { depth++; cur.push_back(ch); }
            else if (ch == ')' || ch == ']' || ch == '}') { depth = std::max(0, depth - 1); cur.push_back(ch); }
            else if (ch == ',' && depth == 0) { args.push_back(pyStrip(cur)); cur.clear(); }
            else cur.push_back(ch);
        }
        i++;
    }
    const std::string tail = pyStrip(cur);
    if (!tail.empty() || !pyStrip(argsText).empty()) args.push_back(tail);
    return args;
}

std::string firstArg(const std::string& argsText) {
    const std::vector<std::string> args = splitArgs(argsText);
    return args.empty() ? "" : args[0];
}

// ------------------------------------------------------------------ 表体扫描

std::map<std::string, std::string> scanTableBodies(const std::string& content) {
    std::map<std::string, std::string> result;
    for (const std::smatch& m : findAll(kScanTableBody, content)) {
        const std::string name = m[1].str();
        const size_t start = static_cast<size_t>(m.position(0) + m.length(0));
        size_t depth = 1;
        size_t pos = start;
        const size_t n = content.size();
        while (pos < n && depth > 0) {
            const char ch = content[pos];
            if (ch == '{') depth++;
            else if (ch == '}') depth--;
            else if (ch == '"' || ch == '\'') {
                const char quote = ch;
                pos++;
                while (pos < n && content[pos] != quote) {
                    if (content[pos] == '\\') pos++;
                    pos++;
                }
            } else if (ch == '-' && pos + 1 < n && content[pos + 1] == '-') {
                while (pos < n && content[pos] != '\n') pos++;
            }
            pos++;
        }
        if (depth == 0) result[name] = content.substr(start, pos - 1 - start);
    }
    return result;
}

struct TableMaps {
    std::map<std::string, std::map<std::string, std::string>> entries;
    std::map<std::string, std::vector<std::string>> arrays;
};

TableMaps parseTableMaps(const std::string& content) {
    std::map<std::string, std::map<std::string, std::string>> tableMaps;
    std::map<std::string, std::vector<std::string>> tableArrayMaps;
    for (const auto& kv : scanTableBodies(content)) {
        std::map<std::string, std::string> entries;
        for (const std::smatch& e : findAll(kTableEntry, kv.second)) entries[e[1].str()] = e[2].str();
        if (!entries.empty()) {
            tableMaps[kv.first] = std::move(entries);
        } else {
            std::vector<std::string> values;
            for (const std::smatch& v : findAll(kTableValue, kv.second)) values.push_back(v[1].str());
            if (!values.empty()) tableArrayMaps[kv.first] = std::move(values);
        }
    }
    return {std::move(tableMaps), std::move(tableArrayMaps)};
}

// ------------------------------------------------------------------ 方法解析

struct MethodDef {
    std::string name;
    std::vector<std::string> params;
    int startLine = 0;
    int endLine = 0;
};

struct MethodTable {
    std::vector<std::string> order;                 // 首次出现顺序（对应 dict 插入顺序）
    std::map<std::string, MethodDef> methods;
};

MethodTable parseMethods(const std::vector<std::string>& lines) {
    std::vector<std::tuple<int, std::string, std::vector<std::string>>> starts;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& code = lines[i];
        if (!hasLiteral(code, "function")) continue;
        std::smatch m;
        if (!matchAtStart(kMethodDef, code, m)) continue;
        std::vector<std::string> params;
        for (const std::string& p : splitByComma(m[2].str(), ',')) {
            const std::string trimmed = pyStrip(p);
            if (!trimmed.empty()) params.push_back(trimmed);
        }
        starts.emplace_back(static_cast<int>(i) + 1, m[1].str(), params);
    }

    MethodTable table;
    for (size_t idx = 0; idx < starts.size(); idx++) {
        const int startLine = std::get<0>(starts[idx]);
        const std::string& name = std::get<1>(starts[idx]);
        const int endLine = (idx + 1 < starts.size()) ? std::get<0>(starts[idx + 1]) - 1
                                                      : static_cast<int>(lines.size());
        if (!table.methods.count(name)) table.order.push_back(name);
        MethodDef def;
        def.name = name;
        def.params = std::get<2>(starts[idx]);
        def.startLine = startLine;
        def.endLine = endLine;
        table.methods[name] = std::move(def);
    }
    return table;
}

std::string methodForLine(const MethodTable& table, int lineNumber) {
    for (const std::string& name : table.order) {
        const MethodDef& m = table.methods.at(name);
        if (m.startLine <= lineNumber && lineNumber <= m.endLine) return m.name;
    }
    return "";
}

// ------------------------------------------------------------------ 条件块判定

bool isConditionalBlock(const std::vector<std::string>& lines, int lineNumber) {
    if (lineNumber < 2) return false;
    int depth = 0;
    const int start = std::max(1, lineNumber - 5);
    for (int i = lineNumber - 1; i >= start; i--) {
        const std::string stripped = pyStrip(lines[static_cast<size_t>(i) - 1]);
        if (stripped.empty()) continue;
        if (stripped.rfind("function ", 0) == 0) return false;
        std::smatch m;
        if (matchAtStart(kCondEnd, stripped, m)) { depth += 1; continue; }
        if (matchAtStart(kCondIf, stripped, m)) {
            if (std::regex_search(stripped, kWordEnd)) continue;
            if (depth == 0) return true;
            depth -= 1;
        }
    }
    return false;
}

// ------------------------------------------------------------------ 表达式解析

const VarMap& emptyVarMap() { static const VarMap kEmpty; return kEmpty; }
const ParamBucket& emptyParamBucket() { static const ParamBucket kEmpty; return kEmpty; }

std::vector<Candidate> resolvePrefabExpr(
    const std::string& rawExpr,
    const VarMap& varCandidates,
    const VarMap& fieldCandidates,
    const ParamBucket& paramCandidates,
    const std::map<std::string, std::map<std::string, std::string>>& tableMaps,
    const std::map<std::string, std::vector<std::string>>* tableArrayMaps) {
    const std::string expr = pyStrip(rawExpr);
    if (expr.empty()) return {};

    {
        std::smatch direct;
        if (std::regex_search(expr, direct, kPrefabIdSearch) && expr.rfind("PREFAB_ID", 0) == 0) {
            return {{direct[1].str(), false}};
        }
    }

    {
        std::smatch tableMatch;
        if (matchAtStart(kBracketIndex, expr, tableMatch)) {
            const std::string tableName = tableMatch[1].str();
            const std::string keyExpr = tableMatch[2].str();
            auto tableIt = tableMaps.find(tableName);
            const std::map<std::string, std::string> kEmptyTable;
            const std::map<std::string, std::string>& table =
                tableIt == tableMaps.end() ? kEmptyTable : tableIt->second;
            std::vector<Candidate> results;
            for (const Candidate& keyCand : resolvePrefabExpr(
                     keyExpr, varCandidates, fieldCandidates, paramCandidates, tableMaps, tableArrayMaps)) {
                auto mapped = table.find(keyCand.first);
                if (mapped != table.end()) results.emplace_back(mapped->second, keyCand.second);
            }
            if (!results.empty()) return uniqueCandidates(results);
            if (tableArrayMaps != nullptr) {
                auto arrIt = tableArrayMaps->find(tableName);
                if (arrIt != tableArrayMaps->end() && !arrIt->second.empty()) {
                    std::vector<Candidate> out;
                    for (const std::string& name : arrIt->second)
                        out.emplace_back(name, arrIt->second.size() > 1);
                    return out;
                }
            }
            return {};
        }
    }

    if (expr.rfind("self.", 0) == 0) {
        auto it = fieldCandidates.find(expr);
        return it == fieldCandidates.end() ? std::vector<Candidate>{} : it->second;
    }

    {
        std::smatch wordMatch;
        if (matchAtStart(kSimpleWord, expr, wordMatch)) {
            auto vIt = varCandidates.find(expr);
            if (vIt != varCandidates.end()) return vIt->second;
            auto pIt = paramCandidates.find(expr);
            if (pIt == paramCandidates.end()) return {};
            std::vector<Candidate> out;
            for (const std::string& name : pIt->second) out.emplace_back(name, false);
            return out;
        }
    }

    {
        std::smatch dotMatch;
        if (matchAtStart(kDotField, expr, dotMatch)) {
            const std::string base = dotMatch[1].str();
            auto vIt = varCandidates.find(base);
            if (vIt != varCandidates.end()) return vIt->second;
            auto fIt = fieldCandidates.find(base);
            if (fIt != fieldCandidates.end()) return fIt->second;
        }
    }
    return {};
}

std::string parentVarFromExpr(const std::string& rawExpr) {
    const std::string expr = pyStrip(rawExpr);
    std::smatch m;
    if (matchAtStart(kParentSelfField, expr, m)) return m[1].str();
    if (matchAtStart(kParentSelfBracket, expr, m)) return m[1].str();
    return "";
}

std::string extractPoolLhs(const std::string& codeLine, size_t callStart) {
    const std::string prefix = codeLine.substr(0, std::min(callStart, codeLine.size()));
    std::smatch m;
    if (std::regex_search(prefix, m, kExtractPoolLhs)) return m[1].str();
    return "";
}

int parameterIndex(const MethodDef& method, const std::string& expression) {
    const auto it = std::find(method.params.begin(), method.params.end(), expression);
    return it == method.params.end() ? -1 : static_cast<int>(it - method.params.begin());
}

struct PoolAllocation {
    std::string method;
    std::string pool;
    std::string parent;
    int poolLine;
    bool conditional;
};

struct SelfMethodCall {
    std::string caller;
    std::vector<std::string> args;
    int line;
    bool conditional;
};

using SelfMethodCallers = std::map<std::string, std::vector<SelfMethodCall>>;
using ScopedPools = std::map<std::pair<std::string, std::string>, std::map<int, std::vector<Candidate>>>;

SelfMethodCallers collectSelfMethodCallers(const std::vector<std::string>& lines, const MethodTable& methods) {
    SelfMethodCallers callers;
    for (size_t index = 0; index < lines.size(); ++index) {
        const int line = static_cast<int>(index) + 1;
        if (!hasLiteral(lines[index], "self")) continue;
        for (const std::smatch& call : findAll(kSelfMethodCall, lines[index])) {
            const std::string callee = call[1].str();
            if (methods.methods.find(callee) == methods.methods.end()) continue;
            callers[callee].push_back({methodForLine(methods, line), splitArgs(call[2].str()), line,
                                       isConditionalBlock(lines, line)});
        }
    }
    return callers;
}

const std::vector<Candidate>* findScopedPool(const ScopedPools& pools, const std::string& scope,
                                             const std::string& name, int line) {
    const auto pool = pools.find({scope, name});
    if (pool == pools.end()) return nullptr;
    const auto next = pool->second.upper_bound(line);
    return next == pool->second.begin() ? nullptr : &std::prev(next)->second;
}

std::vector<DynamicWidget> resolveForwardedPool(const PoolAllocation& allocation, const MethodTable& methods,
                                              const SelfMethodCallers& callers, const VarMap& pools,
                                              const ScopedPools& scopedPools) {
    std::vector<DynamicWidget> widgets;
    std::set<std::tuple<std::string, std::string, std::string, int, bool>> visited;
    std::vector<PoolAllocation> pending{allocation};
    // Substitute both operands at the same call site to preserve pool/parent pairs.
    while (!pending.empty()) {
        const PoolAllocation current = std::move(pending.back());
        pending.pop_back();
        if (!visited.emplace(current.method, current.pool, current.parent, current.poolLine, current.conditional).second)
            continue;

        const std::string poolScope = methodForLine(methods, current.poolLine);
        const auto* candidates = findScopedPool(scopedPools, poolScope, current.pool, current.poolLine);
        const auto method = methods.methods.find(current.method);
        const int poolParam = !candidates && method != methods.methods.end() && poolScope == current.method
            ? parameterIndex(method->second, current.pool) : -1;
        const int parentParam = method == methods.methods.end() ? -1 : parameterIndex(method->second, current.parent);
        const std::string parent = parentVarFromExpr(current.parent);
        if (parentParam < 0 && parent.empty()) continue;
        if (poolParam >= 0 || parentParam >= 0) {
            const auto calls = callers.find(current.method);
            if (calls == callers.end()) continue;
            for (auto call = calls->second.rbegin(); call != calls->second.rend(); ++call) {
                if (std::max(poolParam, parentParam) >= static_cast<int>(call->args.size())) continue;
                pending.push_back({call->caller, poolParam >= 0 ? call->args[poolParam] : current.pool,
                                   parentParam >= 0 ? call->args[parentParam] : current.parent,
                                   poolParam >= 0 ? call->line : current.poolLine,
                                   current.conditional || call->conditional});
            }
            continue;
        }

        if (!candidates) {
            if (current.pool.rfind("self.", 0) == 0) {
                const auto pool = pools.find(current.pool);
                if (pool != pools.end()) candidates = &pool->second;
            } else if (!poolScope.empty()) {
                candidates = findScopedPool(scopedPools, "", current.pool, current.poolLine);
            }
        }
        if (!candidates) continue;
        for (const Candidate& candidate : *candidates) {
            widgets.push_back({candidate.first, parent, allocation.poolLine,
                               current.conditional || candidate.second || candidates->size() > 1, "PrefabPool"});
        }
    }
    return widgets;
}

// ------------------------------------------------------------------ 上下文播种与传播

MethodParamMap seedContextParams(const MethodTable& methods,
                                 const std::vector<LuaScriptCall>* callContexts) {
    MethodParamMap methodParams;
    if (callContexts == nullptr) return methodParams;
    for (const LuaScriptCall& ctx : *callContexts) {
        auto mIt = methods.methods.find(ctx.methodName);
        if (mIt == methods.methods.end()) continue;
        const MethodDef& method = mIt->second;
        ParamBucket& bucket = methodParams[ctx.methodName];
        for (const auto& kv : ctx.prefabArgs) {
            const int argPos = kv.first;
            if (argPos < 1 || argPos > static_cast<int>(method.params.size())) continue;
            const std::string& paramName = method.params[static_cast<size_t>(argPos) - 1];
            for (const std::string& prefabName : kv.second) appendName(bucket, paramName, prefabName);
        }
    }
    return methodParams;
}

void propagateSelfMethodParams(const std::vector<std::string>& lines, const MethodTable& methods,
                               MethodParamMap& methodParams) {
    for (int iter = 0; iter < 6; iter++) {
        bool changed = false;
        for (const std::string& methodName : methods.order) {
            auto srcIt = methodParams.find(methodName);
            if (srcIt == methodParams.end() || srcIt->second.empty()) continue;
            const ParamBucket& sourceParams = srcIt->second;
            const MethodDef& method = methods.methods.at(methodName);
            const VarMap& emptyVars = emptyVarMap();
            const VarMap& emptyFields = emptyVarMap();
            const std::map<std::string, std::map<std::string, std::string>> emptyTables;
            for (int ln = method.startLine; ln <= method.endLine; ln++) {
                const std::string& codeLine = lines[static_cast<size_t>(ln) - 1];
                if (!hasLiteral(codeLine, "self")) continue;
                for (const std::smatch& call : findAll(kSelfMethodCall, codeLine)) {
                    const std::string targetName = call[1].str();
                    auto targetIt = methods.methods.find(targetName);
                    if (targetIt == methods.methods.end()) continue;
                    const MethodDef& targetMethod = targetIt->second;
                    const std::vector<std::string> args = splitArgs(call[2].str());
                    ParamBucket& targetBucket = methodParams[targetName];
                    for (size_t index = 1; index <= args.size(); index++) {
                        if (index > targetMethod.params.size()) break;
                        const std::vector<std::string> names = candidateNames(resolvePrefabExpr(
                            args[index - 1], emptyVars, emptyFields, sourceParams, emptyTables, nullptr));
                        for (const std::string& prefabName : names) {
                            if (appendName(targetBucket, targetMethod.params[index - 1], prefabName))
                                changed = true;
                        }
                    }
                }
            }
        }
        if (!changed) break;
    }
}

// ------------------------------------------------------------------ 子调用记录

void recordChildCall(std::vector<LuaScriptCall>& childCalls, const std::string& targetVar,
                     const std::string& methodName, const std::string& argsText, int lineNumber,
                     const VarMap& varCandidates, const VarMap& fieldCandidates,
                     const ParamBucket& paramCandidates,
                     const std::map<std::string, std::map<std::string, std::string>>& tableMaps,
                     const std::map<std::string, std::vector<std::string>>* tableArrayMaps) {
    std::map<int, std::vector<std::string>> argPrefabs;
    const std::vector<std::string> args = splitArgs(argsText);
    for (size_t index = 1; index <= args.size(); index++) {
        const std::vector<std::string> names = candidateNames(resolvePrefabExpr(
            args[index - 1], varCandidates, fieldCandidates, paramCandidates, tableMaps, tableArrayMaps));
        if (!names.empty()) argPrefabs[static_cast<int>(index)] = names;
    }
    if (!argPrefabs.empty()) {
        LuaScriptCall call;
        call.targetVar = targetVar;
        call.methodName = methodName;
        call.prefabArgs = std::move(argPrefabs);
        call.lineNumber = lineNumber;
        childCalls.push_back(std::move(call));
    }
}

std::string callKey(const LuaScriptCall& call, int lineNumber) {
    std::string key = call.targetVar + "\x1f" + call.methodName + "\x1f" + std::to_string(lineNumber);
    for (const auto& kv : call.prefabArgs) {
        key += "\x1f" + std::to_string(kv.first) + "=";
        for (const std::string& n : kv.second) key += n + ",";
    }
    return key;
}

struct ParsedLuaScript {
    std::vector<std::string> lines;
    TableMaps tables;
    MethodTable methods;
};

void profileLuaCacheEvent(const char* event, const fs::path& path) {
    if (profEnabled()) std::fprintf(stderr, "[lua-cache] %s %s\n", event, path.u8string().c_str());
}

ParsedLuaScript parseLuaScript(const std::string& content) {
    ParsedLuaScript script;
    // 保留原始行号与 CRLF；方法和语句分析都使用去掉单行注释的行。
    size_t start = 0;
    while (true) {
        const auto end = content.find('\n', start);
        script.lines.push_back(stripComment(content.substr(start, end - start)));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    script.tables = parseTableMaps(content);
    script.methods = parseMethods(script.lines);
    return script;
}

LuaAnalysis analyzeLuaScript(const ParsedLuaScript& script, MethodParamMap methodParams) {
    LuaAnalysis result;
    const auto& lines = script.lines;
    const auto& methods = script.methods;
    const auto& tableMaps = script.tables.entries;
    const auto& tableArrayMaps = script.tables.arrays;
    propagateSelfMethodParams(lines, methods, methodParams);

    VarMap varCandidates;
    VarMap fieldCandidates;
    VarMap poolCandidates;
    ScopedPools scopedPools;
    std::vector<PoolAllocation> forwardedPools;
    std::map<std::string, std::vector<std::string>> parentCandidates;
    std::set<std::string> prefabComponentVars;
    std::map<std::string, std::string> bindScriptTargets;
    std::set<std::tuple<std::string, std::string, int, std::string>> seenWidgets;
    std::set<std::string> seenCalls;

    auto appendWidget = [&result, &seenWidgets](const DynamicWidget& widget,
                                                const std::string& sourceTag) {
        const auto key = std::make_tuple(widget.prefabName, widget.parentVar, widget.lineNumber, sourceTag);
        if (seenWidgets.count(key)) return false;
        seenWidgets.insert(key);
        result.widgets.push_back(widget);
        return true;
    };

    for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
        const int lineNumber = static_cast<int>(lineIndex) + 1;
        const std::string& codeLine = lines[lineIndex];
        if (pyStrip(codeLine).empty()) continue;

        const std::string activeMethod = methodForLine(methods, lineNumber);
        const ParamBucket& paramCandidates = [&]() -> const ParamBucket& {
            auto it = methodParams.find(activeMethod);
            return it == methodParams.end() ? emptyParamBucket() : it->second;
        }();

        if (hasLiteral(codeLine, "PREFAB_ID.")) {
            for (const std::smatch& assign : findAll(kPrefabVarAssign, codeLine)) {
                VarMap::mapped_type& bucket = varCandidates[assign[1].str()];
                const Candidate item{assign[2].str(), false};
                if (std::find(bucket.begin(), bucket.end(), item) == bucket.end()) bucket.push_back(item);
            }
        }

        if (hasLiteral(codeLine, "self.")) {
            for (const std::smatch& assign : findAll(kSelfFieldAssign, codeLine)) {
                const std::string fieldKey = "self." + assign[1].str();
                const std::string rhs = pyStrip(assign[2].str());
                if (rhs.find("PrefabPool.New") == std::string::npos) {
                    const std::vector<Candidate> candidates = resolvePrefabExpr(
                        rhs, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
                    if (!candidates.empty()) fieldCandidates[fieldKey] = uniqueCandidates(candidates);
                }
            }
        }

        if (hasLiteral(codeLine, "=")) {
            std::smatch localAssign;
            if (std::regex_search(codeLine, localAssign, kLocalAssign)
                && localAssign[2].str().find("PrefabPool.New") == std::string::npos) {
                const std::string lhs = localAssign[1].str();
                const std::string rhs = pyStrip(localAssign[2].str());
                const std::vector<Candidate> candidates = resolvePrefabExpr(
                    rhs, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
                if (!candidates.empty()) varCandidates[lhs] = uniqueCandidates(candidates);
                std::vector<std::string> selfFields;
                for (const std::smatch& sf : findAll(kSelfField, rhs)) selfFields.push_back(sf[1].str());
                if (!selfFields.empty()) {
                    std::vector<std::string>& bucket = parentCandidates[lhs];
                    for (const std::string& fieldName : selfFields) {
                        if (std::find(bucket.begin(), bucket.end(), fieldName) == bucket.end())
                            bucket.push_back(fieldName);
                    }
                }
            }
        }

        if (hasLiteral(codeLine, "PrefabPool")) {
            for (const std::smatch& poolMatch : findAll(kPrefabPoolNew, codeLine)) {
                const std::string poolKey = extractPoolLhs(codeLine, static_cast<size_t>(poolMatch.position(0)));
                if (poolKey.empty()) continue;
                const std::string expr = firstArg(poolMatch[1].str());
                const std::vector<Candidate> candidates = resolvePrefabExpr(
                    expr, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
                if (!candidates.empty()) {
                    auto& pool = poolCandidates[poolKey];
                    pool = uniqueCandidates(candidates);
                    scopedPools[{activeMethod, poolKey}][lineNumber] = pool;
                }
            }
        }

        if (hasLiteral(codeLine, "UIPrefabComponent")) {
            for (const std::smatch& componentMatch : findAll(kUiPrefabComponentCreate, codeLine)) {
                prefabComponentVars.insert(componentMatch[1].str());
            }
        }

        if (hasLiteral(codeLine, "AddPrefab")) {
            std::smatch directMatch;
            if (std::regex_search(codeLine, directMatch, kAddPrefabDirect)) {
                DynamicWidget widget;
                widget.prefabName = directMatch[1].str();
                widget.parentVar = directMatch[2].str();
                widget.lineNumber = lineNumber;
                widget.isConditional = isConditionalBlock(lines, lineNumber);
                widget.source = "AddPrefab";
                appendWidget(widget, "add_prefab");
            } else {
                std::smatch varMatch;
                if (std::regex_search(codeLine, varMatch, kAddPrefabVar)) {
                    const std::string prefabVar = varMatch[1].str();
                    const std::string parentExpr = varMatch[2].str();
                    std::vector<std::string> parentVars;
                    if (parentExpr.rfind("self.", 0) == 0) {
                        parentVars.push_back(parentVarFromExpr(parentExpr));
                    } else {
                        auto pcIt = parentCandidates.find(parentExpr);
                        if (pcIt != parentCandidates.end()) parentVars = pcIt->second;
                    }
                    const std::vector<Candidate> candidates = resolvePrefabExpr(
                        prefabVar, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
                    const bool isCondPrefab = isConditionalBlock(lines, lineNumber) || candidates.size() > 1;
                    const bool isCondParent = parentVars.size() > 1;
                    for (const Candidate& cand : candidates) {
                        for (const std::string& pv : parentVars) {
                            if (pv.empty()) continue;
                            DynamicWidget widget;
                            widget.prefabName = cand.first;
                            widget.parentVar = pv;
                            widget.lineNumber = lineNumber;
                            widget.isConditional = isCondPrefab || cand.second || isCondParent;
                            widget.source = "AddPrefabVar";
                            appendWidget(widget, "add_prefab_var");
                        }
                    }
                }
            }
        }

        if (hasLiteral(codeLine, "Allocate")) {
            for (const std::smatch& allocateMatch : findAll(kPoolAllocate, codeLine)) {
                const std::string poolKey = allocateMatch[1].str();
                const std::string parentExpr = firstArg(allocateMatch[2].str());
                const auto method = methods.methods.find(activeMethod);
                const auto* scoped = findScopedPool(scopedPools, activeMethod, poolKey, lineNumber);
                if (method != methods.methods.end() && ((!scoped && parameterIndex(method->second, poolKey) >= 0) ||
                                                        parameterIndex(method->second, parentExpr) >= 0)) {
                    forwardedPools.push_back({activeMethod, poolKey, parentExpr, lineNumber,
                                              isConditionalBlock(lines, lineNumber)});
                    continue;
                }

                const std::string parentVar = parentVarFromExpr(parentExpr);
                if (parentVar.empty()) continue;
                const auto poolIt = poolCandidates.find(poolKey);
                if (poolIt == poolCandidates.end() || poolIt->second.empty()) continue;
                const bool isCond = isConditionalBlock(lines, lineNumber) || poolIt->second.size() > 1;
                for (const Candidate& cand : poolIt->second) {
                    appendWidget({cand.first, parentVar, lineNumber, isCond || cand.second, "PrefabPool"}, "prefab_pool");
                }
            }
        }

        if (hasLiteral(codeLine, "Init") && hasLiteral(codeLine, ":")) {
            for (const std::smatch& componentInit : findAll(kUiPrefabComponentInit, codeLine)) {
            if (!prefabComponentVars.count(componentInit[1].str())) continue;
            const std::vector<std::string> args = splitArgs(componentInit[2].str());
            if (args.size() < 2) continue;
            const std::string parentVar = parentVarFromExpr(args[0]);
            if (parentVar.empty()) continue;
            const std::vector<Candidate> candidates = resolvePrefabExpr(
                args[1], varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
            if (candidates.empty()) continue;
            const bool isCond = isConditionalBlock(lines, lineNumber) || candidates.size() > 1;
            for (const Candidate& cand : candidates) {
                DynamicWidget widget;
                widget.prefabName = cand.first;
                widget.parentVar = parentVar;
                widget.lineNumber = lineNumber;
                widget.isConditional = isCond || cand.second;
                widget.source = "UIPrefabComponent";
                appendWidget(widget, "uiprefab_component");
            }
            }
        }

        // --- UIScrollList.Create / New ---
        if (hasLiteral(codeLine, "UIScrollList")
            && (std::regex_search(codeLine, kScrollListCreate) || std::regex_search(codeLine, kScrollListNew))) {
            std::vector<std::string> blockLines{codeLine};
            int depth = 0;
            for (char ch : codeLine) {
                if (ch == '(' || ch == '{' || ch == '[') depth++;
                else if (ch == ')' || ch == '}' || ch == ']') depth--;
            }
            size_t idx = lineIndex + 1;
            while (depth > 0 && idx < lines.size()) {
                const std::string& nextLine = lines[idx];
                blockLines.push_back(nextLine);
                for (char ch : nextLine) {
                    if (ch == '(' || ch == '{' || ch == '[') depth++;
                    else if (ch == ')' || ch == '}' || ch == ']') depth--;
                }
                idx++;
            }
            std::string blockText;
            for (size_t k = 0; k < blockLines.size(); k++) {
                if (k) blockText += "\n";
                blockText += blockLines[k];
            }

            std::string parentVar;
            {
                std::smatch lnMatch;
                if (std::regex_search(blockText, lnMatch, kListNode)) parentVar = lnMatch[1].str();
            }
            for (const std::smatch& pidMatch : findAll(kReturnPrefabId, blockText)) {
                if (parentVar.empty()) continue;
                DynamicWidget widget;
                widget.prefabName = pidMatch[1].str();
                widget.parentVar = parentVar;
                widget.lineNumber = lineNumber;
                widget.isConditional = isConditionalBlock(lines, lineNumber);
                widget.source = "UIScrollList";
                appendWidget(widget, "scroll_list");
            }
        }

        if (hasLiteral(codeLine, "GetBindScript")) {
            for (const std::smatch& bindMatch : findAll(kGetBindScript, codeLine)) {
                bindScriptTargets[bindMatch[1].str()] = bindMatch[2].str();
            }
        }

        if (hasLiteral(codeLine, "GetBindScript")) {
            for (const std::smatch& directCall : findAll(kDirectBindCall, codeLine)) {
            const size_t before = result.childCalls.size();
            recordChildCall(result.childCalls, directCall[1].str(), directCall[2].str(), directCall[3].str(),
                            lineNumber, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
            if (result.childCalls.size() > before) {
                const LuaScriptCall& call = result.childCalls.back();
                const std::string key = callKey(call, lineNumber);
                if (seenCalls.count(key)) result.childCalls.pop_back();
                else seenCalls.insert(key);
            }
            }
        }

        if (hasLiteral(codeLine, ":")) {
            for (const std::smatch& scriptCall : findAll(kScriptMethodCall, codeLine)) {
            const std::string receiver = scriptCall[1].str();
            auto targetIt = bindScriptTargets.find(receiver);
            if (targetIt == bindScriptTargets.end()) continue;
            const size_t before = result.childCalls.size();
            recordChildCall(result.childCalls, targetIt->second, scriptCall[2].str(), scriptCall[3].str(),
                            lineNumber, varCandidates, fieldCandidates, paramCandidates, tableMaps, &tableArrayMaps);
            if (result.childCalls.size() > before) {
                const LuaScriptCall& call = result.childCalls.back();
                const std::string key = callKey(call, lineNumber);
                if (seenCalls.count(key)) result.childCalls.pop_back();
                else seenCalls.insert(key);
            }
            }
        }
    }

    if (!forwardedPools.empty()) {
        const auto callers = collectSelfMethodCallers(lines, methods);
        for (const PoolAllocation& allocation : forwardedPools) {
            for (const DynamicWidget& widget : resolveForwardedPool(allocation, methods, callers, poolCandidates, scopedPools)) {
                appendWidget(widget, "prefab_pool");
            }
        }
        std::stable_sort(result.widgets.begin(), result.widgets.end(), [](const DynamicWidget& a, const DynamicWidget& b) {
            return a.lineNumber < b.lineNumber;
        });
    }
    return result;
}

struct CachedLuaAnalysis {
    std::once_flag ready;
    LuaAnalysis result;
};

struct CachedLuaScript {
    std::mutex mutex;
    std::optional<ParsedLuaScript> parsed;
    // 以真正参与参数传播的初始参数表为键，保留候选 prefab 的先后次序。
    std::map<MethodParamMap, CachedLuaAnalysis> analyses;
};

} // namespace

const LuaAnalysis* cachedLuaFileAnalysis(const fs::path& luaPath,
                                         const std::vector<LuaScriptCall>* callContexts) {
    static LuaFileCache<CachedLuaScript> files;
    auto* slot = files.entryFor(luaPath);
    if (!slot) return nullptr;
    auto& file = slot->second;
    std::unique_lock<std::mutex> lock(file.mutex);
    if (!file.parsed) {
        const auto* content = cachedLuaSource(slot->first);
        if (!content) return nullptr;
        file.parsed = parseLuaScript(*content);
        profileLuaCacheEvent("parse", slot->first);
    }
    const ParsedLuaScript& script = *file.parsed;
    auto entry = file.analyses.try_emplace(seedContextParams(script.methods, callContexts)).first;
    const auto& params = entry->first;
    auto& analysis = entry->second;
    lock.unlock();
    // 文件已准备好后，不同上下文可并发分析；同一上下文只发布一次。
    std::call_once(analysis.ready, [&] {
        analysis.result = analyzeLuaScript(script, params);
        profileLuaCacheEvent("analyze", slot->first);
    });
    return &analysis.result;
}

LuaAnalysis analyzeLuaFileDetailed(const fs::path& luaPath,
                                   const std::vector<LuaScriptCall>* callContexts) {
    const auto* analysis = cachedLuaFileAnalysis(luaPath, callContexts);
    return analysis ? *analysis : LuaAnalysis{};
}

std::vector<DynamicWidget> analyzeLuaFile(const fs::path& luaPath) {
    const auto* analysis = cachedLuaFileAnalysis(luaPath);
    return analysis ? analysis->widgets : std::vector<DynamicWidget>{};
}

fs::path resolveLuaPath(const std::string& scriptPath, const fs::path& clientMuiRoot) {
    std::string rel = scriptPath;
    for (char& c : rel) if (c == '/') c = static_cast<char>(fs::path::preferred_separator);
    return clientMuiRoot / fs::u8path(rel);
}

} // namespace pr
