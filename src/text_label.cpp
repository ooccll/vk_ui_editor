// text_label.cpp — Label 断行与尺寸测量（对应 label_wrap.py + label_texture.measure_label）
#include "text_label.h"
#include "json_util.h"
#include "prefab_tree.h"
#include "text_common.h"

#include <algorithm>
#include <tuple>

namespace pr {

namespace {

// renderer.NO_LINE_START_CHARS 的行首禁则集合（label_wrap._LINE_START_SYMBOLS）
const uint32_t kLineStartSymbols[] = {
    '!', ',', '.', ':', ';', '\'', '}', ']', '%', '?', '>',
    0x3001, 0x2018, 0x201C, 0x300B, 0xFF1F, 0x3002, 0xFF0C, 0xFF01,
};

bool isLineStartSymbol(uint32_t cp) {
    for (uint32_t s : kLineStartSymbols) if (s == cp) return true;
    return false;
}

uint32_t firstCodepoint(const std::string& text) {
    const std::vector<uint32_t> cps = utf8ToCodepoints(text);
    return cps.empty() ? 0 : cps[0];
}

bool isAllPySpace(const std::string& text) {
    const std::vector<uint32_t> cps = utf8ToCodepoints(text);
    if (cps.empty()) return false;
    for (uint32_t cp : cps) if (!isPySpace(cp)) return false;
    return true;
}

std::string joinGraphemes(const std::vector<std::string>& units, size_t from, size_t to) {
    std::string out;
    for (size_t i = from; i < to && i < units.size(); i++) out += units[i];
    return out;
}

} // namespace

std::optional<std::string> ellipsizeLabel(const std::string& text, double width, const std::string& marker,
                                         const std::function<double(const std::string&)>& measure) {
    if (text.empty() || text.find_first_of("\r\n") != std::string::npos || measure(text) <= width) {
        return std::nullopt;
    }
    if (measure(marker) > width) return std::string();

    std::vector<size_t> boundaries{0};
    for (const auto& grapheme : graphemes(text)) {
        boundaries.push_back(boundaries.back() + grapheme.size());
    }
    if (boundaries.size() < 2 || boundaries.back() != text.size()) return marker;
    size_t low = 0, high = boundaries.size() - 2;
    while (low < high) {
        const size_t mid = low + (high - low + 1) / 2;
        if (measure(text.substr(0, boundaries[mid]) + marker) <= width) low = mid;
        else high = mid - 1;
    }
    return text.substr(0, boundaries[low]) + marker;
}

const std::string* dxLabelFullTextTip(const Node& node) {
    return node.labelEllipsis && node.labelEllipsis->tip ? &*node.labelEllipsis->tip : nullptr;
}

std::vector<std::string> wrapLabelText(const std::string& rawText, const FontMeasure& measure,
                                      double width) {
    std::vector<std::string> result;
    const std::string text = normalizeNewlines(rawText);
    for (const std::string& paragraph : splitLines(text)) {
        if (width < 0 || paragraph.empty()) {
            result.push_back("");
            continue;
        }
        std::vector<std::string> units = graphemes(paragraph);
        std::vector<std::string> lines;
        double total = measure(paragraph);
        while (total > width && units.size() > 1) {
            // canvas 分片器先估一个切点，再最多考察 10 个词边界
            long estimate = std::max<long>(0, static_cast<long>(units.size() * width / total));
            for (int i = 0; i < 10; i++) {
                const double prefixWidth = total - measure(joinGraphemes(units, estimate, units.size()));
                if (prefixWidth <= width) break;
                estimate = static_cast<long>(estimate * width / prefixWidth);
            }
            long cut = estimate;
            for (int i = 0; i < 10; i++) {
                const std::string suffix = joinGraphemes(units, estimate, units.size());
                if (total - measure(suffix) > width) break;
                cut = estimate;
                const std::vector<std::string> tokens = wordTokens(lstrip(suffix));
                const long step = tokens.empty() ? 1
                    : static_cast<long>(graphemes(tokens[0]).size());
                estimate += step;
            }
            cut = std::min<long>(static_cast<long>(units.size()), std::max<long>(1, cut));

            std::string suffix = joinGraphemes(units, cut, units.size());
            if (!suffix.empty() && isLineStartSymbol(firstCodepoint(suffix))) {
                const std::vector<std::string> tokens = wordTokens(joinGraphemes(units, 0, cut));
                if (!tokens.empty() && !isAllPySpace(tokens.back())) {
                    cut = std::max<long>(1,
                        cut - static_cast<long>(graphemes(tokens.back()).size()));
                }
            }
            suffix = joinGraphemes(units, cut, units.size());
            const std::string prefix = joinGraphemes(units, 0, cut);
            if (!suffix.empty() && isWordCharacterCp(firstCodepoint(suffix))) {
                const std::vector<std::string> tokens = wordTokens(prefix);
                if (!tokens.empty() && isWordCharacterCp(firstCodepoint(tokens.back()))
                    && prefix != tokens.back()) {
                    cut -= static_cast<long>(graphemes(tokens.back()).size());
                }
            }
            cut = std::max<long>(1, cut);

            std::string line = joinGraphemes(units, 0, cut);
            if (!lines.empty()) line = lstrip(line);
            if (!line.empty()) lines.push_back(line);

            units.erase(units.begin(), units.begin() + cut);
            total = measure(joinGraphemes(units, 0, units.size()));
        }
        std::string remainder = joinGraphemes(units, 0, units.size());
        if (!lines.empty()) remainder = lstrip(remainder);
        if (!remainder.empty() || lines.empty()) lines.push_back(remainder);
        for (const std::string& line : lines) result.push_back(line);
    }
    return result;
}

} // namespace pr
