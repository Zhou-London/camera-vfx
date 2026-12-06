#include "check.h"
#include "agent/claude_session.h"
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
    WriteFile(folder / kTextMessageFile, "\xEF\xBB\xBF\r\n读 {files}\r\n{prompt}\r\n\r\n");
    const std::vector<Preset> presets = LoadPresets(folder);
    const std::string textMessage = LoadMessageTemplate(folder / kTextMessageFile), pictureMessage = LoadMessageTemplate(folder / kPictureMessageFile);
    std::filesystem::remove_all(folder, ec);
    return textMessage == "读 {files}\n{prompt}" && pictureMessage.empty() && fallback.empty() && presets.size() == 4 && presets[0].label == "讲解画面" && presets[0].prompt == "第一行\n第二行" &&
           presets[1].label == "翻译文字" && presets[1].prompt == "# 标题可以用井号\n[方括号也行]\n\n只输出译文" && presets[2].label == "最后" &&
           presets[3].label == "没有编号";
}

std::optional<Json> ParseLine(const std::string& line) {
    if (line.empty() || line.back() != '\n' || line.find('\n') != line.size() - 1) return std::nullopt;
    return Json::Parse(std::string_view(line).substr(0, line.size() - 1));
}

bool TestUserMessage() {
    const std::string text = "读\nC:\\shots\\1.md\n\n翻译 \"引号\"";
    const std::optional<Json> message = ParseLine(UserMessageLine(text));
    if (!message) return false;
    const std::vector<Json>& blocks = (*message)["message"]["content"].Items();
    return (*message)["type"].Str() == "user" && (*message)["message"]["role"].Str() == "user" && blocks.size() == 1 && blocks[0]["type"].Str() == "text" &&
           blocks[0]["text"].Str() == text;
}

// Whatever is said to Claude is in the files: the template gets the preset and the file list put in, nothing more.
bool TestFillMessage() {
    const std::vector<std::filesystem::path> two = {L"C:\\截图\\1.md", L"C:\\截图\\2.md"}, one = {L"x.png"};
    return FillMessage("读\n{files}\n\n{prompt}", "翻译", two) == "读\nC:\\截图\\1.md\nC:\\截图\\2.md\n\n翻译" &&
           FillMessage("{prompt}", "看 {files} 再答", one) == "看 x.png 再答" && FillMessage("{prompt}!", "a{prompt}b", one) == "a{prompt}b!" &&
           FillMessage("{files}|{files}", "", one) == "x.png|x.png" && FillMessage("原样", "翻译", two) == "原样" && FillMessage("", "翻译", two).empty();
}

// A stand-in for Claude Code: answers every line with the number of content blocks and the text of the first.
constexpr char kEchoAgent[] =
    "[Console]::InputEncoding = New-Object System.Text.UTF8Encoding $false\n"
    "[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false\n"
    "while (($line = [Console]::In.ReadLine()) -ne $null) {\n"
    "  $content = @(($line | ConvertFrom-Json).message.content)\n"
    "  $reply = @{ type = 'result'; subtype = 'success'; is_error = $false; total_cost_usd = 0; duration_ms = 1 }\n"
    "  $reply.result = [string]$content.Count + ' block: ' + $content[0].text\n"
    "  [Console]::Out.WriteLine(($reply | ConvertTo-Json -Compress))\n"
    "  [Console]::Out.Flush()\n"
    "}\n";

using Seen = std::vector<std::pair<AgentEvent::Kind, std::string>>;

Seen RunSession(ClaudeSession& session, int turns) {
    Seen seen;
    const int64_t deadline = Qpc::Now() + Qpc::FromMs(60000);
    while (turns > 0 && Qpc::Now() < deadline) {
        AgentEvent e;
        if (!session.PopEvent(e)) {
            Sleep(10);
            continue;
        }
        turns -= e.kind == AgentEvent::Kind::Done || e.kind == AgentEvent::Kind::Failed;
        seen.emplace_back(e.kind, e.text);
    }
    return seen;
}

bool TestSession() {
    using Kind = AgentEvent::Kind;
    const std::filesystem::path folder = std::filesystem::path(ExeDir()) / L"agent_test_session";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder, ec);
    WriteFile(folder / L"echo_agent.ps1", kEchoAgent);
    const std::wstring command = L"powershell -NoProfile -ExecutionPolicy Bypass -File \"" + (folder / L"echo_agent.ps1").wstring() + L"\"";
    const std::string words = "READ\n{files}\nTHEN {prompt}";
    auto got = [&](const std::string& prompt, const std::vector<std::filesystem::path>& files) { return "1 block: " + FillMessage(words, prompt, files); };

    Seen prepared, asTheyAre, withoutWords;
    int read = 0;
    {
        // The screenshots are turned into other files first (their text): Claude is handed those.
        AgentOptions options{command, folder, words};
        options.prepare = [&](const std::vector<std::filesystem::path>& images) {
            std::vector<ShotFile> files;
            for (std::filesystem::path image : images)
                files.push_back(image.filename() == L"blank.png" ? ShotFile{{}, "没有文字"} : ShotFile{image.replace_extension(L".md"), {}});
            read += (int)images.size();
            return files;
        };
        ClaudeSession session(std::move(options));
        session.Ask("ask", {folder / L"page.png"});
        session.Ask("ask", {folder / L"blank.png"});
        session.Ask("plain", {});
        session.Ask("ask", {folder / L"page.png", folder / L"blank.png", folder / L"next.png"});
        prepared = RunSession(session, 4);
    }
    {
        ClaudeSession session(AgentOptions{command, folder, words});
        session.Ask("ask", {folder / L"a.png", folder / L"b.png"});
        asTheyAre = RunSession(session, 1);
    }
    {
        ClaudeSession session(AgentOptions{command, folder});
        session.Ask("ask", {folder / L"a.png"});
        session.Ask("plain", {});
        withoutWords = RunSession(session, 2);
    }
    std::filesystem::remove_all(folder, ec);
    const Seen expectedPrepared = {{Kind::Reading, ""},
                                   {Kind::Asked, ""},
                                   {Kind::Done, got("ask", {folder / L"page.md"})},
                                   {Kind::Reading, ""},
                                   {Kind::Failed, "没有文字"},
                                   {Kind::Asked, ""},
                                   {Kind::Done, "1 block: plain"},
                                   {Kind::Reading, ""},
                                   {Kind::Skipped, "第 2 张：没有文字"},
                                   {Kind::Asked, ""},
                                   {Kind::Done, got("ask", {folder / L"page.md", folder / L"next.md"})}};
    const Seen expectedAsTheyAre = {{Kind::Asked, ""}, {Kind::Done, got("ask", {folder / L"a.png", folder / L"b.png"})}};
    return read == 5 && prepared == expectedPrepared && asTheyAre == expectedAsTheyAre && withoutWords.size() == 3 &&
           withoutWords[0].first == Kind::Failed && withoutWords[2] == std::pair<Kind, std::string>{Kind::Done, "1 block: plain"};
}

// A stand-in that thinks before it answers, in the lines Claude Code writes: estimates of how much it has thought
// while it is at it, a line that is none of the session's business, then the thinking block without its text.
constexpr char kThinkingAgent[] =
    "while (($line = [Console]::In.ReadLine()) -ne $null) {\n"
    "  foreach ($reply in @(\n"
    "    '{\"type\":\"system\",\"subtype\":\"thinking_tokens\",\"estimated_tokens\":50,\"estimated_tokens_delta\":50}',\n"
    "    '{\"type\":\"system\",\"subtype\":\"status\",\"status\":\"requesting\"}',\n"
    "    '{\"type\":\"system\",\"subtype\":\"thinking_tokens\",\"estimated_tokens\":223,\"estimated_tokens_delta\":173}',\n"
    "    '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"x\"}]}}',\n"
    "    '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"ok\",\"total_cost_usd\":0,\"duration_ms\":1}')) {\n"
    "    [Console]::Out.WriteLine($reply)\n"
    "  }\n"
    "  [Console]::Out.Flush()\n"
    "}\n";

bool TestThinking() {
    using Kind = AgentEvent::Kind;
    const std::filesystem::path folder = std::filesystem::path(ExeDir()) / L"agent_test_thinking";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder, ec);
    WriteFile(folder / L"thinking_agent.ps1", kThinkingAgent);
    std::vector<std::pair<Kind, int>> seen;
    {
        ClaudeSession session(
            AgentOptions{L"powershell -NoProfile -ExecutionPolicy Bypass -File \"" + (folder / L"thinking_agent.ps1").wstring() + L"\"", folder});
        session.Ask("plain", {});
        const int64_t deadline = Qpc::Now() + Qpc::FromMs(60000);
        for (bool done = false; !done && Qpc::Now() < deadline;) {
            AgentEvent e;
            if (!session.PopEvent(e)) {
                Sleep(10);
                continue;
            }
            done = e.kind == Kind::Done || e.kind == Kind::Failed;
            seen.emplace_back(e.kind, e.tokens);
        }
    }
    std::filesystem::remove_all(folder, ec);
    return seen == std::vector<std::pair<Kind, int>>{{Kind::Asked, 0}, {Kind::Thinking, 50}, {Kind::Thinking, 173}, {Kind::Thought, 0}, {Kind::Done, 0}};
}
}

int main() {
    SetLogConsole(false);
    check::Expect(TestJson(), "json: nested values, escapes and surrogate pairs");
    check::Expect(TestJsonRejects(), "json: malformed documents are rejected");
    check::Expect(TestJsonQuote(), "json: quoting round-trips");
    check::Expect(TestPresets(), "presets: one file each, order, labels, skipped files; no files, no presets; the message template is not a preset");
    check::Expect(TestUserMessage(), "user message: one text block holding the text as it is");
    check::Expect(TestFillMessage(), "message template: the preset and the files go in where the template says, a preset may name the files itself");
    check::Expect(TestSession(), "session: Claude is told which files to read in the template's words; a screenshot without a file is left out");
    check::Expect(TestThinking(), "session: while Claude thinks, each estimate of how much is passed on, then that it is through; lines it has no use for are skipped");
    LogShutdown();
    return check::Summary();
}
