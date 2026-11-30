#include "glitch_detector.h"

namespace cameravfx {

namespace {
constexpr size_t kHistoryFrames = (GlitchDetector::kCyclesBefore + 2) * GlitchDetector::kMaxPeriod;
}

std::optional<SuspectPair> GlitchDetector::OnFrame(const CaptureVerdict& v) {
    if (!history_.empty() && v.seq != history_.back().seq + 1) history_.clear();
    history_.push_back(v);
    if (history_.size() > kHistoryFrames) history_.pop_front();
    for (int period = kMinPeriod; period <= kMaxPeriod; period++)
        for (int anomalies = 1; anomalies < period; anomalies++)
            if (std::optional<SuspectPair> s = Match(period, anomalies)) return s;
    return std::nullopt;
}

// Window, oldest first: kCyclesBefore periods in cadence, `anomalies` frames that are new where a repeat belongs,
// then one full period in cadence again (exactly one new frame), which fixes the phase.
std::optional<SuspectPair> GlitchDetector::Match(int period, int anomalies) const {
    const int before = kCyclesBefore * period;
    const int window = before + anomalies + period;
    if ((int)history_.size() < window) return std::nullopt;
    const auto at = [&](int i) -> const CaptureVerdict& { return history_[history_.size() - window + i]; };

    int newInLastPeriod = -1;
    for (int i = window - period; i < window; i++) {
        if (!at(i).unique) continue;
        if (newInLastPeriod >= 0) return std::nullopt;
        newInLastPeriod = i;
    }
    if (newInLastPeriod < 0) return std::nullopt;
    const auto expectNew = [&](int i) { return (newInLastPeriod - i) % period == 0; };

    for (int i = 0; i < before; i++)
        if (at(i).unique != expectNew(i)) return std::nullopt;
    for (int i = before; i < before + anomalies; i++)
        if (!at(i).unique || expectNew(i)) return std::nullopt;

    const CaptureVerdict& suspect = at(before);
    if (suspect.changedRowFirst < 0) return std::nullopt;
    int reference = before - 1;
    while (!at(reference).unique) reference--;

    SuspectPair s;
    s.period = period;
    s.referenceN = at(reference).n;
    s.suspectN = suspect.n;
    s.changedFrac = suspect.changedFrac;
    s.changedRowFirst = suspect.changedRowFirst;
    s.changedRowLast = suspect.changedRowLast;
    return s;
}

}
