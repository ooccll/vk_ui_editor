// commands_imsearch.cpp — imsearch 子命令：截图搜图的文本侧（对应 screenshot_search 文本部分）
#include "json_util.h"
#include "ocr.h"
#include "render_cli.h"
#include "screenshot_structure.h"
#include "screenshot_text.h"

#include <fstream>
#include <iterator>

namespace {

bool loadJsonFile(const std::string& path, ordered_json& out, std::string& err) {
    std::ifstream in(u8path(path), std::ios::binary);
    if (!in) { err = "无法打开文件: " + path; return false; }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    try {
        out = ordered_json::parse(text);
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
        return false;
    }
    return true;
}

// 取 OCR 文本：--ocr-text 优先，其次 --image（跑 OCR）
bool resolveOcrText(const Args& a, std::string& text, std::string& err) {
    if (a.optPresent("ocr-text")) {
        text = a.get("ocr-text");
        return true;
    }
    if (a.optPresent("image")) {
        text = pr::extractOcrText(a.get("image"), err);
        return true;   // OCR 失败时 text 为空，err 交由调用方展示
    }
    err = "需要 --ocr-text 或 --image";
    return false;
}

} // namespace

int cmdImSearch(const Args& a) {
    const bool sigMode = a.has("ocr-signature");
    const bool scoresMode = a.has("text-scores");
    const bool queryMode = a.has("query-scores");
    const bool termsMode = a.has("structure-terms");
    const bool structMode = a.has("structure");
    const bool searchMode = a.has("search-image");
    const int modeCount = (sigMode ? 1 : 0) + (scoresMode ? 1 : 0) + (queryMode ? 1 : 0)
                          + (termsMode ? 1 : 0) + (structMode ? 1 : 0) + (searchMode ? 1 : 0);
    if (modeCount != 1) {
        printErr("用法: prefab_render imsearch (--ocr-signature | --text-scores | --query-scores "
                 "| --structure-terms) [选项]\n"
                 "  --ocr-signature (--ocr-text TEXT | --image PNG) [--query Q]\n"
                 "  --text-scores   --index 索引.json (--ocr-text TEXT | --image PNG) [--query Q]\n"
                 "  --query-scores  --index 索引.json --query Q\n"
                 "  --structure-terms --tags a,b,c\n"
                 "  --structure     --image PNG [--query Q] [--structure-keywords a,b]\n"
                 "  --search-image  --index 索引.json --image PNG [--limit N] [--query Q]"
                 " [--structure-keywords a,b]");
        return 2;
    }

    const std::string query = a.optPresent("query") ? a.get("query") : "";
    std::vector<std::string> structureKeywords;
    if (a.optPresent("structure-keywords")) {
        const std::string raw = a.get("structure-keywords");
        size_t start = 0;
        while (start <= raw.size()) {
            const size_t comma = raw.find(',', start);
            const std::string part = raw.substr(
                start, comma == std::string::npos ? std::string::npos : comma - start);
            if (!part.empty()) structureKeywords.push_back(part);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }

    if (structMode || searchMode) {
        if (!a.optPresent("image")) {
            printErr("--structure / --search-image 需要 --image PNG");
            return 2;
        }
        pr::Image queryImage;
        std::string decodeErr;
        if (!pr::decodePng(a.get("image"), queryImage, decodeErr)) {
            printErr("图片解码失败（需要 PNG）: " + decodeErr);
            return 1;
        }
        if (structMode) {
            std::string ocrErr;
            const std::string ocrText = pr::extractOcrText(a.get("image"), ocrErr);
            const ordered_json ocrSig = pr::buildOcrSignature(ocrText, query);
            ordered_json sig = pr::inferStructureFromImage(queryImage, ocrSig, query);
            sig = pr::applyStructureKeywordOverride(sig, structureKeywords);
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["signature"] = std::move(sig);
            if (!ocrErr.empty()) out["ocrError"] = ocrErr;
            printJson(out, a.has("pretty"));
            return 0;
        }
        if (!a.optPresent("index")) {
            printErr("--search-image 需要 --index 索引.json");
            return 2;
        }
        ordered_json index;
        std::string err;
        if (!loadJsonFile(a.get("index"), index, err)) { printErr(err); return 1; }
        int limit = 30;
        if (a.optPresent("limit") && !parseIntStrict(a.get("limit"), limit, 0, 100000)) {
            printErr("--limit 不是合法整数");
            return 2;
        }
        ordered_json results;
        ordered_json meta;
        if (!pr::searchPrefabsByImage(a.get("image"), index, limit, query, structureKeywords,
                                      results, meta, err)) {
            printErr(err);
            return 1;
        }
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["count"] = results.size();
        out["results"] = std::move(results);
        out["meta"] = std::move(meta);
        printJson(out, a.has("pretty"));
        return 0;
    }

    if (termsMode) {
        std::vector<std::string> tags;
        if (a.optPresent("tags")) {
            std::string raw = a.get("tags");
            size_t start = 0;
            while (start <= raw.size()) {
                const size_t comma = raw.find(',', start);
                const std::string part = raw.substr(start, comma == std::string::npos ? std::string::npos
                                                                                      : comma - start);
                if (!part.empty()) tags.push_back(part);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
        const std::vector<std::string> terms = pr::makeStructureTerms(tags);
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        ordered_json arr = ordered_json::array();
        for (const std::string& t : terms) arr.push_back(t);
        out["terms"] = std::move(arr);
        printJson(out, a.has("pretty"));
        return 0;
    }

    if (queryMode) {
        if (!a.optPresent("index") || query.empty()) {
            printErr("--query-scores 需要 --index 索引.json 与 --query Q");
            return 2;
        }
        ordered_json index;
        std::string err;
        if (!loadJsonFile(a.get("index"), index, err)) { printErr(err); return 1; }
        ordered_json scores = pr::collectTextScoreMap(index, query);
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["count"] = scores.size();
        out["scores"] = std::move(scores);
        printJson(out, a.has("pretty"));
        return 0;
    }

    std::string ocrErr;
    std::string ocrText;
    if (!resolveOcrText(a, ocrText, ocrErr)) { printErr(ocrErr); return 2; }

    if (sigMode) {
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["signature"] = pr::buildOcrSignature(ocrText, query);
        if (!ocrErr.empty()) out["ocrError"] = ocrErr;
        printJson(out, a.has("pretty"));
        return 0;
    }

    // --text-scores
    if (!a.optPresent("index")) {
        printErr("--text-scores 需要 --index 索引.json");
        return 2;
    }
    ordered_json index;
    std::string err;
    if (!loadJsonFile(a.get("index"), index, err)) { printErr(err); return 1; }
    const ordered_json signature = pr::buildOcrSignature(ocrText, query);
    ordered_json scores = ordered_json::object();
    const ordered_json& items = pr::member(index, "items");
    std::error_code ec;
    if (items.is_array()) {
        for (const ordered_json& item : items) {
            const auto scored = pr::scoreTextSignatureAgainstItem(signature, query, item);
            if (scored.first <= 0.0) continue;
            const std::string path = pr::strOr(pr::member(item, "path"), "");
            std::string key = fs::absolute(u8path(path), ec).u8string();
            fs::path keyPath = u8path(key);
            keyPath.make_preferred();
            key = keyPath.u8string();
            ordered_json entry = ordered_json::object();
            entry["score"] = scored.first;
            ordered_json reasons = ordered_json::array();
            for (const std::string& r : scored.second) reasons.push_back(r);
            entry["reasons"] = std::move(reasons);
            scores[key] = std::move(entry);
        }
    }
    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["count"] = scores.size();
    out["scores"] = std::move(scores);
    if (!ocrErr.empty()) out["ocrError"] = ocrErr;
    printJson(out, a.has("pretty"));
    return 0;
}