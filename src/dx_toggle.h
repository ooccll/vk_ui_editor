#pragma once

#include "json_util.h"

namespace pr {

enum class DxToggleInteraction { Normal, Hover, Pressed, Disabled };

struct DxTogglePreview {
    int nodeId = -1;
    bool checked = false;
    DxToggleInteraction interaction = DxToggleInteraction::Normal;
};

inline bool dxToggleChecked(const ordered_json& toggle) {
    const auto& checked = firstNonNull(toggle, "_N$isChecked", "isChecked");
    return checked.is_null() || truthy(checked);
}

inline DxTogglePreview effectiveDxToggleState(const ordered_json& toggle, int nodeId,
                                               const DxTogglePreview* preview) {
    if (preview && preview->nodeId == nodeId) return *preview;
    const auto& interactable = firstNonNull(toggle, "_N$interactable", "interactable");
    return {nodeId, dxToggleChecked(toggle),
        !interactable.is_null() && !truthy(interactable) ? DxToggleInteraction::Disabled : DxToggleInteraction::Normal};
}

} // namespace pr
