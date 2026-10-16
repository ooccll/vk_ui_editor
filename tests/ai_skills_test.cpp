#include "ai_skills.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#endif
namespace fs = std::filesystem;
int checks = 0;
void check(bool yes, const std::string& message) { ++checks; if (!yes) throw std::runtime_error(message); }
void write(const fs::path& path, const std::string& text) { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file.write(text.data(), std::streamsize(text.size())); }
void junction(const fs::path& link, const fs::path& target) {
#ifdef _WIN32
    fs::create_directory(link);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    check(handle != INVALID_HANDLE_VALUE, "open junction");
    struct MountPoint { DWORD tag; WORD length, reserved, substituteOffset, substituteLength, printOffset, printLength; wchar_t path[32768]; } data{};
    const auto substitute = L"\\??\\" + fs::absolute(target).wstring(); const auto printable = fs::absolute(target).wstring();
    data.tag = IO_REPARSE_TAG_MOUNT_POINT; data.substituteLength = WORD(substitute.size() * sizeof(wchar_t));
    data.printOffset = data.substituteLength + sizeof(wchar_t); data.printLength = WORD(printable.size() * sizeof(wchar_t));
    std::copy(substitute.begin(), substitute.end(), data.path);
    std::copy(printable.begin(), printable.end(), data.path + substitute.size() + 1);
    data.length = WORD(8 + data.substituteLength + data.printLength + 2 * sizeof(wchar_t));
    DWORD written = 0; const bool ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, data.length + 8, nullptr, 0, &written, nullptr) != 0;
    CloseHandle(handle); check(ok, "create junction without symlink privilege");
#else
    fs::create_directory_symlink(target, link);
#endif
}
int main() {
    const auto root = fs::temp_directory_path() / ("prefab-skills-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        const auto skill = root / "catalog" / fs::u8path("中文技能");
        write(skill / "SKILL.md", "---\nname: \"布局助手\"\ndescription: >\n  调整布局\n  保留节点名称\n---\n# Instruction\nUse editor tools.\n");
        write(skill / "references" / "guide.md", "资源说明\n");
        write(skill / "scripts" / "example.py", "print('must never execute')\n");
        write(skill / "binary.bin", std::string("a\0b", 3));
        write(skill / "invalid.txt", std::string("\xc0\xaf", 2));
        write(skill / "large.txt", std::string(256 * 1024 + 1, 'a'));
        write(root / "outside" / "secret.txt", "outside secret");
        write(root / "outside" / "SKILL.md", "---\nname: outside\n---\n");
        junction(skill / "escape", root / "outside");
        prefab_ai::SkillCatalog catalog;
        const auto entries = catalog.scan({(root / "catalog").u8string()});
        check(entries.size() == 1 && entries[0].name == "布局助手" && entries[0].description == "调整布局 保留节点名称", "scan names/frontmatter and skip junction escape");
        check(entries[0].instructions.empty(), "catalog does not inject instructions before selection");
        std::vector<prefab_ai::SkillEntry> selected; std::string error, text;
        check(prefab_ai::SkillCatalog::load({entries[0].path}, selected, error), error);
        check(selected.size() == 1 && selected[0].instructions.find("Use editor tools") != std::string::npos, "load selected instructions");
        auto read = [&](const std::string& path) { return prefab_ai::SkillCatalog::readResource(selected, entries[0].path, path, text, error); };
        check(read("references/guide.md") && text == "资源说明\n", "read UTF-8 resource");
        auto readAs = [&](const std::string& skillPath) { return prefab_ai::SkillCatalog::readResource(selected, skillPath, "references/guide.md", text, error); };
        check(readAs(entries[0].root) && text == "资源说明\n", "a hand-written skillPath may name the skill directory");
        std::string slashed = entries[0].path; std::replace(slashed.begin(), slashed.end(), '\\', '/');
        check(readAs(slashed) && text == "资源说明\n", "a hand-written skillPath may use forward slashes");
        check(readAs(entries[0].path + "/") && text == "资源说明\n", "a trailing separator still resolves");
#ifdef _WIN32
        std::string lowered = entries[0].path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        check(readAs(lowered) && text == "资源说明\n", "skillPath is matched case-insensitively on Windows");
#endif
        check(!readAs(entries[0].root + "/.."), "reject a skillPath outside the selected skill");
        check(read("scripts/example.py") && text.find("must never execute") != std::string::npos, "scripts are inert text");
        check(!read("../outside/secret.txt"), "reject parent traversal");
        check(!read((root / "outside" / "secret.txt").u8string()), "reject absolute path");
        check(!read("references/guide.md:stream"), "reject alternate data streams");
        check(!read("escape/secret.txt") && text.empty(), "reject junction escaping skill root");
        check(!read("binary.bin"), "reject binary");
        check(!read("invalid.txt"), "reject malformed UTF-8");
        check(!read("large.txt"), "reject oversized text");
        check(!prefab_ai::SkillCatalog::readResource({}, entries[0].path, "references/guide.md", text, error), "unselected/revoked skills cannot read");
        check(!prefab_ai::SkillCatalog::load({entries[0].path, (root / "missing" / "SKILL.md").u8string()}, selected, error) && selected.empty(), "failed selection leaves no partial grant");
        fs::remove(skill / "escape"); fs::remove_all(root);
        std::printf("AI skills: %d checks passed\n", checks); return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "%s\nFixture: %s\n", e.what(), root.u8string().c_str()); return 1; }
}
