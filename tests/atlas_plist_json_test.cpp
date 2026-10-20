// Verifies that the in-process plist -> json conversion stays byte-identical to
// Tools/TexUnpacker/PlistToJson.exe (json.dumps(indent=4), digits-only coordinates,
// no trailing newline). The expected text below was produced by that executable.
//
//   zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O1 -I. -Isrc \
//       -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi \
//       -Ithird_party/freetype/include tests/atlas_plist_json_test.cpp \
//       src/util.cpp src/raster_image.cpp src/sha256.cpp src/math_match.cpp \
//       -o gui_imgui/build/atlas_plist_json_test.exe
//   gui_imgui/build/atlas_plist_json_test.exe
#include "gui_imgui/atlas_jobs.cpp"
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
const char* kPlist = R"XML(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>frames</key>
  <dict>
    <key>中文_旋转.png</key>
    <dict>
      <key>frame</key><string>{{12,34},{56,78}}</string>
      <key>offset</key><string>{-5,-7}</string>
      <key>rotated</key><true/>
      <key>sourceSize</key><string>{100,120}</string>
    </dict>
    <key>plain.png</key>
    <dict>
      <key>frame</key><string>{{0,0},{1,1}}</string>
      <key>offset</key><string>{0,0}</string>
      <key>rotated</key><false/>
      <key>sourceSize</key><string>{2,3}</string>
    </dict>
  </dict>
</dict>
</plist>
)XML";
const char* kExpected = R"JSON([
    {
        "name": "中文_旋转.png",
        "rect": {
            "x": 12,
            "y": 34,
            "w": 56,
            "h": 78
        },
        "offset": {
            "x": 5,
            "y": 7
        },
        "rotated": true,
        "originalSize": {
            "w": 100,
            "h": 120
        },
        "centerRect": {
            "x": 0,
            "y": 0,
            "w": 100,
            "h": 120
        }
    },
    {
        "name": "plain.png",
        "rect": {
            "x": 0,
            "y": 0,
            "w": 1,
            "h": 1
        },
        "offset": {
            "x": 0,
            "y": 0
        },
        "rotated": false,
        "originalSize": {
            "w": 2,
            "h": 3
        },
        "centerRect": {
            "x": 0,
            "y": 0,
            "w": 2,
            "h": 3
        }
    }
])JSON";
std::string bytes(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}
}

int main() {
    const auto directory = fs::temp_directory_path() / ("atlas-plist-json-" + pr::sha256Hex(std::to_string(GetCurrentProcessId())).substr(0, 8));
    const auto plist = directory / "atlas.plist", json = directory / "atlas.json";
    try {
        fs::create_directories(directory);
        { std::ofstream stream(plist, std::ios::binary); stream << kPlist; }
        atlas::convertPlistToJson(plist, json);
        const auto actual = bytes(json);
        if (actual != kExpected) {
            std::cerr << "plist -> json differs from PlistToJson.exe output\n";
            size_t index = 0;
            while (index < actual.size() && index < std::string(kExpected).size() && actual[index] == kExpected[index]) ++index;
            std::cerr << "first difference at byte " << index << "\n";
            fs::remove_all(directory);
            return 1;
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        std::error_code error; fs::remove_all(directory, error);
        return 1;
    }
    std::error_code error; fs::remove_all(directory, error);
    std::cout << "PASS atlas_plist_json\n";
    return 0;
}
