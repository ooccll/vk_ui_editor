// Read-only preflight driver. Cache fixtures stay under the test's LOCALAPPDATA.
#include "gui_imgui/atlas_jobs.cpp"
#include <iostream>
int main(int argc, char** argv) {
    try {
        if (argc != 2) return 2;
        int count = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!args || count != 2) return 2;
        const fs::path input(args[1]); LocalFree(args);
        const auto request = ordered_json::parse(atlas::read(input));
        const auto project = request.at("project").get<std::string>();
        auto cancel = std::make_shared<std::atomic<bool>>(request.value("cancel", false));
        if (request.value("op", "scan") == "record") {
            const auto png = u8path(request.at("png").get<std::string>());
            const auto record = atlas::textureRecordPath(project, png);
            fs::create_directories(record.parent_path());
            atlas::write(record, request.value("corrupt", false) ? "invalid" :
                ordered_json{{"version", 1}, {"hashes", atlas::textureHashes(atlas::textureFiles(png), *cancel)}}.dump());
            std::cout << "{\"ok\":true}";
        } else std::cout << atlas::textureChanges(project, request.at("directory").get<std::string>(), cancel).dump();
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what(); return 1; }
}
