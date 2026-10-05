#include "sfx_preview.h"
#include "sfx_render.h"
#include "sfx_native.h"
#define NOMINMAX
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace pr {
Image::Image(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    : width(w), height(h), pixels(size_t(w) * h * 4) {
    for (size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = r; pixels[i + 1] = g; pixels[i + 2] = b; pixels[i + 3] = a;
    }
}
double estimateSfxDuration(const std::string&, const std::string&) { return 3.0; }
std::vector<double> sfxReferenceBounds(const std::string&, const std::string&) { return {-10,-20,30,40}; }
// Test-only native renderer double: fault injection never enters production code.
struct NativeSfxRenderer::Impl { int prepared = 0, cancelled = 0; };
NativeSfxRenderer::NativeSfxRenderer() : impl_(new Impl) {}
NativeSfxRenderer::~NativeSfxRenderer() = default;
nlohmann::json NativeSfxRenderer::timings() const { return {{"prepared", impl_->prepared}, {"cancelled", impl_->cancelled}}; }
bool NativeSfxRenderer::render(const SfxFrameRequest& r, Image& image, std::vector<std::string>&, std::string& error, const std::function<bool()>& cancelled) {
    if (r.clientRoot.find("missing-prefab-client") != std::string::npos) {
        error = "missing test client"; return false;
    }
    if (r.pssPath == "crash") ExitProcess(73);
    if (r.pssPath == "hang") Sleep(INFINITE);
    if (r.pssPath == "error") { error = "test render error"; return false; }
    if (r.operation == "prepare" && r.pssPath == "preparing") {
        for (int i = 0; i < 100; ++i) {
            if (cancelled && cancelled()) { ++impl_->cancelled; error = "test preparation cancelled"; return false; }
            Sleep(3);
        }
        ++impl_->prepared;
    }
    if (r.operation != "render") return true;
    if (r.pssPath == "slow") Sleep(150);
    image = Image(r.width, r.height, 20, 180, 240, 255);
    return true;
}
}

static void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
static pr::SfxFrameResult wait(pr::SfxPreview& service) {
    pr::SfxFrameResult result;
    for (int i = 0; i < 500; ++i) {
        if (service.poll(result)) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("worker test timed out");
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--sfx-worker") return pr::runSfxPreviewWorker(argv[2]);
    try {
        pr::SfxFrameRequest r;
        r.clientRoot = "client"; r.pssPath = "test";
        r.width = 16; r.height = 12;
        pr::SfxPreview service;
        check(service.state() == pr::SfxPreviewState::idle && service.launches() == 0, "must be lazy");
        service.request(r);
        auto result = wait(service);
        check(result.error.empty() && result.image.pixels.size() == 16 * 12 * 4, "frame transfer");
        check(result.image.pixels[0] == 20 && result.duration == 3.0, "pixels and duration");
        r.time = 0.5; service.request(r); result = wait(service);
        check(result.error.empty() && result.request.time == 0.5 && service.launches() == 1, "persistent worker");
        r.pssPath = "error"; service.request(r); result = wait(service);
        check(!result.error.empty() && result.image.empty(), "render error is isolated");
        r.pssPath = "test"; service.request(r); result = wait(service);
        check(result.error.empty(), "recovery after render error");
        r.pssPath = "crash"; service.request(r); result = wait(service);
        check(!result.error.empty() && result.image.empty(), "crash is isolated");
        service.stop(); r.pssPath = "test"; service.request(r); result = wait(service);
        check(result.error.empty() && service.launches() == 2, "restart after crash");
        service.stop();
        pr::SfxPreview timeout(100);
        r.pssPath = "hang"; timeout.request(r); result = wait(timeout);
        check(!result.error.empty() && timeout.state() == pr::SfxPreviewState::failed, "timeout is isolated");
        timeout.stop();
        pr::SfxPreview cancel;
        cancel.request(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto before = std::chrono::steady_clock::now(); cancel.stop();
        check(std::chrono::steady_clock::now() - before < std::chrono::seconds(2), "cancel must interrupt wait");
        pr::SfxPreview missing;
        r.backend = "client"; r.clientRoot = "Z:/missing-prefab-client"; r.pssPath = "test";
        missing.request(r); result = wait(missing);
        check(!result.error.empty() && result.image.empty(), "missing DLL is isolated");
        pr::SfxPreview invalid;
        r.width = -1; invalid.request(r); result = wait(invalid);
        check(!result.error.empty() && invalid.launches() == 0, "invalid request must not launch");
        pr::SfxPreview tagged;
        pr::SfxPreview startup;
        r.width = 16; r.clientRoot = "client"; r.workspace = 8; r.operation = "warmup"; r.pssPath.clear();
        startup.request(r); startup.cancel(8, 1);
        result = wait(startup);
        check(result.request.operation == "cancel" && startup.engineReady() && startup.launches() == 1,
              "startup cancel erased session engine warmup");
        startup.stop();
        r.width = 16; r.clientRoot = "client"; r.workspace = 7; r.node = 5; r.generation = 1;
        r.operation = "warmup"; r.pssPath.clear(); tagged.request(r); result = wait(tagged);
        check(result.error.empty() && result.image.empty() && tagged.engineReady(), "engine-only warmup");
        r.operation = "prepare"; r.pssPath = "test"; tagged.request(r); result = wait(tagged);
        check(result.image.empty() && result.error.empty(), "preparation never publishes pixels");
        check(result.referenceBounds == std::vector<double>({-10,-20,30,40}), "preparation transfers reference bounds without pixels");
        r.pssPath = "preparing"; tagged.request(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        r.operation = "render"; ++r.generation; tagged.request(r); result = wait(tagged);
        check(result.error.empty() && result.request.generation == r.generation && !result.image.empty(),
              "play during preparation did not return the new playback frame");
        check(result.timings.at("prepared") == 1 && result.timings.at("cancelled") == 0,
              "play cancelled and restarted the same asset preparation");
        r.operation = "render"; r.pssPath = "slow"; tagged.request(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        tagged.cancel(7, ++r.generation);
        result = wait(tagged);
        check(result.request.operation == "cancel" && result.image.empty(), "cancel rejects in-flight pixels");
        r.generation = 3; r.pssPath = "test"; tagged.request(r); result = wait(tagged);
        check(result.error.empty() && tagged.launches() == 1, "replay retains engine");
        r.pssPath = "slow"; r.target = 101; tagged.request(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        r.pssPath = "test"; r.target = 102; tagged.request(r);
        tagged.cancel(r.workspace, 999, 101);
        result = wait(tagged);
        check(result.error.empty() && result.request.target == 102, "picker target isolation");
        r.target = 0; tagged.request(r); result = wait(tagged);
        check(result.error.empty() && result.request.target == 0 && tagged.launches() == 1, "canvas resumes shared engine");
        r.pssPath = "crash"; tagged.request(r); result = wait(tagged);
        r.pssPath = "test"; tagged.retry(r); result = wait(tagged);
        check(result.error.empty() && tagged.launches() == 2, "explicit asynchronous retry");
        tagged.stop();
        pr::SfxPreview removedBackend;
        r.width = 16; r.backend = "approximate";
        removedBackend.request(r); result = wait(removedBackend);
        check(!result.error.empty() && removedBackend.launches() == 0, "removed backend must not launch");
        r.backend = "client"; r.clientRoot = "client";
        pr::Image exported; std::vector<std::string> warnings; std::string exportError;
        check(pr::renderClientSfxFrame(r, exported, warnings, exportError) && !exported.empty(), "native export entry");
        std::puts("PASS lazy startup, frame transfer, reuse, errors, crash, restart, timeout, cancel, missing DLL, validation");
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL %s\n", e.what()); return 1; }
}
