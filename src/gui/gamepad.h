#pragma once
#include <deque>
#include <mutex>
#include <thread>

namespace cameravfx {

struct PadEvent {
    enum class Kind { Up, Down, Left, Right, Accept, Back, Capture, Panel, Hide, Sticks };
    Kind kind = Kind::Sticks;
    bool fromStick = false;
    float leftX = 0, leftY = 0, rightX = 0, rightY = 0;
    float seconds = 0;
};

// The first connected XInput controller, read on a thread of its own: button presses and repeating directions
// as events, plus the stick positions (right and down positive) for as long as a stick is off centre.
class Gamepad {
public:
    ~Gamepad() { Stop(); }
    void Start();
    void Stop();
    bool Pop(PadEvent& event);

private:
    void Run();
    void Push(const PadEvent& event);

    std::mutex m_;
    std::deque<PadEvent> events_;
    bool stop_ = false;
    std::thread thread_;
};

}
