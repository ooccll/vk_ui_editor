#pragma once
// sha1.h — SHA-1（对应 slice_exporter 去重签名用的 hashlib.sha1）
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pr {

// 任意字节流的 SHA-1 十六进制小写摘要
std::string sha1Hex(const uint8_t* data, size_t length);
std::string sha1Hex(const std::string& data);

// 对应 slice_exporter._rgba_signature：sha1("{w}x{h}|" + RGBA 字节)
std::string rgbaSignatureHex(int width, int height, const std::vector<uint8_t>& rgba);

} // namespace pr