#include "app.h"
#include <format>

namespace cameravfx {

namespace {
constexpr wchar_t kScreenshotFolder[] = L"screenshots";
#if CAMERAVFX_AGENT
constexpr wchar_t kPromptsFolder[] = L"prompts";
constexpr char kWaiting[] = "等待 Claude…";
constexpr char kThinking[] = "思考中…";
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
    [[maybe_unused]] bool readsText = false;
#if CAMERAVFX_OCR
    if (options_.agent && options_.ocr) {
        ocr_ = std::make_unique<OcrService>(OcrOptions{options_.ocrUrl, options_.ocrTimeoutSec});
        readsText = true;
        LOGI("ocr: Claude Code is given each screenshot as a Markdown file written by the OXR service at %s, not the picture", options_.ocrUrl.c_str());
    }
#endif
#if CAMERAVFX_AGENT
    if (options_.agent) {
        const std::filesystem::path folder =
            options_.prompts.empty() ? std::filesystem::path(ExeDir()) / kPromptsFolder : std::filesystem::path(Utf8ToWide(options_.prompts.c_str()));
        presets_ = LoadPresets(folder);
        for (const Preset& p : presets_) labels.push_back(p.label);
        messageTemplate_ = LoadMessageTemplate(folder / (readsText ? kTextMessageFile : kPictureMessageFile));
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
    HandleAgentEvents(now);
#endif
#if CAMERAVFX_OCR
    ShowOcrState(now);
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
        if (HeldCount() > 0) {
            shotSteps_.push_back({ShotStep::Kind::AskHeld, {}, action.preset});
        } else if (pipeline_.Freeze()) {
            TakeScreenshot({0, 0, (LONG)pipeline_.Display().Width(), (LONG)pipeline_.Display().Height()}, action.preset, now);
            pipeline_.Unfreeze();
        } else {
            gui_.Toast("还没有画面可以截图", now);
        }
        break;
    case UiAction::Kind::ClearHeld: shotSteps_.push_back({ShotStep::Kind::DropHeld}); break;
    case UiAction::Kind::NewChat:
        heldShots_.clear();
        for (ShotStep& step : shotSteps_)
            if (step.preset == UiAction::kHold) step.preset = UiAction::kSaveOnly;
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

int App::HeldCount() const {
    int held = (int)heldShots_.size();
    for (const ShotStep& step : shotSteps_) held = step.kind == ShotStep::Kind::Shot && step.preset < 0 ? held + (step.preset == UiAction::kHold) : 0;
    return held;
}

void App::TakeScreenshot(const RECT& windowRect, int preset, int64_t now) {
    if (preset == UiAction::kHold && HeldCount() >= kMaxHeldShots) {
        gui_.Toast(std::format("最多暂存 {} 张：先选预设提问，或点「清空」", kMaxHeldShots), now);
        return;
    }
    const std::filesystem::path path = NewScreenshotPath(screenshotDir_);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool started = !ec && pipeline_.SaveFrozen(windowRect, path, [shots = savedShots_, path](bool saved) {
        std::lock_guard<std::mutex> lk(shots->m);
        shots->shots.push_back({path, saved});
    });
    if (started) {
        shotSteps_.push_back({ShotStep::Kind::Shot, path, preset});
        return;
    }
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
    for (const SavedShot& shot : shots)
        for (ShotStep& step : shotSteps_)
            if (step.kind == ShotStep::Kind::Shot && step.path == shot.path) step.saved = shot.saved;
    for (; !shotSteps_.empty() && (shotSteps_.front().kind != ShotStep::Kind::Shot || shotSteps_.front().saved); shotSteps_.pop_front())
        FinishShotStep(shotSteps_.front(), now);
    gui_.SetHeld(HeldCount());
}

void App::FinishShotStep(const ShotStep& step, int64_t now) {
    std::vector<std::filesystem::path> asked;
    if (step.kind == ShotStep::Kind::DropHeld) {
        if (!heldShots_.empty()) gui_.Toast(std::format("已清空暂存的 {} 张截图（文件还在）", heldShots_.size()), now);
        heldShots_.clear();
        return;
    }
    if (step.kind == ShotStep::Kind::AskHeld) {
        asked.swap(heldShots_);
    } else {
        const std::string path = WideToUtf8(step.path.c_str());
        if (!*step.saved) {
            gui_.Toast("截图保存失败：" + path, now);
            return;
        }
        shotsSaved_++;
        LOGI("screenshot: %s", path.c_str());
        if (step.preset == UiAction::kHold) {
            heldShots_.push_back(step.path);
            gui_.Toast(std::format("已暂存第 {} 张：翻页后继续截，截到最后一张时选预设提问", heldShots_.size()), now);
            return;
        }
        gui_.Toast("已保存 " + path, now);
        if (step.preset < 0) return;
        asked.swap(heldShots_);
        asked.push_back(step.path);
    }
#if CAMERAVFX_AGENT
    if (!asked.empty() && (size_t)step.preset < presets_.size()) AskClaude(step.preset, std::move(asked), now);
#endif
}

#if CAMERAVFX_AGENT
void App::AskClaude(int preset, std::vector<std::filesystem::path> images, int64_t now) {
    if (!agent_) {
        AgentOptions agent{Utf8ToWide(options_.agentCommand.c_str()), screenshotDir_, messageTemplate_};
#if CAMERAVFX_OCR
        if (ocr_)
            agent.prepare = [ocr = ocr_.get()](const std::vector<std::filesystem::path>& shots) {
                std::vector<ShotFile> files;
                for (OcrText& read : ocr->ReadAll(shots)) files.push_back({std::move(read.file), std::move(read.error)});
                return files;
            };
#endif
        agent_ = std::make_unique<ClaudeSession>(std::move(agent));
    }
    const Preset& p = presets_[preset];
    const size_t count = images.size();
    LOGI("agent: asking '%s' about %zu screenshot(s), the last one %s", p.label.c_str(), count, WideToUtf8(images.back().filename().c_str()).c_str());
    agent_->Ask(p.prompt, std::move(images));
    waitingAnswers_.push_back(count > 1 ? std::format("{}（{} 张截图）", p.label, count) : p.label);
    if (!answering_) BeginNextAnswer(now);
}

void App::BeginNextAnswer(int64_t now) {
    answering_ = !waitingAnswers_.empty();
    if (!answering_) return;
    gui_.BeginAnswer(std::move(waitingAnswers_.front()));
    waitingAnswers_.pop_front();
    answerHasText_ = false;
    answerStart_ = now;
    activityShown_ = false;
    thinkingTokens_ = 0;
    SetActivity(kWaiting, now);
}

void App::SetActivity(std::string activity, int64_t now) {
    if (activity != activity_) activityShown_ = false;
    activity_ = std::move(activity);
    ShowActivity(now);
}

// The line under an answer in the making: what Claude is at, for how long the question has been out and, while it
// thinks, how much it has thought. It is one line that is rewritten, when Claude turns to something else and
// otherwise once a second, so that a long wait shows life without filling the panel.
void App::ShowActivity(int64_t now) {
    if (!answering_) return;
    const int sec = (int)Qpc::ToSec(now - answerStart_);
    if (activityShown_ && sec == activitySec_) return;
    activityShown_ = true;
    activitySec_ = sec;
    std::string line = activity_;
    if (sec > 0) line += std::format(" · {} s", sec);
    if (activity_ == kThinking && thinkingTokens_ > 0) line += std::format(" · 约 {} tokens", thinkingTokens_);
    gui_.SetActivity(std::move(line));
}

void App::HandleAgentEvents(int64_t now) {
    if (!agent_) return;
    for (AgentEvent e; agent_->PopEvent(e);) {
        switch (e.kind) {
        case AgentEvent::Kind::Started: break;
        case AgentEvent::Kind::Reading: SetActivity(e.images > 1 ? std::format("识别 {} 张截图里的文字…", e.images) : "识别文字…", now); break;
        case AgentEvent::Kind::Skipped:
            LOGW("agent: left out of the question: %s", e.text.c_str());
            gui_.Toast("没有用上 " + e.text, now);
            break;
        case AgentEvent::Kind::Asked: SetActivity(kWaiting, now); break;
        case AgentEvent::Kind::Thinking:
            thinkingTokens_ += e.tokens;
            SetActivity(kThinking, now);
            break;
        case AgentEvent::Kind::Thought: SetActivity("思考完毕，输出中…", now); break;
        case AgentEvent::Kind::ToolUse:
            LOGI("agent: tool %s", e.text.c_str());
            SetActivity("使用工具 " + e.text + "…", now);
            break;
        case AgentEvent::Kind::Text:
            LOGI("agent: %s", e.text.c_str());
            answerHasText_ = true;
            gui_.AppendAnswer(std::move(e.text));
            SetActivity("回答中…", now);
            break;
        case AgentEvent::Kind::Done:
            if (!answerHasText_ && !e.text.empty()) {
                LOGI("agent: %s", e.text.c_str());
                gui_.AppendAnswer(std::move(e.text));
            }
            LOGI("agent: done in %.1f s, $%.4f", e.seconds, e.costUsd);
            gui_.FinishAnswer(std::format("完成 · {:.1f} s · ${:.3f}", e.seconds, e.costUsd), false);
            BeginNextAnswer(now);
            break;
        case AgentEvent::Kind::Failed:
            LOGW("agent: failed: %s", e.text.c_str());
            gui_.FinishAnswer("失败：" + e.text, true);
            BeginNextAnswer(now);
            break;
        }
    }
    ShowActivity(now);
}
#endif

#if CAMERAVFX_OCR
void App::ShowOcrState(int64_t now) {
    if (!ocr_) return;
    const OcrState state = ocr_->State();
    if (state == ocrShown_) return;
    if (state == OcrState::Unreachable) gui_.Toast("OCR 服务没有连上，Claude 读不到截图里的文字", now);
    else if (ocrShown_ == OcrState::Unreachable) gui_.Toast("OCR 服务已连上", now);
    ocrShown_ = state;
}
#endif

}
