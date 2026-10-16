#include "editor_context.h"

#include <cstdio>

namespace {
int failures = 0;

void check(bool condition, const char* description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        ++failures;
    }
}

// Wait on the manager's completion publication, rather than assuming that a
// promise fulfilled inside work() means the enclosing worker has returned.
void waitForWorker(const std::shared_ptr<std::atomic<bool>>& done) {
    while (!done->load()) std::this_thread::yield();
}

void testOwnedResultState() {
    editor::BackgroundJobs jobs;
    std::promise<void> entered, release;
    const auto gate = release.get_future().share();
    auto state = jobs.rebuild;
    std::weak_ptr<editor::RebuildState> lifetime = state;
    std::promise<uint64_t> published;
    auto result = published.get_future();
    jobs.launch([state, gate, &entered, &published] {
        entered.set_value();
        gate.wait();
        state->ownerId = 42;
        state->generation = 7;
        published.set_value(state->ownerId * 100 + state->generation);
    });
    entered.get_future().wait();
    state.reset();
    jobs.rebuild.reset();
    check(!lifetime.expired(), "worker owns result state after owner releases it");
    release.set_value();
    jobs.finish();
    check(result.get() == 4207, "worker publishes to its captured result state");
    check(lifetime.expired(), "joining worker releases captured result state");
}

void testReapAndLaunchCleanup() {
    editor::BackgroundJobs jobs;
    std::promise<void> enteredFirst, enteredSecond, releaseFirst, releaseSecond;
    const auto firstGate = releaseFirst.get_future().share();
    const auto secondGate = releaseSecond.get_future().share();
    auto held = std::make_shared<int>(1);
    std::weak_ptr<int> firstLifetime = held;
    jobs.launch([held, firstGate, &enteredFirst] {
        enteredFirst.set_value();
        firstGate.wait();
    });
    held.reset();
    const auto firstDone = jobs.threads.front().done;
    jobs.launch([secondGate, &enteredSecond] {
        enteredSecond.set_value();
        secondGate.wait();
    });
    const auto secondDone = jobs.threads.back().done;
    enteredFirst.get_future().wait();
    enteredSecond.get_future().wait();
    jobs.reap();
    check(jobs.threads.size() == 2, "reap preserves blocked workers");

    releaseFirst.set_value();
    waitForWorker(firstDone);
    jobs.reap();
    check(jobs.threads.size() == 1 && jobs.threads.front().done == secondDone,
          "reap removes only the completed worker");
    check(firstLifetime.expired(), "reap joins and releases completed worker captures");

    releaseSecond.set_value();
    waitForWorker(secondDone);
    std::promise<void> enteredThird, releaseThird;
    const auto thirdGate = releaseThird.get_future().share();
    jobs.launch([thirdGate, &enteredThird] {
        enteredThird.set_value();
        thirdGate.wait();
    });
    enteredThird.get_future().wait();
    check(jobs.threads.size() == 1 && jobs.threads.front().done != secondDone,
          "launch reaps previously completed workers before adding another");
    releaseThird.set_value();
    jobs.finish();
    check(jobs.threads.empty(), "finish leaves no worker handles");
}

void testFinishWaitsForAllTasks() {
    editor::BackgroundJobs jobs;
    std::promise<void> workerEntered, exportEntered, releaseWorker, releaseExport;
    const auto workerGate = releaseWorker.get_future().share();
    const auto exportGate = releaseExport.get_future().share();
    std::atomic<bool> workerCompleted{false}, exportCompleted{false};
    jobs.launch([workerGate, &workerEntered, &workerCompleted] {
        workerEntered.set_value();
        workerGate.wait();
        workerCompleted.store(true);
    });
    const auto workerDone = jobs.threads.front().done;
    jobs.ccreator.pending = std::async(std::launch::async,
        [exportGate, &exportEntered, &exportCompleted] {
            exportEntered.set_value();
            exportGate.wait();
            exportCompleted.store(true);
            return ordered_json{{"ok", true}, {"binary_path", "test.ccreator"}};
        });
    workerEntered.get_future().wait();
    exportEntered.get_future().wait();

    std::promise<void> finishEntered;
    std::promise<bool> finished;
    auto finishedResult = finished.get_future();
    // No other thread touches the jobs container while finish() owns it.
    std::thread finisher([&] {
        finishEntered.set_value();
        jobs.finish();
        finished.set_value(workerCompleted.load() && exportCompleted.load());
    });
    finishEntered.get_future().wait();
    check(finishedResult.wait_for(std::chrono::seconds(0)) == std::future_status::timeout,
          "finish cannot return while tasks are blocked");
    releaseWorker.set_value();
    waitForWorker(workerDone);
    check(finishedResult.wait_for(std::chrono::seconds(0)) == std::future_status::timeout,
          "finish still waits for ccreator after workers complete");
    releaseExport.set_value();
    const bool allCompleted = finishedResult.get();
    finisher.join();
    check(allCompleted, "finish returns only after worker and ccreator completion");
    check(jobs.threads.empty(), "finish joins and removes all workers");
    check(jobs.ccreator.pending.valid(), "finish preserves ccreator result for polling");
    jobs.finish();
    check(jobs.ccreator.pending.get().value("ok", false), "ccreator result survives repeated finish");
    jobs.finish();
    jobs.reap();
    check(jobs.threads.empty(), "finish and reap are safe with no tasks or future");
}
}

int main() {
    testOwnedResultState();
    testReapAndLaunchCleanup();
    testFinishWaitsForAllTasks();
    if (failures) return 1;
    std::puts("PASS: background job ownership, reaping, shutdown and repeated finish");
    return 0;
}
