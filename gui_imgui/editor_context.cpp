#include "editor_context.h"
namespace editor {
void BackgroundJobs::launch(std::function<void()> work) {
    reap();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([done, work = std::move(work)] {
        work();
        done->store(true);
    });
    threads.push_back({std::move(thread), std::move(done)});
}

void BackgroundJobs::reap() {
    for (auto it = threads.begin(); it != threads.end();) {
        if (!it->done->load()) { ++it; continue; }
        it->thread.join();
        it = threads.erase(it);
    }
}

void BackgroundJobs::finish() {
    for (auto& worker : threads) if (worker.thread.joinable()) worker.thread.join();
    threads.clear();
    if (ccreator.pending.valid()) ccreator.pending.wait();
}
BackgroundJobs::~BackgroundJobs() { finish(); }
}
