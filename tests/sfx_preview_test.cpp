#include "sfx_preview.h"
#include "sfx_render.h"
#include "sfx_native.h"
#define NOMINMAX
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <fstream>
#include <filesystem>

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
struct NativeSfxRenderer::Impl { bool initialized = false; int prepared = 0, cancelled = 0; nlohmann::json sources=nlohmann::json::array(), assets=nlohmann::json::array(); };
NativeSfxRenderer::NativeSfxRenderer() : impl_(new Impl) {}
NativeSfxRenderer::~NativeSfxRenderer() = default;
nlohmann::json NativeSfxRenderer::timings() const { return {{"prepared", impl_->prepared}, {"cancelled", impl_->cancelled}, {"sourceFiles",impl_->sources}, {"preparedAssets",impl_->assets}}; }
bool NativeSfxRenderer::render(const SfxFrameRequest& r, Image& image, std::vector<std::string>&, std::string& error, const std::function<bool()>& cancelled, const std::function<bool(SfxPreviewState)>& progress) {
    if (r.operation == "cancel") return true;
    if (!impl_->initialized) {
        progress(SfxPreviewState::starting);
        if (r.pssPath == "startup-hang") Sleep(INFINITE);
        if (r.pssPath == "startup-repeat" || r.pssPath == "startup-alternate") {
            for (;;) {
                progress(SfxPreviewState::starting); Sleep(120);
                if (r.pssPath == "startup-alternate") {
                    progress(SfxPreviewState::caching); Sleep(120);
                }
            }
        }
        if (r.pssPath == "startup-slow" || r.pssPath == "pipeline-slow") Sleep(600);
        progress(SfxPreviewState::caching);
        if (r.pssPath == "cache-hang") Sleep(INFINITE);
        if (r.pssPath == "cache-slow" || r.pssPath == "pipeline-slow") Sleep(600);
        progress(SfxPreviewState::starting);
        impl_->initialized = true;
    }
    if (r.pssPath == "watch-source" && impl_->sources.empty()) {
        const auto path=std::filesystem::u8path(r.clientRoot)/"watch.dll";
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&a)){error="missing source";return false;}
        impl_->sources.push_back({{"path",path.u8string()},{"size",(uint64_t(a.nFileSizeHigh)<<32)|a.nFileSizeLow},
            {"time",(uint64_t(a.ftLastWriteTime.dwHighDateTime)<<32)|a.ftLastWriteTime.dwLowDateTime}});
    }
    if (r.clientRoot.find("missing-prefab-client") != std::string::npos) {
        error = "missing test client"; return false;
    }
    if (r.operation == "warmup") return true;
    progress(SfxPreviewState::preparing);
    if (r.pssPath == "prepare-hang") Sleep(INFINITE);
    if (r.pssPath == "cooperative-preload" && r.operation == "prepare") {
        while (!cancelled()) Sleep(5);
        ++impl_->cancelled; error = "特效请求已取消"; return false;
    }
    if (r.pssPath == "phase-edge") Sleep(375);
    if (r.pssPath == "prepare-slow" || r.pssPath == "pipeline-slow" || r.pssPath == "prepared-render-hang") Sleep(600);
    if (r.pssPath == "crash") ExitProcess(73);
    if (r.pssPath == "error") { error = "test render error"; return false; }
    if (r.operation == "prepare" && r.pssPath == "preparing") {
        for (int i = 0; i < 100; ++i) {
            if (cancelled && cancelled()) { ++impl_->cancelled; error = "test preparation cancelled"; return false; }
            Sleep(3);
        }
        ++impl_->prepared;
    }
    if (r.operation == "prepare") impl_->assets.push_back(r.pssPath);
    if (r.operation != "render") return true;
    progress(SfxPreviewState::rendering);
    if (r.pssPath == "hang" || r.pssPath == "render-hang" || r.pssPath == "prepared-render-hang") Sleep(INFINITE);
    if (r.pssPath == "slow") Sleep(150);
    if (r.pssPath == "phase-edge") Sleep(150);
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
static void waitState(pr::SfxPreview& service, pr::SfxPreviewState expected) {
    const auto deadline = GetTickCount64() + 2000;
    while (GetTickCount64() < deadline) {
        if (service.state() == expected) return;
        Sleep(10);
    }
    throw std::runtime_error("worker did not report the expected phase");
}
static void checkTimeout(const pr::SfxFrameResult& result, const char* phase, int budget) {
    check(!result.error.empty() && result.error.find("超时") != std::string::npos,
          "phase timeout did not produce a timeout error");
    check(result.workerStopped && result.image.empty(), "timed-out worker retained pixels or stayed alive");
    check(result.timings.at("timeoutPhase") == phase, "timeout attributed to the wrong phase");
    check(result.timings.at("phaseTimeoutMs") == budget, "wrong phase timeout budget");
    check(result.timings.at("phaseElapsedMs").get<uint64_t>() >= uint64_t(budget),
          "phase timed out before its budget expired");
    check(result.elapsedMs < 4000, "phase reports extended the deadline indefinitely");
}
static void preloadTests() {
    pr::SfxFrameRequest request;
    request.clientRoot = "client"; request.pssPath = "selected";
    request.width = request.height = 16;
    auto candidate = request; candidate.pssPath = "background-a";
    auto second = candidate; second.pssPath = "background-b";
    auto third = candidate; third.pssPath = "background-c";
    auto alias = candidate; alias.pssPath = ".\\BACKGROUND-A";
    {
        pr::SfxPreview service;
        service.preload({candidate}); Sleep(50);
        check(service.launches() == 0, "preload must not cold-start an engine");
        service.request(request); check(wait(service).error.empty(), "foreground startup");
        service.preload({candidate, alias, second, third});
        Sleep(1100);
        pr::SfxFrameResult ignored;
        check(!service.poll(ignored) && service.state() == pr::SfxPreviewState::ready,
              "optional preparation leaked a result or changed visible status");
        service.request(request); const auto result = wait(service);
        check(result.error.empty() && result.timings["preparedAssets"] == nlohmann::json({"background-a", "background-b"}),
              "preload did not deduplicate and limit candidates to two");
        check(service.launches() == 1, "successful preload discarded the session engine");
    }
    {
        pr::SfxPreview service;
        service.request(request); wait(service);
        service.preload({candidate}); Sleep(200);
        service.request(request); auto result = wait(service);
        check(result.timings["preparedAssets"].empty(), "preload ran during recent foreground activity");
        service.preload({candidate}); service.preload({second}); Sleep(1100);
        service.request(request); result = wait(service);
        check(result.timings["preparedAssets"] == nlohmann::json({"background-b"}),
              "obsolete preload candidates were retained");
    }
    {
        pr::SfxPreview service;
        service.request(request); wait(service);
        candidate.pssPath = "cooperative-preload"; service.preload({candidate}); Sleep(1000);
        service.request(request); const auto result = wait(service);
        check(result.error.empty() && result.timings["cancelled"] == 1 && service.launches() == 1,
              "cooperative preload cancellation unnecessarily restarted the engine");
    }
    for (const char* asset : {"prepare-hang", "error", "crash"}) {
        pr::SfxPreview service;
        service.request(request); wait(service);
        candidate.pssPath = asset; service.preload({candidate}); Sleep(1000);
        pr::SfxFrameResult ignored;
        check(!service.poll(ignored), "optional preload failure replaced a foreground result");
        const auto started = GetTickCount64();
        service.request(request); const auto result = wait(service);
        check(result.error.empty() && !result.image.empty(), "foreground did not recover after optional preload failure");
        check(GetTickCount64() - started < 2000, "hung preload blocked a new foreground selection");
        check(service.launches() == 2, "broken preload worker was not replaced exactly once");
    }
}

static void phaseTimeoutTests() {
    const pr::SfxPreviewTimeouts defaults;
    check(defaults.startupMs == 120000 && defaults.cacheMs == 120000 &&
          defaults.prepareMs == 60000 && defaults.renderMs == 15000,
          "production phase budgets changed");
    pr::SfxPreviewTimeouts budgets;
    budgets.startupMs = 1400; budgets.cacheMs = 1400;
    budgets.prepareMs = 1400; budgets.renderMs = 300;
    pr::SfxFrameRequest r;
    r.clientRoot = "client"; r.width = 16; r.height = 12;
    // A direct render or prepare may cold-start the engine too. Its operation
    // name must not make the slow initialization consume the frame budget.
    for (const char* operation : {"warmup", "prepare", "render"}) {
        pr::SfxPreview service(budgets);
        r.operation = operation; r.pssPath = "startup-slow";
        service.request(r);
        waitState(service, pr::SfxPreviewState::starting);
        check(service.statusText().find("初始化") != std::string::npos,
              "startup UI status does not identify initialization");
        auto result = wait(service);
        check(result.error.empty() && service.engineReady(), "slow cold start used the frame timeout");
        check((r.operation == "render") != result.image.empty(), "cold-start operation returned wrong pixels");
    }
    for (const char* operation : {"prepare", "render"}) {
        pr::SfxPreview service(budgets);
        r.operation = operation; r.pssPath = "prepare-slow"; service.request(r);
        waitState(service, pr::SfxPreviewState::preparing);
        const auto result = wait(service);
        check(result.error.empty(), "asset preparation used the frame timeout");
    }
    {
        pr::SfxPreview service(budgets);
        r.operation = "render"; r.pssPath = "pipeline-slow"; service.request(r);
        const auto result = wait(service);
        check(result.error.empty() && !result.image.empty() && result.elapsedMs > 1500,
              "sequential startup/cache/preparation shared one phase deadline");
    }
    struct HungPhase { const char* asset; const char* phase; int pr::SfxPreviewTimeouts::* budget; };
    for (const auto& hung : {
            HungPhase{"startup-hang", "starting", &pr::SfxPreviewTimeouts::startupMs},
            HungPhase{"cache-hang", "caching", &pr::SfxPreviewTimeouts::cacheMs},
            HungPhase{"prepare-hang", "preparing", &pr::SfxPreviewTimeouts::prepareMs},
            HungPhase{"render-hang", "rendering", &pr::SfxPreviewTimeouts::renderMs}}) {
        auto limits = budgets; limits.*(hung.budget) = 400;
        pr::SfxPreview service(limits);
        r.operation = "render"; r.pssPath = hung.asset; service.request(r);
        const auto result = wait(service);
        checkTimeout(result, hung.phase, 400);
        const auto diagnostic = std::filesystem::u8path(result.timings.at("diagnosticLog").get<std::string>());
        check(std::filesystem::is_regular_file(diagnostic), "timeout diagnostic file missing");
        service.stop();
        check(std::filesystem::is_regular_file(diagnostic), "stop removed the timeout diagnostic");
        std::ifstream input(diagnostic); nlohmann::json saved; input >> saved;
        check(saved.dump().find(hung.asset) != std::string::npos &&
              saved.dump().find(hung.phase) != std::string::npos,
              "timeout diagnostic omitted request or failed phase");
        r.pssPath = "test"; service.retry(r);
        const auto recovered = wait(service);
        check(recovered.error.empty() && !recovered.image.empty() && service.launches() == 2,
              "explicit retry did not recover after a phase timeout");
    }
    {
        pr::SfxPreview service(budgets);
        r.operation = "render"; r.pssPath = "prepared-render-hang"; service.request(r);
        const auto result = wait(service);
        checkTimeout(result, "rendering", budgets.renderMs);
        check(result.elapsedMs >= 800, "render timeout consumed prior preparation time");
    }
    for (const char* asset : {"startup-repeat", "startup-alternate"}) {
        auto limits = budgets; limits.startupMs = 400;
        pr::SfxPreview service(limits);
        r.operation = "render"; r.pssPath = asset; service.request(r);
        checkTimeout(wait(service), "starting", limits.startupMs);
    }
    {
        auto limits = budgets; limits.prepareMs = 400;
        pr::SfxPreview service(limits);
        r.operation = "render"; r.pssPath = "phase-edge"; service.request(r);
        check(wait(service).error.empty(), "completed phase was charged for the next polling interval");
    }
    {
        auto limits = budgets; limits.prepareMs = 400;
        pr::SfxPreview service(limits);
        r.operation = "render"; r.pssPath = "prepare-hang"; service.request(r);
        waitState(service, pr::SfxPreviewState::preparing);
        r.pssPath = "queued-after-hang"; ++r.generation; service.request(r);
        Sleep(700); // Let the queued request run before consuming the failed result.
        const auto result = wait(service);
        checkTimeout(result, "preparing", limits.prepareMs);
        check(result.timings.contains("diagnosticLog"), "queued request erased timeout diagnostics");
    }
    for (const auto& hung : {
            std::pair<const char*, pr::SfxPreviewState>{"cache-hang", pr::SfxPreviewState::caching},
            {"prepare-hang", pr::SfxPreviewState::preparing}}) {
        pr::SfxPreview service;
        r.operation = "render"; r.pssPath = hung.first; service.request(r);
        waitState(service, hung.second);
        const auto before = GetTickCount64(); service.stop();
        check(GetTickCount64() - before < 2000, "long phase budget delayed shutdown");
    }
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
        {
            pr::SfxPreview caching(100);
            r.pssPath="cache-slow";caching.request(r);result=wait(caching);
            check(result.error.empty()&&!result.image.empty(),"cache preparation consumed engine response timeout");
        }
        phaseTimeoutTests();
        preloadTests();
        {
            const auto root=std::filesystem::absolute("tests/out/sfx_watcher")/std::to_string(GetCurrentProcessId());
            std::filesystem::create_directories(root);
            const auto source=root/"watch.dll";
            {std::ofstream file(source);file<<"old";}
            r.clientRoot=root.u8string();r.pssPath="watch-source";
            pr::SfxPreview watching;watching.request(r);result=wait(watching);
            check(result.error.empty(),"watcher initialization");
            // Idle update must publish an invalidation without another render request.
            {std::ofstream file(source);file<<"new content";}
            result=wait(watching);
            check(result.sourceChanged && result.workerStopped && result.image.empty() && !watching.engineReady(),"idle update did not stop worker");
            watching.request(r);result=wait(watching);
            check(result.sourceChanged && watching.launches()==1,"update implicitly restarted the worker");
            watching.retry(r);result=wait(watching);
            check(result.error.empty() && !result.sourceChanged && watching.launches()==2,"explicit update reload failed");
            std::filesystem::remove(source);
            watching.request(r);result=wait(watching);
            check(result.sourceChanged && result.workerStopped,"missing source accepted before rendering");
            watching.stop();std::filesystem::remove(root);
        }
        r.clientRoot="client";r.pssPath="test";
        pr::Image exported; std::vector<std::string> warnings; std::string exportError;
        check(pr::renderClientSfxFrame(r, exported, warnings, exportError) && !exported.empty(), "native export entry");
        std::puts("PASS lazy startup, frame transfer, reuse, errors, crash, restart, phase budgets, timeout diagnostics, cancel, missing DLL, validation");
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL %s\n", e.what()); return 1; }
}
