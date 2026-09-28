// sha1.cpp — 标准 SHA-1 实现（仅用于切片去重签名，非安全用途）
#include "sha1.h"

#include <cstdio>

namespace pr {
namespace {

inline uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void sha1Block(const uint8_t* block, uint32_t* h) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24)
               | (static_cast<uint32_t>(block[i * 4 + 1]) << 16)
               | (static_cast<uint32_t>(block[i * 4 + 2]) << 8)
               | static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        const uint32_t tmp = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = tmp;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

} // namespace

std::string sha1Hex(const uint8_t* data, size_t length) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    const uint64_t bitLen = static_cast<uint64_t>(length) * 8;

    size_t offset = 0;
    while (offset + 64 <= length) {
        sha1Block(data + offset, h);
        offset += 64;
    }

    uint8_t tail[128];
    const size_t rest = length - offset;
    for (size_t i = 0; i < rest; i++) tail[i] = data[offset + i];
    tail[rest] = 0x80;
    const size_t padded = (rest + 1 + 8 <= 64) ? 64 : 128;
    for (size_t i = rest + 1; i < padded - 8; i++) tail[i] = 0;
    for (int i = 0; i < 8; i++) {
        tail[padded - 1 - static_cast<size_t>(i)] = static_cast<uint8_t>((bitLen >> (8 * i)) & 0xFF);
    }
    sha1Block(tail, h);
    if (padded == 128) sha1Block(tail + 64, h);

    char out[41];
    std::snprintf(out, sizeof(out), "%08x%08x%08x%08x%08x", h[0], h[1], h[2], h[3], h[4]);
    return std::string(out);
}

std::string sha1Hex(const std::string& data) {
    return sha1Hex(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

std::string rgbaSignatureHex(int width, int height, const std::vector<uint8_t>& rgba) {
    std::string prefix = std::to_string(width) + "x" + std::to_string(height) + "|";
    std::vector<uint8_t> buffer;
    buffer.reserve(prefix.size() + rgba.size());
    buffer.insert(buffer.end(), prefix.begin(), prefix.end());
    buffer.insert(buffer.end(), rgba.begin(), rgba.end());
    return sha1Hex(buffer.data(), buffer.size());
}

} // namespace pr