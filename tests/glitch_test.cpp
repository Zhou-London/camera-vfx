#include "check.h"
#include "capture/glitch_detector.h"
#include <cstdio>
#include <string>
#include <vector>

using namespace cameravfx;

using check::Expect;

namespace {

constexpr int kBandRow = 600, kBandRowLast = 655;

struct Feed {
    GlitchDetector detector;
    uint64_t seq = 0;
    std::vector<SuspectPair> found;
    std::vector<uint64_t> foundAtSeq;

    // 'U' = new, 'R' = repeat, 'N' = new but only scattered noise changed (no changed row band), '_' = a lost frame.
    void Run(const std::string& pattern) {
        for (char c : pattern) {
            seq++;
            if (c == '_') continue;
            CaptureVerdict v;
            v.seq = seq;
            v.n = (int64_t)seq;
            v.unique = c != 'R';
            if (c == 'U') {
                v.changedFrac = 0.05f;
                v.changedRowFirst = kBandRow;
                v.changedRowLast = kBandRowLast;
            }
            if (std::optional<SuspectPair> s = detector.OnFrame(v)) {
                found.push_back(*s);
                foundAtSeq.push_back(seq);
            }
        }
    }
};

void TestSteady() {
    printf("steady cadences\n");
    for (const char* cycle : {"UR", "URR", "URRR", "U"}) {
        Feed f;
        std::string pattern;
        for (int i = 0; i < 40; i++) pattern += cycle;
        f.Run(pattern);
        Expect(f.found.empty(), "1 new per %zu frames for %zu frames: no suspect", std::string(cycle).size(), pattern.size());
    }
}

void TestThirtyInSixty() {
    printf("30 fps content in a 60 Hz signal\n");
    {
        Feed f;
        f.Run("URURURURUR");
        const uint64_t anomaly = f.seq + 2;
        f.Run("UUUR");
        Expect(f.found.size() == 1, "one repeat position broken: %zu suspect(s)", f.found.size());
        if (!f.found.empty()) {
            const SuspectPair& s = f.found[0];
            Expect(s.period == 2, "  period %d", s.period);
            Expect(s.suspectN == (int64_t)anomaly && s.referenceN == (int64_t)anomaly - 1, "  suspect #%lld vs its twin #%lld", (long long)s.suspectN,
                   (long long)s.referenceN);
            Expect(s.changedRowFirst == kBandRow && s.changedRowLast == kBandRowLast, "  rows %d-%d", s.changedRowFirst, s.changedRowLast);
            Expect(f.foundAtSeq[0] == anomaly + 2, "  reported 2 frames after it, once the cadence is back in phase");
        }
        f.Run("URURURURUR");
        Expect(f.found.size() == 1, "  ... and reported only once (%zu)", f.found.size());
    }
    {
        Feed f;
        f.Run("URURURURURUUURURURURURUUURUR");
        Expect(f.found.size() == 2, "two separate broken repeats: %zu suspects", f.found.size());
    }
    {
        Feed f;
        f.Run("URURURURURUURURURUR");
        Expect(f.found.empty(), "a content frame one refresh early (phase shift): no suspect");
    }
    {
        Feed f;
        f.Run("URURURURURRURURURUR");
        Expect(f.found.empty(), "a content frame one refresh late (phase shift): no suspect");
    }
    {
        Feed f;
        f.Run("URURURURURUUUUUUUUUUUU");
        Expect(f.found.empty(), "content goes to 60 fps: no suspect");
    }
    {
        Feed f;
        f.Run("URURURURURUNUR");
        Expect(f.found.empty(), "a repeat missed only through scattered noise (no changed row band): no suspect");
    }
    {
        Feed f;
        f.Run("URURUR_UUURURURUR");
        Expect(f.found.empty(), "a lost frame right before the break: history restarts, no suspect");
    }
    {
        Feed f;
        f.Run("URUUUR");
        Expect(f.found.empty(), "too little cadence before the break: no suspect");
    }
}

void TestTwentyInSixty() {
    printf("20 fps content in a 60 Hz signal\n");
    {
        Feed f;
        f.Run("URRURRURRURR");
        const uint64_t anomaly = f.seq + 3;
        f.Run("URUURR");
        Expect(f.found.size() == 1 && f.found[0].period == 3 && f.found[0].suspectN == (int64_t)anomaly &&
                   f.found[0].referenceN == (int64_t)anomaly - 2,
               "second repeat position broken: suspect #%lld vs #%lld (period %d)", f.found.empty() ? -1LL : (long long)f.found[0].suspectN,
               f.found.empty() ? -1LL : (long long)f.found[0].referenceN, f.found.empty() ? 0 : f.found[0].period);
    }
    {
        Feed f;
        f.Run("URRURRURRURR");
        const uint64_t anomaly = f.seq + 2;
        f.Run("UUUURR");
        Expect(f.found.size() == 1 && f.found[0].suspectN == (int64_t)anomaly && f.found[0].referenceN == (int64_t)anomaly - 1,
               "first repeat position broken (and the next repeat differs from it): one suspect, #%lld vs #%lld",
               f.found.empty() ? -1LL : (long long)f.found[0].suspectN, f.found.empty() ? -1LL : (long long)f.found[0].referenceN);
    }
}

}

int main() {
    TestSteady();
    TestThirtyInSixty();
    TestTwentyInSixty();
    return check::Summary();
}
