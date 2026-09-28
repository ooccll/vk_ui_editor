// commands_ocr.cpp — ocr 子命令：截图文字识别（对应 screenshot_search.extract_ocr_text）
#include "json_util.h"
#include "ocr.h"
#include "render_cli.h"

int cmdOcr(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render ocr <图片.png> [--out 结果.json] [--pretty]");
        return 2;
    }
    const std::string imagePath = a.pos[0];
    std::string err;
    const std::string text = pr::extractOcrText(imagePath, err);
    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["image"] = imagePath;
    out["text"] = text;
    if (!err.empty()) out["ocrError"] = err;
    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    if (outPath.empty()) {
        printJson(out, a.has("pretty"));
        return 0;
    }
    std::string werr;
    if (!writeFileBin(u8path(outPath), out.dump(a.has("pretty") ? 2 : -1), werr)) {
        printErr(werr);
        return 1;
    }
    ordered_json ack = ordered_json::object();
    ack["ok"] = true;
    ack["output"] = outPath;
    printJson(ack, a.has("pretty"));
    return 0;
}
