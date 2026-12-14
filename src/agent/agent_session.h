#pragma once
#include "util/common.h"
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cameravfx {

class Json;

enum class AgentProtocol { Auto, Claude, Antigravity };

AgentProtocol ResolveAgentProtocol(AgentProtocol requested, std::wstring_view command);
const char* AgentProtocolName(AgentProtocol protocol);

// The file the agent is to read for one screenshot. With an error there is none and the screenshot is left out.
struct ShotFile {
    std::filesystem::path file;
    std::string error;
};

struct AgentOptions {
    std::wstring command;
    std::filesystem::path workDir;
    // What is said to the agent around a prompt to hand it the files of a request: the caller's text with
    // {prompt} and {files} in it (see FillMessage). The session has no wording of its own.
    std::string messageTemplate;
    // Set: the screenshots of a request go through it together, and the agent is handed the files it names
    // instead of the screenshots themselves, one ShotFile per screenshot in their order. It runs on the session's
    // own thread and may take its time.
    std::function<std::vector<ShotFile>(const std::vector<std::filesystem::path>&)> prepare;
    AgentProtocol protocol = AgentProtocol::Auto;
};

struct AgentEvent {
    enum class Kind { Started, Reading, Skipped, Asked, Thinking, Thought, ToolUse, Text, TextDelta, Done, Failed };
    Kind kind = Kind::Started;
    std::string text;
    double costUsd = 0;
    double seconds = 0;
    int images = 0;
    // Thinking: how many tokens the agent has thought since the Thinking before, by its own estimate while it is
    // still at it. Done (when !hasCost): total tokens consumed by the turn if reported.
    int tokens = 0;
    bool hasCost = false;
};

// One AI CLI conversation (Claude Code or Antigravity agy) in a child process, spoken to in stream-json lines
// over its stdin / stdout. The process starts with the first Ask and lives until Reset or destruction; every call
// returns at once. A request is a prompt and screenshots. The agent is not shown them: it is told, in the words
// of the message template, which files to read. A screenshot without a file is left out (Skipped); when none is
// left the turn fails. A request without screenshots is the prompt as it is.
class AgentSession {
public:
    explicit AgentSession(AgentOptions options);
    ~AgentSession();
    AgentSession(const AgentSession&) = delete;
    AgentSession& operator=(const AgentSession&) = delete;

    // The images belong to one question, in the order they were taken; none makes it a plain question.
    void Ask(std::string prompt, std::vector<std::filesystem::path> images);
    void Reset();
    bool PopEvent(AgentEvent& event);
    AgentProtocol Protocol() const { return protocol_; }

private:
    struct Request {
        std::string prompt;
        std::vector<std::filesystem::path> images;
    };

    void Work();
    bool Launch();
    void Shutdown();
    bool Write(const std::string& line);
    void ReadOutput();
    void HandleLine(std::string_view line);
    void HandleClaudeEvent(const Json& m);
    void HandleAntigravityEvent(const Json& m);
    void Push(AgentEvent event);
    void EndTurn();

    const AgentOptions options_;
    const AgentProtocol protocol_;
    std::mutex m_;
    std::condition_variable wake_;
    std::deque<Request> requests_;
    std::deque<AgentEvent> events_;
    bool busy_ = false;
    bool reset_ = false;
    bool quit_ = false;
    bool alive_ = false;

    // Antigravity stream-json tracks cumulative duration & tokens across turns in one conversation.
    double lastAgyDurationSec_ = 0;
    int lastAgyTotalTokens_ = 0;
    int lastTextStepIndex_ = -1;
    int trailingNewlines_ = 2;

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
    HANDLE stdoutRead_ = nullptr;
    std::thread reader_;
    std::thread worker_;
};

// One stream-json line: a user message that is this text and nothing else.
std::string UserMessageLine(const std::string& text, AgentProtocol protocol = AgentProtocol::Claude);

}
