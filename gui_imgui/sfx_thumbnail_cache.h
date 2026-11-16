#pragma once
// Historical picker thumbnails only. Native preparation always runs independently.
#include "raster_image.h"
#include "pss_file.h"
#include "third_party/nlohmann/json.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace inspector {
class SfxThumbnailCache {
    using Json = nlohmann::json;
    using Path = std::filesystem::path;
    struct Root {
        std::atomic<uint64_t> epoch{1};
        HANDLE notification = INVALID_HANDLE_VALUE;
        ~Root() { if (notification != INVALID_HANDLE_VALUE) FindCloseChangeNotification(notification); }
    };
public:
    struct Lookup {
        std::atomic<bool> ready{false}, cancelled{false}, stored{false};
        bool hit = false;
        pr::Image image;
    private:
        friend class SfxThumbnailCache;
        std::string root, pss, key;
        std::shared_ptr<Root> watch;
        uint64_t epoch = 0;
        Json fingerprint;
    };
    explicit SfxThumbnailCache(Path directory = {}) : directory_(std::move(directory)) {
        static std::atomic<uint64_t> sequence{0};
        session_ = std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()) + "-" + std::to_string(++sequence);
        worker_ = std::thread([this] { run(); });
    }
    ~SfxThumbnailCache() {
        { std::lock_guard<std::mutex> lock(mutex_); stopping_ = true; jobs_.clear(); }
        wake_.notify_one();
        if (worker_.joinable()) worker_.join();
    }
    std::shared_ptr<Lookup> load(const std::string& root, const std::string& pss) {
        auto lookup = std::make_shared<Lookup>(); lookup->root = root; lookup->pss = pss;
        if (!enqueue([this, lookup] { loadFile(lookup); }, true)) lookup->ready = true;
        return lookup;
    }
    bool valid(const std::shared_ptr<Lookup>& lookup) const {
        return lookup && lookup->ready.load() && !lookup->cancelled && lookup->watch &&
            lookup->epoch == lookup->watch->epoch.load();
    }
    // Input must be a fitted native frame, before compositing onto the popup background.
    bool store(const std::shared_ptr<Lookup>& lookup, const pr::Image& native) {
        if (!valid(lookup) || native.empty() || native.width > 8192 || native.height > 8192 ||
            native.pixels.size() != size_t(native.width) * native.height * 4) return false;
        size_t visible = 0;
        for (size_t i = 0; i < native.pixels.size(); i += 4)
            if (std::max({native.pixels[i], native.pixels[i+1], native.pixels[i+2]}) > 8) ++visible;
        if (visible < 16) return false; // Alpha alone also accepts fully dark/empty particles.
        pr::Image small(256, 256);
        for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x) {
            const auto* source = native.at(x * native.width / 256, y * native.height / 256);
            std::copy_n(source, 4, small.at(x,y));
        }
        return enqueue([this, lookup, image=std::move(small)] { saveFile(lookup, image); }, false);
    }
private:
    Path directory_;
    std::string session_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> jobs_;
    bool stopping_ = false;
    std::map<std::string, std::shared_ptr<Root>> roots_;
    static constexpr size_t maxFiles_ = 64;

    static std::string normalized(std::string value) {
        std::replace(value.begin(), value.end(), '\\', '/');
        for (char& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        return value;
    }
    static std::string hash(const std::string& value) {
        uint64_t h = 1469598103934665603ull;
        for (unsigned char c : value) { h ^= c; h *= 1099511628211ull; }
        std::ostringstream text; text << std::hex << h; return text.str();
    }
    static bool reparse(const Path& p) {
        const DWORD attributes = GetFileAttributesW(p.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    }
    bool enqueue(std::function<void()> job, bool urgent) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || jobs_.size() >= 8) return false;
        if (urgent) jobs_.push_front(std::move(job)); else jobs_.push_back(std::move(job));
        wake_.notify_one(); return true;
    }
    bool directoryReady() {
        if (directory_.empty()) {
            wchar_t local[32768]; const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA",local,32768);
            if (!n || n >= 32768) return false;
            directory_ = Path(local) / "vk_ui_editor/cache/sfx-thumbnails-v1";
        }
        std::error_code ec;
        std::filesystem::create_directories(directory_, ec);
        return !ec && !reparse(directory_);
    }
    std::shared_ptr<Root> watch(const std::string& root) {
        const auto key = normalized(root);
        auto found = roots_.find(key); if (found != roots_.end()) return found->second;
        if (roots_.size() >= 8) return {};
        auto state = std::make_shared<Root>();
        state->notification = FindFirstChangeNotificationW((std::filesystem::u8path(root)/"data").c_str(), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
        if (state->notification == INVALID_HANDLE_VALUE) return {};
        roots_[key] = state; return state;
    }
    void pollChanges() {
        for (auto& item : roots_) {
            auto& state = *item.second;
            if (state.notification == INVALID_HANDLE_VALUE) continue;
            if (WaitForSingleObject(state.notification, 0) != WAIT_TIMEOUT) {
                ++state.epoch;
                if (!FindNextChangeNotification(state.notification)) {
                    FindCloseChangeNotification(state.notification); state.notification = INVALID_HANDLE_VALUE;
                }
            }
        }
    }
    static Json stamp(const Path& path) {
        std::error_code ec;
        Json result={{"path",normalized(path.generic_u8string())}};
        const bool exists=std::filesystem::is_regular_file(path,ec);
        if(ec && ec!=std::errc::no_such_file_or_directory) throw std::runtime_error("thumbnail dependency is inaccessible");
        result["exists"]=exists;
        if(exists) {
            result["size"]=std::filesystem::file_size(path);
            result["time"]=std::filesystem::last_write_time(path).time_since_epoch().count();
        }
        return result;
    }
    // This is a conservative fingerprint of known direct dependencies, not a claim to
    // understand the engine's packed resources, aliases, or complete shader graph.
    // Across launches a matching thumbnail is always labelled as a historical preview.
    static Json fingerprint(const std::string& root, const std::string& pss) {
        const auto base=std::filesystem::u8path(root);
        const auto pssFile=base/std::filesystem::u8path(normalized(pss));
        if(!std::filesystem::is_regular_file(pssFile)) throw std::runtime_error("missing thumbnail source");
        Json result=Json::array();
        result.push_back(stamp(pssFile));
        result.push_back(stamp(base/"bin64/KG3DEngineDX11EX64.dll"));
        result.push_back(stamp(base/"bin64/KG3DEngineAdapterX64.dll"));
        pr::PssFile file; std::string error;
        if(!pr::loadPssFile(pssFile.u8string(),file,error)) throw std::runtime_error(error);
        std::set<std::string> dependencies;
        auto add=[&](const std::string& value) {
            if(value.empty())return;
            const auto path=std::filesystem::u8path(normalized(value)).lexically_normal();
            if(path.is_absolute() || path.empty() || *path.begin()=="..") return;
            dependencies.insert(path.generic_u8string());
            const auto extension=path.extension().u8string();
            if(extension==".tga" || extension==".dds" || extension==".fx" || extension==".fx5" || extension==".jsondef") {
                for(const auto* alternative:{".dds",".hdd1",".hdd2",".fx5",".mtex"}) {
                    auto candidate=path;candidate.replace_extension(alternative);dependencies.insert(candidate.generic_u8string());
                }
            }
        };
        for(const auto& material:file.materials) {add(material.defineName);for(const auto& texture:material.textureFiles)add(texture);}
        for(const auto& emitter:file.emitters) add(emitter.meshName);
        for(const auto& track:file.tracks)add(track.path);
        if(dependencies.size()>256)throw std::runtime_error("thumbnail dependency limit");
        for(const auto& dependency:dependencies) result.push_back(stamp(base/std::filesystem::u8path(dependency)));
        return result;
    }
    void loadFile(const std::shared_ptr<Lookup>& lookup) {
        try {
            if(lookup->cancelled || !directoryReady()) {lookup->ready=true;return;}
            lookup->watch=watch(lookup->root);pollChanges();
            if(!lookup->watch || lookup->watch->notification==INVALID_HANDLE_VALUE) {lookup->ready=true;return;}
            lookup->epoch=lookup->watch->epoch.load();
            lookup->key=normalized(lookup->root)+"\n"+normalized(lookup->pss);
            lookup->fingerprint=fingerprint(lookup->root,lookup->pss);
            const auto path=directory_/(hash(lookup->key)+".thumb");
            std::error_code sizeError;const auto fileSize=std::filesystem::file_size(path,sizeError);
            if(!sizeError && fileSize>=256*256*4 && fileSize<512*1024 && !reparse(path)) {
                std::ifstream input(path,std::ios::binary);
                std::string line;std::getline(input,line);
                if(line.size()<128*1024 && !line.empty()) {
                    const auto meta=Json::parse(line);
                    const auto now=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                    const auto age=now-meta.value("created",int64_t(0));
                    if(meta.value("owner","")=="vk_ui_editor.sfx-thumbnail.v1" && meta.value("key","")==lookup->key &&
                       meta.at("fingerprint")==lookup->fingerprint && age>=0 && age<7*24*3600 &&
                       (meta.value("session","")!=session_ || meta.value("epoch",uint64_t(0))==lookup->epoch)) {
                        pr::Image image(256,256);input.read(reinterpret_cast<char*>(image.pixels.data()),image.pixels.size());
                        pollChanges();
                        if(input && !lookup->cancelled && lookup->epoch==lookup->watch->epoch.load()) {
                            lookup->image=std::move(image);lookup->hit=true;
                        }
                    }
                }
            }
        } catch(...) { /* An optional historical preview must never interrupt native rendering. */ }
        lookup->ready=true;
    }
    void saveFile(const std::shared_ptr<Lookup>& lookup,const pr::Image& image) {
        try {
            pollChanges();
            if(!valid(lookup) || !directoryReady() || fingerprint(lookup->root,lookup->pss)!=lookup->fingerprint)return;
            Json meta={{"owner","vk_ui_editor.sfx-thumbnail.v1"},{"key",lookup->key},{"fingerprint",lookup->fingerprint},
                {"session",session_},{"epoch",lookup->epoch},{"created",std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())}};
            const auto path=directory_/(hash(lookup->key)+".thumb");
            const auto temporary=directory_/(hash(lookup->key)+"-"+session_+".tmp");
            if(reparse(path)||reparse(temporary))return;
            {std::ofstream output(temporary,std::ios::binary|std::ios::trunc);output<<meta.dump()<<'\n';
             output.write(reinterpret_cast<const char*>(image.pixels.data()),image.pixels.size());output.close();if(!output)return;}
            pollChanges();
            if(!valid(lookup)) {std::filesystem::remove(temporary);return;}
            if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
                std::filesystem::remove(temporary);return;
            }
            lookup->stored=true;trim();
        } catch(...) {}
    }
    void trim() {
        std::vector<std::pair<std::filesystem::file_time_type,Path>> files;
        for(const auto& entry:std::filesystem::directory_iterator(directory_)) {
            if(reparse(entry.path()) || !entry.is_regular_file())continue;
            if(entry.path().extension()==".thumb")files.emplace_back(entry.last_write_time(),entry.path());
            else if(entry.path().extension()==".tmp" &&
                std::filesystem::file_time_type::clock::now()-entry.last_write_time()>std::chrono::hours(1))
                std::filesystem::remove(entry.path()); // Abandoned atomic writes only; never recurse.
        }
        std::sort(files.begin(),files.end());
        for(size_t i=0;i+maxFiles_<files.size();++i)std::filesystem::remove(files[i].second);
    }
    void run() {
        for(;;) {
            std::function<void()> job;
            {std::unique_lock<std::mutex> lock(mutex_);wake_.wait_for(lock,std::chrono::milliseconds(100),[&]{return stopping_||!jobs_.empty();});
             if(stopping_)return;if(!jobs_.empty()){job=std::move(jobs_.front());jobs_.pop_front();}}
            pollChanges();
            if(job)job();
        }
    }
};

inline SfxThumbnailCache& sfxThumbnailCache() { static SfxThumbnailCache cache; return cache; }
}
