#include "check.h"
#include "gui/overlay_ui.h"

using namespace cameravfx;

namespace {

constexpr FrameSize kWindow{1920, 1080};
constexpr int kFrameWaitMs = 3000;

struct Ui {
    OverlayUi ui;
    int64_t now = Qpc::Now();
    Ui() {
        ui.SetWindow(kWindow);
        ui.Start({"讲解", "翻译"});
        ui.Tick(now);
    }
    void Pad(PadEvent::Kind kind) { ui.OnPad({kind}, now += Qpc::FromMs(20)); }
    void Sticks(float leftX, float leftY, float rightX, float rightY, float seconds) {
        PadEvent e;
        e.leftX = leftX;
        e.leftY = leftY;
        e.rightX = rightX;
        e.rightY = rightY;
        e.seconds = seconds;
        ui.OnPad(e, now += Qpc::FromMs(20));
    }
    void Mouse(UiMouse::Kind kind, int x, int y) { ui.OnMouse({kind, x, y}, now += Qpc::FromMs(20)); }
    std::optional<UiAction> Action() {
        UiAction a;
        return ui.PopAction(a) ? std::optional<UiAction>(a) : std::nullopt;
    }
    bool Next(UiAction::Kind kind, int preset = UiAction::kSaveOnly) {
        const std::optional<UiAction> a = Action();
        return a && a->kind == kind && a->preset == preset;
    }
};

bool Same(const std::optional<RECT>& r, LONG left, LONG top, LONG right, LONG bottom) {
    return r && r->left == left && r->top == top && r->right == right && r->bottom == bottom;
}

bool TestPadScreenshot() {
    Ui u;
    u.Pad(PadEvent::Kind::Capture);
    bool ok = u.Next(UiAction::Kind::BeginCapture) && Same(u.ui.Spotlight(), 480, 270, 1440, 810) && !u.ui.WantsCursor();
    u.Sticks(1, 0, 0, 0, 0.1f);
    ok = ok && Same(u.ui.Spotlight(), 570, 270, 1530, 810);
    u.Sticks(0, 0, -1, -1, 0.1f);
    ok = ok && Same(u.ui.Spotlight(), 615, 225, 1485, 855);
    u.Pad(PadEvent::Kind::Accept);
    u.Pad(PadEvent::Kind::Down);
    u.Pad(PadEvent::Kind::Accept);
    const std::optional<UiAction> shot = u.Action();
    return ok && shot && shot->kind == UiAction::Kind::Capture && shot->preset == 1 && Same(shot->rect, 615, 225, 1485, 855) && !u.ui.Spotlight() &&
           !u.Action();
}

bool TestPadPanel() {
    Ui u;
    u.Pad(PadEvent::Kind::Panel);
    u.Pad(PadEvent::Kind::Accept);
    bool ok = u.Next(UiAction::Kind::QuickAsk, 0);
    u.Pad(PadEvent::Kind::Right);
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.Next(UiAction::Kind::QuickAsk, 1);
    u.Pad(PadEvent::Kind::Back);
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.Next(UiAction::Kind::BeginCapture);
    u.Pad(PadEvent::Kind::Back);
    return ok && u.Next(UiAction::Kind::CancelCapture) && !u.Action();
}

bool TestPointerScreenshot() {
    Ui u;
    const bool escLeft = !u.ui.OnKey(VK_ESCAPE);
    bool ok = escLeft && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture) && Same(u.ui.Spotlight(), -16, -16, -16, -16);
    u.Mouse(UiMouse::Kind::Move, 400, 300);
    u.Mouse(UiMouse::Kind::Down, 400, 300);
    u.Mouse(UiMouse::Kind::Move, 900, 700);
    u.Mouse(UiMouse::Kind::Up, 900, 700);
    ok = ok && Same(u.ui.Spotlight(), 400, 300, 900, 700) && u.ui.WantsCursor();
    u.Mouse(UiMouse::Kind::Move, 1000, 480);
    u.Mouse(UiMouse::Kind::Down, 1000, 480);
    u.Mouse(UiMouse::Kind::Up, 1000, 480);
    const std::optional<UiAction> shot = u.Action();
    ok = ok && shot && shot->kind == UiAction::Kind::Capture && shot->preset == 0 && Same(shot->rect, 400, 300, 900, 700);
    ok = ok && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture) && u.ui.OnKey(VK_RETURN) && Same(u.ui.Spotlight(), 0, 0, 1920, 1080);
    return ok && u.ui.OnKey('0') && u.Next(UiAction::Kind::Capture) && u.ui.OnKey(VK_TAB) && u.ui.OnKey(VK_ESCAPE) && !u.ui.OnKey(VK_ESCAPE);
}

bool TestHide() {
    Ui u;
    auto click = [&](int x, int y) {
        u.Mouse(UiMouse::Kind::Move, x, y);
        u.Mouse(UiMouse::Kind::Down, x, y);
        u.Mouse(UiMouse::Kind::Up, x, y);
    };
    constexpr int kFirstButtonX = 100, kHideButtonX = 600, kToolbarY = 50;
    click(kHideButtonX, kToolbarY);
    click(kFirstButtonX, kToolbarY);
    bool ok = !u.Action();
    click(kFirstButtonX, kToolbarY);
    ok = ok && u.Next(UiAction::Kind::BeginCapture);
    u.Pad(PadEvent::Kind::Hide);
    ok = ok && u.Next(UiAction::Kind::CancelCapture) && !u.ui.Spotlight();
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && !u.Action();
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.Next(UiAction::Kind::BeginCapture);
    u.Pad(PadEvent::Kind::Back);
    ok = ok && u.Next(UiAction::Kind::CancelCapture) && u.ui.OnKey('H') && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture);
    return ok && !u.Action();
}

bool TestHold() {
    Ui u;
    auto click = [&](int x, int y) {
        u.Mouse(UiMouse::Kind::Move, x, y);
        u.Mouse(UiMouse::Kind::Down, x, y);
        u.Mouse(UiMouse::Kind::Up, x, y);
    };
    constexpr int kClearButtonX = 760, kToolbarY = 50;
    click(kClearButtonX, kToolbarY);
    bool ok = !u.Action();

    // Pointer: the menu under a selection is save only, the two presets, hold, cancel.
    ok = ok && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture);
    u.Mouse(UiMouse::Kind::Move, 400, 300);
    u.Mouse(UiMouse::Kind::Down, 400, 300);
    u.Mouse(UiMouse::Kind::Up, 900, 700);
    click(1000, 600);
    const std::optional<UiAction> held = u.Action();
    ok = ok && held && held->kind == UiAction::Kind::Capture && held->preset == UiAction::kHold && Same(held->rect, 400, 300, 900, 700) && !u.ui.Spotlight() &&
         !u.Action();

    // Key and gamepad: a holds, and below the last preset comes hold, then cancel.
    ok = ok && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture) && u.ui.OnKey(VK_RETURN) && u.ui.OnKey('A') &&
         u.Next(UiAction::Kind::Capture, UiAction::kHold);
    u.Pad(PadEvent::Kind::Capture);
    u.Pad(PadEvent::Kind::Accept);
    for (int i = 0; i < 2; i++) u.Pad(PadEvent::Kind::Down);
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.Next(UiAction::Kind::BeginCapture) && u.Next(UiAction::Kind::Capture, UiAction::kHold);

    // With shots held the toolbar offers to drop them; the panel's presets stay one action for the caller to route.
    u.ui.SetHeld(3);
    click(kClearButtonX, kToolbarY);
    ok = ok && u.Next(UiAction::Kind::ClearHeld);
    u.ui.SetHeld(0);
    click(kClearButtonX, kToolbarY);
    return ok && !u.Action();
}

bool TestDrawing() {
    Ui u;
    u.ui.BeginAnswer("讲解");
    u.ui.AppendAnswer("## 标题\n\n- **粗体**项\n\n```\ncode\n```");
    u.ui.FinishAnswer("完成", false);
    bool drewPanel = false;
    for (int waited = 0; waited < kFrameWaitMs && !drewPanel; waited += 10) {
        Sleep(10);
        for (OverlayFrame f; u.ui.TakeFrame(f);) {
            const bool inside = f.dirty.left >= 0 && f.dirty.top >= 0 && f.dirty.right <= (LONG)kWindow.width && f.dirty.bottom <= (LONG)kWindow.height;
            const size_t expected = (size_t)(f.dirty.right - f.dirty.left) * (size_t)(f.dirty.bottom - f.dirty.top) * 4;
            if (!inside || f.pixels.size() != expected || f.size.width != kWindow.width) return false;
            bool opaque = false;
            for (size_t i = 3; i < f.pixels.size() && !opaque; i += 4) opaque = f.pixels[i] > 200;
            drewPanel |= f.visible && opaque && f.dirty.right > (LONG)kWindow.width * 3 / 4;
        }
    }
    return drewPanel;
}

}

int main() {
    SetLogConsole(false);
    check::Expect(TestPadScreenshot(), "gamepad: screenshot, move and resize the selection, pick a preset");
    check::Expect(TestPadPanel(), "gamepad: panel, preset buttons, back");
    check::Expect(TestPointerScreenshot(), "pointer and keys: drag a region, click the menu, whole picture, escape order");
    check::Expect(TestHide(), "hide: the button, the gamepad and the key hide the controls; one button brings them back");
    check::Expect(TestHold(), "hold: the menu, the key and the gamepad keep a shot for later; the toolbar drops the held ones");
    check::Expect(TestDrawing(), "drawing: the answer panel reaches the caller as an overlay frame");
    LogShutdown();
    return check::Summary();
}
