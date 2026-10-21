#include "ai_progress.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
int main() {
    int checks = 0;
    auto check = [&](bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); };
    try {
        AiProgressState p; check(p.elapsed(999999) == 0 && !p.view(999999).stalled, "idle has no elapsed turn or stall warning");
        p.start("one", 1000, false); p.document("a", "A.prefab", "project/A.prefab");
        check(p.phase == ProgressPhase::Connecting && p.elapsed(6000) == 5000, "cold connection and wall time");
        check(p.accepts("one") && !p.accepts("old"), "turn identity");
        p.sessionPhase("connecting", 5000); check(p.lastActivityAt == 1000, "repeated phase is not new activity");
        p.sessionPhase("waiting_ai", 6000); check(p.phase == ProgressPhase::WaitingAi, "prompt sent");
        p.text("\n ", 8000); check(p.lastActivityAt == 6000, "whitespace is not activity");
        p.text("hello", 9000); p.sessionPhase("waiting_ai", 10000);
        check(p.phase == ProgressPhase::Replying && p.lastActivityAt == 9000, "late prompt event cannot hide streaming");
        p.advisoryTool("prefab_get_tree", "running", "读取节点树", 11000);
        check(p.phase == ProgressPhase::ReadingDocument, "CLI tool before host");
        p.advisoryTool("prefab_get_tree", "completed", "读取节点树", 12000);
        check(p.phase == ProgressPhase::WaitingAi, "CLI tool completed");
        p.beginTool("r1", "prefab_search_resources", "查找现有资源", 13000);
        p.document("b", "sub/B.prefab", "project/sub/B.prefab"); p.loading("等待目录扫描", 14000);
        check(p.view(15000).document == "当前文档：sub/B.prefab", "current tool document");
        p.beginTool("r1", "prefab_search_resources", "查找现有资源", 30000); p.loading("等待目录扫描", 40000);
        check(p.lastActivityAt == 14000, "polling does not renew activity");
        check(!p.view(43000).stalled && p.view(44000).stalled, "30 second inactivity threshold");
        p.text("加载期间的说明", 44500);
        check(p.phase == ProgressPhase::ReadingResources && p.lastActivityAt == 44500, "text records activity without replacing host phase");
        p.loading("资源索引已就绪", 45000); check(!p.view(45000).stalled, "real loading progress resumes");
        p.endTool("查找现有资源", true, 46000);
        check(p.view(46000).document == "最近处理：sub/B.prefab" && p.phase == ProgressPhase::WaitingAi, "host completed exits tool state");
        p.advisoryTool("prefab_search_resources", "running", "查找现有资源", 47000);
        check(p.phase == ProgressPhase::WaitingAi && p.lastActivityAt == 46000, "late CLI start ignored after host receipt");
        p.sessionPhase("connecting", 47500);
        check(p.phase == ProgressPhase::WaitingAi && p.lastActivityAt == 46000, "queued connection event cannot rewind host progress");
        p.humanWait(true, false, 48000); p.humanWait(true, false, 58000);
        p.text("late", 60000); p.sessionPhase("connecting", 61000);
        check(p.phase == ProgressPhase::WaitingAnswer && p.waitingSince == 48000, "human wait has priority and stable start");
        check(p.elapsed(78000) == 77000 && p.totalWait(78000) == 30000, "wall time includes human wait");
        check(!p.view(100000).stalled && p.view(78000).activity.find("累计等待 00:30") != std::string::npos, "human wait presentation without stall");
        p.humanWait(false, true, 80000); check(p.waitingSince == 48000, "overlapping human wait not double counted");
        p.humanWait(false, false, 83000, "已收到回答");
        check(p.totalWait(90000) == 35000 && p.phase == ProgressPhase::WaitingAi, "first answer accumulates wait");
        p.humanWait(true, false, 100000); p.stopping(110000);
        check(p.totalWait(120000) == 45000 && p.phase == ProgressPhase::Stopping, "cancel settles second wait");
        p.beginTool("late", "prefab_apply_operations", "修改", 120000); p.humanWait(true, false, 120000);
        check(p.phase == ProgressPhase::Stopping && !p.humanWaiting, "stop cannot be overwritten");
        p.finish(120000, false, true);
        check(p.elapsed(999999) == 119000 && p.totalWait(999999) == 45000 && !p.accepts("one"), "terminal time frozen");
        p.start("two", 200000, true); check(p.humanWaitMs == 0 && !p.hostSeen && p.phase == ProgressPhase::WaitingAi, "next turn resets state");
        p.beginTool("edit", "prefab_apply_operations", "修改", 201000); p.endTool("修改", false, 201001);
        check(p.lastActivity == "修改失败" && p.phase == ProgressPhase::WaitingAi, "quick failed tool ends immediately");
        p.finishing(202000); p.sessionPhase("reconnecting", 203000); p.text("late", 204000);
        check(p.phase == ProgressPhase::Finishing && p.lastActivityAt == 202000, "finishing is protected");
        p.finish(205000, true, false); check(p.phase == ProgressPhase::Completed, "success terminal");
        check(progressDuration(0) == "00:00" && progressDuration(3599999) == "59:59" && progressDuration(3600000) == "01:00:00", "time formatting");
        check(progressToolPhase("prefab_wait_document") == ProgressPhase::LoadingDocument && progressToolPhase("prefab_apply_operations") == ProgressPhase::Editing, "tool stages");
        std::cout << "AI progress: " << checks << " checks passed\n";
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
