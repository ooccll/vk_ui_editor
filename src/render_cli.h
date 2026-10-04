#pragma once
// render_cli.h — prefab_render 公共定义
//
// 复用 prefab_tool 的 Args 解析、UTF-8 文件读写与保真 JSON 序列化（dumpPrefab）：
// 通过 build.cmd 的 -I..\prefab_tool -I..\prefab_tool\src 引用单一实现，
// 并链接 ..\prefab_tool\src\util.cpp 与 ..\prefab_tool\src\prefab_model.cpp。
#include "prefab_cli.h"

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// ---------------- 子命令（返回进程退出码）----------------
int cmdState(const Args& a);
int cmdCompare(const Args& a);
int cmdBatch(const Args& a);
int cmdRender(const Args& a);
int cmdRenderSfx(const Args& a);
int cmdIncrSelftest(const Args& a);
int cmdQuery(const Args& a);
int cmdSearch(const Args& a);
int cmdResolve(const Args& a);
int cmdLua(const Args& a);
int cmdDynamic(const Args& a);
int cmdRuns(const Args& a);
int cmdSig(const Args& a);
int cmdManifest(const Args& a);
int cmdFontInfo(const Args& a);
int cmdExport(const Args& a);
int cmdNodeExport(const Args& a);
int cmdClipboard(const Args& a);
int cmdOcr(const Args& a);
int cmdImSearch(const Args& a);