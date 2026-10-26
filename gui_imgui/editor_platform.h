#pragma once
#include "editor_types.h"
namespace editor {
bool aiImeComposing(Application& app);
bool aiImeEnterBlocked(Application& app);
void aiHandleImeMessage(Application& app, UINT message, WPARAM key = 0);

bool initD3D(Application& app, HWND hwnd);
void cleanupRenderTarget(Application& app);
std::string exeDir();
// 当前运行 exe 的最后修改时间，按本地时间格式化到分钟；读取失败返回空字符串。
std::string exeModifiedTime();
void openDirNative(const std::string& dir);
void runGame(WorkspaceState& st);
void openPrefabDirectory(WorkspaceState& st, const std::filesystem::path& source);
std::string pickFolderDialog(HWND owner, const std::string& initial);
std::vector<std::string> pickAiAttachmentFiles(HWND owner, const std::string& initial = {});
// 读取系统剪贴板中的位图/DIB，统一转为 RGBA8888；调用方负责在 GUI 线程使用。
bool captureClipboardImage(pr::Image& image, std::string& error);
PrefabSaveChoice pickPrefabSaveDialog(Application& app, HWND owner, const WorkspaceState& st,
                                      const std::string& defaultName = {},
                                      const std::string& initialDir = {},
                                      const std::wstring& title = L"保存预制文件");
void openOutputDir();

bool restartForAvailableUpdate();

void openDynamicWidgetNewInstance(Application& app, const WorkspaceState& st, const DynamicRow& row);
void updateWindowTitle(Application& app, const WorkspaceState& st);
LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
std::vector<std::string> wideArgsUtf8();
bool rejectSharedLibraryLaunch();
}
