#pragma once
#include "dx_button.h"

namespace inspector::dxbutton {

inline bool tableName(const std::string& name) {
    if (name.size() < 10) return false;
    if (name.find_first_of("/\\:*?\"<>|") != std::string::npos || name.find('.') != name.size()-4) return false;
    std::string lower = name;
    for (auto& c : lower) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return lower == "string.txt" || (lower.size() > 11 && lower.rfind("string_",0) == 0 && lower.substr(lower.size()-4) == ".txt");
}

inline bool validTable(const std::string& table) {
    return table.rfind("Scheme/Case/",0) == 0 && tableName(table.substr(12));
}

inline std::string tableLimit(const ordered_json& objects, int changed, const std::string& table) {
    std::set<std::string> used;
    for (int id = 0; id < int(objects.size()); ++id) {
        const auto& o = objects[id];
        if (!o.is_object() || o.value("_enabled",true) == false) continue;
        if (id == changed) { if (!table.empty()) used.insert(table); continue; }
        const auto type = objectType(o);
        if (type == "cc.Localization" && !o.value("key", "").empty() && !o.value("tablePath","").empty())
            used.insert(o["tablePath"].get<std::string>());
        if ((type == "cc.Button" || type == "cc.Toggle") && o.value("buttonTipsEnabled",false) &&
            !trim(o.value("buttonTipsKey","")).empty() && !trim(o.value("buttonTipsTable","")).empty())
            used.insert(trim(o.value("buttonTipsTable","")));
    }
    return used.size() > 5 ? "一个预制最多使用 5 张字符串表" : "";
}

inline std::string unescapeText(const std::string& raw) {
    std::string text;
    for (size_t i=0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i+1 < raw.size()) {
            const char c = raw[i+1];
            if (c == 'n' || c == 't' || c == 'r' || c == '"' || c == '\\') {
                text += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c; ++i; continue;
            }
        }
        text += raw[i];
    }
    return text;
}

struct TipsTable {
    std::map<std::string,std::string> entries;
    std::string error;
    fs::path source;
    fs::file_time_type revision{};
    double checkAt = 0;

    void read(const fs::path& root, const std::string& table, double now) {
        if (!validTable(table) || root.empty()) { entries.clear(); source.clear(); error = "无效的 DX 字符串表"; return; }
        const auto txt = root / u8path(table);
        if (source == txt && now < checkAt) return;
        auto file = txt;
        std::error_code ec;
        const bool binary = !fs::is_regular_file(file,ec);
        if (binary) file.replace_extension(".kbt");
        auto stamp = fs::last_write_time(file,ec);
        const bool unchanged = source == txt && revision == stamp && !ec;
        source = txt; revision = stamp; checkAt = now + 1;
        if (unchanged) return;
        error.clear(); entries.clear();
        std::string bytes;
        if (binary) {
            if (!readFileBin(file,bytes,error)) return;
            const auto word = [&](size_t offset) {
                const auto* b = reinterpret_cast<const unsigned char*>(bytes.data()+offset);
                return uint32_t(b[0]) | uint32_t(b[1])<<8 | uint32_t(b[2])<<16 | uint32_t(b[3])<<24;
            };
            if (bytes.size()<32 || bytes.compare(0,4,"KBT ") || word(8)!=3 || word(12)!=bytes.size() ||
                word(20)!=115 || word(24)!=105 || (word(28)!=83 && word(28)!=115) || word(4)>(bytes.size()-32)/12) {
                error = "无效的 DX 字符串 KBT 表"; return;
            }
            size_t count=word(4), pool=32+count*12;
            const auto stringAt = [&](uint32_t offset, std::string& s) {
                if (offset >= bytes.size()-pool) return false;
                const size_t begin=pool+offset, end=bytes.find('\0',begin);
                if (end == std::string::npos) return false;
                s = bytes.substr(begin,end-begin); return pr::decodeDxTableText(s,error);
            };
            for (size_t i=0;i<count;++i) {
                std::string key,value;
                if (!stringAt(word(32+i*12),key) || !stringAt(word(40+i*12),value)) {
                    entries.clear(); error = "KBT 字符串无效"; return;
                }
                entries.emplace(std::move(key),std::move(value));
            }
            return;
        }
        if (!pr::readDxTableText(file,bytes,error)) return;
        std::istringstream lines(bytes);
        std::string line;
        if (!std::getline(lines,line) || trim(line)!="ID\tLength\tString") { error="缺少 ID / Length / String 表头"; return; }
        while (std::getline(lines,line)) {
            if (!line.empty() && line.back()=='\r') line.pop_back();
            if (trim(line).empty()) continue;
            const auto tab=line.find('\t'), next=tab==std::string::npos ? tab : line.find('\t',tab+1);
            if (tab==0 || next==std::string::npos) { entries.clear(); error="字符串表存在无效行"; return; }
            entries.emplace(line.substr(0,tab),unescapeText(line.substr(next+1)));
        }
    }
};

} // namespace inspector::dxbutton
