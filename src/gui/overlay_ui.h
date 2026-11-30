#pragma once
#include "gamepad.h"
#include "util/common.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cameravfx {

struct UiMouse {
    enum class Kind { Move, Down, Up, Wheel };
    Kind kind = Kind::Move;
    int x = 0, y = 0;
    bool right = false;
    int wheel = 0;
};

struct UiAction {
    enum class Kind { BeginCapture, CancelCapture, Capture, QuickAsk, NewChat };
    static constexpr int kSaveOnly = -1;
    Kind kind = Kind::BeginCapture;
    RECT rect{};
    int preset = kSaveOnly;
};

struct OverlayFrame {
    FrameSize size;
    bool visible = false;
    RECT dirty{};
    std::vector<uint8_t> pixels;
};

// The controls drawn over the picture, sized for a television: toolbar, screenshot selection, preset menu and the
// panel with Claude's answers (Markdown). Everything can be reached with a pointer (mouse or touch) or a gamepad;
// the keyboard only offers shortcuts. Input and model updates only change state; a thread of its own draws it
// (Direct2D in software) into premultiplied BGRA frames that the caller uploads. The selection rectangle itself
// is left to the caller.
class OverlayUi {
public:
    OverlayUi();
    ~OverlayUi();
    void Start(std::vector<std::string> presetLabels);
    void Stop();

    void SetWindow(FrameSize size);
    void Tick(int64_t now);
    bool OnKey(int vk);
    void OnMouse(const UiMouse& e, int64_t now);
    void OnPad(const PadEvent& e, int64_t now);
    bool PopAction(UiAction& action);
    void CancelCapture();

    void BeginAnswer(std::string title);
    void SetActivity(std::string text);
    void AppendAnswer(std::string text);
    void FinishAnswer(std::string status, bool failed);
    void ClearAnswers();
    void Toast(std::string text, int64_t now);

    std::optional<RECT> Spotlight() const;
    bool WantsCursor() const;
    bool TakeFrame(OverlayFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}
