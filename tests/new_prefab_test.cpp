#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>
#include <stdexcept>

namespace {
int checks = 0;
void check(bool ok, const std::string& message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
}

int main() {
    try {
        const auto output = u8path("tests/out/new_prefab/中文工程");
        fs::create_directories(output);
        const auto path = output / u8path("新建预制.prefab");
        std::error_code cleanup; fs::remove(path, cleanup);
        inspector::EditDocument doc, other;
        check(!doc.hasDocument() && !doc.dirty(), "empty workspace has no document");
        doc.createEmpty(); other.createEmpty();
        const auto initial = doc.doc.arr;
        check(doc.hasDocument() && doc.isUntitled() && doc.dirty() && doc.doc.path.empty(), "new document stays in memory and needs saving");
        check(doc.identity() != other.identity(), "untitled documents have distinct identities");
        check(initial.size() == 3 && initial[1]["_parent"].is_null() && initial[1]["_children"].empty() &&
            initial[1]["_components"].empty() && initial[1]["_contentSize"]["width"] == 0, "empty root template");
        inspector::EditDocument scratch;
        scratch.doc.arr = initial; scratch.saved = initial;
        check(!scratch.isUntitled() && !scratch.dirty(), "internal scratch documents keep their saved baseline semantics");
        std::string error; pr::PrefabTree tree;
        check(validateNodeGraph(initial, error) && pr::parsePrefabTreeData(initial, tree, error), "template has valid references and renders");
        check(!doc.canUndo() && !doc.canRedo() && !fs::exists(path), "creation has no editing history or output file");
        check(doc.set(1, "/_name", "中文根节点").empty(), "edit root before first save");
        check(doc.undo() && doc.doc.arr == initial && doc.dirty(), "undoing first edit still requires saving");
        check(doc.redo() && doc.doc.arr[1]["_name"] == "中文根节点", "redo works before saving");
        inspector::NodeSnapshot snapshot;
        check(doc.copyNode(1, snapshot).empty() && snapshot.sourcePath.find("untitled:") == 0, "untitled node copy has a source identity");
        const auto beforeFailure = doc.doc.arr;
        check(!doc.saveAs(output / "missing" / "Failure.prefab").empty() && doc.isUntitled() && doc.dirty() &&
            doc.doc.arr == beforeFailure && doc.canUndo(), "failed save preserves document and history");
        check(writeFileBin(path, "existing", error), "prepare existing file");
        check(!doc.saveAs(path).empty() && doc.isUntitled(), "existing target needs explicit overwrite");
        std::string bytes;
        check(readFileBin(path, bytes, error) && bytes == "existing", "unconfirmed overwrite keeps original file");
        const auto identity = doc.identity();
        check(doc.saveAs(path, true).empty() && !doc.isUntitled() && !doc.dirty() && doc.identity() == identity, "first save binds path without changing identity");
        check(doc.canUndo() && doc.undo() && doc.dirty() && doc.doc.arr == initial, "saving preserves undo history");
        check(doc.save().empty() && !doc.dirty(), "later save writes existing path");
        inspector::EditDocument reloaded;
        check(reloaded.load(path).empty() && reloaded.doc.arr == initial, "saved file reloads correctly");
        check(doc.set(1, "/_name", "Unsaved").empty() && writeFileBin(path, "external", error), "prepare external conflict");
        check(!doc.save().empty() && doc.dirty() && readFileBin(path, bytes, error) && bytes == "external", "existing file conflict stays protected");
        other.discard();
        check(!other.hasDocument() && !other.dirty() && !other.canUndo(), "discarding untitled document releases it");
        std::printf("new prefab: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, error.what()); return 1;
    }
}
