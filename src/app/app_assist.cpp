#include "app.h"
#include <format>

namespace cameravfx {

namespace {
constexpr wchar_t kScreenshotFolder[] = L"screenshots";
#if CAMERAVFX_AGENT
constexpr wchar_t kPromptsFolder[] = L"prompts";
#endif

std::filesystem::path NewScreenshotPath(const std::filesystem::path& root) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    return root / std::format(L"{:04}-{:02}-{:02}", t.wYear, t.wMonth, t.wDay) /
           std::format(L"{:02}{:02}{:02}-{:03}.png", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
}
}

void App::StartGui() {
    if (!options_.gui) return;
    screenshotDir_ = options_.screenshotDir.empty() ? std::filesystem::path(ExeDir()) / kScreenshotFolder
                                                     : std::filesystem::path(Utf8ToWide(options_.screenshotDir.c_str()));
    std::vector<std::string> labels;
#if CAMERAVFX_AGENT
    if (options_.agent) {
        presets_ = LoadPresets(options_.prompts.empty() ? std::filesystem::path(ExeDir()) / kPromptsFolder
                                                        : std::filesystem::path(Utf8ToWide(options_.prompts.c_str())));
        for (const Preset& p : presets_) labels.push_back(p.label);
    }
#endif
    LOGI("screenshots: %s; %zu preset prompt(s) for Claude Code", WideToUtf8(screenshotDir_.c_str()).c_str(), labels.size());
    gui_.Start(std::move(labels));
    guiOn_ = true;
}

void App::UpdateGui(int64_t now) {
    if (!guiOn_) {
        for (MouseEvent e; pipeline_.PopMouse(e);) {}
        return;
    }
    gui_.SetWindow({pipeline_.Display().Width(), pipeline_.Display().Height()});
    for (MouseEvent e; pipeline_.PopMouse(e);) {
        UiMouse mouse;
        mouse.kind = e.kind == MouseEvent::Kind::Down ? UiMouse::Kind::Down : e.kind == MouseEvent::Kind::Up ? UiMouse::Kind::Up
                   : e.kind == MouseEvent::Kind::Wheel ? UiMouse::Kind::Wheel : UiMouse::Kind::Move;
        mouse.x = e.x;
        mouse.y = e.y;
        mouse.right = e.right;
        mouse.wheel = e.wheel;
        gui_.OnMouse(mouse, now);
    }
    gui_.Tick(now);
    for (UiAction action; gui_.PopAction(action);) HandleUiAction(action, now);
    HandleSavedShots(now);
#if CAMERAVFX_AGENT
    HandleAgentEvents();
#endif
    pipeline_.SetSpotlight(gui_.Spotlight());
    pipeline_.SetCursorVisible(gui_.WantsCursor());
    for (OverlayFrame frame; gui_.TakeFrame(frame);) {
        if (!frame.pixels.empty()) pipeline_.SetOverlay(frame.size, frame.dirty, frame.pixels.data());
        if (!frame.visible) pipeline_.HideOverlay();
    }
}

void App::HandleUiAction(const UiAction& action, int64_t now) {
    switch (action.kind) {
    case UiAction::Kind::BeginCapture:
        if (pipeline_.Freeze()) break;
        gui_.CancelCapture();
        gui_.Toast("还没有画面可以截图", now);
        break;
    case UiAction::Kind::CancelCapture: pipeline_.Unfreeze(); break;
    case UiAction::Kind::Capture:
        TakeScreenshot(action.rect, action.preset, now);
        pipeline_.Unfreeze();
        break;
    case UiAction::Kind::QuickAsk:
        if (pipeline_.Freeze()) {
            TakeScreenshot({0, 0, (LONG)pipeline_.Display().Width(), (LONG)pipeline_.Display().Height()}, action.preset, now);
            pipeline_.Unfreeze();
        } else {
            gui_.Toast("还没有画面可以截图", now);
        }
        break;
    case UiAction::Kind::NewChat:
#if CAMERAVFX_AGENT
        if (agent_) agent_->Reset();
        waitingAnswers_.clear();
        answering_ = false;
        gui_.ClearAnswers();
        gui_.Toast("已开始新对话", now);
        LOGI("agent: new conversation");
#endif
        break;
    }
}

void App::TakeScreenshot(const RECT& windowRect, int preset, int64_t now) {
    const std::filesystem::path path = NewScreenshotPath(screenshotDir_);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool started = !ec && pipeline_.SaveFrozen(windowRect, path, [shots = savedShots_, path, preset](bool saved) {
        std::lock_guard<std::mutex> lk(shots->m);
        shots->shots.push_back({path, preset, saved});
    });
    if (started) return;
    LOGW("screenshot: nothing saved to %s (%s)", WideToUtf8(path.c_str()).c_str(), ec ? "cannot create the folder" : "the selection has no picture in it");
    gui_.Toast(ec ? "无法创建截图目录" : "选区里没有画面", now);
}

void App::HandleSavedShots(int64_t now) {
    std::deque<SavedShot> shots;
    {
        std::unique_lock<std::mutex> lk(savedShots_->m, std::try_to_lock);
        if (!lk) return;
        shots.swap(savedShots_->shots);
    }
    for (const SavedShot& shot : shots) {
        const std::string path = WideToUtf8(shot.path.c_str());
        if (!shot.saved) {
            gui_.Toast("截图保存失败：" + path, now);
            continue;
        }
        shotsSaved_++;
        LOGI("screenshot: %s", path.c_str());
        gui_.Toast("已保存 " + path, now);
#if CAMERAVFX_AGENT
        if (shot.preset >= 0 && (size_t)shot.preset < presets_.size()) AskClaude(shot.preset, shot.path);
#endif
    }
}

#if CAMERAVFX_AGENT
void App::AskClaude(int preset, const std::filesystem::path& image) {
    if (!agent_) agent_ = std::make_unique<ClaudeSession>(AgentOptions{Utf8ToWide(options_.agentCommand.c_str()), screenshotDir_});
    const Preset& p = presets_[preset];
    LOGI("agent: asking '%s' about %s", p.label.c_str(), WideToUtf8(image.filename().c_str()).c_str());
    agent_->Ask(p.prompt, image);
    waitingAnswers_.push_back(p.label);
    if (!answering_) BeginNextAnswer();
}

void App::BeginNextAnswer() {
    answering_ = !waitingAnswers_.empty();
    if (!answering_) return;
    gui_.BeginAnswer(std::move(waitingAnswers_.front()));
    gui_.SetActivity("等待 Claude…");
    waitingAnswers_.pop_front();
    answerHasText_ = false;
}

void App::HandleAgentEvents() {
    if (!agent_) return;
    for (AgentEvent e; agent_->PopEvent(e);) {
        switch (e.kind) {
        case AgentEvent::Kind::Started: break;
        case AgentEvent::Kind::Thinking: gui_.SetActivity("思考中…"); break;
        case AgentEvent::Kind::ToolUse:
            LOGI("agent: tool %s", e.text.c_str());
            gui_.SetActivity("使用工具 " + e.text + "…");
            break;
        case AgentEvent::Kind::Text:
            LOGI("agent: %s", e.text.c_str());
            answerHasText_ = true;
            gui_.AppendAnswer(std::move(e.text));
            gui_.SetActivity("回答中…");
            break;
        case AgentEvent::Kind::Done:
            if (!answerHasText_ && !e.text.empty()) {
                LOGI("agent: %s", e.text.c_str());
                gui_.AppendAnswer(std::move(e.text));
            }
            LOGI("agent: done in %.1f s, $%.4f", e.seconds, e.costUsd);
            gui_.FinishAnswer(std::format("完成 · {:.1f} s · ${:.3f}", e.seconds, e.costUsd), false);
            BeginNextAnswer();
            break;
        case AgentEvent::Kind::Failed:
            LOGW("agent: failed: %s", e.text.c_str());
            gui_.FinishAnswer("失败：" + e.text, true);
            BeginNextAnswer();
            break;
        }
    }
}
#endif

}
