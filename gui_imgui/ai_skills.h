#pragma once
#include <string>
#include <vector>

namespace prefab_ai {
struct SkillEntry {
    std::string path, root, name, description, instructions;
};
class SkillCatalog {
public:
    std::vector<SkillEntry> scan(const std::vector<std::string>& directories);
    const std::vector<std::string>& errors() const { return errors_; }
    static bool load(const std::vector<std::string>& skillPaths, std::vector<SkillEntry>& selected, std::string& error);
    static bool readResource(const std::vector<SkillEntry>& selected, const std::string& skillPath,
                             const std::string& relativePath, std::string& text, std::string& error);
private:
    std::vector<std::string> errors_;
};
}
