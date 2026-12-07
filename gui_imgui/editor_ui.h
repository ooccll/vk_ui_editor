#pragma once
#include "editor_types.h"
namespace editor {
ID3D11ShaderResourceView* uploadUiTexture(Application& app, const pr::Image& image);
void drawUi(Application& app, WorkspaceState& st, bool& wantQuit);
}
