#include "prefab_edit.h"
#include "prefab_tree.h"
#include "cocos_clipboard.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>

using inspector::EditDocument;
namespace {
int checks = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
void checkDisplayOrder(const ordered_json& object, const std::vector<std::string>& expected, const char* message) {
    const auto before = object.dump();
    const auto fields = inspector::properties(object);
    size_t next = 0;
    for (const auto& p : fields) if (next < expected.size() && p.name == expected[next]) ++next;
    if (next != expected.size()) {
        std::fprintf(stderr, "Missing/out of order: %s; actual:", expected[next].c_str());
        for (const auto& p : fields) std::fprintf(stderr, " %s", p.name.c_str());
        std::fprintf(stderr, "\n");
    }
    check(next == expected.size(), message);
    check(object.dump() == before, "display sorting leaves property storage and JSON order unchanged");
}
ordered_json displayFixture(const std::string& type) {
    for (const auto& c : inspector::componentCatalog()) if (c.type == type) {
        auto object = c.defaults;
        object["__type__"] = type;
        return object;
    }
    throw std::runtime_error("Missing component fixture: " + type);
}
void displayOrderChecks() {
    auto label = displayFixture("cc.Label");
    label["unknownZ"] = 7; label["unknownA"] = 9;
    checkDisplayOrder(label, {"string", "horizontalAlign", "verticalAlign", "fontSize", "lineHeight", "spacingX",
        "overflow", "enableWrapText", "font", "fontFamily", "enableBold", "enableItalic", "enableUnderline",
        "underlineHeight", "cacheMode", "useSystemFont", "materials", "writingMode", "columnDirection",
        "verticalCharacterSpacing", "verticalColumnSpacing", "unknownZ", "unknownA"}, "Label follows Creator; extensions and unknowns stay at end");
    label["_N$string"] = label["_string"]; label.erase("_string");
    checkDisplayOrder(label, {"string", "fontSize", "materials", "writingMode", "unknownZ", "unknownA"}, "Label deprecated aliases do not change display order");
    checkDisplayOrder(nodeTemplate("Node", -1, 0), {"position", "rotation", "scale", "anchorPoint", "contentSize",
        "color", "opacity", "skewX", "skewY", "groupIndex"}, "Node Anchor precedes Size and Skew axes stay together");
    auto sprite = displayFixture("cc.Sprite"); sprite["_type"] = 3;
    checkDisplayOrder(sprite, {"spriteFrame", "type", "fillType", "fillCenter", "fillStart", "fillRange",
        "sizeMode", "trim", "materials"}, "Sprite follows actual custom Inspector, including filled properties");
    auto button = displayFixture("cc.Button");
    button["_normalMaterial"] = nullptr; button["_grayMaterial"] = nullptr;
    checkDisplayOrder(button, {"target", "interactable", "enableAutoGrayEffect", "normalMaterial", "grayMaterial",
        "transition", "normalColor", "pressedColor", "hoverColor", "disabledColor", "duration", "normalSprite",
        "pressedSprite", "hoverSprite", "disabledSprite", "zoomScale", "clickEvents"}, "Button custom materials and transition groups follow Creator");
    checkDisplayOrder(displayFixture("cc.Layout"), {"type", "resizeMode", "cellSize", "startAxis",
        "paddingLeft", "paddingRight", "paddingTop", "paddingBottom", "spacingX", "spacingY", "verticalDirection",
        "horizontalDirection", "affectedByScale"}, "Layout padding matches custom Inspector order");
    checkDisplayOrder(displayFixture("cc.LuaBind"), {"bFirstOnEnter", "scriptPath", "variables",
        "variablesTable", "constVariables", "animNode", "fadeInClips", "fadeOutClips"}, "LuaBind generated template groups match Creator");
    checkDisplayOrder(displayFixture("cc.Animation"), {"defaultClip", "_clips", "playOnLoad"},
        "Generic Inspector retains visible private properties in declaration position");
    checkDisplayOrder(displayFixture("cc.ScrollView"), {"content", "horizontal", "vertical", "inertia",
        "elastic", "bounceDuration", "showScrollBar", "barMarginFromBoundary", "barMarginForLength", "scrollEvents",
        "cancelInnerEvents", "bounceWhenNeeded", "whiteSwallowTouches"}, "ScrollView uses active generic Inspector");
    checkDisplayOrder(displayFixture("cc.PageView"), {"content", "sizeMode", "direction", "scrollThreshold",
        "autoPageTurningThreshold", "inertia", "elastic", "bounceDuration", "indicator", "pageTurningSpeed",
        "pageTurningEventTiming", "pageEvents", "cancelInnerEvents"}, "PageView custom order overrides ScrollView parent");
    checkDisplayOrder(displayFixture("cc.SkeletonAnimation"), {"defaultClip", "_clips", "playOnLoad", "model"},
        "Generic template expands inherited properties in place");
    checkDisplayOrder(displayFixture("cc.DistanceJoint"), {"connectedBody", "anchor", "connectedAnchor",
        "collideConnected", "distance", "frequency", "dampingRatio"}, "Joint custom prefix precedes generic fields");
    checkDisplayOrder(ordered_json{{"__type__", "unknown.Component"}, {"z", 1}, {"a", 2}}, {"z", "a"},
        "Unknown component retains its original field order");
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 5); root["_parent"] = nullptr;
    root["_children"] = ordered_json::array({mkRef(6)});
    root["_components"] = ordered_json::array({mkRef(2), mkRef(3), mkRef(4)});
    std::string error;
    auto label = componentTemplate("cc.Label", 1, error);
    label["_string"] = "Original"; label["_N$string"] = "Original";
    label["unknownData"] = ordered_json{{"keep", ordered_json::array({1, "value", nullptr})}};
    label["clickEvents"] = ordered_json::array({ordered_json{{"__type__", "cc.ClickEvent"}, {"target", mkRef(6)},
        {"component", "cc.Label"}, {"_componentId", "cc.Label"}, {"handler", "onClick"}, {"customEventData", ""}}});
    auto widget = componentTemplate("cc.Widget", 1, error);
    auto child = nodeTemplate("Hidden", 1, 7); child["_active"] = false;
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root, label, widget,
        ordered_json{{"__type__", "cc.LuaBind"}, {"node", mkRef(1)}, {"_enabled", true},
            {"scriptPath", "original.lua"}, {"variables", ordered_json::array()}, {"constVariables", ordered_json::array()},
            {"variablesTable", ordered_json::array()}}, prefabInfoTemplate(1, "root-info"), child, prefabInfoTemplate(1, "child-info")});
}
void backgroundBlurChecks(const fs::path& folder) {
    constexpr const char* key = "bBackgroundBlur";
    constexpr const char* path = "/bBackgroundBlur";
    const auto dx = folder / "project_hd";
    const auto vk = folder / "project";
    fs::create_directories(dx);
    fs::create_directories(vk);
    std::string error;
    check(writeFileBin(dx / "project.json", R"({"version":"2.4.9","ui_solution":"hd"})", error),
        "write DX project profile");

    auto legacy = fixture();
    const int spriteExtId = int(legacy.size());
    auto spriteExt = displayFixture("cc.SpriteExt");
    spriteExt["node"] = mkRef(6);
    legacy[6]["_components"].push_back(mkRef(spriteExtId));
    legacy.push_back(spriteExt);
    const auto original = dumpPrefab(legacy);
    const auto dxPrefab = dx / "legacy.prefab";
    check(writeFileBin(dxPrefab, original, error), "write legacy DX SpriteExt with no blur field");
    EditDocument doc;
    check(doc.load(dxPrefab).empty(), "open legacy DX SpriteExt");
    const auto fields = doc.listProperties(spriteExtId, inspector::PropertyList::Inspector);
    const std::vector<std::string> expected{"sync", "flippedX", "flippedY", key};
    std::vector<std::string> names;
    for (const auto& field : fields) names.push_back(field.name);
    check(names == expected, "DX Inspector displays background blur after both flips");
    const auto property = doc.describeProperty(spriteExtId, key);
    check(property.type == "Boolean" && inspector::storageKey(doc.doc.arr[spriteExtId], property) == key &&
        inspector::propertyValue(doc.doc.arr[spriteExtId], property) == false,
        "missing DX property displays its Boolean default and uses the Creator storage key");
    const auto revision = doc.revision;
    std::string unchanged;
    check(doc.set(spriteExtId, path, false).empty() && doc.save().empty() && doc.revision == revision &&
        doc.doc.arr == legacy && readFileBin(dxPrefab, unchanged, error) && unchanged == original,
        "showing or setting the legacy default does not rewrite the prefab");
    check(!doc.set(spriteExtId, path, 1).empty() && doc.revision == revision,
        "DX background blur rejects non-Boolean values");
    doc.clearDirty();
    check(doc.set(spriteExtId, path, true).empty() && doc.value(spriteExtId, path) == true &&
        doc.revision > revision && doc.dirtyNodeIds.count(6),
        "toggling background blur edits the SpriteExt and invalidates its preview node");
    check(doc.undo() && !doc.doc.arr[spriteExtId].contains(key) && doc.redo() && doc.value(spriteExtId, path) == true,
        "undo and redo restore missing and explicitly enabled values");
    check(doc.set(spriteExtId, path, false).empty() && !doc.doc.arr[spriteExtId].contains(key) && !doc.dirty(),
        "toggling off restores the absent field while the legacy prefab is the saved baseline");
    check(doc.set(spriteExtId, path, true).empty() && doc.save().empty() && doc.load(dxPrefab).empty() &&
        doc.value(spriteExtId, path) == true,
        "enabled value survives writing and reopening the DX prefab");
    check(doc.set(spriteExtId, path, false).empty() && doc.save().empty() && doc.load(dxPrefab).empty() &&
        doc.value(spriteExtId, path) == false,
        "turning a saved setting off writes an explicit false");

    // Older VK components and ones with an unknown copied DX key both keep the VK Inspector.
    legacy[spriteExtId][key] = true;
    const auto vkPrefab = vk / "legacy.prefab";
    check(writeFileBin(vkPrefab, dumpPrefab(legacy), error) && doc.load(vkPrefab).empty(), "open VK SpriteExt");
    const auto vkFields = doc.listProperties(spriteExtId);
    check(std::none_of(vkFields.begin(), vkFields.end(), [&](const auto& field) { return field.key == key; }) &&
        !doc.set(spriteExtId, path, false).empty() && doc.value(spriteExtId, path) == true,
        "VK hides and cannot edit the DX-specific field while preserving it as file data");

    for (const auto& project : {dx, vk}) {
        doc.createEmpty(project);
        check(doc.applyAtomic([](EditDocument& staged) { return staged.addComponent(1, "cc.Sprite"); }).empty(),
            "adding a Sprite to a blank prefab creates its SpriteExt dependency");
        const auto components = compIds(doc.doc.arr, 1);
        const auto& component = doc.doc.arr[components.front()];
        check(components.size() == 2 && inspector::objectType(component) == "cc.SpriteExt" &&
            (project == dx ? component.contains(key) && component[key] == false : !component.contains(key)),
            "only newly added DX SpriteExt instances serialize the default");
    }
}
void widgetSizeFollowChecks(const fs::path& folder) {
    constexpr const char* target = "/sizeAnchorTarget";
    constexpr const char* height = "/sizeAnchorHeight";
    constexpr const char* offset = "/sizeAnchorHeightOffset";
    const auto dx = folder / "project_hd";
    const auto vk = folder / "project";
    const auto dxFile = dx / "WidgetSize.prefab";
    const auto vkFile = vk / "WidgetSize.prefab";
    const auto data = fixture();
    constexpr int widget = 3;
    std::string error;
    EditDocument doc;
    check(writeFileBin(dxFile, dumpPrefab(data), error) && doc.load(dxFile).empty(), "load DX Widget with omitted size fields");
    check(doc.describeProperty(widget, "sizeAnchorTarget").type == "cc.Node" &&
          doc.describeProperty(widget, "sizeAnchorHeight").fallback == false &&
          doc.describeProperty(widget, "sizeAnchorHeightOffset").fallback == 0,
          "legacy Widget exposes Creator's typed size-follow defaults");
    auto detached = nodeTemplate("Detached", -1, 0);
    detached["_parent"] = nullptr;
    const int detachedId = int(doc.doc.arr.size());
    doc.doc.arr.push_back(detached);
    const auto before = doc.doc.arr;
    const auto revision = doc.revision;
    check(!doc.set(widget, target, mkRef(1)).empty() && !doc.set(widget, target, mkRef(2)).empty() &&
          !doc.set(widget, target, mkRef(detachedId)).empty() && !doc.set(widget, height, 1).empty() &&
          !doc.set(widget, offset, "20").empty() && doc.doc.arr == before && doc.revision == revision,
          "reject own node, component, disconnected node and invalid field types without editing the document");
    doc.doc.arr.erase(detachedId);
    check(doc.set(widget, target, mkRef(6)).empty() && doc.set(widget, height, true).empty() &&
          doc.set(widget, offset, -12.5).empty() && doc.undo() && doc.value(widget, offset).is_null() &&
          doc.redo() && doc.save().empty() && doc.load(dxFile).empty() &&
          doc.value(widget, target) == mkRef(6) && doc.value(widget, height) == true && doc.value(widget, offset) == -12.5,
          "negative fractional increment and valid child target survive editing, undo, redo and reload");
    auto saved = doc.doc.arr;
    check(writeFileBin(vkFile, dumpPrefab(saved), error) && doc.load(vkFile).empty() &&
          doc.describeProperty(widget, "sizeAnchorTarget").readOnly && !doc.set(widget, target, nullptr).empty() &&
          !doc.set(widget, height, false).empty() && doc.doc.arr == saved,
          "VK protects DX size fields while preserving serialized values");
    for (const auto& project : {dx, vk}) {
        doc.createEmpty(project);
        int id = -1;
        check(doc.addComponent(1, "cc.Widget", &id).empty() &&
              (project == dx ? doc.value(id, height) == false && doc.value(id, offset) == 0
                             : !doc.doc.arr[id].contains("sizeAnchorHeight")),
              "Widget creation adds size defaults in DX only");
    }
}

void buttonTargetDragChecks(const fs::path& folder) {
    constexpr const char* dragType = "cc.ButtonTargetDrag";
    EditDocument d;
    d.createEmpty(folder / "project_hd");
    const int root = rootId(d.doc.arr);
    const int handle = d.createNode(root).nodeId;
    const int target = d.createNode(root).nodeId;
    const int toggle = d.createNode(root).nodeId;
    check(!d.canAddComponent(handle, dragType).empty(), "target drag requires an existing ordinary Button");
    check(d.addComponent(toggle, "cc.Toggle").empty() && !d.canAddComponent(toggle, dragType).empty(),
          "Toggle is ineligible for target drag");
    int button = -1, extension = -1, drag = -1;
    check(d.addComponent(handle, "cc.Button", &button).empty() &&
          d.addComponent(handle, "cc.ButtonExt", &extension).empty(), "add ordinary Button with its extension");
    check(d.describeProperty(extension, "freedrag").key == "_freedrag" && d.value(extension, "/_freedrag") == false,
          "new DX ButtonExt uses the engine's private free-drag key");
    check(d.set(extension, "/freedrag", true).empty(), "enable free drag");
    const auto beforeDrag = d.doc.arr;
    check(d.addComponent(handle, dragType, &drag).empty() && d.value(drag, "/_enabled") == true &&
          d.value(drag, "/dragTarget").is_null() && d.value(extension, "/_freedrag") == false,
          "adding target drag defaults to the Prefab root and turns off free drag");
    check(!d.canAddComponent(handle, dragType).empty(), "cannot attach target drag twice");
    const auto afterDrag = d.doc.arr;
    check(d.undo() && d.doc.arr == beforeDrag && d.redo() && d.doc.arr == afterDrag,
          "undo and redo attaching target drag atomically restores the other mode");
    check(d.describeProperty(drag, "dragTarget").type == "cc.Node", "drag target uses the node picker");
    check(d.set(drag, "/dragTarget", mkRef(target)).empty() && d.value(drag, "/dragTarget") == mkRef(target) &&
          !d.set(drag, "/dragTarget", mkRef(button)).empty(), "drag target accepts only node references");
    const int detached = int(d.doc.arr.size());
    d.doc.arr.push_back(nodeTemplate("Detached", -1, 0));
    check(!d.set(drag, "/dragTarget", mkRef(detached)).empty(), "drag target must belong to the current Prefab");
    d.doc.arr.erase(detached);
    check(d.set(extension, "/_freedrag", true).empty() && d.value(drag, "/_enabled") == false,
          "enabling free drag disables target drag");
    d.doc.arr[extension].erase("_freedrag");
    d.doc.arr[extension]["freedrag"] = true;
    check(d.set(drag, "/_enabled", true).empty() && d.value(extension, "/freedrag") == false,
          "enabling target drag disables legacy free drag storage");
    check(d.addComponent(target, "cc.Button").empty(), "add Button on the paste destination");
    inspector::ComponentSnapshot snapshot;
    check(d.copyComponent(handle, drag, snapshot).empty(), "copy target drag with its node reference");
    const auto pasted = d.pasteComponents(target, {snapshot});
    check(pasted.error.empty() && pasted.items.size() == 1 && pasted.items.front().error.empty() &&
          d.value(pasted.items.front().targetId, "/dragTarget") == mkRef(target),
          "component paste retains the same-Prefab node reference");
    const int emptyHost = d.createNode(root).nodeId;
    for (const int ineligible : {emptyHost, toggle}) {
        const auto before = d.doc.arr;
        const auto rejected = d.pasteComponents(ineligible, {snapshot});
        check(rejected.items.size() == 1 && !rejected.items.front().error.empty() && d.doc.arr == before,
              "pasting drag alone does not create a Button on an ineligible node");
    }
    inspector::ComponentSnapshot copiedButton;
    check(d.copyComponent(handle, button, copiedButton).empty(), "copy the Button for a batch paste");
    const std::vector<inspector::ComponentSnapshot> selections[] = {{snapshot, copiedButton}, {copiedButton, snapshot}};
    for (const auto& selection : selections) {
        const int destination = d.createNode(root).nodeId;
        const auto batch = d.pasteComponents(destination, selection);
        const auto components = compIds(d.doc.arr, destination);
        check(batch.error.empty() && batch.items.size() == 2 && batch.items[0].error.empty() && batch.items[1].error.empty() &&
              batch.items[0].type == selection[0].type && batch.items[1].type == selection[1].type &&
              components.size() == 2 && inspector::objectType(d.doc.arr[components[0]]) == "cc.Button" &&
              inspector::objectType(d.doc.arr[components[1]]) == dragType &&
              d.value(components[1], "/dragTarget") == mkRef(target),
              "batch paste supports both selection orders and assigns Button before drag");
    }
    check(d.set(drag, "/dragTarget", nullptr).empty() && d.value(drag, "/dragTarget").is_null(),
          "clearing the target restores default root dragging");

    d.createEmpty(folder / "project");
    check(d.addComponent(1, "cc.Button").empty() && !d.addComponent(1, dragType).empty(),
          "VK cannot add target drag");
}
void editorPrefabNoteChecks(const fs::path& folder) {
    constexpr auto noteType = "cc.NodeLoadPrefab-EditorOnly";
    EditDocument doc;
    doc.createEmpty(folder / "project_hd");
    const int root = rootId(doc.doc.arr);
    const int child = doc.createNode(root).nodeId;
    int note = -1, sprite = -1, alpha = -1, childNote = -1;
    check(doc.addComponent(root, noteType, &note).empty() && doc.doc.arr[note].at("_objFlags") == 16 &&
          doc.value(note, "/prefabPath") == "" && doc.value(note, "/iniSource") == "",
          "DX creates an empty editor-only prefab annotation with an optional INI source");
    check(doc.addComponent(root, "cc.Sprite", &sprite).empty(), "add Sprite after the editor-only note");
    const auto renderers = compIds(doc.doc.arr, root);
    check(renderers.size() == 3 && inspector::objectType(doc.doc.arr[renderers[0]]) == "cc.SpriteExt" &&
          renderers[1] == sprite && renderers[2] == note, "adding a renderer preserves dependency order and keeps the note last");
    check(doc.addComponent(root, "cc.FollowGlobalUIAlpha", &alpha).empty() &&
          doc.value(alpha, "/_enabled") == true && !doc.canAddComponent(root, "cc.FollowGlobalUIAlpha").empty() &&
          !doc.canAddComponent(root, noteType).empty(), "DX marker components are unique and alpha starts enabled");
    inspector::ComponentSnapshot spriteCopy, noteCopy;
    check(doc.copyComponent(root, sprite, spriteCopy).empty() && doc.copyComponent(root, note, noteCopy).empty() &&
          doc.addComponent(child, noteType, &childNote).empty(), "prepare editor-only note paste destination");
    const auto paste = doc.pasteComponents(child, {spriteCopy});
    const auto pasted = compIds(doc.doc.arr, child);
    check(paste.error.empty() && paste.items.at(0).error.empty() && pasted.size() == 3 &&
          pasted[1] == paste.items.at(0).targetId && pasted[2] == childNote,
          "pasting a renderer after the note preserves nested Creator export order");

    auto legacy = doc.doc.arr;
    legacy[childNote]["prefabPath"] = "Prefab/目标.prefab";
    legacy[childNote].erase("iniSource");
    const auto legacyFile = folder / "project_hd" / "LegacyPrefabNote.prefab";
    std::string error;
    check(writeFileBin(legacyFile, dumpPrefab(legacy), error) && doc.load(legacyFile).empty(),
          "open a DX prefab annotation saved before the INI source field was added");
    const auto fields = doc.listProperties(childNote, inspector::PropertyList::Inspector);
    const auto sourceField = std::find_if(fields.begin(), fields.end(), [](const auto& field) {
        return field.key == "iniSource";
    });
    check(sourceField != fields.end() && sourceField->label == "INI来源" && sourceField->type == "String" &&
          sourceField->tooltip.find("ui/Config/Default/xxx.ini#SectionName") != std::string::npos &&
          inspector::propertyValue(doc.doc.arr[childNote], *sourceField) == "" && !doc.dirty(),
          "legacy DX annotation displays the empty INI source with format help and stays clean");
    const auto iniSource = "ui/Config/Default/示例.ini#动态节点";
    check(doc.set(childNote, "/iniSource", iniSource).empty() && doc.value(childNote, "/iniSource") == iniSource &&
          doc.undo() && doc.doc.arr == legacy && doc.redo(), "edit, undo and redo the INI source independently");
    check(doc.save().empty() && doc.load(legacyFile).empty() && doc.value(childNote, "/iniSource") == iniSource &&
          doc.value(childNote, "/prefabPath") == legacy[childNote]["prefabPath"],
          "the authored INI source survives saving and reopening without changing the prefab path");
    check(doc.set(childNote, "/iniSource", "").empty() && doc.save().empty() && doc.load(legacyFile).empty() &&
          doc.value(childNote, "/iniSource") == "", "clearing the saved INI source leaves an empty annotation");

    EditDocument vk;
    vk.createEmpty(folder / "project");
    const auto rejected = vk.pasteComponents(rootId(vk.doc.arr), {noteCopy});
    check(!rejected.items.at(0).error.empty() && compIds(vk.doc.arr, rootId(vk.doc.arr)).empty(),
          "a copied DX note cannot be inserted into VK");
}
void canvasCreationChecks(const fs::path& folder) {
    const auto project = folder / "canvas-project";
    const auto assets = project / "assets" / "Views";
    fs::create_directories(assets);
    fs::create_directories(project / "settings");
    std::string error;
    check(writeFileBin(project / "settings" / "project.json",
        R"({"design-resolution-width":1280,"design-resolution-height":720,"fit-width":true,"fit-height":false})",
        error), "write Canvas project profile");
    EditDocument d;
    d.createEmpty(assets);
    const auto before = d.doc.arr;
    int canvas = -1;
    check(d.applyAtomic([&](EditDocument& staged) { return staged.addComponent(1, "cc.Canvas", &canvas); }).empty(),
          "create Canvas in an untitled project's atomic edit");
    const auto ids = compIds(d.doc.arr, 1);
    check(ids.size() == 2 && ids.front() == canvas && inspector::objectType(d.doc.arr[ids.back()]) == "cc.Widget",
          "Canvas precedes its new Widget and retains its own ID");
    const ordered_json size = {{"__type__", "cc.Size"}, {"width", 1280}, {"height", 720}};
    const auto& comp = d.doc.arr[canvas];
    check(comp["_designResolution"] == size && comp["_fitWidth"] == true && comp["_fitHeight"] == false,
          "Canvas uses this workspace's project preferences");
    const auto& widget = d.doc.arr[ids.back()];
    check(widget["_alignFlags"] == 45 && widget["_originalWidth"] == 1280 && widget["_originalHeight"] == 720,
          "Widget stretches on both axes and remembers the original active Canvas dimensions");
    const auto& root = d.doc.arr[1];
    check(root["_contentSize"] == size && root["_trs"]["array"][0] == 640 && root["_trs"]["array"][1] == 360,
          "the primary Canvas sizes and centers its node");
    const auto after = d.doc.arr;
    check(d.undo() && d.doc.arr == before && d.redo() && d.doc.arr == after, "undo and redo Canvas initialization atomically");
    auto file = assets / "Canvas.prefab";
    check(d.saveAs(file, true).empty() && d.load(file).empty() && d.doc.arr == after, "Canvas preferences and Widget survive reload");

    auto existing = before;
    existing[1]["_active"] = false;
    existing[1]["_contentSize"]["width"] = 222; existing[1]["_contentSize"]["height"] = 132;
    existing[1]["_trs"]["array"][2] = 3;
    auto oldWidget = componentTemplate("cc.Widget", 1, error);
    oldWidget["_alignFlags"] = 18; oldWidget["_left"] = 3; oldWidget["_top"] = 17;
    oldWidget["_enabled"] = false; oldWidget["_isAbsLeft"] = false; oldWidget["alignMode"] = 0;
    oldWidget["_horizontalCenter"] = 8; oldWidget["_verticalCenter"] = 9;
    const int widgetId = int(existing.size());
    existing[1]["_components"].push_back(mkRef(widgetId));
    existing.push_back(oldWidget);
    check(writeFileBin(file, dumpPrefab(existing), error) && d.load(file).empty() &&
          d.addComponent(1, "cc.Canvas", &canvas).empty(), "add inactive Canvas to a saved prefab with an existing Widget");
    auto expectedWidget = oldWidget;
    expectedWidget["_alignFlags"] = 45; expectedWidget["_originalWidth"] = 222; expectedWidget["_originalHeight"] = 132;
    expectedWidget["_top"] = 0; expectedWidget["_left"] = 0;
    check(compIds(d.doc.arr, 1) == std::vector<int>({widgetId, canvas}) && d.doc.arr[widgetId] == expectedWidget,
          "reuse original Widget, preserving its other options");
    check(d.doc.arr[canvas]["_designResolution"] == size && d.doc.arr[1]["_contentSize"] == existing[1]["_contentSize"] &&
          d.doc.arr[1]["_trs"] == existing[1]["_trs"], "inactive Canvas takes preferences before changing node geometry");
    check(d.set(1, "/_active", true).empty() && d.doc.arr[1]["_contentSize"] == size &&
          d.doc.arr[1]["_trs"]["array"][2] == 3, "first activation resizes Canvas and preserves Z position");
    existing[widgetId]["__type__"] = "cc.StudioWidget";
    check(writeFileBin(file, dumpPrefab(existing), error) && d.load(file).empty() &&
          d.addComponent(1, "cc.Canvas", &canvas).empty() && compIds(d.doc.arr, 1).size() == 2 &&
          d.doc.arr[widgetId]["__type__"] == "cc.StudioWidget" && d.doc.arr[widgetId]["_alignFlags"] == 45,
          "Canvas recognizes an existing Widget subclass");

    d.createEmpty(assets);
    const int branch = d.createNode(1).nodeId;
    const int first = d.createNode(branch).nodeId, second = d.createNode(branch).nodeId;
    const int outside = d.createNode(1).nodeId;
    int firstCanvas = -1;
    check(d.set(branch, "/_active", false).empty() && d.addComponent(second, "cc.Canvas").empty() &&
          d.addComponent(first, "cc.Canvas", &firstCanvas).empty() && d.set(branch, "/_active", true).empty() &&
          d.doc.arr[first]["_contentSize"] == size && d.doc.arr[second]["_contentSize"]["width"] == 0,
          "simultaneous canvas preloads pick the first child in hierarchy order");
    check(d.set(branch, "/_active", false).empty() && d.addComponent(outside, "cc.Canvas").empty() &&
          d.doc.arr[outside]["_contentSize"]["width"] == 0, "a hidden primary still owns the Canvas singleton");
    check(d.removeComponent(first, firstCanvas).error.empty() && d.undo(), "undo destruction restores the primary Canvas");
    const int last = d.createNode(1).nodeId;
    check(d.addComponent(last, "cc.Canvas").empty() && d.doc.arr[last]["_contentSize"]["width"] == 0,
          "restored primary wins over newly added canvases");
    check(d.removeComponent(first, firstCanvas).error.empty(), "remove primary while secondary canvases remain");
    const int next = d.createNode(1).nodeId;
    check(d.addComponent(next, "cc.Canvas").empty() && d.doc.arr[next]["_contentSize"] == size,
          "after primary destruction the next first preload claims the singleton");
}

void validationChecks(const fs::path& path) {
    EditDocument d;
    check(d.load(path).empty(), "load validation fixture");
    const auto original = d.doc.arr;
    int notifications = 0;
    d.onEdited = [&](const EditDocument&) { ++notifications; };
    check(d.set(1, "/_name", "Validation baseline").empty(), "establish existing undo history");
    const auto baseline = d.doc.arr;
    const ordered_json size{{"__type__", "cc.Size"}, {"width", 320}, {"height", 180}};
    check(d.setProperty(1, inspector::propertyFor(d.doc.arr[1], "contentSize"), size).empty(), "valid whole Size through inspector API");
    const auto resized = d.doc.arr;
    check(d.undo() && d.doc.arr == baseline && d.canUndo() && d.canRedo(), "establish undo and redo before rejected edits");
    d.clearDirty();
    const auto revision = d.revision;
    const auto notificationCount = notifications;
    const auto activeChanges = d.activeChanges;
    const auto removedObjects = d.removedObjects;
    auto rejected = [&](const std::string& error) {
        check(!error.empty(), "invalid property value must be rejected");
        check(d.doc.arr == baseline && d.revision == revision && notifications == notificationCount,
              "rejected edit leaves document, revision and notifications unchanged");
        check(d.canUndo() && d.canRedo() && d.dirty() && d.saved == original,
              "rejected edit preserves undo, redo and saved baseline");
        check(!d.dirtyAll && d.dirtyNodeIds.empty() && d.activeChanges == activeChanges && d.removedObjects == removedObjects,
              "rejected edit leaves preview invalidation state unchanged");
    };
    auto rejectBoth = [&](int id, const std::string& name, const std::string& pointer, const ordered_json& value) {
        rejected(d.set(id, pointer, value));
        rejected(d.setProperty(id, inspector::propertyFor(d.doc.arr[id], name), value));
    };
    rejectBoth(1, "contentSize", "/_contentSize", {{"width", "bad number"}, {"height", 50}});
    rejectBoth(1, "contentSize", "/_contentSize", {{"width", 50}});
    rejectBoth(1, "anchorPoint", "/_anchorPoint", {{"x", false}, {"y", 0.5}});
    rejectBoth(1, "color", "/_color", {{"r", 255}, {"g", "green"}, {"b", 255}, {"a", 255}});
    rejectBoth(1, "color", "/_color", {{"r", 256}, {"g", 0}, {"b", 0}, {"a", 255}});
    rejected(d.set(1, "/contentSize/width", "bad number"));
    rejected(d.set(1, "/anchorPoint/x", "bad number"));
    rejected(d.set(1, "/color/a", false));
    rejectBoth(2, "overflow", "/_overflow", 999);
    rejected(d.set(2, "/overflow", 999));
    rejected(d.set(2, "/_N$overflow", 999));
    rejectBoth(4, "variables", "/variables", 42);
    rejectBoth(4, "variables", "/variables", ordered_json::array({mkRef(1)}));
    rejectBoth(4, "variables", "/variables", ordered_json::array({mkRef(999999)}));
    rejected(d.resizeArray(4, "/variables", -1, "cc.LuaConstVariable"));
    check(d.doc.arr.size() == baseline.size(), "failed array insertion does not leave an orphan value object");
    rejectBoth(2, "string", "/_string", nullptr);
    check(d.redo() && d.doc.arr == resized, "rejected edits preserve the exact redo entry");
    check(d.undo() && d.doc.arr == baseline && d.undo() && d.doc.arr == original,
          "valid whole-property edit and earlier edits retain exact undo states");
    check(d.redo() && d.redo() && d.doc.arr == resized, "valid edits remain redoable after rejected writes");
}
void labelSerializationChecks(const fs::path& folder) {
    const auto path = folder / "legacy_label.prefab";
    auto legacy = fixture();
    legacy[2]["_string"] = "火锅可以食用了";
    legacy[2].erase("_N$string");
    const auto expectedText = legacy[2]["_string"];
    const auto expectedBytes = dumpPrefab(legacy);
    std::string error, disk;
    auto reset = [&](EditDocument& d) {
        check(writeFileBin(path, expectedBytes, error), "write isolated legacy Label fixture");
        check(d.load(path).empty(), "load legacy Label fixture");
    };
    EditDocument d;
    reset(d);
    int edits = 0;
    d.onEdited = [&](const EditDocument&) { ++edits; };
    const auto revision = d.revision;
    pr::PrefabTree preview;
    check(pr::parsePrefabTreeData(d.doc.arr, preview, error) &&
          preview.byIdx[1]->label()->json()["_string"] == expectedText, "legacy Label still previews its text");
    check(d.doc.arr == legacy && !d.dirty() && !d.canUndo() && edits == 0 &&
          readFileBin(path, disk, error) && disk == expectedBytes, "load and preview never repair source or mark it edited");
    auto expected = legacy;
    expected[2]["_N$string"] = expectedText;
    check(d.save().empty() && readFileBin(path, disk, error) && ordered_json::parse(disk) == expected,
          "explicit clean save adds Creator text field and preserves all other records and references");
    check(!d.dirty() && d.doc.arr == legacy && d.saved == legacy && d.sourceBytes == disk &&
          d.revision == revision && edits == 0 && !d.canUndo(), "save repairs output only without edit history or notifications");
    const auto savedTime = fs::last_write_time(path);
    check(d.save().empty() && fs::last_write_time(path) == savedTime,
          "second clean save is a no-op with updated external-change baseline");
    check(d.set(6, "/_name", "改名").empty() && d.save().empty(), "edit and save after repair uses updated source baseline");
    expected[6]["_name"] = "改名";
    check(readFileBin(path, disk, error) && ordered_json::parse(disk) == expected,
          "saving unrelated edit keeps repaired text and unknown fields");
    check(d.undo() && d.doc.arr == legacy && d.redo() && d.doc.arr[6]["_name"] == "改名",
          "save repair does not alter existing undo and redo snapshots");
    EditDocument reloaded;
    check(reloaded.load(path).empty() && reloaded.doc.arr[2]["_N$string"] == expectedText,
          "saved legacy text survives reload through Creator serialized key");

    reset(d);
    check(d.set(6, "/_name", "Other edit").empty() && d.save().empty(), "unrelated first edit also repairs legacy Label on save");
    check(readFileBin(path, disk, error) && ordered_json::parse(disk)[2] == expected[2], "unrelated save repairs only missing alias");
    reset(d);
    check(d.setProperty(2, inspector::propertyFor(d.doc.arr[2], "string"), expectedText).empty() && d.dirty() &&
          d.doc.arr[2]["_N$string"] == expectedText, "same-value property edit fills absent serialized alias");
    const auto repaired = d.doc.arr;
    check(d.undo() && d.doc.arr == legacy && !d.dirty() && d.redo() && d.doc.arr == repaired,
          "same-value alias repair is one reversible edit");
    check(d.set(2, "/_N$string", "改为中文").empty() && d.doc.arr[2]["_string"] == "改为中文",
          "AI alias edit synchronizes canonical Label text");
    check(d.set(2, "/_string", "").empty() && d.doc.arr[2].at("_N$string") == "" &&
          d.doc.arr[2].at("_string") == "", "clearing text retains both explicit empty strings");
    check(d.undo() && d.doc.arr[2]["_string"] == "改为中文" && d.redo() && d.doc.arr[2].at("_N$string") == "",
          "empty Label string edit is reversible");
    auto aliasOnly = legacy;
    aliasOnly[2]["_N$string"] = expectedText; aliasOnly[2].erase("_string");
    check(writeFileBin(path, dumpPrefab(aliasOnly), error) && d.load(path).empty(), "load serialized-alias-only Label");
    check(d.setProperty(2, inspector::propertyFor(d.doc.arr[2], "string"), expectedText).empty() &&
          d.doc.arr[2]["_string"] == expectedText && d.undo() && d.doc.arr == aliasOnly,
          "same-value alias-only edit fills primary text and undoes exactly");

    auto existing = legacy;
    existing[2]["_N$string"] = "引擎已有文本";
    check(writeFileBin(path, dumpPrefab(existing), error) && d.load(path).empty() &&
          d.set(6, "/_name", "Other edit").empty() && d.save().empty(), "save Label with differing existing alias");
    existing[6]["_name"] = "Other edit";
    check(readFileBin(path, disk, error) && ordered_json::parse(disk) == existing,
          "automatic repair never overwrites an existing serialized alias");

    reset(d);
    const auto exportedPath = folder / "legacy_label_export.prefab";
    check(d.saveNodeAsPrefab(1, exportedPath, true).empty() && readFileBin(exportedPath, disk, error), "export legacy Label subtree");
    const auto exported = ordered_json::parse(disk);
    bool found = false;
    for (const auto& object : exported) if (inspector::objectType(object) == "cc.Label") {
        found = true;
        check(object["_N$string"] == expectedText && object["unknownData"] == legacy[2]["unknownData"],
              "node export repairs Label text and preserves unknown data");
        const auto target = refId(object["clickEvents"][0]["target"]);
        check(target >= 0 && target < int(exported.size()) && exported[target]["_name"] == "Hidden",
              "node export preserves and remaps internal references");
    }
    check(found && d.doc.arr == legacy && !d.dirty() && readFileBin(path, disk, error) && disk == expectedBytes,
          "node export leaves original document and disk untouched");
    EditDocument untitled;
    untitled.createEmpty();
    untitled.doc.arr = legacy; // An imported old Label in an otherwise valid untitled document.
    check(untitled.saveAs(folder / "legacy_label_first_save.prefab", true).empty() && !untitled.isUntitled(),
          "first save accepts imported legacy Label");
    check(readFileBin(untitled.doc.path, disk, error) && ordered_json::parse(disk)[2]["_N$string"] == expectedText &&
          untitled.doc.arr == legacy, "first save repairs only output snapshot");

    reset(d);
    check(writeFileBin(path, expectedBytes + "\n", error), "simulate external modification of clean legacy document");
    check(!d.save().empty() && !d.dirty() && d.doc.arr == legacy && d.sourceBytes == expectedBytes &&
          readFileBin(path, disk, error) && disk == expectedBytes + "\n", "clean repair save respects external modification conflict");
    reset(d);
    d.doc.path = folder / "missing_label_directory" / "output.prefab";
    check(!d.save().empty() && d.doc.arr == legacy && d.sourceBytes == expectedBytes,
          "failed clean repair save preserves document and source baseline");

    reset(d);
    int added = -1;
    check(d.addComponent(6, "cc.Label", &added).empty() &&
          d.doc.arr[added].at("_string") == d.doc.arr[added].at("_N$string"), "GUI addComponent path supplies both Label text fields");
    check(d.set(added, "/_string", "新建中文文本").empty() && d.save().empty() && reloaded.load(path).empty() &&
          reloaded.doc.arr[added]["_string"] == "新建中文文本" && reloaded.doc.arr[added]["_N$string"] == "新建中文文本",
          "new Label Chinese text survives save and reload with Creator serialization key");
}

void colliderCreationChecks(const fs::path& folder) {
    auto data = fixture();
    data[6]["_contentSize"] = {{"__type__", "cc.Size"}, {"width", 160}, {"height", 80}};
    data[6]["_anchorPoint"] = {{"__type__", "cc.Vec2"}, {"x", 0.25}, {"y", 0.75}};
    const auto path = folder / "collider_defaults.prefab";
    std::string error;
    EditDocument doc;
    check(writeFileBin(path, dumpPrefab(data), error) && doc.load(path).empty(), "load collider fixture");
    int added;
    for (const char* type : {"cc.BoxCollider", "cc.PhysicsBoxCollider"}) {
        check(doc.addComponent(6, type, &added).empty() && doc.value(added, "/_size") == data[6]["_contentSize"] &&
              doc.value(added, "/_offset/x") == 40 && doc.value(added, "/_offset/y") == -20, type);
        doc.discard();
    }
    for (const char* type : {"cc.CircleCollider", "cc.PhysicsCircleCollider"}) {
        check(doc.addComponent(6, type, &added).empty() && doc.value(added, "/_radius") == 160 &&
              doc.value(added, "/_offset/x") == 0 && doc.value(added, "/_offset/y") == 0, type);
        doc.discard();
    }
    auto point = [](double x, double y) { return ordered_json{{"__type__", "cc.Vec2"}, {"x", x}, {"y", y}}; };
    const auto corners = ordered_json::array({point(-40,-60), point(-40,20), point(120,20), point(120,-60)});
    check(doc.addComponent(6, "cc.PhysicsChainCollider", &added).empty() && doc.value(added, "/points") == corners,
          "chain collider fits rectangular node bounds at the stored anchor");
    doc.discard();
    const auto square = ordered_json::array({point(-50,-50), point(50,-50), point(50,50), point(-50,50)});
    for (const char* type : {"cc.PolygonCollider", "cc.PhysicsPolygonCollider"})
        check(doc.addComponent(6, type, &added).empty() && doc.value(added, "/points") == square, type);
    check(doc.addComponent(1, "cc.PhysicsChainCollider", &added).empty() && doc.value(added, "/points") == square,
          "zero-size nodes use Creator's square chain fallback");
}

void materialInitializationChecks(const fs::path& folder) {
    // First material slots from Creator 2.4.9's Add Component command on active nodes.
    const char* sprite = "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432";
    const char* unlit = "2a296057-247c-4a1c-bbeb-0548b6c98650";
    const std::pair<const char*, const char*> defaults[] = {
        {"cc.Label", sprite}, {"cc.Sprite", sprite}, {"cc.Mask", sprite}, {"cc.MotionStreak", sprite},
        {"cc.ParticleSystem", sprite}, {"dragonBones.ArmatureDisplay", sprite},
        {"cc.Graphics", "a153945d-2511-4c14-be7b-05d242f47d57"},
        {"sp.Skeleton", "7afd064b-113f-480e-b793-8817d19f63c3"},
        {"cc.MeshRenderer", unlit}, {"cc.SkinnedMeshRenderer", unlit},
    };
    auto original = fixture();
    original[6]["_active"] = true;
    original[2]["_materials"] = ordered_json::array(); // Existing active Label with no materials.
    const auto path = folder / "component_materials.prefab";
    std::string error;
    check(writeFileBin(path, dumpPrefab(original), error), "write render component fixture");
    EditDocument d;
    check(d.load(path).empty() && d.doc.arr == original, "opening a prefab preserves existing material slots");
    for (const auto& [type, uuid] : defaults) {
        const auto expected = ordered_json::array({ordered_json{{"__uuid__", uuid}}});
        int id = -1;
        d.discard();
        check(d.addComponent(6, type, &id).empty() && d.doc.arr[id].at("_materials") == expected, type);
        check(d.doc.arr[2] == original[2], "adding a sibling renderer preserves unrelated material slots");

        d.discard();
        check(d.set(1, "/_active", false).empty() && d.addComponent(6, type, &id).empty(), type);
        check(d.doc.arr[id].at("_materials") == ordered_json::array(), "an inactive ancestor defers material creation");
        check(d.set(1, "/_active", true).empty() && d.doc.arr[id].at("_materials") == expected, type);
    }

    d.discard();
    int id = -1;
    const ordered_json custom{{"__uuid__", "99000000-0000-4000-8000-000000000001"}};
    const ordered_json tail{{"__uuid__", "99000000-0000-4000-8000-000000000002"}};
    const auto deferred = ordered_json::array({nullptr, tail});
    const auto filled = ordered_json::array({ordered_json{{"__uuid__", sprite}}, tail});
    check(d.set(1, "/_active", false).empty() && d.addComponent(6, "cc.Label", &id).empty() &&
          d.set(id, "/_enabled", false).empty() && d.set(id, "/_materials", deferred).empty(),
          "prepare a disabled renderer with an empty first slot and a custom second slot");
    check(d.save().empty() && d.load(path).empty() && d.doc.arr[id].at("_materials") == deferred,
          "saving and reopening an inactive branch preserves the uninitialized slot");
    const auto before = d.doc.arr;
    check(d.set(1, "/_active", true).empty() && d.doc.arr[id].at("_materials") == filled,
          "node preload fills only slot zero even for a disabled renderer");
    const auto after = d.doc.arr;
    check(d.undo() && d.doc.arr == before && d.redo() && d.doc.arr == after,
          "undo and redo activation with material initialization as one edit");
    const auto assigned = ordered_json::array({custom, tail});
    check(d.set(1, "/_active", false).empty() && d.set(id, "/_materials", assigned).empty() &&
          d.set(1, "/_active", true).empty() && d.doc.arr[id].at("_materials") == assigned,
          "activation preserves an explicitly assigned first material and all remaining slots");
    check(d.set(id, "/_materials", ordered_json::array()).empty() && d.set(1, "/_active", false).empty() &&
          d.set(1, "/_active", true).empty() && d.doc.arr[id].at("_materials").empty(),
          "reactivation preserves slots cleared after the first preload");
    check(d.set(6, "/_active", false).empty(), "disable branch for reparenting");
    const auto child = d.createNode(6);
    check(child.error.empty() && d.addComponent(child.nodeId, "cc.Label", &id).empty() &&
          d.doc.arr[id].at("_materials").empty(), "a new child under a disabled parent defers preload");
    check(d.moveNodes({child.nodeId}, 1, inspector::NodeMovePlacement::AsChild).changed &&
          d.doc.arr[id].at("_materials")[0].at("__uuid__") == sprite, "moving a branch activates its renderers");
    check(d.undo() && d.doc.arr[id].at("_materials").empty() &&
          d.applyAtomic([&](EditDocument& staged) {
              return staged.moveNode(child.nodeId, 1, inspector::NodeMovePlacement::AsChild).error;
          }).empty() && d.doc.arr[id].at("_materials")[0].at("__uuid__") == sprite,
          "undo restores the pending preload for a subsequent atomic move");
    check(d.undo(), "restore the inactive branch before an atomic activation cycle");
    const auto inactive = d.doc.arr;
    const auto revision = d.revision;
    check(d.applyAtomic([&](EditDocument& staged) {
        auto error = staged.set(6, "/_active", true);
        if (error.empty()) error = staged.set(id, "/_materials", ordered_json::array());
        if (error.empty()) error = staged.set(6, "/_active", false);
        return error;
    }).empty() && d.doc.arr == inactive && d.revision == revision, "a net-zero activation cycle does not dirty the prefab");
    check(d.set(6, "/_active", true).empty() && d.doc.arr[id].at("_materials").empty(),
          "a net-zero batch retains the first activation of the same renderer");
}
}
static void persistentUuidChecks() {
    EditDocument d;
    d.createEmpty();
    const int root = rootId(d.doc.arr);
    int first = -1, second = -1;
    check(d.addComponent(root, "cc.PersistentUUID", &first).empty() && d.addComponent(root, "cc.PersistentUUID", &second).empty(),
          "add two persistent UUID components");
    const auto id = d.value(first, "/PersistentUUID").get<std::string>();
    check(id.size() == 22 && id.substr(0, 2).find_first_not_of("0123456789abcdef") == std::string::npos &&
          d.value(second, "/PersistentUUID") != id, "each enabled instance gets its own compressed Creator UUID");
    const auto secondId = d.value(second, "/PersistentUUID");
    check(d.undo() && d.redo() && d.value(second, "/PersistentUUID") == secondId, "redo keeps the original generated UUID");
    check(d.set(first, "/PersistentUUID", "").empty() && d.set(second, "/_enabled", false).empty() &&
          d.set(second, "/_enabled", true).empty() && d.value(first, "/PersistentUUID") == "",
          "enabling an unrelated component preserves an explicitly cleared UUID");
    const auto branch = d.createNode(root);
    check(branch.error.empty() && d.set(branch.nodeId, "/_active", false).empty(), "prepare inactive branch");
    const auto child = d.createNode(branch.nodeId);
    int deferred = -1;
    check(child.error.empty() && d.addComponent(child.nodeId, "cc.PersistentUUID", &deferred).empty() &&
          d.value(deferred, "/PersistentUUID") == "", "inactive ancestor defers the persistent UUID");
    check(d.set(deferred, "/_enabled", false).empty() &&
          d.moveNode(child.nodeId, root, inspector::NodeMovePlacement::AsChild).changed &&
          d.value(deferred, "/PersistentUUID") == "", "a disabled component waits after its node becomes active");
    check(d.set(deferred, "/_enabled", true).empty() && d.value(deferred, "/PersistentUUID").get<std::string>().size() == 22,
          "enabling the component initializes its UUID");
    check(d.set(deferred, "/PersistentUUID", "existing").empty() && d.set(root, "/_active", false).empty() &&
          d.set(root, "/_active", true).empty() && d.value(deferred, "/PersistentUUID") == "existing" &&
          d.value(first, "/PersistentUUID").get<std::string>().size() == 22,
          "branch activation regenerates empty identifiers and preserves existing identifiers");
}

void dxScrollbarChecks(const fs::path& folder) {
    const auto project = folder / "project_hd";
    EditDocument doc;
    doc.createEmpty(project);
    const int root = rootId(doc.doc.arr);
    const int track = doc.createNode(root).nodeId;
    const int slider = doc.createNode(track).nodeId;
    const int arrow = doc.createNode(track).nodeId;
    const int outside = doc.createNode(root).nodeId;
    int scroll = -1, bar = -1, handle = -1, arrowButton = -1, unrelatedButton = -1;
    check(doc.addComponent(root, "cc.ScrollView", &scroll).empty() &&
        doc.addComponent(track, "cc.Scrollbar", &bar).empty() &&
        doc.addComponent(slider, "cc.Button", &handle).empty() &&
        doc.addComponent(arrow, "cc.Button", &arrowButton).empty() &&
        doc.addComponent(outside, "cc.Button", &unrelatedButton).empty(), "create DX scrollbar and controls");
    const auto visible = [&](int id, const char* field, const char* type) {
        const auto properties = doc.listProperties(id, inspector::PropertyList::Inspector);
        return std::any_of(properties.begin(), properties.end(), [&](const auto& property) {
            return property.name == field && property.type == type;
        });
    };
    check(doc.set(scroll, "/horizontal", false).empty() &&
        visible(scroll, "horizontalScrollBar", "cc.Scrollbar") && visible(scroll, "verticalScrollBar", "cc.Scrollbar"),
        "both binding slots are visible in the DX generic ScrollView inspector");
    check(visible(bar, "handleButton", "cc.Button") && visible(bar, "decrementButton", "cc.Button") &&
        visible(bar, "incrementButton", "cc.Button") && visible(bar, "fixedHandleLength", "Boolean") &&
        visible(bar, "scrollStep", "Number") && visible(bar, "wheelScrollStep", "Number"),
        "DX Scrollbar exposes the six authored fields with their Creator types");
    check(doc.doc.arr[bar]["handleButton"].is_null() && doc.doc.arr[bar]["decrementButton"].is_null() &&
        doc.doc.arr[bar]["incrementButton"].is_null() && doc.doc.arr[bar]["fixedHandleLength"] == false &&
        doc.doc.arr[bar]["scrollStep"] == 0 && doc.doc.arr[bar]["wheelScrollStep"] == 0,
        "DX Scrollbar serializes Creator defaults for new components");
    check(!doc.set(scroll, "/verticalScrollBar", mkRef(handle)).empty() &&
        !doc.set(bar, "/handleButton", mkRef(unrelatedButton)).empty() &&
        !doc.set(bar, "/handleButton", 42).empty(), "invalid component types, scopes and value shapes are rejected");
    check(doc.set(scroll, "/verticalScrollBar", mkRef(bar)).empty() &&
        doc.set(bar, "/handleButton", mkRef(handle)).empty() &&
        doc.set(bar, "/decrementButton", mkRef(arrowButton)).empty() &&
        doc.set(bar, "/fixedHandleLength", true).empty() && doc.set(bar, "/scrollStep", 4.5).empty() &&
        doc.set(bar, "/wheelScrollStep", 18).empty(), "edit and bind DX scrollbar properties");
    check(doc.undo() && doc.value(bar, "/wheelScrollStep") == 0 && doc.redo() &&
        doc.value(bar, "/wheelScrollStep") == 18, "DX scrollbar edits support undo and redo");
    inspector::ComponentSnapshot component;
    check(doc.copyComponent(track, bar, component).empty(), "copy authored scrollbar component");
    const auto pasted = doc.pasteComponents(outside, {component});
    check(pasted.error.empty() && pasted.items.size() == 1 && pasted.items.front().targetId >= 0 &&
        pasted.items.front().clearedReferences == 2 && doc.value(pasted.items.front().targetId, "/scrollStep") == 4.5,
        "paste preserves scrollbar settings and clears out-of-scope references");
    inspector::NodeSnapshot subtree;
    check(doc.copyNode(track, subtree).empty(), "copy scrollbar subtree with its controls");
    const auto copied = doc.pasteNodes(root, {subtree});
    check(copied.error.empty() && copied.roots.size() == 1, "paste the scrollbar subtree");
    const int copiedTrack = copied.roots.front();
    const int copiedBar = compIds(doc.doc.arr, copiedTrack).front();
    check(parentNodeId(doc.doc.arr, nodeOfComponent(doc.doc.arr, refId(doc.value(copiedBar, "/handleButton")))) == copiedTrack,
        "subtree paste remaps the handle to the copied scrollbar track");
    const auto filename = project / "ScrollBarEdit.prefab";
    check(doc.saveAs(filename, true).empty() && doc.load(filename).empty() &&
        doc.doc.arr[scroll]["_N$verticalScrollBar"] == mkRef(bar) &&
        doc.doc.arr[bar]["handleButton"] == mkRef(handle) && doc.doc.arr[bar]["decrementButton"] == mkRef(arrowButton) &&
        doc.doc.arr[bar]["fixedHandleLength"] == true && doc.doc.arr[bar]["scrollStep"] == 4.5,
        "save and reload both new and legacy scrollbar properties without rewriting reference types");
}

int main() {
    try {
        persistentUuidChecks();
        displayOrderChecks();
        const fs::path folder = u8path("tests/out/inspector_model");
        fs::create_directories(folder);
        backgroundBlurChecks(folder);
        widgetSizeFollowChecks(folder);
        buttonTargetDragChecks(folder);
        editorPrefabNoteChecks(folder);
        dxScrollbarChecks(folder);
        canvasCreationChecks(folder);
        labelSerializationChecks(folder);
        materialInitializationChecks(folder);
        colliderCreationChecks(folder);
        const fs::path path = folder / u8path("编辑测试.prefab");
        const auto original = fixture();
        std::string source = dumpPrefab(original), error;
        std::string crlf;
        for (char c : source) { if (c == '\n') crlf += "\r\n"; else crlf += c; }
        check(writeFileBin(path, crlf, error), "write fixture");
        validationChecks(path);
        EditDocument d;
        check(d.load(path).empty() && !d.dirty(), "load clean document");
        const auto tooltipRevision = d.revision;
        check(inspector::propertyFor(d.doc.arr[1], "contentSize").tooltip ==
              "节点的内容尺寸，以像素为单位，在排版中至关重要。修改 size 不会影响子节点。", "Creator Size tooltip matches original Chinese");
        check(inspector::propertyFor(d.doc.arr[1], "position").tooltip == "相对父节点的位置坐标，以像素为单位", "virtual position tooltip");
        check(inspector::propertyFor(d.doc.arr[1], "anchorPoint").tooltip.find("(0,0)") != std::string::npos, "anchor tooltip");
        check(inspector::propertyFor(d.doc.arr[2], "_N$string").tooltip == "Label 显示的文本内容字符串", "tooltip follows deprecated storage alias");
        check(inspector::propertyFor(d.doc.arr[2], "cacheMode").tooltip.find("\n 3. CHAR") != std::string::npos, "multiline localized tooltip");
        check(inspector::propertyFor(d.doc.arr[2], "verticalCharacterSpacing").tooltip ==
              "同列字符之间的额外间距（像素），缩字时等比缩放", "custom direct Chinese tooltip");
        check(inspector::propertyFor(d.doc.arr[3], "isAlignLeft").tooltip == "是否对齐父节点左边", "Widget virtual flag tooltip");
        check(inspector::propertyFor(d.doc.arr[3], "left").tooltip.find("百分比") != std::string::npos, "Widget offset tooltip");
        check(inspector::propertyFor(d.doc.arr[4], "bFirstOnEnter").tooltip == "是否在加载后调用OnEnter函数", "Lua extension tooltip");
        check(inspector::propertyFor(ordered_json{{"__type__", "cc.Sprite"}}, "spriteFrame").tooltip ==
              "渲染 Sprite 使用的 SpriteFrame 图片资源", "custom SpriteFrame inspector tooltip");
        check(inspector::propertyFor(ordered_json{{"__type__", "cc.Sprite"}, {"_srcBlendFactor", 770}}, "_srcBlendFactor").tooltip ==
              "混合显示两张图片时，源图片的取值模式", "fallback blend field tooltip");
        check(inspector::propertyFor(ordered_json{{"__type__", "cc.Button"}}, "normalColor").tooltip !=
              inspector::propertyFor(ordered_json{{"__type__", "cc.Button"}}, "normalSprite").tooltip, "shared display labels retain distinct explanations");
        check(inspector::propertyFor(d.doc.arr[2]["clickEvents"][0], "handler").tooltip == "处理点击事件的方法", "nested event tooltip");
        check(inspector::propertyFor(d.doc.arr[2], "unknownData").tooltip.empty(), "unknown field has no invented explanation");
        check(inspector::propertyFor(d.doc.arr[2], "_enabled").tooltip.find("update") != std::string::npos, "component enabled tooltip");
        check(!d.dirty() && d.revision == tooltipRevision && d.doc.arr == original, "tooltip metadata leaves document unchanged");
        check(d.set(2, "/_string", "修改后的中文文本").empty(), "edit label string");
        check(d.doc.arr[2]["_N$string"] == d.doc.arr[2]["_string"] && d.dirty(), "synchronize label aliases");
        std::string disk;
        check(readFileBin(path, disk, error) && disk == crlf, "editing does not write file");
        pr::PrefabTree tree;
        check(pr::parsePrefabTreeData(d.doc.arr, tree, error), "parse in-memory tree");
        check(tree.byIdx[1]->label()->json()["_string"] == "修改后的中文文本", "preview reads edited text");
        const auto clipboard = pr::buildNodeSubtreePayloadFromDocument(d.doc.arr, "1");
        bool copied = false;
        for (const auto& o : clipboard) if (inspector::objectType(o) == "cc.Label" && o["_string"] == "修改后的中文文本") copied = true;
        check(copied, "clipboard reads edited text");
        const auto snapshot = d.snapshot();
        check(d.set(2, "/_string", "Original").empty() && !d.dirty(), "restoring original clears dirty");
        check(d.set(2, "/_N$string", "AliasEdit").empty() && d.doc.arr[2]["_string"] == "AliasEdit", "editing deprecated alias synchronizes primary");
        check(d.set(2, "/clickEvents/0/component", "cc.Button").empty() && d.doc.arr[2]["clickEvents"][0]["_componentId"] == "cc.Button",
              "event component name synchronizes class ID");
        d.discard();
        check((*snapshot)[2]["_string"] == "修改后的中文文本", "background snapshot is immutable");
        check(d.set(1, "/@position/x", 12.5).empty() && d.doc.arr[1]["_trs"]["array"][0] == 12.5, "position mapping");
        check(d.set(1, "/@rotation/z", 90).empty(), "edit rotation");
        const auto& trs = d.doc.arr[1]["_trs"]["array"];
        check(std::abs(trs[5].get<double>() - std::sqrt(0.5)) < 1e-12 && std::abs(trs[6].get<double>() - std::sqrt(0.5)) < 1e-12,
              "2D rotation synchronizes quaternion");
        check(d.set(1, "/_is3DNode", true).empty(), "enable 3D");
        check(d.set(1, "/@rotation", ordered_json{{"__type__", "cc.Vec3"}, {"x", 30}, {"y", 45}, {"z", 60}}).empty(), "edit 3D rotation");
        check(std::abs(d.doc.arr[1]["_trs"]["array"][4].get<double>() - 0.43967973954090955) < 1e-12 &&
              std::abs(d.doc.arr[1]["_trs"]["array"][5].get<double>() - 0.3604234056503559) < 1e-12, "Creator 3D rotation convention");
        check(d.set(1, "/_opacity", 256).size() > 0 && d.doc.arr[1]["_opacity"] == 255, "reject out-of-range number");
        check(d.set(1, "/_children", ordered_json::array()).size() > 0, "protect structural fields");
        check(d.set(1, "/_groupIndex", 1).empty() && d.doc.arr[1]["groupIndex"] == 1, "synchronize signed and unsigned numeric aliases");
        check(d.set(2, "/_N$file", ordered_json{{"__uuid__", "font-uuid"}}).empty() && !d.doc.arr[2]["_isSystemFontUsed"].get<bool>(),
              "font assignment disables system font");
        check(!d.set(2, "/_N$file", "invalid").empty(), "reject invalid resource reference");
        check(d.set(3, "/@isAlignTop", true).empty() && d.set(3, "/@isAlignBottom", true).empty(), "Widget edge flags");
        check(d.set(3, "/@isAlignVerticalCenter", true).empty() && (d.doc.arr[3]["_alignFlags"].get<int>() & 7) == 2,
              "Widget center excludes edges");
        check(!d.set(3, "/_target", mkRef(6)).empty(), "Widget target must be ancestor");
        d.discard();
        check(!d.dirty() && d.doc.arr == original, "discard restores entire document");
        const auto offsetRevision = d.revision;
        check(d.setWidgetOffset(3, "left", "25%").empty() && d.doc.arr[3]["_left"] == 0.25 &&
              d.doc.arr[3]["_isAbsLeft"] == false && d.revision == offsetRevision + 1, "Widget percentage and unit commit together");
        check(d.setWidgetOffset(3, "left", "-2.5").empty() && d.doc.arr[3]["_left"] == -0.025 &&
              d.doc.arr[3]["_isAbsLeft"] == false, "Widget input without suffix retains percent unit");
        check(d.setWidgetOffset(3, "left", " +10.5px ").empty() && d.doc.arr[3]["_left"] == 10.5 &&
              d.doc.arr[3]["_isAbsLeft"] == true, "Widget pixel input supports signed fractional values");
        const auto validWidget = d.doc.arr[3];
        const auto validRevision = d.revision;
        check(!d.setWidgetOffset(3, "left", "not-a-number%").empty() && d.doc.arr[3] == validWidget && d.revision == validRevision,
              "invalid Widget input leaves both value and unit unchanged");
        check(!d.setWidgetOffset(3, "left", "infpx").empty() && !d.setWidgetOffset(3, "left", "20em").empty(),
              "reject non-finite margins and unknown units");
        check(!d.setWidgetOffset(3, "left", "+-2px").empty() && d.doc.arr[3] == validWidget,
              "reject a duplicated numeric sign without changing the Widget");
        check(d.setWidgetOffset(3, "left", "0px").empty() && !d.dirty(), "restoring Widget value and unit clears dirty");
        check(!d.setWidgetOffset(2, "left", "10px").empty() && !d.setWidgetOffset(3, "_target", "10px").empty(),
              "Widget offset interface only accepts Widget margin properties");
        for (const auto& name : {"top", "bottom", "right", "horizontalCenter", "verticalCenter"})
            check(d.setWidgetOffset(3, name, "12.5%").empty(), "all Widget margin axes support percentage input");
        d.discard();
        check(d.set(2, "/_writingMode", 1).empty() && d.set(2, "/_writingMode", 0).empty() && !d.dirty(),
              "restoring an implicit default removes the introduced field");
        EditDocument implicit;
        implicit.doc.arr = original; implicit.doc.arr[2].erase("_styleFlags"); implicit.saved = implicit.doc.arr;
        check(implicit.set(2, "/@enableBold", true).empty() && implicit.set(2, "/@enableBold", false).empty() && !implicit.dirty(),
              "restoring an implicit bit flag removes the introduced storage");
        const size_t oldSize = d.doc.arr.size();
        check(d.resizeArray(4, "/variables", -1, "cc.LuaVariable").empty(), "append Lua variable");
        check(d.doc.arr.size() == oldSize + 1 && refId(d.doc.arr[4]["variables"][0]) == int(oldSize), "append preserves existing IDs");
        check(d.set(int(oldSize), "/_node", mkRef(6)).empty() && d.set(int(oldSize), "/name", "HiddenBinding").empty(), "edit Lua binding");
        check(d.resizeArray(4, "/variables", 0, "cc.LuaVariable").empty() && !d.dirty(), "removing new variable restores clean state");
        check(d.resizeArray(4, "/variablesTable", -1, "cc.LuaVariableTable").empty() &&
              d.resizeArray(int(oldSize), "/luaVariableTable", -1, "cc.LuaVariable").empty(), "append nested Lua variable table");
        check(d.resizeArray(4, "/variablesTable", 0, "cc.LuaVariableTable").empty() && !d.dirty(),
              "unlinking a new table removes its unreachable new variables");
        check(d.set(6, "/_name", "RenamedHidden").empty(), "hidden nodes remain editable");
        check(d.save().empty() && !d.dirty(), "save succeeds and clears dirty");
        EditDocument reload;
        check(reload.load(path).empty() && reload.doc.arr[6]["_name"] == "RenamedHidden", "reload saved values");
        check(readFileBin(path, disk, error) && disk.find("\r\n") != std::string::npos, "save preserves CRLF");
        check(reload.doc.arr[2]["unknownData"] == original[2]["unknownData"] && reload.doc.arr[5] == original[5], "preserve unknown data and PrefabInfo");
        check(reload.set(2, "/_string", "Unsaved").empty(), "edit before conflict");
        check(writeFileBin(path, disk + "\r\n", error), "simulate external change");
        check(!reload.save().empty() && reload.dirty(), "external change blocks save and keeps draft");
        check(readFileBin(path, source, error) && source == disk + "\r\n", "conflicting source remains untouched");
        check(writeFileBin(path, disk, error), "restore test source");
        reload.doc.path = folder / "missing" / "output.prefab";
        check(!reload.save().empty() && reload.dirty(), "save failure retains edits");
        const auto fields = inspector::properties(original[2]);
        bool font = false, overflow = false;
        for (const auto& p : fields) {
            if (p.name == "font") font = p.type == "cc.Font";
            if (p.name == "overflow") overflow = p.enums["RESIZE_HEIGHT"] == 3;
        }
        check(font && overflow, "bundled Creator metadata defines references and enums");
        const auto tableFields = inspector::properties(ordered_json{{"__type__", "cc.LuaVariableTable"},
            {"tableName", "Table"}, {"luaVariableTable", ordered_json::array()}});
        bool nestedVariables = false;
        for (const auto& p : tableFields) if (p.name == "luaVariableTable") nestedVariables = p.type == "cc.LuaVariable";
        check(nestedVariables, "nested Lua variable arrays retain declared element type");
        check(inspector::isAssetType("cc.TiledMapAsset") && inspector::isAssignable("cc.Toggle", "cc.Button"),
              "asset and component inheritance is available to reference filters");
        const auto additionPath = folder / u8path("组件测试.prefab");
        check(writeFileBin(additionPath, dumpPrefab(original), error), "write component fixture");
        EditDocument addition;
        check(addition.load(additionPath).empty(), "load component fixture");
        const auto& catalog = inspector::componentCatalog();
        check(catalog.size() >= 71, "complete local Creator component menu");
        for (const auto& c : catalog) {
            addition.discard();
            int added = -1;
            const auto revision = addition.revision;
            check(addition.addComponent(6, c.type, &added).empty(), ("add " + c.type).c_str());
            check(added >= int(original.size()) && addition.revision == revision + 1 && addition.dirty(), "atomic structural edit");
            check(inspector::objectType(addition.doc.arr[added]) == c.type && nodeOfComponent(addition.doc.arr, added) == 6,
                  "new component type and owner");
            for (int i = 0; i < int(original.size()); ++i)
                if (i != 6) check(addition.doc.arr[i] == original[i], "existing records and IDs preserved");
            check(validateNodeGraph(addition.doc.arr, error), ("valid graph " + c.type).c_str());
            pr::PrefabTree parsed;
            check(pr::parsePrefabTreeData(addition.doc.arr, parsed, error) && parsed.byIdx[6]->getComponent(c.type),
                  ("parsed component " + c.type).c_str());
            check(ordered_json::parse(dumpPrefab(addition.doc.arr)) == addition.doc.arr, "default values serialize losslessly");
        }
        addition.discard();
        check(addition.addComponent(6, "cc.LabelOutline").empty(), "outline adds Label dependency");
        const auto outlineIds = compIds(addition.doc.arr, 6);
        check(outlineIds.size() == 2 && inspector::objectType(addition.doc.arr[outlineIds[0]]) == "cc.Label", "dependency precedes component");
        check(addition.doc.arr[outlineIds[1]]["_color"]["a"] == 255 && addition.doc.arr[outlineIds[1]]["_width"] == 1,
              "typed color and private defaults");
        check(addition.addComponent(6, "cc.LabelShadow").empty() && compIds(addition.doc.arr, 6).size() == 3, "reuse dependency");
        const auto rejected = addition.doc.arr;
        const auto rejectedRevision = addition.revision;
        check(!addition.addComponent(6, "cc.Sprite").empty() && addition.doc.arr == rejected && addition.revision == rejectedRevision,
              "renderer conflict leaves no SpriteExt dependency behind");
        check(!addition.addComponent(6, "cc.Label").empty(), "reject duplicate renderer");
        addition.discard();
        check(addition.addComponent(6, "cc.Sprite").empty(), "sprite adds SpriteExt dependency");
        const auto spriteIds = compIds(addition.doc.arr, 6);
        check(spriteIds.size() == 2 && inspector::objectType(addition.doc.arr[spriteIds[0]]) == "cc.SpriteExt", "custom dependency");
        check(addition.doc.arr[spriteIds[1]]["_srcBlendFactor"] == 770, "serialized mixin defaults");
        const std::pair<const char*, const char*> optionalPeers[] = {
            {"cc.LayoutExt", "cc.Layout"}, {"cc.ToggleObject", "cc.Toggle"},
        };
        for (const auto& [extension, peer] : optionalPeers) {
            addition.discard();
            int extId = -1, peerId = -1;
            check(addition.addComponent(6, extension, &extId).empty() && compIds(addition.doc.arr, 6) == std::vector<int>{extId},
                  "adding the extension on its own creates just the requested component");
            addition.discard();
            check(addition.addComponent(6, peer, &peerId).empty() && addition.addComponent(6, extension, &extId).empty() &&
                  compIds(addition.doc.arr, 6) == std::vector<int>{peerId, extId}, "explicit companion survives adding extension");
            check(addition.removeComponent(6, peerId).error.empty() && compIds(addition.doc.arr, 6) == std::vector<int>{extId},
                  "removing the optional companion preserves the extension");
        }
        addition.discard();
        check(addition.addComponent(6, "cc.DistanceJoint").empty(), "inherited Joint dependency");
        check(inspector::objectType(addition.doc.arr[compIds(addition.doc.arr, 6)[0]]) == "cc.RigidBody", "Joint auto adds RigidBody");
        check(addition.addComponent(6, "cc.PhysicsBoxCollider").empty(), "physics reuses RigidBody");
        addition.discard();
        check(addition.addComponent(6, "cc.AudioSource").empty() && addition.addComponent(6, "cc.AudioSource").empty(), "allow multiple where Creator allows");
        for (const auto& type : {"cc.Component", "cc.LuaVariable", "cc.Material", "unknown.Type"}) {
            const auto before = addition.doc.arr; const auto revision = addition.revision;
            check(!addition.addComponent(6, type).empty() && before == addition.doc.arr && revision == addition.revision, "reject non-menu classes without changes");
        }
        check(!addition.addComponent(2, "cc.Widget").empty() && !addition.addComponent(-1, "cc.Widget").empty(), "reject non-node target");
        addition.discard();
        int skeletonId = -1;
        check(addition.addComponent(6, "sp.Skeleton", &skeletonId).empty(), "add Spine");
        check(addition.set(skeletonId, "/timeScale", 2.0).empty(), "edit Spine property");
        const auto additionSnapshot = addition.snapshot();
        const auto payload = pr::buildNodeSubtreePayloadFromDocument(addition.doc.arr, "6");
        bool spineCopied = false;
        for (const auto& o : payload) if (inspector::objectType(o) == "sp.Skeleton") spineCopied = o["timeScale"] == 2.0;
        check(spineCopied, "non-cc component clipboard includes edits");
        check(readFileBin(additionPath, disk, error) && ordered_json::parse(disk) == original, "add leaves disk untouched until save");
        check(addition.save().empty() && addition.load(additionPath).empty() && addition.doc.arr[skeletonId]["timeScale"] == 2.0, "save and reload non-cc component");
        check(addition.addComponent(6, "cc.LuaBind").empty(), "add LuaBind alongside renderer");
        addition.discard();
        check(!addition.dirty() && addition.doc.arr == *additionSnapshot, "discard removes newly added components");
        const auto notificationPath = folder / "notifications.prefab";
        check(writeFileBin(notificationPath, dumpPrefab(original), error), "write edit notification fixture");
        EditDocument notifications;
        int edits = 0;
        notifications.onEdited = [&](const EditDocument& document) {
            check(document.doc.path == notificationPath, "notification identifies edited prefab");
            ++edits;
        };
        check(notifications.load(notificationPath).empty() && edits == 0, "load does not notify edits");
        check(notifications.set(2, "/_string", "Original").empty() && edits == 0, "same value does not notify");
        check(!notifications.set(1, "/_opacity", 999).empty() && edits == 0, "invalid value does not notify");
        check(notifications.set(2, "/_string", "Changed").empty() && edits == 1, "property change notifies");
        check(notifications.set(2, "/_string", "Original").empty() && edits == 2 && !notifications.dirty(), "restoring original notifies");
        check(notifications.setWidgetOffset(3, "left", "10px").empty() && edits == 3, "Widget offset notifies");
        check(notifications.setWidgetOffset(3, "left", "10px").empty() && edits == 3, "same Widget offset does not notify");
        check(notifications.resizeArray(4, "/variables", -1, "cc.LuaVariable").empty() && edits == 4, "array edit notifies once");
        int component = -1;
        check(notifications.addComponent(6, "cc.BlockInputEvents", &component).empty() && edits == 5, "component addition notifies");
        check(notifications.removeComponent(6, component).error.empty() && edits == 6, "component removal notifies");
        notifications.discard();
        check(edits == 6, "discard does not notify edits");
        check(notifications.set(2, "/_string", "Saved").empty() && edits == 7, "edit before save notifies");
        check(notifications.save().empty() && notifications.load(notificationPath).empty() && edits == 7, "save and reload do not notify edits");
        std::printf("inspector model: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
