#include "check.h"
#include "gui/overlay_ui.h"
#include <algorithm>
#include <cmath>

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
    void Mouse(UiMouse::Kind kind, int x, int y, int wheel = 0) { ui.OnMouse({kind, x, y, false, wheel}, now += Qpc::FromMs(20)); }
    void Click(int x, int y) {
        Mouse(UiMouse::Kind::Move, x, y);
        Mouse(UiMouse::Kind::Down, x, y);
        Mouse(UiMouse::Kind::Up, x, y);
    }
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
    // Focus is now on the collapsed floating orb; Accept expands controls, then Accept starts capture.
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.ui.FabExpanded() && !u.Action();
    u.Pad(PadEvent::Kind::Accept);
    ok = ok && u.Next(UiAction::Kind::BeginCapture) && !u.ui.FabExpanded();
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

bool TestFabToggleAndDrag() {
    Ui u;
    const POINT start = u.ui.FabCenter();
    bool ok = !u.ui.FabExpanded() && !u.ui.PanelOpen() && start.x == 51 && start.y == 51;

    // Click the floating orb to expand controls.
    u.Click(start.x, start.y);
    ok = ok && u.ui.FabExpanded();

    // Click "Agent" (2nd button to the right of orb: fab.right=78, gap=8, btn0=[86..214], btn1=[222..350]).
    u.Click(280, start.y);
    ok = ok && u.ui.PanelOpen();

    // Click the floating orb again to hide controls: the already-open Agent window MUST remain open!
    u.Click(start.x, start.y);
    ok = ok && !u.ui.FabExpanded() && u.ui.PanelOpen();

    // Drag the floating orb to the right side of the screen (> 6px): moves without toggling expanded state.
    u.Mouse(UiMouse::Kind::Move, start.x, start.y);
    u.Mouse(UiMouse::Kind::Down, start.x, start.y);
    u.Mouse(UiMouse::Kind::Move, 1840, 300);
    ok = ok && u.ui.Cursor() == UiCursor::Move;
    u.Mouse(UiMouse::Kind::Up, 1840, 300);
    const POINT moved = u.ui.FabCenter();
    ok = ok && moved.x == 1840 && moved.y == 300 && !u.ui.FabExpanded() && u.ui.PanelOpen();

    // Click the moved orb on the right side: controls expand to the LEFT (never off-screen).
    u.Click(moved.x, moved.y);
    ok = ok && u.ui.FabExpanded();
    // 3 buttons expanded left of orb (fab.left=1813, gap=8, rowW=3*128+2*8=400 -> barLeft=1405):
    // btn0 (Capture) = [1405..1533], btn1 (Agent) = [1541..1669], btn2 (NewChat) = [1677..1805].
    u.Click(1740, moved.y);
    ok = ok && u.Next(UiAction::Kind::NewChat);

    // Click "Capture" (btn0) -> starts capture and auto-collapses the orb bar.
    u.Click(1460, moved.y);
    ok = ok && u.Next(UiAction::Kind::BeginCapture) && !u.ui.FabExpanded();

    // Gamepad Hide / key H during capture cancels capture; in idle toggles controls without closing panel.
    u.Pad(PadEvent::Kind::Hide);
    ok = ok && u.Next(UiAction::Kind::CancelCapture) && !u.ui.Spotlight() && u.ui.PanelOpen();
    ok = ok && u.ui.OnKey('H') && u.ui.FabExpanded() && u.ui.OnKey('H') && !u.ui.FabExpanded() && u.ui.PanelOpen();

    // Panel must be closed manually (e.g. close button).
    const RECT p = u.ui.PanelRect();
    u.Click(p.right - 14 - 20, p.top + 12 + 20);
    return ok && !u.ui.PanelOpen() && !u.Action();
}

bool TestHold() {
    Ui u;
    // Expand the orb at default top-left (center 51,51):
    // buttons right of orb: [86..214] Capture, [222..350] Agent, [358..486] NewChat, [494..622] ClearHeld (when held > 0).
    constexpr int kClearButtonX = 550, kToolbarY = 51;
    u.Click(51, 51);
    u.Click(kClearButtonX, kToolbarY);
    bool ok = !u.Action();

    // Pointer: the menu under a selection is save only, the two presets, hold, cancel.
    ok = ok && u.ui.OnKey('C') && u.Next(UiAction::Kind::BeginCapture);
    u.Mouse(UiMouse::Kind::Move, 400, 300);
    u.Mouse(UiMouse::Kind::Down, 400, 300);
    u.Mouse(UiMouse::Kind::Up, 900, 700);
    u.Click(1000, 600);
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

    // With shots held, expanding the orb offers to drop them.
    u.ui.SetHeld(3);
    u.Click(51, 51);
    u.Click(kClearButtonX, kToolbarY);
    ok = ok && u.Next(UiAction::Kind::ClearHeld);
    u.ui.SetHeld(0);
    u.Click(kClearButtonX, kToolbarY);
    return ok && !u.Action();
}

bool TestPanelMoveAndResize() {
    Ui u;
    u.ui.SetAgentName("Antigravity");
    u.ui.OnKey(VK_TAB);
    const RECT initial = u.ui.PanelRect();
    bool ok = initial.right == 1896 && initial.top == 24 && initial.bottom == 1056;

    // Hover and drag the header open space to move the panel.
    const int dragX = initial.left + 260, dragY = initial.top + 34;
    u.Mouse(UiMouse::Kind::Move, dragX, dragY);
    ok = ok && u.ui.Cursor() == UiCursor::Move;
    u.Mouse(UiMouse::Kind::Down, dragX, dragY);
    u.Mouse(UiMouse::Kind::Move, dragX - 300, dragY + 40);
    u.Mouse(UiMouse::Kind::Up, dragX - 300, dragY + 40);
    const RECT moved = u.ui.PanelRect();
    ok = ok && moved.left == initial.left - 300 && moved.right == initial.right - 300 && moved.bottom <= (LONG)kWindow.height;

    // Resize from the left edge inwards (shrink width by 120px).
    u.Mouse(UiMouse::Kind::Move, moved.left, (moved.top + moved.bottom) / 2);
    ok = ok && u.ui.Cursor() == UiCursor::SizeWE;
    u.Mouse(UiMouse::Kind::Down, moved.left, (moved.top + moved.bottom) / 2);
    u.Mouse(UiMouse::Kind::Move, moved.left + 120, (moved.top + moved.bottom) / 2);
    u.Mouse(UiMouse::Kind::Up, moved.left + 120, (moved.top + moved.bottom) / 2);
    const RECT narrower = u.ui.PanelRect();
    ok = ok && (narrower.right - narrower.left) == (moved.right - moved.left) - 120;

    // Resize from the bottom-right corner grip and verify minimum size clamping.
    u.Mouse(UiMouse::Kind::Move, narrower.right - 6, narrower.bottom - 6);
    ok = ok && u.ui.Cursor() == UiCursor::SizeNWSE;
    u.Mouse(UiMouse::Kind::Down, narrower.right - 6, narrower.bottom - 6);
    u.Mouse(UiMouse::Kind::Move, narrower.left + 50, narrower.top + 50);
    u.Mouse(UiMouse::Kind::Up, narrower.left + 50, narrower.top + 50);
    const RECT tiny = u.ui.PanelRect();
    ok = ok && (tiny.right - tiny.left) >= 360 && (tiny.bottom - tiny.top) >= 320 && tiny.bottom < narrower.bottom;

    // Click the reset button (next to close button on row 1) to snap back to default.
    const int resetX = tiny.right - 14 - 40 - 6 - 20;
    const int resetY = tiny.top + 12 + 20;
    u.Click(resetX, resetY);
    const RECT reset = u.ui.PanelRect();
    return ok && reset.left == initial.left && reset.top == initial.top && reset.right == initial.right && reset.bottom == initial.bottom;
}

bool TestPanelOpacityAndFont() {
    Ui u;
    u.ui.SetAgentName("Antigravity");
    u.ui.OnKey(VK_TAB);
    const RECT p = u.ui.PanelRect();

    // Row 1 layout: close [right-54..right-14], rightLimit=right-66, opacity [right-190..right-66], font [right-282..right-202].
    const int rightLimit = p.right - 14 - 40 - 12;
    const int trackLeft = rightLimit - 124 + 24;
    const int trackMid = trackLeft + 50;
    const int row1Y = p.top + 12 + 20;

    // Test font size buttons (A+ and A-) and wheel on font area.
    const int fontDownX = rightLimit - 216 + 19;
    const int fontUpX = fontDownX + 42;
    u.Click(fontUpX, row1Y);
    u.Click(fontUpX, row1Y);
    bool ok = std::abs(u.ui.FontScale() - 1.20f) < 0.01f;
    u.Click(fontDownX, row1Y);
    ok = ok && std::abs(u.ui.FontScale() - 1.10f) < 0.01f;
    u.Mouse(UiMouse::Kind::Wheel, fontUpX, row1Y, WHEEL_DELTA);
    ok = ok && std::abs(u.ui.FontScale() - 1.20f) < 0.01f;

    // Test collapsing & expanding bottom preset options via the toggle pill.
    const int toggleX = (p.left + p.right) / 2;
    const int openToggleY = p.bottom - 26 - 58 - 10 - 11;
    ok = ok && u.ui.PresetsOpen();
    u.Click(toggleX, openToggleY);
    ok = ok && !u.ui.PresetsOpen();
    // Clicking where preset button used to be should do nothing while collapsed.
    u.Click(p.left + 100, p.bottom - 55);
    ok = ok && !u.Action();
    // Clicking collapsed toggle pill near panel bottom re-expands presets.
    const int closedToggleY = p.bottom - 14 - 12;
    u.Click(toggleX, closedToggleY);
    ok = ok && u.ui.PresetsOpen();
    u.Click(p.left + 100, p.bottom - 55);
    ok = ok && u.Next(UiAction::Kind::QuickAsk, 0);

    // Drag the opacity slider in row 1 all the way left to minimum (0.20), then wheel up once (+0.05).
    u.Mouse(UiMouse::Kind::Move, trackMid, row1Y);
    u.Mouse(UiMouse::Kind::Down, trackMid, row1Y);
    u.Mouse(UiMouse::Kind::Move, trackLeft, row1Y);
    u.Mouse(UiMouse::Kind::Up, trackLeft, row1Y);
    ok = ok && std::abs(u.ui.PanelOpacity() - 0.20f) < 0.02f;

    u.Mouse(UiMouse::Kind::Wheel, trackMid, row1Y, WHEEL_DELTA);
    ok = ok && std::abs(u.ui.PanelOpacity() - 0.25f) < 0.02f;

    // Verify rendered panel alpha actually respects low opacity (<= 90 at 25% opacity).
    u.ui.BeginAnswer("测试");
    u.ui.AppendAnswerDelta("流式 ");
    u.ui.AppendAnswerDelta("内容");
    u.ui.FinishAnswer("完成", false);
    bool sawLowAlphaPanel = false;
    for (int waited = 0; waited < kFrameWaitMs && !sawLowAlphaPanel; waited += 10) {
        Sleep(10);
        for (OverlayFrame f; u.ui.TakeFrame(f);) {
            if (!f.visible || f.pixels.empty() || f.dirty.right <= (LONG)kWindow.width * 3 / 4) continue;
            const LONG w = f.dirty.right - f.dirty.left;
            BYTE maxAlpha = 0;
            for (LONG y = std::max(f.dirty.top, p.top + 120); y < std::min(f.dirty.bottom, p.bottom - 20); y++) {
                for (LONG x = std::max(f.dirty.left, p.left + 20); x < std::min(f.dirty.right, p.right - 20); x++) {
                    const size_t idx = ((size_t)(y - f.dirty.top) * (size_t)w + (size_t)(x - f.dirty.left)) * 4;
                    maxAlpha = std::max(maxAlpha, f.pixels[idx + 3]);
                }
            }
            if (maxAlpha > 30 && maxAlpha <= 90) sawLowAlphaPanel = true;
        }
    }
    return ok && sawLowAlphaPanel;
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
    check::Expect(TestFabToggleAndDrag(), "fab: click toggles controls without closing panel, drag repositions with edge-aware popout");
    check::Expect(TestHold(), "hold: the menu, the key and the gamepad keep a shot for later; the toolbar drops the held ones");
    check::Expect(TestPanelMoveAndResize(), "panel: mouse drag moves, edge/corner drags resize with min clamp, reset restores dock");
    check::Expect(TestPanelOpacityAndFont(), "panel: font size A-/A+, collapsible presets, opacity slider/wheel, and translucent rendering");
    check::Expect(TestDrawing(), "drawing: the answer panel reaches the caller as an overlay frame");
    LogShutdown();
    return check::Summary();
}
