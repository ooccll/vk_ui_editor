// commands_clipboard.cpp — 剪贴板桥子命令（对应 cocos_clipboard.py）
#include "cocos_clipboard.h"
#include "json_util.h"
#include "render_cli.h"

#include <cstring>

namespace {

const char* kB64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const std::string& data) {
    std::string out;
    size_t i = 0;
    while (i + 2 < data.size()) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16)
                               | (static_cast<unsigned char>(data[i + 1]) << 8)
                               | static_cast<unsigned char>(data[i + 2]);
        out.push_back(kB64Alphabet[(n >> 18) & 63]);
        out.push_back(kB64Alphabet[(n >> 12) & 63]);
        out.push_back(kB64Alphabet[(n >> 6) & 63]);
        out.push_back(kB64Alphabet[n & 63]);
        i += 3;
    }
    const size_t rem = data.size() - i;
    if (rem == 1) {
        const unsigned int n = static_cast<unsigned char>(data[i]) << 16;
        out.push_back(kB64Alphabet[(n >> 18) & 63]);
        out.push_back(kB64Alphabet[(n >> 12) & 63]);
        out += "==";
    } else if (rem == 2) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16)
                               | (static_cast<unsigned char>(data[i + 1]) << 8);
        out.push_back(kB64Alphabet[(n >> 18) & 63]);
        out.push_back(kB64Alphabet[(n >> 12) & 63]);
        out.push_back(kB64Alphabet[(n >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

std::string base64Decode(const std::string& text) {
    std::string out;
    unsigned int buffer = 0;
    int bits = 0;
    for (char c : text) {
        if (c == '=' || c == '\n' || c == '\r') continue;
        const char* pos = std::strchr(kB64Alphabet, c);
        if (pos == nullptr) continue;
        buffer = (buffer << 6) | static_cast<unsigned int>(pos - kB64Alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

} // namespace

int cmdClipboard(const Args& a) {
    const bool formatsMode = a.has("formats");
    const bool payloadMode = a.has("payload");
    const bool bridgeMode = a.has("bridge");
    const bool copyMode = a.has("copy");
    const bool encodeSampleMode = a.has("encode-sample");
    const int modeCount = (formatsMode ? 1 : 0) + (payloadMode ? 1 : 0) + (bridgeMode ? 1 : 0)
                          + (copyMode ? 1 : 0) + (encodeSampleMode ? 1 : 0);
    if (modeCount != 1) {
        printErr("用法: prefab_render clipboard (--formats | --payload <prefab> --node ID"
                 " | --bridge <prefab> --node ID [--name N] | --copy <prefab> --node ID"
                 " | --encode-sample <样本.json> --objects <对象数组.json>)"
                 " [--out 结果.json] [--pretty]");
        return 2;
    }

    if (encodeSampleMode) {
        // 对拍用入口：验证 _replace_sample_json / _encode_like_sample 的纯逻辑。
        // 样本描述：{fmt, name, dataBase64, text, jsonContainerKey}
        if (!a.optPresent("sample") || !a.optPresent("objects")) {
            printErr("用法: prefab_render clipboard --encode-sample <样本.json> --objects <对象数组.json>");
            return 2;
        }
        std::string sampleRaw;
        std::string objRaw;
        std::string err;
        if (!readFileBin(u8path(a.get("sample")), sampleRaw, err)
            || !readFileBin(u8path(a.get("objects")), objRaw, err)) {
            printErr(err);
            return 1;
        }
        ordered_json sampleDoc;
        ordered_json objectsDoc;
        try {
            sampleDoc = ordered_json::parse(sampleRaw);
            objectsDoc = ordered_json::parse(objRaw);
        } catch (const std::exception& exc) {
            printErr(std::string("输入 JSON 解析失败: ") + exc.what());
            return 1;
        }
        if (!objectsDoc.is_array()) {
            printErr("--objects 需为对象数组");
            return 1;
        }
        pr::ClipboardFormat sample;
        sample.fmt = static_cast<unsigned int>(pr::intOr(pr::member(sampleDoc, "fmt"), 1));
        sample.name = pr::strOr(pr::member(sampleDoc, "name"), "");
        sample.text = pr::strOr(pr::member(sampleDoc, "text"), "");
        sample.jsonContainerKey = pr::strOr(pr::member(sampleDoc, "jsonContainerKey"), "");
        const std::string b64 = pr::strOr(pr::member(sampleDoc, "dataBase64"), "");
        sample.data = base64Decode(b64);
        std::vector<ordered_json> objects;
        for (const ordered_json& obj : objectsDoc) objects.push_back(obj);
        try {
            const std::string text = pr::replaceSampleJson(sample, objects);
            const std::string bytes = pr::encodeLikeSample(sample, text);
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["text"] = text;
            out["bytesBase64"] = base64Encode(bytes);
            printJson(out, a.has("pretty"));
            return 0;
        } catch (const std::exception& exc) {
            ordered_json out = ordered_json::object();
            out["ok"] = false;
            out["error"] = exc.what();
            printJson(out, a.has("pretty"));
            return 1;
        }
    }

    if (formatsMode) {
        const std::vector<pr::ClipboardFormat> entries = pr::sampleCocosClipboard();
        const std::vector<std::string> lines = pr::describeClipboardFormats(entries);
        ordered_json formats = ordered_json::array();
        for (const pr::ClipboardFormat& entry : entries) {
            ordered_json e = ordered_json::object();
            e["fmt"] = entry.fmt;
            e["name"] = entry.name;
            e["bytes"] = entry.data.size();
            e["hasJson"] = entry.hasJson;
            std::string preview = entry.text;
            for (char& c : preview) {
                if (c == '\r' || c == '\n') c = ' ';
            }
            e["text"] = preview;
            formats.push_back(std::move(e));
        }
        ordered_json out = ordered_json::object();
        out["ok"] = true;
        out["count"] = entries.size();
        out["lines"] = lines;
        out["formats"] = std::move(formats);
        printJson(out, a.has("pretty"));
        return 0;
    }

    if (a.pos.empty() || !a.optPresent("node")) {
        printErr("用法: prefab_render clipboard --payload|--bridge|--copy <prefab> --node ID ...");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    const std::string nodeId = a.get("node");

    try {
        if (payloadMode) {
            const std::vector<ordered_json> objects = pr::buildNodeSubtreePayload(prefabPath, nodeId);
            ordered_json arr = ordered_json::array();
            for (const ordered_json& obj : objects) arr.push_back(obj);
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["prefab"] = prefabPath;
            out["node_id"] = nodeId;
            out["count"] = arr.size();
            out["objects"] = std::move(arr);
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

        if (bridgeMode) {
            const std::string nodeName = a.optPresent("name") ? a.get("name") : "";
            const std::string path = pr::writeNodeSubtreeBridgePayload(prefabPath, nodeId, nodeName);
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["payload_path"] = path;
            out["runtime_dir"] = pr::bridgeRuntimeDir();
            printJson(out, a.has("pretty"));
            return 0;
        }

        std::string usedFormat;
        std::string err;
        if (pr::copyNodeSubtreeToCocos(prefabPath, nodeId, usedFormat, err)) {
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["format"] = usedFormat;
            printJson(out, a.has("pretty"));
            return 0;
        }
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = err;
        printJson(out, a.has("pretty"));
        return 1;
    } catch (const std::exception& exc) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = exc.what();
        printJson(out, a.has("pretty"));
        return 1;
    }
}