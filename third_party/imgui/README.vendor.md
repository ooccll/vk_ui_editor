# third_party/imgui — Dear ImGui（vendored）

- 来源：https://github.com/ocornut/imgui
- 版本：tag `v1.92.9-docking`（下载 zip 的 sha256 前缀 `e669b6e964f1ed11`）
- 许可：MIT（见 `LICENSE.txt`，Copyright (c) 2014-2026 Omar Cornut）

只保留构建所需文件：核心 4 个 cpp + 头 + imstb_*，以及 `backends/imgui_impl_win32.*`
与 `backends/imgui_impl_dx11.*`，以及 `misc/freetype/imgui_freetype.h/.cpp`（同一 tag，
用于系统 Emoji 彩色字形）。未包含 `imgui_demo.cpp`、其余 `misc/`、`examples/`、`docs/`。

FreeType 加载器原始文件 SHA256：
- `imgui_freetype.h`：`f290a0d40662b70987f510652d391aca12e436235eb51152e55aeb9f7d3f45d9`
- `imgui_freetype.cpp`：`6fbaadf01384465d8f520f8b2f3016e2ebd0e56b40f8e2e24b0f6ed7f343a910`

升级方式：重新下载目标 tag，按同样清单覆盖，并更新本文件的版本与 sha256。
