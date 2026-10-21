// Development-only GPU candidate renderer. Historical source objects are input;
// observed layout and reference PNG pixels are never used to produce the image.
#include "gpu_preview.h"
#include "pipeline.h"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
ordered_json readJson(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read JSON: " + path.u8string());
    return ordered_json::parse(input);
}
void require(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Operation failed" : error);
}
}

int wmain(int argc, wchar_t** argv) {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    try {
        if (argc != 2) throw std::runtime_error("Usage: gpu_engine_probe manifest.json");
        const auto manifest = readJson(fs::path(argv[1]));
        const auto driver = manifest.value("driver", std::string("hardware"));
        require(driver == "hardware" || driver == "warp", "Unknown driver");
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr,
            driver == "hardware" ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
            nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context)),
            "D3D11 device creation failed (no automatic driver fallback)");
        std::ofstream report(fs::u8path(manifest.at("results").get<std::string>()), std::ios::binary);
        require(bool(report), "Cannot create result log");
        std::string error;
        const std::string backend = manifest.value("textBackend", std::string("freetype"));
        auto raster = pr::createTextRaster(backend, error);
        require(bool(raster), error);
        bool allOk = true;
        {
            GpuPreview gpu(device, context);
            size_t completed = 0;
            for (const auto& job : manifest.at("cases")) {
                ordered_json result{{"relative", job.at("relative")}, {"driver", driver},
                    {"featureLevel", int(level)}, {"textBackend", backend}, {"renderer", "gpu"}};
                try {
                    error.clear();
                    const auto state = readJson(fs::u8path(job.at("snapshot").get<std::string>()));
                    pr::PrefabTree tree;
                    require(pr::parsePrefabTreeData(state.at("sourcePrefab").at("objects"), tree, error), error);
                    const auto resourcePrefab = job.at("resourcePrefab").get<std::string>();
                    pr::PipelineOptions pipeline;
                    pipeline.canvasW = state.at("width").get<int>();
                    pipeline.canvasH = state.at("height").get<int>();
                    pr::preparePrefabLayout(tree, resourcePrefab, pipeline);
                    auto index = pr::AssetIndex::forPrefab(resourcePrefab);
                    pr::AtlasCache atlas(*index);
                    pr::RenderOptions options;
                    options.canvasWidth = int(pipeline.canvasW);
                    options.canvasHeight = int(pipeline.canvasH);
                    options.textRasterBackend = backend; options.textRaster = raster.get();
                    pr::RenderStats stats;
                    require(gpu.render(tree.root, *index, atlas, options, stats, error), error);
                    pr::Image image;
                    // The original exporter encodes readPixels RGBA directly.
                    require(gpu.readback(image, error), error);
                    require(pr::writePngRgba(job.at("output").get<std::string>(), image, error), error);
                    result["missingSpriteFrames"] = stats.missingSpriteFrames;
                    result["diagnostics"] = ordered_json::array();
                    for (const auto& diagnostic : stats.diagnostics)
                        result["diagnostics"].push_back(pr::diagnosticToJson(diagnostic, nullptr));
                    result["status"] = stats.missingSpriteFrames ? "missing-resources" : "rendered";
                    allOk = allOk && stats.missingSpriteFrames == 0;
                } catch (const std::exception& ex) {
                    result["status"] = "render-failed"; result["error"] = ex.what(); allOk = false;
                }
                report << result.dump() << '\n'; report.flush();
                if (++completed % 25 == 0) std::cout << "rendered " << completed << '\n' << std::flush;
            }
        }
        context->Release(); device->Release();
        return allOk ? 0 : 1;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        if (context) context->Release();
        if (device) device->Release();
        return 2;
    }
}
