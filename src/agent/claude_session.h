#pragma once
#include "util/common.h"
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace cameravfx {

struct AgentOptions {
    std::wstring command;
    std::filesystem::path workDir;
};

struct AgentEvent {
    enum class Kind { Started, Thinking, ToolUse, Text, Done, Failed };
    Kind kind = Kind::Started;
    std::string text;
    double costUsd = 0;
    double seconds = 0;
};

// One Claude Code conversation in a child process, spoken to in stream-json lines over its stdin / stdout.
// The process starts with the first Ask and lives until Reset or destruction; every call returns at once.
class ClaudeSession {
public:
    explicit ClaudeSession(AgentOptions options);
    ~ClaudeSession();
    ClaudeSession(const ClaudeSession&) = delete;
    ClaudeSession& operator=(const ClaudeSession&) = delete;

    void Ask(std::string prompt, std::filesystem::path image);
    void Reset();
    bool PopEvent(AgentEvent& event);

private:
    struct Request {
        std::string prompt;
        std::filesystem::path image;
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

}
