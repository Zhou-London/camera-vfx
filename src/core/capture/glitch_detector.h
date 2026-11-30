#pragma once
#include <cstdint>
#include <deque>
#include <optional>

namespace cameravfx {

// The repeat check's verdict on one captured frame, compared on the raw bytes the device delivered.
struct CaptureVerdict {
    uint64_t seq = 0;
    int64_t n = 0;
    bool unique = false;
    float changedFrac = 0;
    int changedRowFirst = -1, changedRowLast = -1;
};

// A frame that should have repeated its twin but did not, inside an otherwise steady cadence: one of the two
// carries data the source never sent (a corrupt transfer). referenceN is the twin, suspectN the frame that differs.
struct SuspectPair {
    int period = 0;
    int64_t referenceN = 0;
    int64_t suspectN = 0;
    float changedFrac = 0;
    int changedRowFirst = -1, changedRowLast = -1;
};

// Content at 1 new frame per P signal frames (P = 2..4) arrives as new, repeat, ... A corrupt frame breaks one or two
// repeat positions (a corrupt repeat differs from its twin; a corrupt new frame makes its clean repeat differ) while
// the cadence before and after stays in phase. A real content change shifts the phase or changes the period instead.
class GlitchDetector {
public:
    static constexpr int kMinPeriod = 2, kMaxPeriod = 4;
    static constexpr int kCyclesBefore = 3;

    std::optional<SuspectPair> OnFrame(const CaptureVerdict& v);
    void Reset() { history_.clear(); }

private:
    std::optional<SuspectPair> Match(int period, int anomalies) const;
    std::deque<CaptureVerdict> history_;
};

}
