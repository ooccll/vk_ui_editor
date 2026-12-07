#include "font_preview.h"
#include "asset_index.h"
#include "bmfont.h"
#include "font_tables.h"
#include "glyph_raster.h"
#include "dx_text_catalog.h"
#include "label_paint.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace inspector {

SchemeSample renderSchemeSample(const pr::DxFontSchemeStyle& style, const std::string& assetsRoot,
                                const std::string& backend, const std::string& text, int width, int height) {
    SchemeSample sample;
    sample.scale = style.scale;
    const auto font = pr::resolveDxSchemeFont(style, assetsRoot);
    std::error_code ec;
    const auto* tables = fs::is_regular_file(u8path(font.file), ec) ? pr::loadFontTables(font.file) : nullptr;
    if (!tables || !tables->valid) {
        sample.error = "无法读取试样字体：" + style.asset;
        return sample;
    }
    std::set<uint32_t> missing;
    for (auto cp : pr::utf8ToCodepoints(text)) {
        if (cp > 32 && !tables->cmap.count(cp)) missing.insert(cp);
    }
    sample.missing = pr::codepointsToUtf8({missing.begin(), missing.end()});
    if (text.empty() || style.scale == 0) return sample;
    if (!(style.scale > 0) || !std::isfinite(style.scale)) {
        sample.error = "请输入有效的字体缩放";
        return sample;
    }
    const ordered_json label = {{"_N$overflow",1},{"_enableWrapText",true},{"_N$verticalAlign",1}};
    const auto layout = pr::measureLabel(label, {}, false, {}, false,
        std::clamp(width/style.scale,1.,2048.), std::clamp(height/style.scale,1.,512.), tables, &style, &text);
    if (layout.canvasWidth > 4096 || layout.canvasHeight > 2048 || style.fontSize > 2048) {
        sample.error = "字体尺寸或效果超出试样纹理范围";
        return sample;
    }
    auto raster = pr::createTextRaster(backend,sample.error);
    if (!raster) return sample;
    pr::LabelPaintInput input;
    input.font.file = font.file;
    std::copy(style.color.begin(),style.color.end(),input.color);
    pr::paintLabel(layout,input,*raster,sample.image,sample.error);
    return sample;
}

bool renderFontPreview(const std::string& prefab, const std::string& uuid,
                       const FontPreviewSettings& settings, pr::GlyphEngine& engine,
                       pr::Image& image, FontPreviewMetadata& metadata, std::string& error) {
    const auto index = pr::AssetIndex::forPrefab(prefab);
    const std::string file = index->resolvePath(uuid);
    std::error_code ec;
    if (file.empty() || !fs::is_regular_file(u8path(file), ec)) {
        error = "找不到字体文件：" + (file.empty() ? uuid : file); return false;
    }
    std::string ext = u8path(file).extension().u8string();
    for (auto& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    const bool bitmap = ext == ".fnt";
    std::shared_ptr<const pr::BmFont> bm;
    const pr::FontTables* tables = nullptr;
    bool numeric = false;
    metadata.family = u8path(file).stem().u8string();
    if (bitmap) {
        metadata.type = "位图字体";
        bm = pr::loadBmFont(file);
        if (!bm) { error = "无法读取位图字体：" + file; return false; }
        if (bm->chars.empty()) { error = "位图字体没有可用字形（仅支持文本 BMFont 格式）"; return false; }
        if (bm->pages.empty()) { error = "找不到或无法读取位图字体图片页：" + file; return false; }
        for (const auto& glyph : bm->chars) if (!bm->pages.count(glyph.second.page)) {
            error = "位图字体图片页缺失：page " + std::to_string(glyph.second.page); return false;
        }
        metadata.nativeSize = bm->fontSize > 0 ? bm->fontSize : bm->lineHeight > 0 ? bm->lineHeight : 32;
        metadata.glyphCount = bm->chars.size();
        numeric = true;
        bool hasDigits = false;
        for (const auto& glyph : bm->chars) {
            const int cp = glyph.first;
            hasDigits |= cp >= '0' && cp <= '9';
            if (!(cp >= '0' && cp <= '9') && std::string(" +-.,:%/").find(char(cp)) == std::string::npos) numeric = false;
            if (cp > 127) numeric = false;
        }
        numeric &= hasDigits;
    } else if (ext == ".ttf" || ext == ".otf" || ext == ".ttc" || ext == ".otc") {
        metadata.type = "矢量字体";
        tables = pr::loadFontTables(file);
        if (!tables || !tables->valid) { error = "无法解析矢量字体字形表：" + file; return false; }
        metadata.glyphCount = tables->cmap.size();
    } else {
        error = "暂不支持该字体格式：" + ext; return false;
    }
    metadata.text = settings.text;
    if (settings.automatic) {
        if (numeric) { metadata.text = "0123456789+-"; metadata.preset = 3; }
        else if (!settings.currentText.empty()) { metadata.text = settings.currentText; metadata.preset = 0; }
        else metadata.text = "中文字体 AaBb 0123456789";
    }
    const double size = std::clamp(settings.size, 8.0f, 128.0f) * settings.scale;
    const int width = std::clamp(settings.width, 32, 4096), height = std::clamp(settings.height, 32, 4096);
    const double padding = 12 * settings.scale;
    const double usable = std::max(1.0, width - padding * 2);
    const double bitmapScale = bitmap ? size / metadata.nativeSize : 1;
    double lineHeight = size * 1.4;
    if (bitmap) {
        int extent = bm->lineHeight;
        for (const auto& entry : bm->chars) extent = std::max(extent, entry.second.yoffset + entry.second.height);
        lineHeight = std::max(1.0, extent * bitmapScale) + 4 * settings.scale;
    }
    std::vector<std::string> lines;
    std::string line;
    double advance = 0;
    std::set<uint32_t> missing;
    // Render supported glyphs only; a system-font fallback would misrepresent the selected resource.
    for (uint32_t cp : pr::utf8ToCodepoints(metadata.text)) {
        if (cp == '\r') continue;
        if (cp == '\n') { lines.push_back(line); line.clear(); advance = 0; continue; }
        if (cp == '\t') cp = ' ';
        const bool covered = bitmap ? bm->chars.count(int(cp)) != 0 : tables->cmap.count(cp) != 0;
        if (!covered && cp != ' ') { missing.insert(cp); continue; }
        if (bitmap && cp == ' ' && !covered) continue;
        const std::string glyph = pr::codepointsToUtf8({cp});
        const double step = bitmap ? bm->chars.at(int(cp)).xadvance * bitmapScale : pr::textAdvance(*tables, size, glyph);
        if (!line.empty() && advance + step > usable) { lines.push_back(line); line.clear(); advance = 0; }
        line += glyph; advance += step;
        metadata.hasGlyphs |= cp != ' ';
    }
    if (!line.empty()) lines.push_back(line);
    metadata.missing = pr::codepointsToUtf8(std::vector<uint32_t>(missing.begin(), missing.end()));
    const double totalHeight = lines.size() * lineHeight;
    const int contentHeight = std::max(height, std::min(4096, int(std::ceil(totalHeight + padding * 2))));
    image = pr::Image(width, contentHeight);
    double y = std::max(padding, (contentHeight - totalHeight) * 0.5);
    for (const auto& text : lines) {
        if (y >= contentHeight) break;
        if (bitmap) {
            const uint8_t white[4] = {255, 255, 255, 255};
            // 这里已按 usable 手工断行，每行单独绘制；options 只描述这一行的字号与对齐，
            // 关闭自动换行/溢出裁剪，保持与旧版逐行调用一致。
            pr::BmFontLayoutOptions options;
            options.fontSize = size;
            options.lineHeight = std::ceil(lineHeight);
            options.boxWidth = usable;
            options.boxHeight = std::ceil(lineHeight);
            options.horizontalAlign = 0;
            options.verticalAlign = 0;
            options.enableWrapText = false;
            options.overflow = 0;
            if (!text.empty() && !pr::renderBmFontText(image, text, *bm, int(padding), int(y), int(usable),
                    int(std::ceil(lineHeight)), options, white, error)) {
                if (error.empty()) error = "无法绘制位图字体试样";
                return false;
            }
        } else if (!text.empty()) {
            pr::TextMask mask;
            if (!engine.renderMask(file, 0, size, text, "lt", 0, true, 0, 0, mask, error)) return false;
            const uint8_t dark[4] = {35, 35, 39, 255}, light[4] = {230, 230, 234, 255};
            pr::blendMask(image, int(padding) + mask.offsetX, int(y) + mask.offsetY, mask, settings.light ? dark : light);
        }
        y += lineHeight;
    }
    return true;
}

} // namespace inspector
