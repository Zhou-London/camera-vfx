#include "presets.h"
#include "util/common.h"

namespace cameravfx {

namespace {
constexpr size_t kMaxPresets = 9;
constexpr char kCommentMark = '#';

std::string_view Trimmed(std::string_view s) {
    const size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

std::vector<Preset> ParsePresets(std::string_view text) {
    std::vector<Preset> presets;
    while (!text.empty()) {
        const size_t eol = text.find('\n');
        const std::string_view raw = text.substr(0, eol);
        text.remove_prefix(eol == std::string_view::npos ? text.size() : eol + 1);
        const std::string_view line = Trimmed(raw);
        if (!line.empty() && line.front() == kCommentMark) continue;
        if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
            presets.push_back({std::string(Trimmed(line.substr(1, line.size() - 2))), {}});
            continue;
        }
        if (presets.empty()) continue;
        std::string& prompt = presets.back().prompt;
        if (!prompt.empty()) prompt += '\n';
        prompt += line;
    }
    for (Preset& p : presets) p.prompt = std::string(Trimmed(p.prompt));
    std::erase_if(presets, [](const Preset& p) { return p.label.empty() || p.prompt.empty(); });
    if (presets.size() > kMaxPresets) presets.resize(kMaxPresets);
    return presets;
}
}

std::vector<Preset> LoadPresets(const std::wstring& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) text.append(buffer, n);
        fclose(f);
    } else {
        LOGW("prompts: cannot read %s; using the built-in prompt", WideToUtf8(path.c_str()).c_str());
    }
    constexpr std::string_view kBom = "\xEF\xBB\xBF";
    std::string_view body = text;
    if (body.starts_with(kBom)) body.remove_prefix(kBom.size());
    std::vector<Preset> presets = ParsePresets(body);
    if (presets.empty()) presets.push_back({"讲解画面", "这是我正在看的画面的截图。用简洁的中文说明画面里正在发生什么、有哪些关键信息。用纯文本回答，不要用 Markdown。"});
    return presets;
}

}
