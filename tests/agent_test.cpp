#include "check.h"
#include "agent/json.h"
#include "agent/presets.h"
#include "util/common.h"
#include <cstdio>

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

bool TestPresets() {
    const std::wstring path = ExeDir() + L"\\agent_test_prompts.txt";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fputs("\xEF\xBB\xBF# comment\r\nignored before the first section\r\n[ 讲解 ]\r\n第一行\r\n\r\n第二行\r\n# skipped\r\n[empty]\r\n\r\n[翻译]\r\n只输出译文\r\n", f);
    fclose(f);
    const std::vector<Preset> presets = LoadPresets(path);
    _wremove(path.c_str());
    const std::vector<Preset> fallback = LoadPresets(path);
    return presets.size() == 2 && presets[0].label == "讲解" && presets[0].prompt == "第一行\n\n第二行" && presets[1].label == "翻译" &&
           presets[1].prompt == "只输出译文" && fallback.size() == 1;
}

}

int main() {
    SetLogConsole(false);
    check::Expect(TestJson(), "json: nested values, escapes and surrogate pairs");
    check::Expect(TestJsonRejects(), "json: malformed documents are rejected");
    check::Expect(TestJsonQuote(), "json: quoting round-trips");
    check::Expect(TestPresets(), "presets: sections, comments, BOM, fallback");
    LogShutdown();
    return check::Summary();
}
