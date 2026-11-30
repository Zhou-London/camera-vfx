#include "gamepad.h"
#include "util/common.h"
#include <xinput.h>
#include <cmath>

namespace cameravfx {

namespace {
constexpr DWORD kPollMs = 8;
constexpr double kRescanMs = 1500;
constexpr double kFirstRepeatMs = 420;
constexpr double kNextRepeatMs = 130;
constexpr float kStickDeadZone = 0.24f;
constexpr float kStickAsDirection = 0.6f;
constexpr float kStickRange = 32767.f;
constexpr size_t kMaxQueuedEvents = 256;
constexpr int kNoPad = -1;

float Axis(SHORT raw) {
    const float v = std::clamp((float)raw / kStickRange, -1.f, 1.f);
    const float magnitude = std::abs(v);
    return magnitude < kStickDeadZone ? 0.f : std::copysign((magnitude - kStickDeadZone) / (1 - kStickDeadZone), v);
}

struct Direction {
    PadEvent::Kind kind;
    bool held = false;
    bool fromStick = false;
    int64_t nextRepeat = 0;
};
}

void Gamepad::Start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { Run(); });
}

void Gamepad::Stop() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    thread_.join();
}

bool Gamepad::Pop(PadEvent& event) {
    std::unique_lock<std::mutex> lk(m_, std::try_to_lock);
    if (!lk || events_.empty()) return false;
    event = events_.front();
    events_.pop_front();
    return true;
}

void Gamepad::Push(const PadEvent& event) {
    std::lock_guard<std::mutex> lk(m_);
    if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
    events_.push_back(event);
}

void Gamepad::Run() {
    SetThreadDescription(GetCurrentThread(), L"CameraVFX gamepad");
    int pad = kNoPad;
    int64_t nextScan = 0, lastPoll = Qpc::Now();
    WORD heldButtons = 0;
    bool sticksMoved = false;
    Direction directions[] = {{PadEvent::Kind::Up}, {PadEvent::Kind::Down}, {PadEvent::Kind::Left}, {PadEvent::Kind::Right}};
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stop_) return;
        }
        Sleep(kPollMs);
        const int64_t now = Qpc::Now();
        const float seconds = (float)Qpc::ToSec(now - lastPoll);
        lastPoll = now;
        XINPUT_STATE state{};
        if (pad == kNoPad) {
            if (now < nextScan) continue;
            nextScan = now + Qpc::FromMs(kRescanMs);
            for (int i = 0; i < XUSER_MAX_COUNT && pad == kNoPad; i++)
                if (XInputGetState((DWORD)i, &state) == ERROR_SUCCESS) pad = i;
            if (pad == kNoPad) continue;
            LOGI("gamepad %d connected: a select, b back, x screenshot, y hides the controls, menu button opens the panel", pad);
            heldButtons = state.Gamepad.wButtons;
        } else if (XInputGetState((DWORD)pad, &state) != ERROR_SUCCESS) {
            LOGI("gamepad %d disconnected", pad);
            pad = kNoPad;
            continue;
        }
        const XINPUT_GAMEPAD& g = state.Gamepad;
        const WORD pressed = g.wButtons & ~heldButtons;
        heldButtons = g.wButtons;
        if (pressed & XINPUT_GAMEPAD_A) Push({PadEvent::Kind::Accept});
        if (pressed & XINPUT_GAMEPAD_B) Push({PadEvent::Kind::Back});
        if (pressed & XINPUT_GAMEPAD_X) Push({PadEvent::Kind::Capture});
        if (pressed & XINPUT_GAMEPAD_START) Push({PadEvent::Kind::Panel});
        if (pressed & XINPUT_GAMEPAD_Y) Push({PadEvent::Kind::Hide});

        PadEvent sticks;
        sticks.leftX = Axis(g.sThumbLX);
        sticks.leftY = -Axis(g.sThumbLY);
        sticks.rightX = Axis(g.sThumbRX);
        sticks.rightY = -Axis(g.sThumbRY);
        sticks.seconds = seconds;
        const bool moved = sticks.leftX || sticks.leftY || sticks.rightX || sticks.rightY;
        if (moved || sticksMoved) Push(sticks);
        sticksMoved = moved;

        const bool dpad[] = {(g.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0, (g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0,
                             (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0, (g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0};
        const bool stick[] = {sticks.leftY < -kStickAsDirection, sticks.leftY > kStickAsDirection, sticks.leftX < -kStickAsDirection,
                              sticks.leftX > kStickAsDirection};
        for (size_t i = 0; i < std::size(directions); i++) {
            Direction& d = directions[i];
            const bool held = dpad[i] || stick[i];
            if (held && (!d.held || now >= d.nextRepeat)) {
                PadEvent e{d.kind};
                e.fromStick = !dpad[i];
                Push(e);
                d.nextRepeat = now + Qpc::FromMs(d.held ? kNextRepeatMs : kFirstRepeatMs);
            }
            d.held = held;
        }
    }
}

}
