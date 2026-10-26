// Verifies that the frame JSON published after a repack is rebuilt from the atlas
// meta (so nine-slice borders survive) and stays byte-identical to the existing
// repository files: tab indentation and no trailing newline.
//
//   zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc \
//       -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi \
//       -Ithird_party/freetype/include tests/atlas_meta_json_test.cpp \
//       src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp \
//       -lole32 -o gui_imgui/build/atlas_meta_json_test.exe
//   gui_imgui/build/atlas_meta_json_test.exe
#include "gui_imgui/atlas_jobs.cpp"
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
const char* kMeta = R"JSON({
  "ver": "1.2.6",
  "importer": "asset",
  "type": "Texture Packer",
  "subMetas": {
    "中文_旋转.png": {
      "trimType": "auto",
      "rotated": true,
      "offsetX": -5,
      "offsetY": -7,
      "trimX": 12,
      "trimY": 34,
      "width": 56,
      "height": 78,
      "rawWidth": 100,
      "rawHeight": 120,
      "borderTop": 5,
      "borderBottom": 7,
      "borderLeft": 4,
      "borderRight": 6,
      "subMetas": {}
    },
    "plain.png": {
      "trimType": "auto",
      "rotated": false,
      "offsetX": 0,
      "offsetY": 0,
      "trimX": 0,
      "trimY": 0,
      "width": 2,
      "height": 3,
      "rawWidth": 2,
      "rawHeight": 3,
      "borderTop": 0,
      "borderBottom": 0,
      "borderLeft": 0,
      "borderRight": 0,
      "subMetas": {}
    }
  }
})JSON";
const char* kExpected = "[\n"
    "\t{\n"
    "\t\t\"name\": \"中文_旋转.png\",\n"
    "\t\t\"rect\": {\n"
    "\t\t\t\"x\": 12,\n"
    "\t\t\t\"y\": 34,\n"
    "\t\t\t\"w\": 56,\n"
    "\t\t\t\"h\": 78\n"
    "\t\t},\n"
    "\t\t\"offset\": {\n"
    "\t\t\t\"x\": -5,\n"
    "\t\t\t\"y\": -7\n"
    "\t\t},\n"
    "\t\t\"rotated\": true,\n"
    "\t\t\"originalSize\": {\n"
    "\t\t\t\"w\": 100,\n"
    "\t\t\t\"h\": 120\n"
    "\t\t},\n"
    "\t\t\"centerRect\": {\n"
    "\t\t\t\"x\": 4,\n"
    "\t\t\t\"y\": 5,\n"
    "\t\t\t\"w\": 46,\n"
    "\t\t\t\"h\": 66\n"
    "\t\t}\n"
    "\t},\n"
    "\t{\n"
    "\t\t\"name\": \"plain.png\",\n"
    "\t\t\"rect\": {\n"
    "\t\t\t\"x\": 0,\n"
    "\t\t\t\"y\": 0,\n"
    "\t\t\t\"w\": 2,\n"
    "\t\t\t\"h\": 3\n"
    "\t\t},\n"
    "\t\t\"offset\": {\n"
    "\t\t\t\"x\": 0,\n"
    "\t\t\t\"y\": 0\n"
    "\t\t},\n"
    "\t\t\"rotated\": false,\n"
    "\t\t\"originalSize\": {\n"
    "\t\t\t\"w\": 2,\n"
    "\t\t\t\"h\": 3\n"
    "\t\t},\n"
    "\t\t\"centerRect\": {\n"
    "\t\t\t\"x\": 0,\n"
    "\t\t\t\"y\": 0,\n"
    "\t\t\t\"w\": 2,\n"
    "\t\t\t\"h\": 3\n"
    "\t\t}\n"
    "\t}\n"
    "]";
std::string bytes(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}
}

int main() {
    const auto directory = fs::temp_directory_path() / ("atlas-meta-json-" + pr::sha256Hex(std::to_string(GetCurrentProcessId())).substr(0, 8));
    const auto meta = directory / "atlas.plist.meta", json = directory / "atlas.json";
    try {
        fs::create_directories(directory);
        { std::ofstream stream(meta, std::ios::binary); stream << kMeta; }
        atlas::convertMetaToJson(meta, json);
        if (bytes(json) != kExpected) {
            std::cerr << "meta -> json does not match the repository layout\n";
            fs::remove_all(directory);
            return 1;
        }
        // Repacking an atlas whose JSON used four spaces keeps that indentation.
        { std::ofstream stream(json, std::ios::binary); stream << "[\n    {\n    }\n]"; }
        atlas::convertMetaToJson(meta, json);
        const auto spaced = bytes(json);
        if (spaced.compare(0, 8, "[\n    {\n") != 0 || spaced.find('\t') != std::string::npos) {
            std::cerr << "existing four-space indentation was not preserved: " << spaced.substr(0, 24) << "\n";
            fs::remove_all(directory);
            return 1;
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        std::error_code error; fs::remove_all(directory, error);
        return 1;
    }
    std::error_code error; fs::remove_all(directory, error);
    std::cout << "PASS atlas_meta_json\n";
    return 0;
}
