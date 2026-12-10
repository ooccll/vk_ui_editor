#pragma once
#include "imgui.h"
#include "sfx_preview.h"
#include <map>
#include <memory>
#include <string>

namespace inspector {
class PssPicker {
public:
    PssPicker();
    ~PssPicker();
    void open(const std::string& root, const std::string& current, uint64_t workspace, int node,
              std::shared_ptr<pr::SfxPreview> service, bool dxProject);
    void close();
    bool isOpen() const;
    void tick();
    bool receive(const pr::SfxFrameResult&, const std::shared_ptr<pr::SfxPreview>&);
    void draw(float scale, std::map<std::string, ImVec4>& controls);
    bool takeChoice(std::string& path);
    bool takeImage(pr::Image& image);
    void setTexture(ImTextureID texture);
    nlohmann::json state() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
