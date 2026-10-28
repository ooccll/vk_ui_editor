// Tests silent failures from the right-click wrapper without registry writes.
#include "gui_imgui/atlas_jobs.cpp"
#include <iostream>

void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main(int argc, char** argv) {
    // This test EXE doubles as a deliberately faulty converter, receiving a PNG.
    if (argc == 2) {
        const fs::path input(argv[1]); const auto name = input.stem().string();
        int pngCount = 0;
        for (const auto& file : fs::directory_iterator(input.parent_path()))
            if (file.path().extension() == ".png") ++pngCount;
        if (pngCount != 1) return 17; // The original directory must never reach the wrapper.
        if (name == "missing") return 0;
        if (name == "failure") return 9;
        std::string data("\xabKTX 11\xbb\r\n\x1a\n", 12);
        auto word = [&](uint32_t value) { for (int i = 0; i < 4; ++i) data.push_back(char(value >> (8*i))); };
        for (auto value : {0x04030201u, 0u, 1u, 0u, name == "srgb" ? 0x93d4u : 0x93b4u, 0x1908u, 1u, 1u, 0u, 0u, 1u, 1u, 0u, 16u}) word(value);
        if (name != "truncated") data.append(16, '\0');
        auto output = input; output.replace_extension(".ktx"); atlas::write(output, data);
        return 0;
    }
    try {
        const auto root = fs::absolute("tests/out/atlas_ktx_wrapper") / std::to_string(GetTickCount64());
        fs::create_directories(root);
        const auto source = root / "original.png"; atlas::write(source, "original PNG bytes");
        atlas::write(root / "unrelated.png", "unrelated PNG bytes");
        atlas::write(root / "unrelated.ktx", "old KTX bytes");
        wchar_t exe[32768]{}; GetModuleFileNameW(nullptr, exe, 32768);
        atlas::Tools tools; tools.invocation.executable = exe;
        std::atomic<bool> cancel{false};
        for (const auto* name : {"missing", "failure", "truncated", "dimensions", "linear", "srgb"}) {
            bool failed = false;
            try {
                const auto result = atlas::encodeWithContextMenu(tools, source, std::string(name)+".png", root/name, cancel, std::string(name)=="dimensions"?2:1, 1);
                check(fs::is_regular_file(result), "successful conversion missing");
            } catch (const std::exception&) { failed = true; }
            const bool expected = std::string(name)!="linear" && std::string(name)!="srgb";
            check(failed == expected, name);
        }
        check(atlas::read(source) == "original PNG bytes", "original modified");
        check(atlas::read(root / "unrelated.png") == "unrelated PNG bytes" &&
              atlas::read(root / "unrelated.ktx") == "old KTX bytes", "unrelated files modified");
        std::cout << "PASS wrapper false-success, exit failure, truncated KTX, dimensions, linear/sRGB validation\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
