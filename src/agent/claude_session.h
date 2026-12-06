#pragma once
#include "util/common.h"
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cameravfx {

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
};

struct AgentEvent {
    enum class Kind { Started, Reading, Skipped, Asked, Thinking, Thought, ToolUse, Text, Done, Failed };
    Kind kind = Kind::Started;
    std::string text;
    double costUsd = 0;
    double seconds = 0;
    int images = 0;
    // Thinking: how many tokens Claude has thought since the Thinking before, by its own estimate while it is
    // still at it. Thought says that it is through with it; what it writes next comes in one piece, later.
    int tokens = 0;
};

// One Claude Code conversation in a child process, spoken to in stream-json lines over its stdin / stdout.
// The process starts with the first Ask and lives until Reset or destruction; every call returns at once.
// A request is a prompt and screenshots. The agent is not shown them: it is told, in the words of the message
// template, which files to read. A screenshot without a file is left out (Skipped); when none is left the turn
// fails. A request without screenshots is the prompt as it is.
class ClaudeSession {
public:
    explicit ClaudeSession(AgentOptions options);
    ~ClaudeSession();
    ClaudeSession(const ClaudeSession&) = delete;
    ClaudeSession& operator=(const ClaudeSession&) = delete;

    // The images belong to one question, in the order they were taken; none makes it a plain question.
    void Ask(std::string prompt, std::vector<std::filesystem::path> images);
    void Reset();
    bool PopEvent(AgentEvent& event);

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
    void Push(AgentEvent event);
    void EndTurn();

    const AgentOptions options_;
    std::mutex m_;
    std::condition_variable wake_;
    std::deque<Request> requests_;
    std::deque<AgentEvent> events_;
    bool busy_ = false;
    bool reset_ = false;
    bool quit_ = false;
    bool alive_ = false;

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
    HANDLE stdoutRead_ = nullptr;
    std::thread reader_;
    std::thread worker_;
};

// One stream-json line: a user message that is this text and nothing else.
std::string UserMessageLine(const std::string& text);

}
