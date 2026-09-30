#pragma once
// index_binary.h — PBIX v1：C++ 原生紧凑索引容器
//
// 逻辑模型与 schema v9 的 JSON 索引完全一致（同一批 item 字段），但存储方式针对
// C++ 读取重新设计：
//   * 字符串池化去重——sprite 别名在全库被重复存了几十上百遍，池化后只留一份；
//   * item 定长记录——结构指纹的长键名折叠成定长数值，去掉 JSON 的键名/引号/缩进；
//   * sprite 引用全局字典化——每引用只留四个整数下标。
// 读取走内存映射，并提供只读少数字段的轻量访问器（目录视图无需物化整份索引）。
//
// 本文件只负责「格式」：写入、读回、以及轻量访问。打分逻辑仍消费 readBinaryIndex
// 物化出的 schema v9 JSON，两者严格分离，保证移植前后评分语义不变。
#include "json_util.h"

namespace pr {

// PBIX 不设版本号：写入端与读取端始终同源发布，格式一旦变化就直接改，不保留旧数据兼容。
// 文件类型靠开头的 magic "PBIX" 判别（这是类型标记，不是版本）。
// 结构合法性由记录长度、各段偏移范围等运行时检查兜底，读不出就是结构不对，而不是版本不对。

// 增量重建用的外部输入签名：这两张表变了，所有条目的 sprite_refs / tab_descs 都可能失效
struct AuxSignatures {
    uint64_t metaSigHash = 0;   // 图集 *.plist.meta 的 (路径, mtime) 集合哈希；0 表示未扫描
    uint64_t tabHash = 0;       // MUI Tab 描述表内容哈希；0 表示无 Tab 表
};

// 写出二进制索引；index 需为 schema v9 形状的 JSON 对象。
// srcSizes 为每条 item 的 prefab 源文件字节数（与 items 同序，可空），只供增量重建做变化比对，
// 不进入 schema（导回 JSON 时不出现该字段）。
bool writeBinaryIndex(const fs::path& path, const ordered_json& index, const AuxSignatures& aux,
                      const std::vector<uint32_t>& srcSizes, std::string& err);

// 按 magic 嗅探是否为 PBIX（文件不存在/读取失败返回 false）
bool isBinaryIndex(const fs::path& path);

// 读回 schema v9 形状的 JSON（与 loadSearchIndex 读 JSON 的结果同构）
bool readBinaryIndex(const fs::path& path, ordered_json& out, std::string& err);

// 轻量只读视图：映射文件后按需读取少量字段，不物化 JSON。
// 目录列表只需要 rel_path / tab_descs，用它可以避免为了几十 KB 的描述去解析整份索引。
class BinaryIndex {
public:
    BinaryIndex() = default;
    ~BinaryIndex();
    BinaryIndex(const BinaryIndex&) = delete;
    BinaryIndex& operator=(const BinaryIndex&) = delete;

    bool open(const fs::path& path, std::string& err);
    void close();

    bool ok() const { return data_ != nullptr && headerOk_; }
    size_t itemCount() const { return itemCount_; }
    std::string_view prefabRoot() const { return prefabRoot_; }
    // 映射区的原始字节（供同模块的解码函数使用）
    const uint8_t* bytes() const { return data_; }
    size_t byteSize() const { return size_; }
    // 增量重建用：外部输入签名
    AuxSignatures aux() const;
    // 增量重建用：逐条读取少量字段（不物化整份 JSON）
    std::string_view relPath(size_t i) const;
    double mtime(size_t i) const;
    // prefab 源文件字节数（增量重建的变化比对用；0 表示未知）
    uint32_t srcSize(size_t i) const;
    std::string_view generatedAt() const;
    // 增量重建用：物化单条 item 为 schema v9 形状的 JSON（未变条目直接搬过来）
    bool itemJson(size_t i, ordered_json& out) const;
    // 该条目的 tab_descs（描述），已按 JSON 数组顺序返回视图
    std::vector<std::string_view> tabDescs(size_t i) const;

private:
    const uint8_t* data_ = nullptr;   // 映射基址（或回退时的堆缓冲）
    size_t size_ = 0;
    std::string fallback_;            // 非 Windows：整文件读入堆
    void* fileHandle_ = nullptr;
    void* mapHandle_ = nullptr;
    bool headerOk_ = false;
    uint32_t itemCount_ = 0;
    uint32_t itemRecordSize_ = 0;
    uint32_t itemsOff_ = 0;
    std::string_view prefabRoot_;
};

} // namespace pr