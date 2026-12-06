#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cameravfx {

struct Preset {
    std::string label;
    std::string prompt;
};

// One preset per .md or .txt file in the folder: the whole file is the prompt, the file name without its
// leading number is the label and that number sets the order. Files starting with '_' are left out.
std::vector<Preset> LoadPresets(const std::filesystem::path& folder);

// Every word the agent is sent comes from the prompts folder. Besides the presets it holds the message templates:
// what the program says around a preset to hand over the files to read. One for the screenshots' text (.md files),
// one for the screenshots themselves (pictures). In a template {prompt} stands for the preset and {files} for the
// files, one full path per line; a preset may use {files} too.
inline constexpr wchar_t kTextMessageFile[] = L"_消息模板-文本.md";
inline constexpr wchar_t kPictureMessageFile[] = L"_消息模板-图片.md";
inline constexpr std::string_view kPromptMark = "{prompt}";
inline constexpr std::string_view kFilesMark = "{files}";

// The template as written, without the blank lines around it; empty when the file is missing or blank.
std::string LoadMessageTemplate(const std::filesystem::path& file);
std::string FillMessage(std::string_view messageTemplate, std::string_view prompt, const std::vector<std::filesystem::path>& files);

}
