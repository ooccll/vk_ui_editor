// A synthetic DX/VK project pair exercises the public pixel rendering entry points.
#include "gpu_preview.h"
#include "layout_world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Device {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    Device() {
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                          D3D11_SDK_VERSION, &device, nullptr, &context)), "create WARP device");
    }
    ~Device() { context->Release(); device->Release(); }
};

struct Rect { int x, y, width, height; };

ordered_json ref(int id) { return {{"__id__", id}}; }

void jsonFile(const fs::path& path, const ordered_json& value) {
    fs::create_directories(path.parent_path());
    std::string error;
    require(writeFileBin(path, value.dump(), error), error);
}

constexpr const char* kClear = "40000000-0000-4000-8000-000000000001";
constexpr const char* kBand = "40000000-0000-4000-8000-000000000002";
constexpr const char* kGlass = "40000000-0000-4000-8000-000000000003";
constexpr const char* kLower = "40000000-0000-4000-8000-000000000004";
constexpr const char* kUpper = "40000000-0000-4000-8000-000000000005";
constexpr const char* kTileBackground = "40000000-0000-4000-8000-000000000006";
constexpr const char* kStencil = "40000000-0000-4000-8000-000000000007";
constexpr const char* kSoftStencil = "40000000-0000-4000-8000-000000000008";

void texture(const fs::path& directory, const std::string& name, const char* id, const pr::Image& image) {
    const auto path = directory / (name + ".png");
    fs::create_directories(directory);
    std::string error;
    require(pr::writePngRgba(path.u8string(), image, error), error);
    auto uuid = std::string(id);
    uuid[0] = '5';
    const ordered_json frame = {{"uuid", id}, {"importer", "sprite-frame"}, {"rawTextureUuid", uuid},
        {"width", image.width}, {"height", image.height}, {"rawWidth", image.width}, {"rawHeight", image.height},
        {"trimX", 0}, {"trimY", 0}, {"rotated", false}};
    jsonFile(directory / (name + ".png.meta"), {{"uuid", uuid}, {"importer", "texture"}, {"type", "sprite"},
        {"subMetas", {{name, frame}}}});
}

pr::Image stripes(int width, int height, int opaqueHeight, bool varyY) {
    pr::Image image(width, height);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        auto* pixel = image.at(x, y);
        pixel[0] = ((x / 3) & 1) ? 235 : 20;
        pixel[1] = varyY ? (((y / 5) & 1) ? 210 : 35) : 24;
        pixel[2] = ((x / 3) & 1) ? 30 : 225;
        pixel[3] = y < opaqueHeight ? 255 : 0;
    }
    return image;
}

std::shared_ptr<const pr::AssetIndex> makeProject(const fs::path& folder, bool dx) {
    const auto project = folder / "CocosCreator" / (dx ? "project_hd" : "project");
    const auto assets = project / "assets";
    fs::create_directories(assets / "Prefab");
    ordered_json profile = {{"version", "2.4.9"}};
    if (dx) profile["ui_solution"] = "hd";
    jsonFile(project / "project.json", profile);

    const auto directory = assets / "TestTextures";
    pr::Image bands(160, 3, 16, 110, 34);
    const std::array<uint8_t, 8> opacity{0, 0, 1, 3, 128, 128, 255, 255};
    for (int y = 0; y < bands.height; ++y) for (int x = 0; x < bands.width; ++x)
        bands.at(x, y)[3] = opacity[x / 20];
    texture(directory, "bands", kBand, bands);
    texture(directory, "clear", kClear, pr::Image(1, 1, 255, 65, 183, 0));
    texture(directory, "glass", kGlass, pr::Image(48, 48, 255, 255, 255, 255));
    auto lower = stripes(385, 193, 121, false);
    for (int y = 92; y < 108; ++y) for (int x = 0; x < lower.width; ++x)
        lower.at(x, y)[3] = ((x / 3) & 1) ? 64 : 192;
    texture(directory, "lower", kLower, lower);
    texture(directory, "upper", kUpper, pr::Image(1, 1, 249, 190, 2, 255));
    texture(directory, "tile_background", kTileBackground, stripes(167, 116, 116, true));
    pr::Image stencil(118, 82, 255, 255, 255, 255);
    for (int y = 0; y < stencil.height; ++y) for (int x = 74; x < stencil.width; ++x)
        stencil.at(x, y)[3] = 0;
    texture(directory, "stencil", kStencil, stencil);
    pr::Image softStencil(160, 80, 255, 255, 255);
    for (int y = 0; y < softStencil.height; ++y) for (int x = 0; x < softStencil.width; ++x)
        softStencil.at(x, y)[3] = std::array<uint8_t, 4>{0, 64, 128, 255}[x / 40];
    texture(directory, "soft_stencil", kSoftStencil, softStencil);

    const auto index = pr::AssetIndex::forPrefab((assets / "Prefab" / "__render_fixture.prefab").u8string());
    require(index && index->paths().isHd == dx, "fixture project detection");
    for (const char* uuid : {kClear, kBand, kGlass, kLower, kUpper, kTileBackground, kStencil, kSoftStencil})
        require(index->resolveSpriteFrame(uuid), std::string("fixture SpriteFrame missing: ") + uuid);
    return index;
}

class Fixture {
    ordered_json data_;
public:
    pr::RenderOptions options;

    Fixture(int width, int height) {
        options.canvasWidth = width;
        options.canvasHeight = height;
        options.textRasterBackend = "freetype";
        data_ = ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", ref(1)}}});
        node("Root", {0, 0, width, height}, -1);
    }

    int node(const char* name, Rect screen, int parent = 1, double parentX = 0, double parentY = 0) {
        const int id = int(data_.size());
        const double x = screen.x + screen.width / 2.0 - options.canvasWidth / 2.0 - parentX;
        const double y = options.canvasHeight / 2.0 - screen.y - screen.height / 2.0 - parentY;
        data_.push_back({{"__type__", "cc.Node"}, {"_name", name}, {"_active", true},
            {"_parent", parent < 0 ? ordered_json() : ref(parent)}, {"_children", ordered_json::array()},
            {"_components", ordered_json::array()}, {"_contentSize", {{"width", screen.width}, {"height", screen.height}}},
            {"_anchorPoint", {{"x", .5}, {"y", .5}}},
            {"_trs", {{"array", ordered_json::array({x, y, 0, 0, 0, 0, 1, 1, 1, 1})}}}});
        if (parent >= 0) data_[parent]["_children"].push_back(ref(id));
        return id;
    }

    void component(int id, const char* type, ordered_json values) {
        data_[id]["_components"].push_back(ref(int(data_.size())));
        values["__type__"] = type;
        values["node"] = ref(id);
        data_.push_back(std::move(values));
    }

    void sprite(int id, const char* uuid) {
        component(id, "cc.Sprite", {{"_enabled", true}, {"_spriteFrame", {{"__uuid__", uuid}}},
            {"_type", 0}, {"_sizeMode", 0}, {"_srcBlendFactor", 770}, {"_dstBlendFactor", 771}});
    }

    void blur(int id) { component(id, "cc.SpriteExt", {{"_enabled", true}, {"bBackgroundBlur", true}}); }

    void parse(pr::PrefabTree& tree) const {
        std::string error;
        require(pr::parsePrefabTreeData(data_, tree, error), error);
        pr::computeLayout(tree.root, options.canvasWidth, options.canvasHeight, true, {});
    }
};

struct SmallScene {
    Fixture fixture{385, 193};
    pr::PrefabTree tree;
    int first, mask, second, clear, unbacked, upper;

    SmallScene() {
        fixture.sprite(fixture.node("Lower UI", {0, 0, 385, 193}), kLower);
        first = fixture.node("Glass alpha bands", {64, 52, 160, 60});
        fixture.sprite(first, kBand);
        fixture.blur(first);

        constexpr Rect maskRect{126, 36, 118, 82};
        mask = fixture.node("Ancestor alpha mask", maskRect);
        fixture.component(mask, "cc.Mask", {{"_enabled", true}, {"_type", 2},
            {"_spriteFrame", {{"__uuid__", kStencil}}}, {"_N$alphaThreshold", .5}});
        second = fixture.node("Second glass", {114, 39, 156, 76}, mask,
                             maskRect.x + maskRect.width / 2.0 - 385 / 2.0,
                             193 / 2.0 - maskRect.y - maskRect.height / 2.0);
        fixture.sprite(second, kGlass);
        fixture.blur(second);

        clear = fixture.node("Fully transparent Sprite", {250, 24, 40, 80});
        fixture.sprite(clear, kClear);
        fixture.blur(clear);
        unbacked = fixture.node("Opaque mask with no lower pixels", {64, 171, 160, 20});
        fixture.sprite(unbacked, kGlass);
        fixture.blur(unbacked);
        upper = fixture.node("Upper UI", {145, 69, 7, 25});
        fixture.sprite(upper, kUpper);
        fixture.parse(tree);
    }

    pr::Node& node(int id) { return *tree.byIdx.at(id); }
    void enableBlur(int id, bool enabled) { (*node(id).getComponent("cc.SpriteExt")->data)["bBackgroundBlur"] = enabled; }
};

class Render {
    const pr::AssetIndex& index_;
    pr::AtlasCache atlas_;
    GpuPreview gpu_;
public:
    Render(Device& device, const pr::AssetIndex& index)
        : index_(index), atlas_(index), gpu_(device.device, device.context) {}

    pr::Image gpu(pr::Node* root, const pr::RenderOptions& options,
                  const GpuPreview::View* view = nullptr, bool straightAlpha = false) {
        pr::RenderStats stats;
        std::string error;
        pr::Image image;
        require(gpu_.render(root, index_, atlas_, options, stats, error, view), error);
        require(stats.missingSpriteFrames == 0, "GPU fixture has missing SpriteFrames");
        require(gpu_.readback(image, error, straightAlpha), error);
        return image;
    }

    pr::Image prepared(pr::Node* root, const pr::RenderOptions& options, const GpuPreview::View* view = nullptr) {
        pr::RenderStats stats;
        std::string error;
        pr::Image image;
        auto frame = GpuPreview::prepare(root, index_, atlas_, options, stats, error, size_t(-1), nullptr, view);
        require(bool(frame), error);
        require(stats.missingSpriteFrames == 0, "prepared fixture has missing SpriteFrames");
        auto* published = gpu_.view();
        require(gpu_.beginPrepared(frame, error), error);
        for (int slices = 0; gpu_.preparedPending(); ++slices) {
            require(slices < 10000, "zero-budget prepared rendering did not finish");
            const auto result = gpu_.stepPrepared(error, 0);
            require(result != GpuPreview::PrepareStep::Failed, error);
            if (result == GpuPreview::PrepareStep::Pending)
                require(gpu_.view() == published, "a partial blur frame reached the published view");
        }
        require(gpu_.readback(image, error), error);
        return image;
    }

    pr::Image cpu(pr::Node* root, const pr::RenderOptions& options,
                  const pr::Viewport* view = nullptr, pr::Image image = {}) {
        pr::RenderStats stats;
        std::string error;
        require(pr::renderPreview(root, index_, atlas_, options, image, stats, error, view), error);
        require(stats.missingSpriteFrames == 0, "CPU fixture has missing SpriteFrames");
        return image;
    }

    pr::Image exportImage(pr::Node* root, const pr::RenderOptions& options) {
        std::string error;
        pr::Image image;
        require(gpu_.renderImage(root, index_, atlas_, options, image, error, true), error);
        return image;
    }

    pr::Image exportPng(pr::Node* root, const pr::RenderOptions& options, const fs::path& path, int& progressCalls) {
        std::string error;
        pr::Image image;
        require(gpu_.writePng(root, index_, atlas_, options, path.u8string(), error, [&](int, int) {
            ++progressCalls;
            return true;
        }), error);
        require(pr::decodePng(path.u8string(), image, error), error);
        return image;
    }
};

void equal(const pr::Image& actual, const pr::Image& expected, int tolerance, const std::string& context) {
    require(actual.width == expected.width && actual.height == expected.height, context + ": different dimensions");
    int maxDifference = 0;
    size_t worst = 0;
    for (size_t i = 0; i < actual.pixels.size(); ++i) {
        const int difference = std::abs(int(actual.pixels[i]) - int(expected.pixels[i]));
        if (difference > maxDifference) { maxDifference = difference; worst = i; }
    }
    if (maxDifference > tolerance) {
        throw std::runtime_error(context + ": pixel (" + std::to_string((worst / 4) % actual.width) + ", " +
            std::to_string((worst / 4) / actual.width) + "), channel " + std::to_string(worst % 4) +
            ", got " + std::to_string(actual.pixels[worst]) + ", expected " + std::to_string(expected.pixels[worst]));
    }
}

pr::Image crop(const pr::Image& image, Rect rect) {
    return pr::cropImage(image, rect.x, rect.y, rect.x + rect.width, rect.y + rect.height);
}

int contrast(const pr::Image& image, int x0, int x1, int y) {
    int result = 0;
    for (int x = x0 + 1; x < x1; ++x) result += std::abs(int(image.at(x, y)[0]) - int(image.at(x - 1, y)[0]));
    return result;
}

void checkBlurCoverage(const pr::Image& actual, const pr::Image& original, const pr::Image& blurred,
                       Rect sample, int coverage, const std::string& context) {
    auto expected = crop(original, sample);
    for (int y = 0; y < sample.height; ++y) for (int x = 0; x < sample.width; ++x) {
        auto* pixel = expected.at(x, y);
        const auto* filtered = blurred.at(x + sample.x, y + sample.y);
        for (int channel = 0; channel < 4; ++channel)
            pixel[channel] = uint8_t((pixel[channel] * (255 - coverage) + filtered[channel] * coverage + 127) / 255);
    }
    equal(crop(actual, sample), expected, 1, context);
}

void compareSmallPixels(const pr::Image& plain, const pr::Image& single, const pr::Image& full,
                        const pr::Image& stacked, const pr::Image& upperOnly,
                        const pr::Image& movedLower, const char* backend) {
    const std::string context = std::string(backend) + ": ";
    for (Rect rectangle : {Rect{76, 64, 14, 20}, Rect{108, 64, 12, 20},
                           Rect{255, 30, 20, 60}, Rect{145, 176, 24, 10}}) {
        equal(crop(single, rectangle), crop(plain, rectangle), 0,
              context + "transparent, sub-cutoff, and unbacked regions stay unchanged");
    }
    const Rect faintMask{128, 64, 11, 20};
    checkBlurCoverage(single, plain, full, faintMask, 3, context + "alpha just above cutoff stays proportional");
    require(crop(single, faintMask).pixels != crop(plain, faintMask).pixels,
            context + "alpha just above cutoff still draws");
    checkBlurCoverage(single, plain, full, {151, 54, 24, 12}, 128, context + "mask alpha blends original and filtered background");
    checkBlurCoverage(single, plain, full, {151, 96, 24, 8}, 128, context + "translucent backdrop blends premultiplied RGBA");
    checkBlurCoverage(single, plain, full, {199, 64, 18, 20}, 255, context + "opaque mask ignores sprite RGB");
    require(contrast(full, 151, 176, 62) * 4 < contrast(plain, 151, 176, 62),
            context + "an opaque white Sprite blurs the underlying stripes at normal node opacity");
    const auto* center = full.at(160, 62);
    require(center[0] > 80 && center[0] < 170 && std::abs(int(center[1]) - 24) <= 1 &&
            center[2] > 80 && center[2] < 170, context + "an opaque white mask takes its RGB from the striped background");
    require(full.at(160, 100)[3] > 70 && full.at(160, 100)[3] < 210,
            context + "filtered backdrop alpha remains translucent");
    require(single.at(160, 62)[3] == 255 && single.at(160, 180)[3] == 0,
            context + "blur preserves opaque coverage and a mask over empty pixels stays transparent");
    const Rect insideMask{155, 57, 43, 9}, outsideMask{207, 57, 15, 12};
    require(crop(stacked, insideMask).pixels != crop(single, insideMask).pixels &&
            crop(stacked, insideMask).pixels != crop(upperOnly, insideMask).pixels,
            context + "upper glass performs another blur of the accumulated lower layer");
    equal(crop(stacked, outsideMask), crop(single, outsideMask), 0, context + "parent SpriteMask alpha clips the blur");
    const Rect foreground{145, 72, 7, 18};
    equal(crop(stacked, foreground), crop(plain, foreground), 0, context + "upper sibling stays crisp");
    require(crop(stacked, foreground).pixels != crop(movedLower, foreground).pixels,
            context + "moving a sibling below the glass puts it into the blur source");
}

void testSmall(Device& device, const pr::AssetIndex& dxIndex, const pr::AssetIndex& vkIndex) {
    SmallScene scene;
    const auto options = scene.fixture.options;
    auto* root = scene.tree.root;
    Render dx(device, dxIndex), vk(device, vkIndex);
    const auto render = [&](Render& renderer) { return std::array<pr::Image, 2>{
        renderer.gpu(root, options), renderer.cpu(root, options)}; };
    const auto vkFlagged = render(vk);
    for (const int id : {scene.first, scene.second, scene.clear, scene.unbacked}) scene.enableBlur(id, false);
    const auto vkPlain = render(vk);
    for (size_t i = 0; i < vkPlain.size(); ++i) equal(vkFlagged[i], vkPlain[i], 0, "VK ignores the DX SpriteExt field");

    scene.node(scene.mask).active = false;
    for (const int id : {scene.first, scene.clear, scene.unbacked}) scene.node(id).active = false;
    const auto plain = render(dx);
    for (const int id : {scene.first, scene.clear, scene.unbacked}) {
        scene.node(id).active = true;
        scene.enableBlur(id, true);
    }
    const auto single = render(dx);
    auto& firstSprite = *scene.node(scene.first).sprite()->data;
    firstSprite["_spriteFrame"]["__uuid__"] = kGlass;
    const auto full = render(dx);
    scene.node(scene.first).opacity = 128;
    scene.node(scene.first).colorR = 25;
    const auto dimmed = render(dx);
    scene.node(scene.first).opacity = 0;
    const auto invisible = render(dx);
    for (size_t i = 0; i < full.size(); ++i) {
        equal(dimmed[i], full[i], 0, "visible blur ignores sprite vertex tint and alpha");
        equal(crop(invisible[i], {64, 52, 160, 60}), crop(plain[i], {64, 52, 160, 60}), 0,
              "a hidden blur node leaves its background untouched");
    }
    scene.node(scene.first).opacity = 255;
    scene.node(scene.first).colorR = 255;
    firstSprite["_spriteFrame"]["__uuid__"] = kBand;
    (*scene.node(scene.first).getComponent("cc.SpriteExt")->data)["_enabled"] = false;
    const auto disabledExt = render(dx);
    for (size_t i = 0; i < single.size(); ++i)
        equal(disabledExt[i], single[i], 0, "disabled SpriteExt still supplies the exported blur setting");
    (*scene.node(scene.first).sprite()->data)["_enabled"] = false;
    const auto disabledSprite = render(dx);
    scene.enableBlur(scene.first, false);
    const auto disabledSpriteAndFlag = render(dx);
    for (size_t i = 0; i < single.size(); ++i)
        equal(disabledSprite[i], disabledSpriteAndFlag[i], 0, "disabled Sprite cannot composite a blur");
    (*scene.node(scene.first).getComponent("cc.Sprite")->data)["_enabled"] = true;
    scene.enableBlur(scene.first, true);

    scene.node(scene.mask).active = true;
    scene.enableBlur(scene.second, true);
    scene.node(scene.first).active = false;
    const auto upperOnly = render(dx);
    scene.node(scene.first).active = true;
    const auto stacked = render(dx);
    equal(dx.prepared(root, options), stacked[0], 0, "prepared WARP and immediate WARP stacking");
    Render cold(device, dxIndex);
    equal(cold.prepared(root, options), stacked[0], 0, "cold prepared WARP includes blur resources");

    auto& children = root->children;
    std::rotate(children.begin() + 1, children.end() - 1, children.end());
    const auto movedLower = render(dx);
    std::rotate(children.begin() + 1, children.begin() + 2, children.end());
    compareSmallPixels(plain[0], single[0], full[0], stacked[0], upperOnly[0], movedLower[0], "WARP");
    compareSmallPixels(plain[1], single[1], full[1], stacked[1], upperOnly[1], movedLower[1], "CPU");
    // Backend arithmetic can differ by rounding. This interior chip has no geometric edges.
    const Rect sample{158, 56, 19, 9};
    equal(crop(stacked[0], sample), crop(stacked[1], sample), 5, "CPU and WARP agree on overlapping glass");

    const Rect rectangle{137, 49, 81, 64};
    const GpuPreview::View gpuView{double(rectangle.x), double(rectangle.y), double(rectangle.width), double(rectangle.height), 1};
    const pr::Viewport cpuView{1, -double(rectangle.x), double(rectangle.y + rectangle.height - options.canvasHeight),
                              rectangle.width, rectangle.height};
    const auto croppedGpu = dx.gpu(root, options, &gpuView);
    equal(croppedGpu, crop(stacked[0], rectangle), 1, "WARP clipped view uses the full-frame blur neighborhood");
    equal(dx.prepared(root, options, &gpuView), croppedGpu, 0, "prepared WARP clipped view");
    equal(dx.cpu(root, options, &cpuView), crop(stacked[1], rectangle), 0, "CPU clipped view uses the same neighborhood");

    auto dirtyOptions = options;
    dirtyOptions.clip = {true, 147, 60, 164, 83};
    dirtyOptions.reuseTarget = true;
    const pr::Image sentinel(options.canvasWidth, options.canvasHeight, 13, 29, 47, 89);
    auto expected = sentinel;
    for (int y = dirtyOptions.clip.y0; y < dirtyOptions.clip.y1; ++y) {
        std::memcpy(expected.at(dirtyOptions.clip.x0, y), stacked[1].at(dirtyOptions.clip.x0, y),
                    size_t(dirtyOptions.clip.x1 - dirtyOptions.clip.x0) * 4);
    }
    equal(dx.cpu(root, dirtyOptions, nullptr, sentinel), expected, 0, "CPU dirty clip writes only its requested pixels");
}

void testSoftMask(Device& device, const pr::AssetIndex& dxIndex) {
    Fixture fixture(201, 119);
    constexpr Rect maskRect{20, 16, 160, 80};
    fixture.sprite(fixture.node("Lower UI", {16, 11, 166, 92}), kTileBackground);
    const int mask = fixture.node("Graded ancestor image mask", maskRect);
    fixture.component(mask, "cc.Mask", {{"_enabled", true}, {"_type", 2},
        {"_spriteFrame", {{"__uuid__", kSoftStencil}}}, {"_N$alphaThreshold", 0}});
    const double parentX = maskRect.x + maskRect.width / 2.0 - 201 / 2.0;
    const double parentY = 119 / 2.0 - maskRect.y - maskRect.height / 2.0;
    const int glass = fixture.node("Glass", {20, 27, 160, 42}, mask, parentX, parentY);
    fixture.sprite(glass, kGlass);
    fixture.blur(glass);
    const int regular = fixture.node("Ordinary Sprite under the same mask", {20, 77, 160, 14}, mask, parentX, parentY);
    fixture.sprite(regular, kUpper);
    pr::PrefabTree tree;
    fixture.parse(tree);
    auto& glassNode = *tree.byIdx.at(glass);
    auto& maskNode = *tree.byIdx.at(mask);
    Render dx(device, dxIndex);
    const auto render = [&] { return std::array<pr::Image, 2>{
        dx.gpu(tree.root, fixture.options), dx.cpu(tree.root, fixture.options)}; };

    (*glassNode.getComponent("cc.SpriteExt")->data)["bBackgroundBlur"] = false;
    const auto withoutBlur = render();
    glassNode.active = false;
    const auto unfiltered = render();
    glassNode.active = true;
    (*glassNode.getComponent("cc.SpriteExt")->data)["bBackgroundBlur"] = true;
    const auto soft = render();
    equal(dx.prepared(tree.root, fixture.options), soft[0], 0, "prepared WARP preserves graded ancestor coverage");
    auto& maskData = *maskNode.getComponent("cc.Mask")->data;
    maskData["_N$alphaThreshold"] = .5;
    const auto hard = render();
    maskData["_enabled"] = false;
    const auto unmasked = render();

    for (size_t backend = 0; backend < soft.size(); ++backend) {
        const std::string context = backend == 0 ? "WARP: " : "CPU: ";
        equal(crop(soft[backend], {21, 78, 158, 10}), crop(withoutBlur[backend], {21, 78, 158, 10}), 0,
              context + "ordinary Sprite keeps its binary mask with glass in the same subtree");
        for (const auto& band : std::array<std::pair<int, int>, 4>{
                 std::pair<int, int>{40, 0}, {80, 64}, {120, 128}, {160, 255}}) {
            const Rect sample{band.first - 5, 36, 10, 23};
            equal(crop(hard[backend], sample), crop(band.second >= 128 ? unmasked[backend] : unfiltered[backend], sample),
                  0, context + "positive threshold keeps the glass mask binary");
            int strongestGlass = 0;
            for (int y = sample.y; y < sample.y + sample.height; ++y)
            for (int x = sample.x; x < sample.x + sample.width; ++x) {
                const auto* original = unfiltered[backend].at(x, y);
                const auto* full = unmasked[backend].at(x, y);
                const auto* covered = soft[backend].at(x, y);
                for (int channel = 0; channel < 4; ++channel) {
                    strongestGlass = std::max(strongestGlass, std::abs(int(full[channel]) - int(original[channel])));
                    const int expected = (original[channel] * (255 - band.second) + full[channel] * band.second + 127) / 255;
                    require(std::abs(int(covered[channel]) - expected) <= 2,
                            context + "blur obeys parent image-mask alpha " + std::to_string(band.second));
                }
            }
            require(strongestGlass >= 30, context + "each mask alpha band covers a visible blur fixture");
        }
    }
}

void testExport(Device& device, const pr::AssetIndex& dxIndex, const fs::path& folder,
                int width, int height, int seamX, int seamY, bool streamedViews) {
    Fixture fixture(width, height);
    fixture.sprite(fixture.node("Lower UI at tile junction", {seamX - 84, seamY - 87, 167, 116}), kTileBackground);
    const int glass = fixture.node("Glass straddling both boundaries", {seamX - 44, seamY - 35, 109, 69});
    fixture.sprite(glass, kGlass);
    fixture.blur(glass);
    pr::PrefabTree tree;
    fixture.parse(tree);
    Render dx(device, dxIndex);
    const GpuPreview::View full{0, 0, double(width), double(height), 1};
    const auto expected = dx.gpu(tree.root, fixture.options, &full, true);
    tree.byIdx.at(glass)->active = false;
    const auto disabled = dx.gpu(tree.root, fixture.options, &full, true);
    tree.byIdx.at(glass)->active = true;
    require(contrast(expected, seamX - 9, seamX + 12, seamY) * 2 <
            contrast(disabled, seamX - 9, seamX + 12, seamY),
            "export fixture has visible blur through the tile junction");
    require(expected.at(1, 1)[3] == 0, "export fixture includes fully transparent pixels");
    const auto image = dx.exportImage(tree.root, fixture.options);
    // Subrectangle filtering can round a bilinear tap differently from the
    // full-target pass. At the tile junction the full and tiled pixels match to one byte.
    const Rect junction{seamX - 7, seamY - 7, 15, 15};
    equal(crop(image, junction), crop(expected, junction), 1, "GPU readback tile junction has no seam");
    equal(image, expected, 2, "odd-sized tiled GPU readback matches the full frame");
    int progressCalls = 0;
    const auto png = dx.exportPng(tree.root, fixture.options,
                                 folder / (streamedViews ? "background_blur_streamed.png" : "background_blur.png"),
                                 progressCalls);
    require(progressCalls > 1, "streaming PNG export reported multiple chunks");
    require(GpuPreview::needsViewport(fixture.options) == streamedViews, "the fixture reaches its intended export path");
    equal(crop(png, junction), crop(expected, junction), 1, "PNG GPU tile junction has no seam");
    equal(png, expected, streamedViews ? 2 : 0, "PNG export preserves the full-frame RGBA pixels");
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto folder = fs::absolute(u8path(argc > 1 ? argv[1] : "tests/out/dx_background_blur"));
        const auto dx = makeProject(folder / "DX", true);
        const auto vk = makeProject(folder / "VK", false);
        Device device;
        testSmall(device, *dx, *vk);
        testSoftMask(device, *dx);
        // Check the 2048-pixel readback tiles in both axes, then the PNG
        // streaming path's 2048-column by 256-row rendering windows.
        testExport(device, *dx, folder, 2147, 2083, 2048, 2048, false);
        testExport(device, *dx, folder, 4195, 285, 4096, 256, true);
        std::puts("PASS DX background blur: WARP immediate/prepared, CPU, VK, compositing, clip, tiles and PNG");
        return 0;
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "FAIL DX background blur: %s\n", exception.what());
        return 1;
    }
}
