// commands_runs.cpp — runs 子命令：富文本 runs 解析（slice_exporter 的富文本片段）
//
// 输入：JSON（单对象或数组），每项 { "raw": "<color=#FF0000>文本</color>", "style": {...} }
// 输出：{ "results": [ { "runs": [...], "unknownEntities": [...] } ] }
#include "json_util.h"
#include "render_cli.h"
#include "rich_text_runs.h"

#include <fstream>

int cmdRuns(const Args& a) {
    const std::string inputPath = a.optPresent("input") ? a.get("input") : "";
    if (inputPath.empty()) {
        printErr("用法: prefab_render runs --input 用例.json [--out 结果.json] [--pretty]");
        return 2;
    }
    std::ifstream in(u8path(inputPath), std::ios::binary);
    if (!in) {
        printErr("无法打开输入文件: " + inputPath);
        return 1;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ordered_json doc;
    try {
        doc = ordered_json::parse(text);
    } catch (const std::exception& e) {
        printErr(std::string("输入 JSON 解析失败: ") + e.what());
        return 1;
    }
    if (doc.is_object()) doc = ordered_json::array({doc});
    if (!doc.is_array()) {
        printErr("输入需为对象或对象数组");
        return 1;
    }

    ordered_json results = ordered_json::array();
    for (const ordered_json& item : doc) {
        const std::string raw = pr::strOr(pr::member(item, "raw"), "");
        const ordered_json& style = pr::member(item, "style");
        std::vector<std::string> unknown;
        ordered_json runs = pr::parseRichTextRuns(raw, style, &unknown);
        ordered_json e = ordered_json::object();
        e["runs"] = std::move(runs);
        e["unknownEntities"] = unknown;
        results.push_back(std::move(e));
    }

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["count"] = results.size();
    out["results"] = std::move(results);

    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    if (outPath.empty()) {
        printJson(out, a.has("pretty"));
    } else {
        std::string werr;
        if (!writeFileBin(u8path(outPath), out.dump(a.has("pretty") ? 2 : -1), werr)) {
            printErr(werr);
            return 1;
        }
        ordered_json ack = ordered_json::object();
        ack["ok"] = true;
        ack["output"] = outPath;
        ack["count"] = out["count"];
        printJson(ack, a.has("pretty"));
    }
    return 0;
}