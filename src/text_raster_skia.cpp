// text_raster_skia.cpp — Skia 文本栅格后端（对齐引擎的栅格化口径）
//
// 复刻 prefab_preview/skia_worker.py 的调用口径：
//   Typeface.MakeFromFile(font, index) → Font(face, size)
//   font.setSubpixel(True) / setEdging(AntiAlias) / setHinting(Normal)
//   Paint(AntiAlias=True, Color=…)；描边 Paint(Style=Stroke, StrokeWidth=stroke*2, Join=Round)
//   逐簇 drawString(anchor="ls")：先描边后填充
// 定位（advance）仍由组装层用自有度量给出，这里只负责「一个簇 → 灰度掩码」。
//
// Skia 以动态库形式在运行时加载（LoadLibrary + GetProcAddress），构建不引入链接期依赖；
// 缺失或加载失败时工厂返回 nullptr，调用方可回退到 freetype 后端。
#include "text_raster_skia.h"
#include "sha256.h"
#include "embedded_resources.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// 随仓入库的 C API 声明：只取类型与枚举，函数符号运行时解析
#include "sk_types.h"

namespace pr {
namespace {

struct Api {
    HMODULE lib = nullptr;
    sk_fontmgr_t* (*fontmgr_create_default)() = nullptr;
    sk_typeface_t* (*fontmgr_create_from_file)(sk_fontmgr_t*, const char*, int) = nullptr;
    void (*fontmgr_unref)(sk_fontmgr_t*) = nullptr;
    sk_font_t* (*font_new_with_values)(sk_typeface_t*, float, float, float) = nullptr;
    void (*font_set_subpixel)(sk_font_t*, bool) = nullptr;
    void (*font_set_baseline_snap)(sk_font_t*, bool) = nullptr;
    void (*font_set_edging)(sk_font_t*, sk_font_edging_t) = nullptr;
    void (*font_set_hinting)(sk_font_t*, sk_font_hinting_t) = nullptr;
    void (*font_delete)(sk_font_t*) = nullptr;
    void (*typeface_unref)(sk_typeface_t*) = nullptr;
    int (*font_text_to_glyphs)(const sk_font_t*, const void*, size_t, sk_text_encoding_t,
                               uint16_t[], int) = nullptr;
    void (*font_get_widths_bounds)(const sk_font_t*, const uint16_t[], int, float[], sk_rect_t[],
                                   const sk_paint_t*) = nullptr;
    sk_surface_t* (*surface_new_raster_direct)(const sk_imageinfo_t*, void*, size_t,
                                              sk_surface_raster_release_proc, void*,
                                              const sk_surfaceprops_t*) = nullptr;
    sk_canvas_t* (*surface_get_canvas)(sk_surface_t*) = nullptr;
    void (*surface_unref)(sk_surface_t*) = nullptr;
    sk_textblob_builder_t* (*textblob_builder_new)() = nullptr;
    void (*textblob_builder_alloc_run_text)(sk_textblob_builder_t*, const sk_font_t*, int, float,
                                            float, int, const sk_rect_t*,
                                            sk_textblob_builder_runbuffer_t*) = nullptr;
    sk_textblob_t* (*textblob_builder_make)(sk_textblob_builder_t*) = nullptr;
    void (*textblob_unref)(sk_textblob_t*) = nullptr;
    void (*textblob_builder_delete)(sk_textblob_builder_t*) = nullptr;
    void (*canvas_draw_text_blob)(sk_canvas_t*, sk_textblob_t*, float, float,
                                  const sk_paint_t*) = nullptr;
    sk_paint_t* (*paint_new)() = nullptr;
    void (*paint_set_antialias)(sk_paint_t*, bool) = nullptr;
    void (*paint_set_color)(sk_paint_t*, sk_color_t) = nullptr;
    void (*paint_set_style)(sk_paint_t*, sk_paint_style_t) = nullptr;
    void (*paint_set_stroke_width)(sk_paint_t*, float) = nullptr;
    void (*paint_set_stroke_join)(sk_paint_t*, sk_stroke_join_t) = nullptr;
    void (*paint_delete)(sk_paint_t*) = nullptr;

    bool loaded = false;
    std::string error;
};

// 文本掩码 gamma：引擎的文本抗锯齿可能带 gamma 校正，可用环境变量做 A/B
// （1.0 = 不校正，保持与 skia_worker.py 一致）。
double maskGammaFromEnv() {
    char buf[32];
    const DWORD n = GetEnvironmentVariableA("PREFAB_PREVIEW_SKIA_GAMMA", buf, 32);
    if (n == 0 || n >= 32) return 1.0;
    try {
        const double value = std::stod(std::string(buf, n));
        return value > 0.0 ? value : 1.0;
    } catch (...) {
        return 1.0;
    }
}

sk_font_hinting_t hintingFromEnv() {
    char buf[32];
    const DWORD n = GetEnvironmentVariableA("PREFAB_PREVIEW_SKIA_HINTING", buf, 32);
    if (n == 0) return NORMAL_SK_FONT_HINTING;
    const std::string value(buf, n);
    if (value == "none") return NONE_SK_FONT_HINTING;
    if (value == "slight") return SLIGHT_SK_FONT_HINTING;
    if (value == "full") return FULL_SK_FONT_HINTING;
    return NORMAL_SK_FONT_HINTING;
}

bool fontFlagFromEnv(const char* name,bool fallback) {
    char value[8];
    const DWORD count=GetEnvironmentVariableA(name,value,sizeof(value));
    if (count==1 && value[0]=='0') return false;
    if (count==1 && value[0]=='1') return true;
    return fallback;
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), size,
                        nullptr, nullptr);
    return out;
}

std::wstring embeddedRuntime(std::string& error) {
    const HMODULE module=GetModuleHandleW(nullptr);
    const HRSRC resource=FindResourceW(module,MAKEINTRESOURCEW(PR_RESOURCE_SKIA_DLL),MAKEINTRESOURCEW(10));
    if (!resource) return {}; // CLI/test binaries can continue using an external runtime.
    const HGLOBAL loaded=LoadResource(module,resource);
    const DWORD size=SizeofResource(module,resource);
    const auto* data=loaded?static_cast<const char*>(LockResource(loaded)):nullptr;
    if (!data || !size) {error="无法读取内嵌文字运行库";return {};}
    const std::string bytes(data,size);
    const auto digest=sha256Hex(bytes);
    const auto root=userDataDir();
    if (root.empty()) {error="无法确定文字运行库缓存目录";return {};}
    const auto directory=u8path(root)/"runtime"/"skia"/digest;
    const auto target=directory/"libSkiaSharp.dll";
    std::string actual,ignored;
    if (fileSha256Hex(target,actual,ignored) && actual==digest) return target.wstring();
    std::error_code ec;fs::create_directories(directory,ec);
    if (ec) {error="无法创建文字运行库缓存目录: "+ec.message();return {};}
    // writeFileBin already stages and atomically replaces its destination.
    // Wrapping it in writeFileAtomic adds a second suffix and can exceed
    // MAX_PATH even when the actual cache path fits in a deep user profile.
    if (!writeFileBin(target,bytes,error)) {
        // A concurrent instance may have published and loaded the same DLL.
        // Accept only the exact embedded bytes, never a partially written file.
        if (!fileSha256Hex(target,actual,ignored) || actual!=digest) return {};
    }
    if (!fileSha256Hex(target,actual,error) || actual!=digest) {
        error="内嵌文字运行库校验失败";return {};
    }
    error.clear();return target.wstring();
}

std::vector<std::wstring> dllCandidates(std::string& embeddedError) {
    std::vector<std::wstring> out;
    wchar_t envBuf[32768];
    const DWORD envLen = GetEnvironmentVariableW(L"PREFAB_PREVIEW_SKIA_DLL", envBuf, 32768);
    if (envLen > 0 && envLen < 32768) out.emplace_back(envBuf);

    const auto embedded=embeddedRuntime(embeddedError);
    if (!embedded.empty()) out.push_back(embedded);
    else if (!embeddedError.empty()) return out;

    wchar_t exeBuf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir(exeBuf, n);
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash);
        out.push_back(dir + L"\\libSkiaSharp.dll");
        out.push_back(dir + L"\\skia\\libSkiaSharp.dll");
        out.push_back(dir + L"\\third_party\\skia\\libSkiaSharp.dll");
        out.push_back(dir + L"\\..\\third_party\\skia\\libSkiaSharp.dll");
    }
    return out;
}

template <typename T>
void resolve(HMODULE lib, const char* name, T& target, std::string& missing) {
    target = reinterpret_cast<T>(GetProcAddress(lib, name));
    if (target == nullptr) {
        if (!missing.empty()) missing += ", ";
        missing += name;
    }
}

Api& api() {
    static Api instance = [] {
        Api a;
        std::string embeddedError;
        for (const std::wstring& path : dllCandidates(embeddedError)) {
            a.lib = LoadLibraryW(path.c_str());
            if (a.lib != nullptr) break;
        }
        if (a.lib == nullptr) {
            a.error = embeddedError.empty()?"无法加载 libSkiaSharp.dll（可用 PREFAB_PREVIEW_SKIA_DLL 指定路径）":embeddedError;
            return a;
        }
        std::string missing;
        resolve(a.lib, "sk_fontmgr_create_default", a.fontmgr_create_default, missing);
        resolve(a.lib, "sk_fontmgr_create_from_file", a.fontmgr_create_from_file, missing);
        resolve(a.lib, "sk_fontmgr_unref", a.fontmgr_unref, missing);
        resolve(a.lib, "sk_font_new_with_values", a.font_new_with_values, missing);
        resolve(a.lib, "sk_font_set_subpixel", a.font_set_subpixel, missing);
        resolve(a.lib, "sk_font_set_baseline_snap", a.font_set_baseline_snap, missing);
        resolve(a.lib, "sk_font_set_edging", a.font_set_edging, missing);
        resolve(a.lib, "sk_font_set_hinting", a.font_set_hinting, missing);
        resolve(a.lib, "sk_font_delete", a.font_delete, missing);
        resolve(a.lib, "sk_typeface_unref", a.typeface_unref, missing);
        resolve(a.lib, "sk_font_text_to_glyphs", a.font_text_to_glyphs, missing);
        resolve(a.lib, "sk_font_get_widths_bounds", a.font_get_widths_bounds, missing);
        resolve(a.lib, "sk_surface_new_raster_direct", a.surface_new_raster_direct, missing);
        resolve(a.lib, "sk_surface_get_canvas", a.surface_get_canvas, missing);
        resolve(a.lib, "sk_surface_unref", a.surface_unref, missing);
        resolve(a.lib, "sk_textblob_builder_new", a.textblob_builder_new, missing);
        resolve(a.lib, "sk_textblob_builder_alloc_run_text", a.textblob_builder_alloc_run_text,
                missing);
        resolve(a.lib, "sk_textblob_builder_make", a.textblob_builder_make, missing);
        resolve(a.lib, "sk_textblob_unref", a.textblob_unref, missing);
        resolve(a.lib, "sk_textblob_builder_delete", a.textblob_builder_delete, missing);
        resolve(a.lib, "sk_canvas_draw_text_blob", a.canvas_draw_text_blob, missing);
        resolve(a.lib, "sk_paint_new", a.paint_new, missing);
        resolve(a.lib, "sk_paint_set_antialias", a.paint_set_antialias, missing);
        resolve(a.lib, "sk_paint_set_color", a.paint_set_color, missing);
        resolve(a.lib, "sk_paint_set_style", a.paint_set_style, missing);
        resolve(a.lib, "sk_paint_set_stroke_width", a.paint_set_stroke_width, missing);
        resolve(a.lib, "sk_paint_set_stroke_join", a.paint_set_stroke_join, missing);
        resolve(a.lib, "sk_paint_delete", a.paint_delete, missing);
        if (!missing.empty()) {
            a.error = "libSkiaSharp.dll 缺少符号: " + missing;
            return a;
        }
        a.loaded = true;
        return a;
    }();
    return instance;
}

class SkiaRaster : public ITextRaster {
public:
    SkiaRaster(Api* api, sk_fontmgr_t* mgr, bool engineCanvas) : api_(api), mgr_(mgr), engineCanvas_(engineCanvas) {}
    bool usesEngineCanvas() const override { return engineCanvas_; }
    ~SkiaRaster() override {
        for (auto& entry : typefaces_) {
            if (entry.second != nullptr) api_->typeface_unref(entry.second);
        }
        if (mgr_ != nullptr) api_->fontmgr_unref(mgr_);
    }

    bool renderMask(const std::string& fontPath, int faceIndex, double size,
                    const std::string& text, const std::string& anchor, double strokeWidth,
                    bool strokeFilled, double startX, double startY, TextMask& out,
                    std::string& err) override {
        out = TextMask();
        if (anchor != "ls") {
            err = "Skia 后端目前只支持 anchor=\"ls\"，收到: " + anchor;
            return false;
        }
        if (text.empty()) return true;
        (void)strokeFilled;   // 与 skia_worker 一致：描边一律「先描边后填充」
        sk_typeface_t* typeface = typefaceFor(fontPath, faceIndex, err);
        if (typeface == nullptr) return false;

        sk_font_t* font = api_->font_new_with_values(typeface, static_cast<float>(size), 1.0f, 0.0f);
        if (font == nullptr) {
            err = "sk_font_new_with_values 失败";
            return false;
        }
        api_->font_set_subpixel(font, engineCanvas_ || fontFlagFromEnv("PREFAB_PREVIEW_SKIA_SUBPIXEL",true));
        api_->font_set_baseline_snap(font, engineCanvas_ || fontFlagFromEnv("PREFAB_PREVIEW_SKIA_BASELINE_SNAP",true));
        // On a transparent surface LCD edging selects DirectWrite's ClearType
        // coverage reduced to A8, rather than its distinct grayscale rasterizer.
        // This matches the captured Creator Canvas2D glyph masks on Windows.
        api_->font_set_edging(font, (engineCanvas_ || fontFlagFromEnv("PREFAB_PREVIEW_SKIA_LCD",false))
            ? SUBPIXEL_ANTIALIAS_SK_FONT_EDGING : ANTIALIAS_SK_FONT_EDGING);
        // hinting 可用环境变量覆盖，便于对引擎做 A/B（默认与 skia_worker.py 一致）
        api_->font_set_hinting(font, engineCanvas_ ? NORMAL_SK_FONT_HINTING : hintingFromEnv());

        const int count = api_->font_text_to_glyphs(font, text.data(), text.size(),
                                                    UTF8_SK_TEXT_ENCODING, nullptr, 0);
        if (count <= 0) {
            api_->font_delete(font);
            return true;   // 无字形（例如空白），空掩码
        }
        std::vector<uint16_t> glyphs(static_cast<size_t>(count));
        api_->font_text_to_glyphs(font, text.data(), text.size(), UTF8_SK_TEXT_ENCODING,
                                  glyphs.data(), count);
        std::vector<float> widths(static_cast<size_t>(count));
        std::vector<sk_rect_t> bounds(static_cast<size_t>(count));
        api_->font_get_widths_bounds(font, glyphs.data(), count, widths.data(), bounds.data(),
                                     nullptr);

        float minLeft = bounds[0].left, maxRight = bounds[0].right;
        float minTop = bounds[0].top, maxBottom = bounds[0].bottom;
        for (int i = 1; i < count; i++) {
            minLeft = std::min(minLeft, bounds[i].left);
            maxRight = std::max(maxRight, bounds[i].right);
            minTop = std::min(minTop, bounds[i].top);
            maxBottom = std::max(maxBottom, bounds[i].bottom);
        }
        if (maxRight <= minLeft || maxBottom <= minTop) {
            api_->font_delete(font);
            return true;   // 纯空白字形，空掩码
        }

        const double margin = strokeWidth > 0.0 ? std::ceil(strokeWidth) + 1.0 : 1.0;
        const int offsetX = static_cast<int>(std::floor(static_cast<double>(minLeft) + startX
                                                        - margin));
        const int offsetY = static_cast<int>(std::floor(static_cast<double>(minTop) + startY
                                                        - margin));
        const int maskW = static_cast<int>(std::ceil(static_cast<double>(maxRight) + startX
                                                     + margin)) - offsetX;
        const int maskH = static_cast<int>(std::ceil(static_cast<double>(maxBottom) + startY
                                                     + margin)) - offsetY;
        if (maskW <= 0 || maskH <= 0 || maskW > 4096 || maskH > 4096) {
            api_->font_delete(font);
            return true;
        }

        std::vector<uint8_t> rgba(static_cast<size_t>(maskW) * maskH * 4, 0);
        sk_imageinfo_t info;
        std::memset(&info, 0, sizeof(info));
        info.colorspace = nullptr;
        info.width = maskW;
        info.height = maskH;
        info.colorType = RGBA_8888_SK_COLORTYPE;
        info.alphaType = PREMUL_SK_ALPHATYPE;
        sk_surface_t* surface = api_->surface_new_raster_direct(
            &info, rgba.data(), static_cast<size_t>(maskW) * 4, nullptr, nullptr, nullptr);
        if (surface == nullptr) {
            api_->font_delete(font);
            err = "sk_surface_new_raster_direct 失败";
            return false;
        }
        sk_canvas_t* canvas = api_->surface_get_canvas(surface);
        const float baselineX = static_cast<float>(startX - offsetX);
        const float baselineY = static_cast<float>(startY - offsetY);

        sk_textblob_builder_t* builder = api_->textblob_builder_new();
        sk_textblob_builder_runbuffer_t run;
        api_->textblob_builder_alloc_run_text(builder, font, count, 0.0f, 0.0f,
                                              static_cast<int>(text.size()), nullptr, &run);
        std::memcpy(run.glyphs, glyphs.data(), sizeof(uint16_t) * static_cast<size_t>(count));
        sk_textblob_t* blob = api_->textblob_builder_make(builder);

        const sk_color_t white = 0xFFFFFFFFu;
        sk_paint_t* fill = api_->paint_new();
        api_->paint_set_antialias(fill, true);
        api_->paint_set_color(fill, white);
        api_->paint_set_style(fill, FILL_SK_PAINT_STYLE);
        if (blob != nullptr) {
            if (strokeWidth > 0.0) {
                sk_paint_t* stroke = api_->paint_new();
                api_->paint_set_antialias(stroke, true);
                api_->paint_set_color(stroke, white);
                api_->paint_set_style(stroke, STROKE_SK_PAINT_STYLE);
                api_->paint_set_stroke_width(stroke, static_cast<float>(strokeWidth * 2.0));
                api_->paint_set_stroke_join(stroke, ROUND_SK_STROKE_JOIN);
                api_->canvas_draw_text_blob(canvas, blob, baselineX, baselineY, stroke);
                api_->paint_delete(stroke);
            }
            api_->canvas_draw_text_blob(canvas, blob, baselineX, baselineY, fill);
        }
        api_->paint_delete(fill);
        if (blob != nullptr) api_->textblob_unref(blob);
        api_->textblob_builder_delete(builder);
        api_->surface_unref(surface);
        api_->font_delete(font);

        out.width = maskW;
        out.height = maskH;
        out.offsetX = offsetX;
        out.offsetY = offsetY;
        out.pixels.resize(static_cast<size_t>(maskW) * maskH);
        const double gamma = engineCanvas_ ? 1.0 : maskGammaFromEnv();
        for (size_t i = 0; i < out.pixels.size(); i++) {
            const uint8_t a = rgba[i * 4 + 3];
            if (gamma == 1.0 || a == 0 || a == 255) {
                out.pixels[i] = a;
            } else {
                const double v = std::pow(static_cast<double>(a) / 255.0, gamma) * 255.0;
                out.pixels[i] = static_cast<uint8_t>(std::min(255.0, std::max(0.0, v + 0.5)));
            }
        }
        return true;
    }

private:
    sk_typeface_t* typefaceFor(const std::string& fontPath, int faceIndex, std::string& err) {
        const std::string key = fontPath + "#" + std::to_string(faceIndex);
        auto it = typefaces_.find(key);
        if (it != typefaces_.end()) return it->second;
        sk_typeface_t* typeface =
            api_->fontmgr_create_from_file(mgr_, fontPath.c_str(), faceIndex);
        if (typeface == nullptr) {
            err = "Skia 无法加载字体文件: " + fontPath;
            return nullptr;
        }
        typefaces_.emplace(key, typeface);
        return typeface;
    }

    Api* api_;
    sk_fontmgr_t* mgr_ = nullptr;
    bool engineCanvas_ = false;
    std::map<std::string, sk_typeface_t*> typefaces_;
};

}   // namespace

std::unique_ptr<ITextRaster> createSkiaTextRaster(std::string& err, bool engineCanvas) {
    Api& a = api();
    if (!a.loaded) {
        err = a.error;
        return nullptr;
    }
    sk_fontmgr_t* mgr = a.fontmgr_create_default();
    if (mgr == nullptr) {
        err = "sk_fontmgr_create_default 失败";
        return nullptr;
    }
    return std::unique_ptr<ITextRaster>(new SkiaRaster(&a, mgr, engineCanvas));
}

bool skiaTextRasterAvailable(std::string& reason) {
    Api& a = api();
    reason = a.loaded ? std::string() : a.error;
    return a.loaded;
}

}   // namespace pr
