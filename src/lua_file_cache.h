#pragma once

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace pr {

// 业务脚本和 prefab 映射表共享同一份解码文本。读取失败返回 nullptr，可再次尝试。
const std::string* cachedLuaSource(const std::filesystem::path& path);

// 表锁只保护条目登记。条目不删除，各文件的读取和解析由各自的条目同步。
template<class Entry>
class LuaFileCache {
    using Path = std::filesystem::path;
    struct PathLess {
        bool operator()(const Path& a, const Path& b) const {
#ifdef _WIN32
            return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
#else
            return a < b;
#endif
        }
    };
    using Entries = std::map<Path, Entry, PathLess>;
    Entries entries_;
    std::mutex mutex_;

public:
    typename Entries::value_type* entryFor(const Path& path) {
        if (path.empty()) return nullptr;
        std::error_code error;
        Path absolute = path.is_absolute() ? path : std::filesystem::absolute(path, error);
        if (error) return nullptr;
        absolute = absolute.lexically_normal();
        absolute.make_preferred();
        std::lock_guard<std::mutex> lock(mutex_);
        return &*entries_.try_emplace(std::move(absolute)).first;
    }
};

} // namespace pr
