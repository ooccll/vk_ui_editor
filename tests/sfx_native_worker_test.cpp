// Optional integration test against the installed, fingerprint-checked HD client.
#include "sfx_preview.h"
#include "sfx_render.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../third_party/stb/stb_image_write.h"
namespace pr {
Image::Image(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) : width(w), height(h), pixels(size_t(w)*h*4) {
    for (size_t i=0; i<pixels.size(); i+=4) {pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=a;}
}
bool renderApproximateSfxFrame(const SfxFrameRequest&, Image&, std::vector<std::string>&, std::string&) {return false;}
bool loadSfxAssets(const std::string&, const std::string&, std::shared_ptr<const SfxAssets>&, std::string&) {return false;}
double sfxDurationSeconds(const PssFile&) {return 1;}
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
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--sfx-worker") return pr::runSfxPreviewWorker(argv[2]);
    try {
        pr::SfxPreview preview;
        pr::SfxFrameRequest r;
        r.clientRoot = "G:/HD/sword3-products/client"; r.pssPath = "data/public/TagEditor/Default.pss";
        r.width = 1600; r.height = 900; r.anchorX = 800; r.anchorY = 450; r.time = 1.0 / 12.0;
        if (argc > 1 && std::string(argv[1]) == "--late-start") r.time = 0.96;
        auto early = request(preview, r);
        if (!early.error.empty()) throw std::runtime_error(early.error);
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
