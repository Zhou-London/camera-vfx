#include "presets.h"
#include "util/common.h"
#include <cwctype>

namespace cameravfx {

namespace {
constexpr size_t kMaxPresets = 9;
constexpr wchar_t kDisabledMark = L'_';
constexpr std::wstring_view kNumberSeparators = L" \t.-_、．）)";
constexpr std::string_view kBom = "\xEF\xBB\xBF";
constexpr size_t kMaxNumberDigits = 6;

struct PresetFile {
    std::filesystem::path path;
    std::wstring label;
    bool numbered = false;
    unsigned long number = 0;
};

bool Before(const PresetFile& a, const PresetFile& b) {
    if (a.numbered != b.numbered) return a.numbered;
    if (a.number != b.number) return a.number < b.number;
    return a.path.filename().native() < b.path.filename().native();
}

PresetFile Describe(const std::filesystem::path& path) {
    PresetFile f{path, path.stem().native()};
    size_t digits = 0;
    while (digits < f.label.size() && digits < kMaxNumberDigits && std::iswdigit(f.label[digits])) digits++;
    if (!digits) return f;
    f.numbered = true;
    f.number = std::wcstoul(f.label.substr(0, digits).c_str(), nullptr, 10);
    const size_t name = f.label.find_first_not_of(kNumberSeparators, digits);
    if (name != std::wstring::npos) f.label.erase(0, name);
    return f;
}

std::string ReadPrompt(const std::filesystem::path& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) text.append(buffer, n);
        fclose(f);
    }
    std::string_view body = text;
    if (body.starts_with(kBom)) body.remove_prefix(kBom.size());
    const size_t first = body.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    std::string prompt(body.substr(first, body.find_last_not_of(" \t\r\n") - first + 1));
    std::erase(prompt, '\r');
    return prompt;
}

bool IsPresetFile(const std::filesystem::directory_entry& entry) {
    std::error_code ec;
    if (!entry.is_regular_file(ec)) return false;
    const std::wstring name = entry.path().filename().native();
    std::wstring extension = entry.path().extension().native();
    for (wchar_t& c : extension) c = (wchar_t)std::towlower(c);
    return !name.empty() && name.front() != kDisabledMark && (extension == L".md" || extension == L".txt");
}
}

std::vector<Preset> LoadPresets(const std::filesystem::path& folder) {
    std::vector<PresetFile> files;
    std::error_code ec;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(folder, ec))
        if (IsPresetFile(entry)) files.push_back(Describe(entry.path()));
    std::sort(files.begin(), files.end(), Before);

    std::vector<Preset> presets;
    for (const PresetFile& f : files) {
        if (presets.size() == kMaxPresets) {
            LOGW("prompts: only the first %zu presets are used; %s and later files are ignored", kMaxPresets, WideToUtf8(f.path.filename().c_str()).c_str());
            break;
        }
        std::string prompt = ReadPrompt(f.path);
        if (prompt.empty()) LOGW("prompts: %s is empty or cannot be read", WideToUtf8(f.path.filename().c_str()).c_str());
        else presets.push_back({WideToUtf8(f.label.c_str()), std::move(prompt)});
    }
    if (presets.empty()) LOGW("prompts: no .md or .txt file in %s, so there is nothing to ask the agent", WideToUtf8(folder.c_str()).c_str());
    return presets;
}

std::string LoadMessageTemplate(const std::filesystem::path& file) {
    std::string text = ReadPrompt(file);
    const std::string name = WideToUtf8(file.c_str());
    if (text.empty()) LOGW("prompts: the message template %s is missing or empty, so the agent cannot be asked", name.c_str());
    else if (text.find(kPromptMark) == std::string::npos) LOGW("prompts: %s has no %s, so the preset itself is not sent", name.c_str(), kPromptMark.data());
    return text;
}

std::string FillMessage(std::string_view messageTemplate, std::string_view prompt, const std::vector<std::filesystem::path>& files) {
    std::string list;
    for (const std::filesystem::path& file : files) list += (list.empty() ? "" : "\n") + WideToUtf8(file.c_str());
    // The preset goes in first, so that it can name the files itself.
    std::string message(messageTemplate);
    const std::pair<std::string_view, std::string_view> marks[] = {{kPromptMark, prompt}, {kFilesMark, list}};
    for (const auto& [mark, value] : marks)
        for (size_t at = 0; (at = message.find(mark, at)) != std::string::npos; at += value.size()) message.replace(at, mark.size(), value);
    return message;
}

}
