// result_envelope.cpp — 统一结果外壳的组装与输出
#include "result_envelope.h"
#include "sha256.h"
#include "state_snapshot.h"

#include <cstdio>
#include <ctime>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

namespace {

// 文件修改时间的 ISO8601 UTC 表示；取不到返回空串。
// 直接用 Win32 FILETIME（100ns since 1601-01-01 UTC），避免依赖标准库时钟纪元的实现细节。
std::string fileMtimeUtc(const fs::path& p) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(p.wstring().c_str(), GetFileExInfoStandard, &fad)) return "";
    ULARGE_INTEGER t;
    t.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    t.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    if (t.QuadPart == 0) return "";
    const long long secs = static_cast<long long>(t.QuadPart / 10000000ULL) - 11644473600LL;
    std::time_t tt = static_cast<std::time_t>(secs);
    std::tm tm{};
    gmtime_s(&tm, &tt);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
#else
    (void)p;
    return "";
#endif
}

std::string numStr(double v) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%g", v);
    return buf;
}

} // namespace

InputIdentity makeInputIdentity(const std::string& prefabPath) {
    InputIdentity out;
    out.prefab = prefabPath;
    if (prefabPath.empty()) {
        out.error = "prefab path is empty";
        return out;
    }
    const fs::path p = u8path(prefabPath);
    std::error_code ec;
    out.exists = fs::is_regular_file(p, ec);
    if (!out.exists) {
        out.error = "prefab file not found: " + prefabPath;
        return out;
    }
    std::string raw;
    std::string err;
    if (readFileBin(p, raw, err)) {
        out.bytes = static_cast<long long>(raw.size());
        out.sha256 = sha256Hex(raw);
    } else if (!err.empty()) {
        out.error = err;
    }
    out.mtimeUtc = fileMtimeUtc(p);
    out.prefabUuid = prefabUuidOf(prefabPath);
    return out;
}

ordered_json canvasJson(double width, double height, double scale) {
    ordered_json o = ordered_json::object();
    o["width"] = static_cast<long long>(std::llround(width));
    o["height"] = static_cast<long long>(std::llround(height));
    o["scale"] = scale;
    return o;
}

ordered_json coordinateSpaceJson(double width, double height, double scale) {
    ordered_json o = ordered_json::object();
    o["canonical"] = "cocos-world";
    o["axis"] = "y-up";
    o["origin"] = "canvas-center";
    o["units"] = "unscaled-pixels";
    o["canvas"] = canvasJson(width, height, scale);
    o["worldToPng"] =
        "x=(worldX+" + numStr(width / 2.0) + ")*" + numStr(scale) +
        ", y=(" + numStr(height / 2.0) + "-worldY)*" + numStr(scale);
    o["pngAxis"] = "y-down";
    o["note"] = "world coordinates do not depend on scale; only the PNG mapping does";
    return o;
}

ordered_json buildResultEnvelope(const ResultEnvelope& r, const NodeIdentityMap* identities) {
    bool strictFailure = false;
    for (const Diagnostic& d : r.diagnostics) {
        if (d.level != "info") strictFailure = true;
    }
    const bool finalOk = r.ok && r.exitCode == 0 && (!r.strict || !strictFailure);
    const int finalExit = finalOk ? 0 : (r.exitCode == 0 ? 2 : r.exitCode);

    ordered_json out = ordered_json::object();
    out["schema"] = "prefab_render.result";
    out["command"] = r.command;
    out["ok"] = finalOk;
    out["exit_code"] = finalExit;
    out["strict"] = r.strict;

    ordered_json input = ordered_json::object();
    input["prefab"] = r.input.prefab;
    input["exists"] = r.input.exists;
    if (r.input.bytes >= 0) input["bytes"] = r.input.bytes;
    if (!r.input.mtimeUtc.empty()) input["mtimeUtc"] = r.input.mtimeUtc;
    if (!r.input.sha256.empty()) input["sha256"] = r.input.sha256;
    if (!r.input.prefabUuid.empty()) input["prefabUuid"] = r.input.prefabUuid;
    if (!r.input.error.empty()) input["error"] = r.input.error;
    out["input"] = input;

    out["canvas"] = canvasJson(r.canvasW, r.canvasH, r.scale);
    out["coordinateSpace"] = coordinateSpaceJson(r.canvasW, r.canvasH, r.scale);

    ordered_json ex = ordered_json::object();
    ex["layoutCalculated"] = r.execution.layoutCalculated;
    ex["textMeasured"] = r.execution.textMeasured;
    ex["resourceResolved"] = r.execution.resourceResolved;
    ex["pixelCollected"] = r.execution.pixelCollected;
    ex["paintCalculated"] = r.execution.paintCalculated;
    ex["paintedNodeCount"] = r.execution.paintedNodeCount;
    ex["textComponentCount"] = r.execution.textComponentCount;
    ex["spriteComponentCount"] = r.execution.spriteComponentCount;
    out["execution"] = ex;

    out["data"] = r.data.is_null() ? ordered_json::object() : r.data;

    if (finalOk) {
        out["error"] = nullptr;
    } else {
        ordered_json e = ordered_json::object();
        if (r.error.present) {
            e["code"] = r.error.code;
            e["message"] = r.error.message;
            if (!r.error.details.is_null()) e["details"] = r.error.details;
        } else {
            e["code"] = "failed";
            e["message"] = "command failed";
        }
        out["error"] = e;
    }

    ordered_json diags = ordered_json::array();
    for (const Diagnostic& d : r.diagnostics) diags.push_back(diagnosticToJson(d, identities));
    out["diagnostics"] = diags;

    ordered_json unk = ordered_json::array();
    for (const ordered_json& u : r.unknowns) unk.push_back(u);
    out["unknowns"] = unk;

    ordered_json arts = ordered_json::array();
    for (const Artifact& a : r.artifacts) {
        ordered_json o = ordered_json::object();
        o["kind"] = a.kind;
        o["path"] = a.path;
        o["format"] = a.format;
        o["attempted"] = a.attempted;
        o["written"] = a.written;
        o["exists"] = a.exists;
        if (a.width > 0) o["width"] = a.width;
        if (a.height > 0) o["height"] = a.height;
        if (!a.error.empty()) o["error"] = a.error;
        arts.push_back(o);
    }
    out["artifacts"] = arts;
    return out;
}

int emitResultEnvelope(const ResultEnvelope& r, const NodeIdentityMap* identities, bool pretty) {
    const ordered_json out = buildResultEnvelope(r, identities);
    const std::string s = pretty ? out.dump(2, ' ', false) : out.dump();
    fwrite(s.data(), 1, s.size(), stdout);
    fputc('\n', stdout);
    fflush(stdout);
    return out["exit_code"].is_number() ? out["exit_code"].get<int>() : 1;
}

} // namespace pr