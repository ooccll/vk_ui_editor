#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>

namespace prefab_ai {
inline constexpr size_t attachmentBytesLimit = 20 * 1024 * 1024;
inline constexpr size_t textFileBytesLimit = 1024 * 1024;
inline constexpr size_t textTotalBytesLimit = 2 * 1024 * 1024;
inline const wchar_t* attachmentImageFilter = L"*.png;*.jpg;*.jpeg;*.webp;*.gif;*.bmp";
inline const wchar_t* attachmentTextFilter = L"*.json;*.txt;*.md;*.markdown;*.csv;*.tsv;*.xml;*.yaml;*.yml;*.ini;*.cfg;*.log;*.lua;*.js;*.jsx;*.ts;*.tsx;*.py;*.c;*.cc;*.cpp;*.h;*.hpp;*.cs;*.java;*.swift;*.rs;*.go;*.html;*.css;*.scss;*.sh;*.ps1;*.bat;*.sql;*.prefab;*.meta";

inline std::string fileAttachmentMime(const std::string& path) {
    auto ext = std::filesystem::u8path(path).extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".bmp") return "image/bmp";
    const std::wstring pattern = L"*" + std::filesystem::u8path(ext).wstring() + L";";
    if (!ext.empty() && (std::wstring(attachmentTextFilter) + L";").find(pattern) != std::wstring::npos)
        return ext == ".json" ? "application/json" : "text/plain";
    return {};
}

inline bool readAttachmentFile(const std::string& path, size_t limit, std::string& bytes, std::string& error) {
    std::error_code ec;
    const auto file = std::filesystem::u8path(path);
    if (!std::filesystem::is_regular_file(file, ec)) { error = "文件不存在或不是普通文件：" + path; return false; }
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) { error = "无法读取文件大小：" + path; return false; }
    if (size > limit) { error = "文件超过单个附件 " + std::to_string(limit / (1024 * 1024)) + " MiB 上限：" + path; return false; }
    std::ifstream stream(file, std::ios::binary);
    if (!stream) { error = "无法读取附件：" + path; return false; }
    // Bounded read also handles a file growing between stat and read.
    bytes.resize(limit + 1); stream.read(bytes.data(), std::streamsize(bytes.size()));
    bytes.resize(size_t(stream.gcount()));
    if (stream.bad() || bytes.size() > limit) { error = "文件读取失败或超过单个附件上限：" + path; return false; }
    return true;
}

inline bool decodeAttachmentText(const std::string& bytes, std::string& text, std::string& error) {
    std::wstring wide;
    const auto byte = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
    if (bytes.size() >= 2 && ((byte(0) == 255 && byte(1) == 254) || (byte(0) == 254 && byte(1) == 255))) {
        if (bytes.size() % 2) { error = "UTF-16 文本不完整"; return false; }
        const bool little = byte(0) == 255;
        for (size_t i = 2; i < bytes.size(); i += 2) wide.push_back(wchar_t(little ? byte(i) | byte(i+1) << 8 : byte(i) << 8 | byte(i+1)));
    } else {
        const size_t start = bytes.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
        if (start == bytes.size()) { text.clear(); return true; }
        auto convert = [&](UINT cp) {
            const int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data()+start, int(bytes.size()-start), nullptr, 0);
            if (!n) return false;
            wide.resize(n); return MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data()+start, int(bytes.size()-start), wide.data(), n) == n;
        };
        if (!convert(CP_UTF8) && (start || !convert(54936))) { error = "文本编码无效，请使用 UTF-8、UTF-16 或 GB18030"; return false; }
    }
    for (wchar_t c : wide) if ((c < 32 && c != '\t' && c != '\r' && c != '\n') || c == 0x7f) {
        error = "附件含二进制控制字符，不能作为文本发送"; return false;
    }
    if (wide.empty()) { text.clear(); return true; }
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    if (!n) { error = "文本含无效 Unicode 字符"; return false; }
    text.resize(n); WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), int(wide.size()), text.data(), n, nullptr, nullptr);
    if (text.size() > textFileBytesLimit) { error = "文本转换为 UTF-8 后超过 1 MiB"; return false; }
    return true;
}

// Only an entire clipboard containing absolute paths is interpreted as files.
// Quoted paths protect spaces and punctuation within a filename.
inline std::vector<std::string> parseAttachmentPaths(const std::string& text) {
    std::vector<std::string> paths;
    size_t i = 0;
    auto separator = [&]() {
        if (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) { ++i; return true; }
        if (text.compare(i, 3, "、") == 0) { i += 3; return true; }
        return false;
    };
    while (i < text.size()) {
        while (separator()) {}
        if (i == text.size()) break;
        std::string path;
        if (text[i] == '"') {
            const auto end = text.find('"', ++i);
            if (end == std::string::npos) return {};
            path = text.substr(i, end-i); i = end+1;
            if (i < text.size() && !separator()) return {};
        } else {
            const auto start = i;
            while (i < text.size() && text[i] != '\r' && text[i] != '\n' && text.compare(i, 3, "、") != 0) ++i;
            path = text.substr(start, i-start);
            const auto last = path.find_last_not_of(" \t");
            path.resize(last == std::string::npos ? 0 : last+1);
        }
        if (path.empty() || path.find('"') != std::string::npos || !std::filesystem::u8path(path).is_absolute()) return {};
        paths.push_back(std::move(path));
    }
    return paths;
}
}
