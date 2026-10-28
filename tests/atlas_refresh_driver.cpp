// Isolated refresh/serialization driver; fault controls never enter the GUI build.
#define ATLAS_REFRESH_TEST
#include "gui_imgui/atlas_jobs.cpp"
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    try {
        // Copied as SpriteNameToFile.exe only in fault-injection fixtures.
        if (argc == 1) {
            const auto config = ordered_json::parse(atlas::read("index-test.json"));
            atlas::write(u8path(config.at("output").get<std::string>()), "partial index");
            Sleep(config.value("delay_ms", 0));
            return 17;
        }
        const auto request = ordered_json::parse(atlas::read(u8path(argv[1])));
        const auto op = request.value("op", "refresh");
        if (op == "export") {
            atlas::convertMetaToJson(u8path(request.at("meta").get<std::string>()), u8path(request.at("output").get<std::string>()));
            std::cout << "{\"ok\":true}" << std::endl; return 0;
        }
        if (op == "lock") {
            atlas::Lock lock(u8path(request.at("index").get<std::string>()));
            std::cout << "READY" << std::endl;
            Sleep(request.value("delay_ms", 3000)); return 0;
        }
        atlas::refreshIndexTimeoutMs = request.value("timeout_ms", 120000);
        std::atomic<bool> cancel{false}, finished{false};
        std::thread timer;
        atlas::Handle locked;
        ordered_json stages = ordered_json::array();
        const auto result = atlas::refreshAll(request.at("project").get<std::string>(), cancel,
            [&](const std::string& stage, int done, int total) {
                stages.push_back({{"stage", stage}, {"done", done}, {"total", total}});
                if (request.contains("lock_stage") && stage.find(request["lock_stage"].get<std::string>()) == 0 && !locked.value) {
                    locked.value = CreateFileW(u8path(request.at("lock_file").get<std::string>()).c_str(), GENERIC_READ,
                        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (locked.value == INVALID_HANDLE_VALUE) throw std::runtime_error("fixture could not lock file");
                }
                if (request.contains("cancel_stage") && stage.find(request["cancel_stage"].get<std::string>()) == 0 && !timer.joinable()) {
                    const auto delay = request.value("cancel_after_ms", 0);
                    if (!delay) cancel = true;
                    else timer = std::thread([&, delay] {
                        for (int waited = 0; waited < delay && !finished; waited += 10) Sleep(10);
                        if (!finished) cancel = true;
                    });
                }
            });
        finished = true; if (timer.joinable()) timer.join();
        std::cout << ordered_json{{"result", result}, {"stages", stages}}.dump(2) << std::endl;
        return 0; // Negative scenarios are assertions in the Python harness.
    } catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 2; }
}
