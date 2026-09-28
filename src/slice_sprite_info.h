#pragma once
// slice_sprite_info.h — 精灵字段（对应 slice_exporter._collect_sprite_info）
#include "asset_index.h"
#include "prefab_cli.h"

namespace pr {

// _collect_sprite_info：cc.Sprite 组件数据 → manifest 的 sprite 块。
// _spriteFrame 缺失/无 __uuid__ 时返回 null（对应 Python 的 None）；
// 解析不到 SpriteFrame 时返回 {spriteFrameUuid, resolved:false}。
ordered_json collectSpriteInfo(const ordered_json& compData, const AssetIndex& index);

} // namespace pr