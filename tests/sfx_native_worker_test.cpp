// Optional integration test against the installed, fingerprint-checked HD client.
#include "sfx_preview.h"
#include "sfx_render.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cmath>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../third_party/stb/stb_image_write.h"
namespace pr {
Image::Image(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) : width(w), height(h), pixels(size_t(w)*h*4) {
    for (size_t i=0; i<pixels.size(); i+=4) {pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=a;}
}
double estimateSfxDuration(const std::string&, const std::string& pss) {
    return pss.find("delayed") != std::string::npos ? 5 : pss.find("UIxinFaSelect") != std::string::npos ? 3.1 : 1;
}
std::vector<double> sfxReferenceBounds(const std::string&, const std::string&) {return {};}
}
static pr::SfxFrameResult request(pr::SfxPreview& preview, const pr::SfxFrameRequest& r) {
    preview.request(r);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    pr::SfxFrameResult result;
    while (std::chrono::steady_clock::now() < deadline) {
        if (preview.poll(result)) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("no native response");
}
static void check(bool ok, const char* message) {if (!ok) throw std::runtime_error(message);}
static int prepareBenchmark() {
    pr::SfxPreview preview;
    pr::SfxFrameRequest r;
    r.clientRoot = "G:/HD/sword3-products/client";
    r.width = 1600; r.height = 900; r.anchorX = 800; r.anchorY = 450;
    r.workspace = 1; r.node = 1; r.generation = 1;
    r.operation = "warmup";
    auto warmed = request(preview, r);
    check(warmed.error.empty(), warmed.error.c_str());
    nlohmann::json report = {{"engineMs", warmed.elapsedMs}, {"assets", nlohmann::json::array()}};
    for (const char* pss : {"data/public/TagEditor/Default.pss",
             "data/source/other/HD特效/UI_M/Pss/Skill/SkillNew/UIxinFaSelect.pss"}) {
        r.pssPath = pss; ++r.generation; r.time = 0; r.operation = "prepare";
        auto prepared = request(preview, r);
        check(prepared.error.empty(), prepared.error.c_str());
        check(prepared.timings.at("prepareSampleBudgetMs") == 750 &&
              prepared.timings.at("preparedThroughSeconds").get<double>() <= 1.000001,
              "first preview returned to full-duration rehearsal");
        r.operation = "render"; r.time = .5;
        auto first = request(preview, r);
        check(first.error.empty(), first.error.c_str());
        size_t lit = 0;
        for (size_t i = 0; i < first.image.pixels.size(); i += 4)
            lit += std::max({first.image.pixels[i], first.image.pixels[i+1], first.image.pixels[i+2]}) > 8;
        std::printf("sample %s prepare=%.1fms first=%.1fms lit=%zu visible=%s through=%.3fs\n", pss,
            prepared.elapsedMs, first.elapsedMs, lit, prepared.timings.value("prepareSampleVisible", false) ? "yes" : "no",
            prepared.timings.value("preparedThroughSeconds", 0.0));
        check(lit > 32, "benchmark first playback frame is blank");
        ++r.generation; r.time = .5;
        auto replay = request(preview, r);
        check(replay.error.empty() && !replay.timings.contains("prepareMs"), "benchmark replay repeated preparation");
        report["assets"].push_back({{"pss", pss}, {"prepareMs", prepared.elapsedMs},
            {"nativePrepare", prepared.timings.value("prepareMs", 0)}, {"firstFrameMs", first.elapsedMs},
            {"replayMs", replay.elapsedMs}, {"litPixels", lit}, {"timings", prepared.timings}});
        std::printf("prepare %.1f ms, first %.1f ms, replay %.1f ms, lit=%zu: %s\n",
            prepared.elapsedMs, first.elapsedMs, replay.elapsedMs, lit, pss);
    }
    std::ofstream out("build/sfx_prepare_benchmark.json"); out << report.dump(2);
    std::puts("PASS native preparation benchmark and visible playback");
    return 0;
}
struct PixelBounds {
    int left, top, right = -1, bottom = -1;
    int width() const { return right - left + 1; }
    int height() const { return bottom - top + 1; }
};
static PixelBounds visibleBounds(const pr::Image& image) {
    PixelBounds box{image.width, image.height};
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const auto* p = image.pixels.data() + (size_t(y) * image.width + x) * 4;
        if (std::max({p[0], p[1], p[2]}) < 8) continue;
        box.left = std::min(box.left, x); box.right = std::max(box.right, x);
        box.top = std::min(box.top, y); box.bottom = std::max(box.bottom, y);
    }
    check(box.right >= box.left && box.bottom >= box.top, "scaled medal frame is blank");
    return box;
}
static void checkMedalScale(pr::SfxPreview& preview, pr::SfxFrameRequest r) {
    r.pssPath = "data/source/other/HD特效/其他/Pss/UI_圆盘旋转_hd.pss";
    // This PSS uses the default billboard size rule. Checking only one axis
    // misses its X/Z averaging and the resulting ellipse when Z stays at 1.
    for (double time : {0.5, 2.0, 8.33}) {
        r.time = time;
        PixelBounds baseline{};
        for (int scale : {1, 2, 3}) {
            r.scaleX = r.scaleY = scale; ++r.generation;
            const auto frame = request(preview, r);
            check(frame.error.empty(), "scaled medal rendering failed");
            const auto box = visibleBounds(frame.image);
            std::printf("medal t=%.2f scale=%d bounds=%d,%d,%d,%d\n", time, scale,
                box.left, box.top, box.right, box.bottom);
            check(std::abs(box.width() - box.height()) <= 4, "uniform scale turned medal into an ellipse");
            check(std::abs((box.left + box.right) * 0.5 - r.anchorX) <= 2 &&
                  std::abs((box.top + box.bottom) * 0.5 - (r.height - r.anchorY)) <= 2,
                  "scaled medal moved away from its anchor");
            if (scale == 1) { baseline = box; check(box.width() > 50, "medal footprint too small"); }
            check(std::abs(box.width() - baseline.width() * scale) <= 8 &&
                  std::abs(box.height() - baseline.height() * scale) <= 8,
                  "medal scale does not match both requested axes");
            if (time == 2.0 && scale == 2)
                stbi_write_png("build/native-medal-scale2.png", r.width, r.height, 4,
                    frame.image.pixels.data(), r.width * 4);
        }
        // At this early sample the rotating layers are nearly axis-aligned.
        // Later their different rotations expand the union's bounding box,
        // so it no longer measures the requested horizontal/vertical sizes.
        if (time != 0.5) continue;
        r.scaleX = 2; r.scaleY = 1; ++r.generation;
        const auto wide = request(preview, r);
        check(wide.error.empty(), "nonuniform medal rendering failed");
        const auto box = visibleBounds(wide.image);
        std::printf("medal t=%.2f scale=2,1 bounds=%d,%d,%d,%d\n", time,
            box.left, box.top, box.right, box.bottom);
        check(std::abs(box.width() - baseline.width() * 2) <= 6 &&
              std::abs(box.height() - baseline.height()) <= 4,
              "nonuniform medal scale does not match requested axes");
    }
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--sfx-worker") return pr::runSfxPreviewWorker(argv[2]);
    try {
        if (argc == 2 && std::string(argv[1]) == "--prepare-benchmark") return prepareBenchmark();
        pr::SfxPreview preview;
        pr::SfxFrameRequest r;
        r.clientRoot = "G:/HD/sword3-products/client"; r.pssPath = "data/public/TagEditor/Default.pss";
        r.width = 1600; r.height = 900; r.anchorX = 800; r.anchorY = 450; r.time = 1.0 / 12.0;
        r.workspace = 1; r.node = 1; r.generation = 1;
        r.operation = "warmup";
        auto warmed = request(preview, r);
        check(warmed.error.empty() && warmed.image.empty() && preview.engineReady(), "engine warmup failed");
        std::printf("warmup %.1f ms %s\n", warmed.elapsedMs, warmed.timings.dump().c_str());
        r.operation = "prepare";
        auto prepared = request(preview, r);
        check(prepared.error.empty() && prepared.image.empty(), "asset preparation failed");
        std::printf("prepare %.1f ms %s\n", prepared.elapsedMs, prepared.timings.dump().c_str());
        r.operation = "render";
        auto early = request(preview, r);
        if (!early.error.empty()) throw std::runtime_error(early.error);
        std::printf("prepared first frame %.1f ms\n", early.elapsedMs);
        check(early.elapsedMs < 500, "prepared frame still waits 500ms");
        r.time = 0.96;
        auto first = request(preview, r);
        if (!first.error.empty()) throw std::runtime_error(first.error);
        size_t lit = 0, transparent = 0;
        for (size_t i=0;i<first.image.pixels.size();i+=4) {
            lit += first.image.pixels[i] || first.image.pixels[i+1] || first.image.pixels[i+2];
            transparent += first.image.pixels[i+3] == 0;
        }
        std::printf("native lit=%zu transparent=%zu\n", lit, transparent);
        check(lit > 100 && transparent > 100, "native frame is blank or opaque");
        stbi_write_png("build/native-worker.png",r.width,r.height,4,first.image.pixels.data(),r.width*4);
        r.time = 1.8;
        auto later = request(preview,r);
        check(later.error.empty() && later.image.pixels != first.image.pixels, "native time did not advance");
        r.time = 0.5;
        auto rewind = request(preview,r);
        check(rewind.error.empty() && !rewind.image.empty(), "native rewind failed");
        check(preview.launches() == 1, "native requests restarted the worker");
        ++r.generation; r.time = 0.0;
        auto replay = request(preview, r);
        check(replay.error.empty() && replay.elapsedMs < 500 && preview.launches() == 1, "replay cold-started");
        std::printf("replay %.1f ms\n", replay.elapsedMs);
        preview.cancel(r.workspace, ++r.generation);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        r.time = 0.96;
        auto afterStop = request(preview,r);
        check(afterStop.error.empty() && preview.launches() == 1, "stop discarded engine");
        std::printf("after stop %.1f ms\n", afterStop.elapsedMs);
        r.width = 512; r.height = 512; r.anchorX = r.anchorY = 256;
        auto resized = request(preview,r);
        if (!resized.error.empty()) std::printf("resize error: %s\n", resized.error.c_str());
        check(resized.error.empty() && resized.image.width == 512 && preview.launches() == 1, "resize discarded engine");
        checkMedalScale(preview, r);
        check(preview.launches() == 1, "scale checks restarted the worker");
        r.opacity = 0;
        for (int i=0;i<3;++i) {
            r.time += 0.02;
            auto blank = request(preview,r);
            check(blank.error.empty() && blank.elapsedMs < 500, "invisible effect incurs repeated warmup waits");
            for (auto pixel : blank.image.pixels) check(pixel == 0, "invisible frame is not empty");
        }
        r.opacity = 255;
        // Copy the installed test PSS into build/, delaying its launcher by two seconds.
        std::ifstream input("G:/HD/sword3-products/client/data/public/TagEditor/Default.pss", std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(input)), {});
        auto read32 = [&](size_t at) { uint32_t value; std::memcpy(&value, bytes.data()+at, 4); return value; };
        check(bytes.size()>52 && read32(12)<100, "unexpected native test PSS header");
        bool delayed = false;
        for (uint32_t n=0;n<read32(12);++n) if (read32(16+n*12)==2) {
            size_t offset=read32(20+n*12); check(offset+316<=bytes.size(), "invalid test launcher");
            float delay=2; std::memcpy(bytes.data()+offset+312,&delay,4); delayed=true;
        }
        check(delayed,"test PSS has no launcher");
        std::ofstream file("build/native-delayed.pss",std::ios::binary); file.write(bytes.data(),bytes.size()); file.close();
        r.pssPath=std::filesystem::absolute("build/native-delayed.pss").u8string(); r.time=0; ++r.generation;
        r.operation="prepare"; preview.request(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const std::string delayedPath=r.pssPath;
        preview.cancel(r.workspace,++r.generation);
        r.operation="render";r.pssPath="data/public/TagEditor/Default.pss";r.time=0.96;
        const auto cancelStart=std::chrono::steady_clock::now();
        auto cancelledPrepare=request(preview,r);
        check(cancelledPrepare.error.empty() && std::chrono::steady_clock::now()-cancelStart<std::chrono::milliseconds(600),
            "obsolete preparation blocks latest selection");
        r.operation="prepare";r.pssPath=delayedPath;r.time=0; ++r.generation;
        auto delayPrepared=request(preview,r);
        check(delayPrepared.error.empty(),"delayed preparation failed");
        check(!delayPrepared.timings.at("prepareSampleVisible").get<bool>() &&
              delayPrepared.timings.at("preparedThroughSeconds").get<double>() <= 1.000001,
              "delayed effect should not need to emit before preparation returns");
        r.operation="render"; r.time=2.96; auto delayFrame=request(preview,r);
        check(delayFrame.error.empty(),"delayed rendering failed");
        size_t delayedLit=0;
        for(size_t i=0;i<delayFrame.image.pixels.size();i+=4) delayedLit+=delayFrame.image.pixels[i]!=0;
        check(delayedLit>100,"delayed particles lost after preparation");
        std::printf("delayed particles=%zu frame=%.1f ms\n",delayedLit,delayFrame.elapsedMs);
        r.pssPath = "data/missing-native-probe.pss";
        auto missing = request(preview,r);
        check(!missing.error.empty() && missing.image.empty(), "missing PSS not isolated");
        preview.stop();
        r.pssPath = "data/public/TagEditor/Default.pss";r.time = 0.96;
        auto retry = request(preview,r);
        check(retry.error.empty() && !retry.image.empty() && preview.launches() == 2, "native retry failed");
        preview.stop();
        std::puts("PASS native pixels, transparency, time advance, rewind, process reuse, missing PSS, retry");
        return 0;
    } catch (const std::exception& e) {std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}
}
