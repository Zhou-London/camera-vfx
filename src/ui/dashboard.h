#pragma once
#include "model/telemetry.h"
#include "util/common.h"
#include <memory>
#include <string>
#include <thread>

namespace cameravfx {

struct DashboardState;

void RestoreConsoleAfterCrash();

// Latency: the measuring instrument (latency, GPU budget, history) next to the settings and the log.
// Status: what is connected and switched on, the settings and the log; it needs no per-frame samples.
enum class DashboardLayout { Latency, Status };

class Dashboard {
public:
    Dashboard();
    ~Dashboard();
    void Start(Telemetry* tel, DashboardLayout layout = DashboardLayout::Latency);
    void SetLayout(DashboardLayout layout);
    void Stop();
    void OnLog(LogLevel lvl, double tSec, const char* msg, size_t len);

    void Pump(Telemetry* tel, int64_t nowQpc);
    std::string RenderText(int width, int height, bool ansi, bool popupOpen) const;
private:
    std::unique_ptr<DashboardState> state_;
    std::thread uiThread_;
};

}
