// commands_sig.cpp — sig 子命令：RGBA 去重签名（对应 slice_exporter._rgba_signature）
#include "json_util.h"
#include "render_cli.h"
#include "sha1.h"

#include <fstream>

int cmdSig(const Args& a) {
    const std::string rgbaPath = a.optPresent("rgba") ? a.get("rgba") : "";
    int width = 0;
    int height = 0;
    if (rgbaPath.empty()
        || !a.optPresent("width") || !parseIntStrict(a.get("width"), width, 0, 100000000)
        || !a.optPresent("height") || !parseIntStrict(a.get("height"), height, 0, 100000000)) {
        printErr("用法: prefab_render sig --rgba 原始RGBA.bin --width W --height H [--pretty]");
        return 2;
    }
    std::string raw;
    std::string err;
    if (!readFileBin(u8path(rgbaPath), raw, err)) {
        printErr(err);
        return 1;
    }
    std::vector<uint8_t> bytes(raw.begin(), raw.end());
    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["width"] = width;
    out["height"] = height;
    out["bytes"] = bytes.size();
    out["signature"] = pr::rgbaSignatureHex(width, height, bytes);
    printJson(out, a.has("pretty"));
    return 0;
}