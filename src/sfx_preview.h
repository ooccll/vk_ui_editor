#pragma once
#include "raster_image.h"
#include "third_party/nlohmann/json.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pr {

struct SfxFrameRequest {
    std::string operation = "render"; // warmup, prepare, render, cancel
    uint64_t workspace = 0, generation = 0, target = 0; // 0: canvas; nonzero: picker instance
    int node = -1;
    std::string clientRoot;
    std::string pssPath;
    std::string backend = "client";
    int width = 1600, height = 900;
    double time = 0.0;
    double anchorX = 0.0, anchorY = 0.0;
    double scaleX = 1.0, scaleY = 1.0, rotation = 0.0;
    double opacity = 255.0, z = 0.5;
    int red = 255, green = 255, blue = 255;
    bool perspective = false, loop = true;
};

enum class SfxPreviewState { idle, starting, caching, preparing, rendering, ready, failed };
const char* sfxPreviewStateName(SfxPreviewState state);
nlohmann::json sfxRequestJson(const SfxFrameRequest& request);
bool parseSfxRequest(const nlohmann::json& json, SfxFrameRequest& request, std::string& error);

struct SfxPreviewTimeouts {
    int startupMs = 120000;
    int cacheMs = 120000;
    int prepareMs = 60000;
    int renderMs = 15000;
};

struct SfxFrameResult {
    uint64_t serial = 0;
    SfxFrameRequest request;
    Image image;
    double duration = 1.0;
    std::vector<double> referenceBounds;
    std::string error;
    bool sourceChanged = false; // Session-wide invalidation, independent of node/target identity.
    bool workerStopped = false;
    std::vector<std::string> warnings;
    double elapsedMs = 0;
    nlohmann::json timings = nlohmann::json::object();
};

// Asynchronous process boundary. The GUI session prewarms and retains the worker until exit.
class SfxPreview {
public:
    explicit SfxPreview(int timeoutMs = 15000);
    explicit SfxPreview(SfxPreviewTimeouts timeouts);
    ~SfxPreview();
    SfxPreview(const SfxPreview&) = delete;
    SfxPreview& operator=(const SfxPreview&) = delete;
    void request(const SfxFrameRequest& request);
    // Replace at most two optional candidates. Never starts an engine or publishes a frame.
    // Runs only after foreground inactivity; any foreground request preempts it.
    void preload(const std::vector<SfxFrameRequest>& candidates);
    void cancel(uint64_t workspace, uint64_t generation, uint64_t target = 0);
    // Explicit failure recovery; process shutdown/recreation happens on the service thread.
    void retry(const SfxFrameRequest& request);
    bool poll(SfxFrameResult& result);
    void stop();
    SfxPreviewState state() const;
    std::string statusText() const;
    uint64_t launches() const;
    bool engineReady() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Internal entry point in the same executable, before creating the GUI or loading a prefab.
int runSfxPreviewWorker(const std::string& channel);
// Synchronous export entry point; uses the same isolated native worker as interactive preview.
bool renderClientSfxFrame(const SfxFrameRequest& request, Image& image,
                              std::vector<std::string>& warnings, std::string& error);

} // namespace pr
