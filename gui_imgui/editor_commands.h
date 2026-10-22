#pragma once
#include "prefab_edit.h"
#include "ai_policy.h"
#include "ai_skills.h"
#include "ai_edit_validation.h"
#include "ai_reference_review.h"

namespace prefab_ai {

// MCP tools/list entries. Tools return ordinary JSON; transport supplies MCP content wrappers.
// Skill resources are only readable for the skills selected this turn, so the reader tool is
// omitted when includeSkillResource is false.
ordered_json editorToolSchemas(bool includeSkillResource = true);

// Main-thread only. Bind once when a turn starts; selection is contextual, not an edit boundary.
// Object references: {"id":123,"token":456}; new objects may use {"alias":"newNode"}
// inside the same apply_operations call. Each mutation requires a resolved documentId, expectedRevision,
// a unique requestId and an operations array. Successful request IDs are never applied twice.
class EditorCommands {
public:
    struct DocumentBinding {
        std::shared_ptr<inspector::EditDocument> document;
        std::vector<int> selectedNodes;
        std::vector<uint64_t> selectedTokens;
        std::string cwd;
    };
    using DocumentCallback = std::function<ordered_json(const ordered_json&)>;
    // 宿主负责工作区/异步加载；回调始终在 GUI 线程调用，返回值直接作为工具结果。
    DocumentCallback listDocumentsCallback;
    DocumentCallback openDocumentCallback;
    DocumentCallback waitDocumentCallback;
    DocumentCallback executeCommandCallback;
    DocumentCallback taskCallback;

    // Callbacks receive validated query/type/limit or screenshot arguments on the GUI thread.
    // Return arbitrary JSON, e.g. {"resources":[...]} or {"content":[MCP image content]}.
    std::function<ordered_json(const ordered_json&)> searchResources;
    std::function<ordered_json(const ordered_json&)> captureScreenshot;
    std::function<ordered_json(const ordered_json&)> captureNodeScreenshot;
    std::function<ordered_json(const ordered_json&)> inspectNodeVisual;
    ReferenceReviews::Callback referenceReview;
    ReferenceReviews::Stamp referenceReviewStamp;
    // 临时参考图节点不属于 EditDocument，由宿主按 documentId 提供只读摘要数组：
    // {id,token,parent,parentToken,name,path,imageWidth,imageHeight,x,y,width,height,opacity,visible}
    std::function<ordered_json(const std::string& documentId)> referenceNodes;
    void bind(std::shared_ptr<inspector::EditDocument> document, std::vector<int> selectedNodes, std::string cwd);
    // 在当前轮次绑定额外文档。文档 ID 来自 EditDocument::identity()，重复绑定会更新选择上下文。
    void attachDocument(std::shared_ptr<inspector::EditDocument> document, std::vector<int> selectedNodes = {}, std::string cwd = {});
    void detachDocument(const std::string& documentId);
    const std::map<std::string, DocumentBinding>& documentBindings() const { return documentBindings_; }
    void setDocumentCallbacks(DocumentCallback list, DocumentCallback open, DocumentCallback wait);
    // Production callers configure a unique turn ID after bind. Legacy tests may use bind alone.
    void configureTurn(std::string turnId, Permission permission, std::vector<SkillEntry> selectedSkills = {});
    // Skills granted for the current turn; empty before configureTurn and after the turn is sealed.
    const std::vector<SkillEntry>& selectedSkills() const { return selectedSkills_; }
    // Host-only: consumes the exact pending request and executes it after revision validation.
    ordered_json approve(const ordered_json& exactArguments);
    void clear();
    bool editingFinished() const { return extendedTask_ ? taskFinished_ : finished_; }
    bool workspaceTask() const { return extendedTask_; }
    bool hasEdits() const;
    ordered_json summary() const;
    ordered_json verificationStatus(const std::string& documentId = "") const {
        auto result=verification_.status(documentId);
        result["referenceReview"]=referenceReviews_.status(referenceReviewStamp,documentId);
        if(result["referenceReview"].value("required",false)){result["required"]=true;result["status"]="pending";}
        return result;
    }
    // Host-only committed batch diffs; never sent to the model with tool responses.
    const ordered_json& changes() const { return changes_; }
    const ordered_json& completion() const { return completion_; }
    ordered_json call(const std::string& tool, const ordered_json& args);
    // Serialize a tentative node.query page with prospective (copy-only) evidence.
    ordered_json prepareQueryResponse(const ordered_json& args, ordered_json result, bool observe = true) const;
    std::shared_ptr<inspector::EditDocument> document() const { return document_; }
private:
    std::shared_ptr<inspector::EditDocument> document_;
    std::vector<int> selectedNodes_;
    std::vector<uint64_t> selectedTokens_;
    std::string cwd_;
    std::string boundDocumentId_;
    std::map<std::string, DocumentBinding> documentBindings_;
    std::string turnId_;
    Permission permission_ = Permission::AutoEdit;
    std::vector<SkillEntry> selectedSkills_;
    ordered_json pendingApproval_, approvedArguments_;
    bool pendingCommand_ = false;
    struct Receipt { ordered_json arguments, result; };
    std::map<std::string, Receipt> receipts_;
    struct ResolvedTarget { ordered_json arguments; std::string documentId; ordered_json completion; };
    std::map<std::string, ResolvedTarget> resolvedTargets_;
    std::set<std::string> finishedDocuments_;
    std::map<std::string, ordered_json> completionByDocument_, finishArgumentsByDocument_;
    bool finished_ = false;
    bool extendedTask_ = false, taskFinished_ = false;
    ordered_json completion_, finishArguments_;
    std::map<std::string, uint64_t> counts_;
    std::set<std::pair<uint64_t, std::string>> propertyTargets_;
    ordered_json changes_ = ordered_json::array();
    validation::Verification verification_;
    ReferenceReviews referenceReviews_;
    void requireReferenceRegistration(const std::string& documentId) const;
    ordered_json finish(const ordered_json& args);
    void seal();
    ordered_json context() const;
    ordered_json apply(const ordered_json& args);
    ordered_json executeCommand(const ordered_json& args);
    ordered_json dispatch(const std::string& tool, const ordered_json& args);
};

} // namespace prefab_ai
