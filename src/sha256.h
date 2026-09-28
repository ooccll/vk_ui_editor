#pragma once
// sha256.h — 输入文件身份哈希（标准 SHA-256，用于"查询后文件是否变化"）
#include "render_cli.h"

#include <string>

namespace pr {

// 字节流的 SHA-256 十六进制小写表示
std::string sha256Hex(const std::string& data);

// 按宽字符路径读取文件并求哈希；失败返回 false 并写 err
bool fileSha256Hex(const fs::path& path, std::string& hex, std::string& err);

} // namespace pr