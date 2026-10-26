// Pure importer driver for the real Creator oracle. Paths arrive through UTF-8 JSON.
#include "gui_imgui/atlas_jobs.cpp"
#include <iostream>
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("expected request JSON path");
        const auto requests = ordered_json::parse(atlas::read(u8path(argv[1])));
        ordered_json results = ordered_json::array();
        for (const auto& request : requests) {
            try {
                const auto base = u8path(request.at("base").get<std::string>());
                if (request.at("kind") == "folder") {
                    std::string error;
                    if (!atlas::ensureCreatorFolderMetas(base.u8string(), request.at("root").get<std::string>(), error)) throw std::runtime_error(error);
                } else if (request.at("kind") == "atlas") {
                    atlas::Temp temp;
                    atlas::writeCreatorMetas(base, base, temp.path);
                    for (const auto& entry : fs::directory_iterator(temp.path / "creator-meta"))
                        atlas::replace(entry.path(), base.parent_path() / entry.path().filename());
                } else {
                    const auto png = atlas::withExtension(base, ".png"), ktx = atlas::withExtension(base, ".ktx");
                    int width = 0, height = 0; std::string error;
                    if (!pr::pngDimensions(png.u8string(), width, height, error)) throw std::runtime_error(error);
                    const auto metas = atlas::makeTextureMetas(png, ktx, width, height);
                    atlas::write(atlas::withExtension(png, ".meta"), atlas::creatorMetaText(metas.png));
                    atlas::write(atlas::withExtension(ktx, ".meta"), atlas::creatorMetaText(metas.ktx));
                }
                results.push_back({{"base", base.u8string()}, {"ok", true}});
            } catch (const std::exception& e) { results.push_back({{"base", request.at("base")}, {"ok", false}, {"error", e.what()}}); }
        }
        std::cout << results.dump(2) << std::endl;
        return std::all_of(results.begin(), results.end(), [](const auto& r) { return r.at("ok").template get<bool>(); }) ? 0 : 1;
    } catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 2; }
}
