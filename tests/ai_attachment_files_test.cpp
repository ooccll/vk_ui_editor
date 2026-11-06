#include "ai_attachment_files.h"
#include "ai_session.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        std::string out, error;
        const std::string chinese = u8"中文标注\n动态加载预制";
        check(decodeAttachmentText(chinese, out, error) && out == chinese, "UTF-8");
        check(decodeAttachmentText("\xef\xbb\xbf" + chinese, out, error) && out == chinese, "UTF-8 BOM");
        check(decodeAttachmentText(std::string("\xff\xfe\x2d\x4e\x87\x65", 6), out, error) && out == u8"中文", "UTF-16 LE");
        check(decodeAttachmentText(std::string("\xfe\xff\x4e\x2d\x65\x87", 6), out, error) && out == u8"中文", "UTF-16 BE");
        check(decodeAttachmentText("\xd6\xd0\xce\xc4", out, error) && out == u8"中文", "GB18030");
        check(decodeAttachmentText("", out, error) && out.empty(), "empty file");
        check(!decodeAttachmentText(std::string("abc\0def", 7), out, error), "binary control rejected");
        check(!decodeAttachmentText(std::string("\xff\xfe\x00\xd8", 4), out, error), "invalid surrogate rejected");
        check(!decodeAttachmentText("\xff\xfe\x01", out, error), "odd UTF-16 rejected");
        check(!decodeAttachmentText("\xef\xbb\xbf\xff", out, error), "invalid BOM UTF-8 rejected");
        check(!decodeAttachmentText("\x81", out, error), "incomplete GB18030 rejected");
        check(!decodeAttachmentText(std::string(textFileBytesLimit + 1, 'a'), out, error), "UTF-8 budget");
        const auto paths = parseAttachmentPaths(u8"\"C:\\有 空格\\a.png\"、\"C:\\中文，标注.json\"\r\nC:\\文件 名.txt");
        check(paths.size() == 3 && paths[0] == u8"C:\\有 空格\\a.png" && paths[2] == u8"C:\\文件 名.txt", "path list");
        check(parseAttachmentPaths(u8"\"C:\\文件、标注.json\"").size() == 1, "quoted punctuation");
        check(parseAttachmentPaths("hello C:\\test.txt").empty(), "ordinary prose");
        check(parseAttachmentPaths("\"C:\\test.txt\" please read").empty(), "mixed prose");
        check(parseAttachmentPaths("\"C:\\test.txt").empty(), "unclosed quote");
        check(parseAttachmentPaths("C:\\test.txt\nnot a path").empty(), "partial list rejected");
        check(parseAttachmentPaths("\\\\server\\share\\file.txt").size() == 1, "UNC");
        check(fileAttachmentMime("x.JSON") == "application/json" && fileAttachmentMime("x.cpp") == "text/plain", "text types");
        check(fileAttachmentMime("x.PNG") == "image/png" && fileAttachmentMime("x.pdf").empty(), "image and unsupported types");
        const auto dir = std::filesystem::current_path() / "tests/out/ai_attachment_files";
        std::filesystem::create_directories(dir);
        const auto path = dir / std::filesystem::u8path(u8"中文 文本.json");
        { std::ofstream stream(path, std::ios::binary); stream << chinese; }
        check(readAttachmentFile(path.u8string(), textFileBytesLimit, out, error) && out == chinese, "bounded file read");
        check(!readAttachmentFile(path.u8string(), 2, out, error), "oversized file");
        check(!readAttachmentFile(dir.u8string(), textFileBytesLimit, out, error), "directory rejected");
        check(!readAttachmentFile((dir / "missing.txt").u8string(), textFileBytesLimit, out, error), "missing file");
        PromptContent prompt; prompt.text = "request"; prompt.textFiles.push_back({u8"标注.json", "{invalid json\n\"quoted\"}"});
        auto sent = promptWithTextFiles(prompt); auto start = sent.find("[{\"name\""); auto end = sent.rfind(']');
        auto decoded = nlohmann::ordered_json::parse(sent.substr(start, end-start+1));
        check(decoded[0]["content"] == prompt.textFiles[0].text && decoded[0]["name"] == prompt.textFiles[0].name, "lossless prompt encoding");
        std::cout << "PASS attachment parsing, encodings, bounded reads and lossless content\n"; return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
