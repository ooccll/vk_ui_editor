#include "ccreator_export.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

int main(int argc, char**) {
    if (argc > 1) {
        const std::string mode = std::getenv("CCREATOR_TEST_MODE");
        if (mode == "hang") Sleep(10000);
        else if (mode == "flood") { for (int i = 0; i < 2000000; ++i) std::putchar('x'); }
        else if (mode == "invalid") std::printf("invalid worker response");
        else if (mode == "shape") std::printf("[]\n");
        else if (mode == "failure") std::printf("{\"ok\":false,\"error\":\"injected failure\"}\n");
        else std::printf("{\"ok\":true}\n");
        return mode == "failure" ? 1 : 0;
    }
    try {
        wchar_t self[32768]; GetModuleFileNameW(nullptr, self, 32768);
        SetEnvironmentVariableW(L"PREFAB_PREVIEW_NODE", self);
        auto run = [](const char* mode) {
            SetEnvironmentVariableA("CCREATOR_TEST_MODE", mode);
            return ccreator::generate("unused.prefab", "unused", 200);
        };
        if (!run("success").value("ok", false)) throw std::runtime_error("final response was not drained");
        const auto failure = run("failure");
        if (failure.value("ok", true) || failure.value("error", "") != "injected failure") throw std::runtime_error("nonzero worker response was lost");
        if (run("invalid").value("ok", true)) throw std::runtime_error("invalid worker response accepted");
        if (run("shape").value("ok", true)) throw std::runtime_error("invalid worker result shape accepted");
        const auto start = GetTickCount64();
        if (run("hang").value("ok", true) || GetTickCount64() - start > 2000) throw std::runtime_error("worker deadline failed");
        if (run("flood").value("ok", true)) throw std::runtime_error("worker output bound failed");
        std::puts("ccreator process: 6 checks passed"); return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
