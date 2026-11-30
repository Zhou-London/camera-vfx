#include "check.h"
#include "agent/json.h"
#include "agent/presets.h"
#include "util/common.h"
#include <cstdio>
#include <filesystem>

using namespace cameravfx;

namespace {

bool TestJson() {
    const std::optional<Json> m = Json::Parse(
        R"({"type":"assistant","message":{"content":[{"type":"text","text":"红色 \"A\"\né😀"},{"type":"tool_use","name":"Read"}]},)"
        R"("n":-1.5e2,"ok":true,"none":null,"empty":[]})");
    if (!m) return false;
    const std::vector<Json>& blocks = (*m)["message"]["content"].Items();
    return (*m)["type"].Str() == "assistant" && blocks.size() == 2 && blocks[0]["text"].Str() == "红色 \"A\"\n\xC3\xA9\xF0\x9F\x98\x80" &&
           blocks[1]["name"].Str() == "Read" && (*m)["n"].Num() == -150 && (*m)["ok"].Bool() && (*m)["none"].IsNull() && (*m)["empty"].Items().empty() &&
           (*m)["missing"]["deeper"].Str().empty();
}

bool TestJsonRejects() {
    for (const char* bad : {"", "{", R"({"a":})", R"({"a":1,})", R"(["x" "y"])", R"("open)", R"({"a":1} trailing)", "tru"})
        if (Json::Parse(bad)) return false;
    return true;
}

bool TestJsonQuote() {
    const std::string quoted = JsonQuote("行1\n\"引号\"\\\t\x01");
    const std::optional<Json> back = Json::Parse(quoted);
    return quoted == "\"行1\\n\\\"引号\\\"\\\\\\t\\u0001\"" && back && back->Str() == "行1\n\"引号\"\\\t\x01";
}

void WriteFile(const std::filesystem::path& path, const char* text) {
    if (FILE* f = _wfopen(path.c_str(), L"wb")) {
        fputs(text, f);
        fclose(f);
    }
}

bool TestPresets() {
    const std::filesystem::path folder = std::filesystem::path(ExeDir()) / L"agent_test_prompts";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    const std::vector<Preset> fallback = LoadPresets(folder);
    std::filesystem::create_directories(folder / L"子文件夹", ec);
    WriteFile(folder / L"10 最后.md", "排在 2 后面");
    WriteFile(folder / L"2-翻译文字.TXT", "\xEF\xBB\xBF\r\n# 标题可以用井号\r\n[方括号也行]\r\n\r\n只输出译文\r\n\r\n");
    WriteFile(folder / L"1 讲解画面.md", "第一行\n第二行");
    WriteFile(folder / L"没有编号.md", "排在有编号的后面");
    WriteFile(folder / L"_停用.md", "不出现");
    WriteFile(folder / L"3 空的.md", "  \r\n");
    WriteFile(folder / L"说明.docx", "不是预设");
    const std::vector<Preset> presets = LoadPresets(folder);
    std::filesystem::remove_all(folder, ec);
    return fallback.size() == 1 && presets.size() == 4 && presets[0].label == "讲解画面" && presets[0].prompt == "第一行\n第二行" &&
           presets[1].label == "翻译文字" && presets[1].prompt == "# 标题可以用井号\n[方括号也行]\n\n只输出译文" && presets[2].label == "最后" &&
           presets[3].label == "没有编号";
}

}

int main() {
    SetLogConsole(false);
    check::Expect(TestJson(), "json: nested values, escapes and surrogate pairs");
    check::Expect(TestJsonRejects(), "json: malformed documents are rejected");
    check::Expect(TestJsonQuote(), "json: quoting round-trips");
    check::Expect(TestPresets(), "presets: one file each, order, labels, skipped files, fallback");
    LogShutdown();
    return check::Summary();
}
