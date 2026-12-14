#include "agent_session.h"
#include "json.h"
#include "presets.h"
#include <cwctype>
#include <format>

namespace cameravfx {

namespace {
constexpr DWORD kPipeBytes = 1 << 16;
constexpr DWORD kExitWaitMs = 1500;
constexpr size_t kLoggedLineBytes = 300;

void CloseAndClear(HANDLE& h) {
    if (h) CloseHandle(h);
    h = nullptr;
}

std::string FailureText(const Json& result) {
    std::string text = result["result"].Str();
    for (const Json& error : result["errors"].Items()) text += (text.empty() ? "" : "\n") + error.Str();
    return text.empty() ? result["subtype"].Str() : text;
}

std::wstring FirstCommandToken(std::wstring_view command) {
    size_t i = 0;
    while (i < command.size() && std::iswspace(command[i])) i++;
    if (i >= command.size()) return {};
    if (command[i] == L'"') {
        const size_t close = command.find(L'"', i + 1);
        return std::wstring(command.substr(i + 1, close == std::wstring_view::npos ? close : close - i - 1));
    }
    size_t end = i;
    while (end < command.size() && !std::iswspace(command[end])) end++;
    return std::wstring(command.substr(i, end - i));
}

}

AgentProtocol ResolveAgentProtocol(AgentProtocol requested, std::wstring_view command) {
    if (requested != AgentProtocol::Auto) return requested;
    const std::wstring exe = FirstCommandToken(command);
    if (exe.empty()) return AgentProtocol::Claude;
    std::wstring stem = std::filesystem::path(exe).stem().wstring();
    for (wchar_t& c : stem) c = (wchar_t)std::towlower(c);
    if (stem == L"agy" || stem == L"antigravity") return AgentProtocol::Antigravity;
    return AgentProtocol::Claude;
}

const char* AgentProtocolName(AgentProtocol protocol) {
    return protocol == AgentProtocol::Antigravity ? "Antigravity" : "Claude Code";
}

std::string UserMessageLine(const std::string& text, AgentProtocol protocol) {
    if (protocol == AgentProtocol::Antigravity) {
        return R"({"event":"user","message":{"role":"user","content":[{"type":"text","text":)" + JsonQuote(text) + R"(}]}})" + "\n";
    }
    return R"({"type":"user","message":{"role":"user","content":[{"type":"text","text":)" + JsonQuote(text) + R"(}]},"parent_tool_use_id":null})" + "\n";
}

AgentSession::AgentSession(AgentOptions options)
    : options_(std::move(options)), protocol_(ResolveAgentProtocol(options_.protocol, options_.command)) {
    worker_ = std::thread([this] { Work(); });
}

AgentSession::~AgentSession() {
    {
        std::lock_guard<std::mutex> lk(m_);
        quit_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void AgentSession::Ask(std::string prompt, std::vector<std::filesystem::path> images) {
    {
        std::lock_guard<std::mutex> lk(m_);
        requests_.push_back({std::move(prompt), std::move(images)});
    }
    wake_.notify_all();
}

void AgentSession::Reset() {
    {
        std::lock_guard<std::mutex> lk(m_);
        reset_ = true;
    }
    wake_.notify_all();
}

bool AgentSession::PopEvent(AgentEvent& event) {
    std::unique_lock<std::mutex> lk(m_, std::try_to_lock);
    if (!lk || events_.empty()) return false;
    event = std::move(events_.front());
    events_.pop_front();
    return true;
}

void AgentSession::Push(AgentEvent event) {
    std::lock_guard<std::mutex> lk(m_);
    events_.push_back(std::move(event));
}

void AgentSession::EndTurn() {
    {
        std::lock_guard<std::mutex> lk(m_);
        busy_ = false;
    }
    wake_.notify_all();
}

void AgentSession::Work() {
    SetThreadDescription(GetCurrentThread(), L"CameraVFX agent");
    const std::string agentName = AgentProtocolName(protocol_);
    for (;;) {
        Request request;
        bool alive = false;
        {
            std::unique_lock<std::mutex> lk(m_);
            wake_.wait(lk, [&] { return quit_ || reset_ || (!requests_.empty() && !busy_); });
            if (quit_) break;
            if (reset_) {
                reset_ = false;
                busy_ = false;
                requests_.clear();
                lk.unlock();
                Shutdown();
                lk.lock();
                events_.clear();
                continue;
            }
            request = std::move(requests_.front());
            requests_.pop_front();
            alive = alive_;
        }
        if (!alive) {
            Shutdown();
            if (!Launch()) {
                Push({AgentEvent::Kind::Failed, "无法启动 " + agentName + "：" + WideToUtf8(options_.command.c_str())});
                continue;
            }
        }
        // The agent is not shown the screenshots directly: the message, in the words of the caller's template,
        // names the files to read. Those are the screenshots themselves, or what prepare made of them.
        const size_t count = request.images.size();
        std::string message = request.prompt;
        if (count) {
            if (options_.messageTemplate.empty()) {
                Push({AgentEvent::Kind::Failed, "没有消息模板，无法告诉 " + agentName + " 去读哪些文件"});
                continue;
            }
            std::vector<std::filesystem::path> files = request.images;
            if (options_.prepare) {
                Push({AgentEvent::Kind::Reading, {}, 0, 0, (int)count});
                std::vector<ShotFile> prepared = options_.prepare(request.images);
                {
                    std::lock_guard<std::mutex> lk(m_);
                    if (quit_ || reset_) continue;
                }
                prepared.resize(count, ShotFile{{}, "没有读取结果"});
                files.clear();
                for (size_t i = 0; i < count; i++)
                    if (prepared[i].error.empty()) files.push_back(std::move(prepared[i].file));
                if (files.empty()) {
                    Push({AgentEvent::Kind::Failed, count > 1 ? std::format("{} 张截图都没有读出内容：{}", count, prepared.front().error) : prepared.front().error});
                    continue;
                }
                for (size_t i = 0; i < count; i++)
                    if (!prepared[i].error.empty()) Push({AgentEvent::Kind::Skipped, std::format("第 {} 张：{}", i + 1, prepared[i].error)});
            }
            message = FillMessage(options_.messageTemplate, request.prompt, files);
        }
        const std::string line = UserMessageLine(message, protocol_);
        {
            std::lock_guard<std::mutex> lk(m_);
            busy_ = true;
            events_.push_back({AgentEvent::Kind::Asked});
        }
        if (!Write(line)) {
            Push({AgentEvent::Kind::Failed, "无法把请求写给 " + agentName});
            EndTurn();
        }
    }
    Shutdown();
}

bool AgentSession::Launch() {
    std::error_code ec;
    std::filesystem::create_directories(options_.workDir, ec);

    lastAgyDurationSec_ = 0;
    lastAgyTotalTokens_ = 0;
    lastTextStepIndex_ = -1;
    trailingNewlines_ = 2;

    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    HANDLE childStdin = nullptr, childStdout = nullptr;
    if (!CreatePipe(&childStdin, &stdinWrite_, &inheritable, 0) || !CreatePipe(&stdoutRead_, &childStdout, &inheritable, kPipeBytes)) {
        LOGE("agent: CreatePipe failed (%lu)", GetLastError());
        CloseAndClear(childStdin);
        CloseAndClear(stdinWrite_);
        return false;
    }
    SetHandleInformation(stdinWrite_, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdoutRead_, HANDLE_FLAG_INHERIT, 0);

    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job_) SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = childStdin;
    startup.hStdOutput = childStdout;
    startup.hStdError = childStdout;
    PROCESS_INFORMATION started{};
    std::wstring command = options_.command;
    const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                        options_.workDir.c_str(), &startup, &started);
    const DWORD error = GetLastError();
    CloseHandle(childStdin);
    CloseHandle(childStdout);
    if (!created) {
        LOGE("agent: cannot start '%s' (%lu); is %s installed and on PATH?", WideToUtf8(options_.command.c_str()).c_str(), error,
             AgentProtocolName(protocol_));
        Shutdown();
        return false;
    }
    if (job_) AssignProcessToJobObject(job_, started.hProcess);
    ResumeThread(started.hThread);
    CloseHandle(started.hThread);
    process_ = started.hProcess;
    {
        std::lock_guard<std::mutex> lk(m_);
        alive_ = true;
    }
    reader_ = std::thread([this] { ReadOutput(); });
    LOGI("agent (%s): started %s (pid %lu) in %s", AgentProtocolName(protocol_), WideToUtf8(options_.command.c_str()).c_str(), started.dwProcessId,
         WideToUtf8(options_.workDir.c_str()).c_str());
    return true;
}

void AgentSession::Shutdown() {
    CloseAndClear(stdinWrite_);
    if (process_ && WaitForSingleObject(process_, kExitWaitMs) != WAIT_OBJECT_0) {
        if (job_) TerminateJobObject(job_, 1);
        else TerminateProcess(process_, 1);
        WaitForSingleObject(process_, kExitWaitMs);
    }
    CloseAndClear(process_);
    CloseAndClear(job_);
    if (stdoutRead_) CancelIoEx(stdoutRead_, nullptr);
    if (reader_.joinable()) reader_.join();
    CloseAndClear(stdoutRead_);
}

bool AgentSession::Write(const std::string& line) {
    size_t sent = 0;
    while (sent < line.size()) {
        DWORD written = 0;
        if (!WriteFile(stdinWrite_, line.data() + sent, (DWORD)std::min<size_t>(line.size() - sent, kPipeBytes), &written, nullptr) || !written) return false;
        sent += written;
    }
    return true;
}

void AgentSession::ReadOutput() {
    SetThreadDescription(GetCurrentThread(), L"CameraVFX agent output");
    std::string pending;
    char buffer[kPipeBytes / 4];
    for (DWORD read = 0; ReadFile(stdoutRead_, buffer, sizeof(buffer), &read, nullptr) && read;) {
        pending.append(buffer, read);
        for (size_t eol; (eol = pending.find('\n')) != std::string::npos;) {
            HandleLine(std::string_view(pending).substr(0, eol));
            pending.erase(0, eol + 1);
        }
    }
    bool interrupted = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        alive_ = false;
        interrupted = std::exchange(busy_, false);
        if (interrupted) events_.push_back({AgentEvent::Kind::Failed, std::string(AgentProtocolName(protocol_)) + " 进程已退出"});
    }
    wake_.notify_all();
    LOGI("agent (%s): process exited%s", AgentProtocolName(protocol_), interrupted ? " in the middle of a turn" : "");
}

void AgentSession::HandleLine(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
    if (line.empty()) return;
    const std::optional<Json> parsed = Json::Parse(line);
    if (!parsed) {
        LOGW("agent: %.*s", (int)std::min(line.size(), kLoggedLineBytes), line.data());
        return;
    }
    const Json& m = *parsed;
    if (protocol_ == AgentProtocol::Antigravity) HandleAntigravityEvent(m);
    else HandleClaudeEvent(m);
}

void AgentSession::HandleClaudeEvent(const Json& m) {
    const std::string& type = m["type"].Str();
    if (type == "system" && m["subtype"].Str() == "init") {
        LOGI("agent: session %s, model %s, permission mode %s", m["session_id"].Str().c_str(), m["model"].Str().c_str(),
             m["permissionMode"].Str().c_str());
        Push({AgentEvent::Kind::Started, m["model"].Str()});
    } else if (type == "system" && m["subtype"].Str() == "thinking_tokens") {
        Push({AgentEvent::Kind::Thinking, {}, 0, 0, 0, (int)m["estimated_tokens_delta"].Num()});
    } else if (type == "assistant") {
        for (const Json& block : m["message"]["content"].Items()) {
            const std::string& kind = block["type"].Str();
            if (kind == "text" && !block["text"].Str().empty()) Push({AgentEvent::Kind::Text, block["text"].Str()});
            else if (kind == "tool_use") Push({AgentEvent::Kind::ToolUse, block["name"].Str()});
            else if (kind == "thinking") Push({AgentEvent::Kind::Thought, {}});
        }
    } else if (type == "result") {
        const bool ok = m["subtype"].Str() == "success" && !m["is_error"].Bool();
        AgentEvent e;
        e.kind = ok ? AgentEvent::Kind::Done : AgentEvent::Kind::Failed;
        e.text = ok ? m["result"].Str() : FailureText(m);
        e.costUsd = m["total_cost_usd"].Num();
        e.seconds = m["duration_ms"].Num() / 1000.0;
        e.hasCost = true;
        Push(std::move(e));
        EndTurn();
    }
}

void AgentSession::HandleAntigravityEvent(const Json& m) {
    const std::string& event = m["event"].Str();
    if (event == "init") {
        const Json& init = m["init"];
        const std::string& model = init["model"].Str();
        LOGI("agent (agy): conversation %s, model %s, permission mode %s", m["conversation_id"].Str().c_str(),
             model.empty() ? "default" : model.c_str(), init["permission_mode"].Str().c_str());
        Push({AgentEvent::Kind::Started, model});
    } else if (event == "step_update") {
        const Json& u = m["step_update"];
        const std::string& stepType = u["step_type"].Str();
        const std::string& state = u["state"].Str();
        const int stepIndex = (int)u["step_index"].Num(-1);
        if (stepType == "tool") {
            if (state == "ACTIVE") {
                std::string tool = u["tool_name"].Str();
                if (tool.empty()) tool = u["tool_info"]["name"].Str();
                if (!tool.empty()) Push({AgentEvent::Kind::ToolUse, std::move(tool)});
            }
        } else if (stepType == "thinking") {
            const int tokens = (int)u["usage"]["thinking_tokens"].Num(0);
            if (state == "DONE") {
                if (tokens > 0) Push({AgentEvent::Kind::Thinking, {}, 0, 0, 0, tokens});
                Push({AgentEvent::Kind::Thought, {}});
            } else {
                Push({AgentEvent::Kind::Thinking, {}, 0, 0, 0, tokens});
            }
        } else if (stepType == "agent_response") {
            if (!u["thinking_delta"].Str().empty() || !u["thought_delta"].Str().empty()) {
                Push({AgentEvent::Kind::Thinking, {}, 0, 0, 0, 0});
            }
            const std::string& delta = u["text_delta"].Str();
            if (!delta.empty()) {
                std::string chunk;
                if (lastTextStepIndex_ != -1 && lastTextStepIndex_ != stepIndex && trailingNewlines_ < 2)
                    chunk.assign((size_t)(2 - trailingNewlines_), '\n');
                chunk += delta;
                for (char c : delta) {
                    if (c == '\n') trailingNewlines_ = std::min(2, trailingNewlines_ + 1);
                    else if (c != '\r') trailingNewlines_ = 0;
                }
                lastTextStepIndex_ = stepIndex;
                Push({AgentEvent::Kind::TextDelta, std::move(chunk)});
            } else if (state == "DONE") {
                const int thinkingTokens = (int)u["usage"]["thinking_tokens"].Num(0);
                if (thinkingTokens > 0 && lastTextStepIndex_ != stepIndex) {
                    Push({AgentEvent::Kind::Thinking, {}, 0, 0, 0, thinkingTokens});
                    Push({AgentEvent::Kind::Thought, {}});
                }
            }
        }
    } else if (event == "result") {
        const Json& r = m["result"];
        const std::string& status = r["status"].Str();
        const std::string& error = r["error"].Str();
        const bool ok = status == "SUCCESS" && error.empty();
        const double cumSec = r["duration_seconds"].Num(0);
        const double turnSec = cumSec >= lastAgyDurationSec_ ? (cumSec - lastAgyDurationSec_) : cumSec;
        if (cumSec > 0) lastAgyDurationSec_ = cumSec;
        const int cumTokens = (int)r["usage"]["total_tokens"].Num(0);
        const int turnTokens = cumTokens >= lastAgyTotalTokens_ ? (cumTokens - lastAgyTotalTokens_) : cumTokens;
        if (cumTokens > 0) lastAgyTotalTokens_ = cumTokens;

        std::string text;
        if (ok) {
            text = r["response"].Str();
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        } else {
            text = !error.empty() ? error : !r["finished_reason"].Str().empty() ? r["finished_reason"].Str() : status;
        }
        lastTextStepIndex_ = -1;
        trailingNewlines_ = 2;

        AgentEvent e;
        e.kind = ok ? AgentEvent::Kind::Done : AgentEvent::Kind::Failed;
        e.text = std::move(text);
        e.seconds = turnSec;
        e.tokens = turnTokens;
        e.hasCost = false;
        Push(std::move(e));
        EndTurn();
    }
}

}
