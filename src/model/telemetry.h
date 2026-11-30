#pragma once
#include "settings.h"
#include "status.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace cameravfx {

struct FrameSample {
    int64_t qpc = 0;
    float latencyMs = kUnknownMs;
    float contentMs = kUnknownMs;
    float delayMs = 0;
    float gpuMs = 0;
    uint8_t flags = 0;
    static constexpr uint8_t kLate = 1, kHold = 2;
};

template <typename T, size_t N>
class SpscRing {
    static_assert((N & (N - 1)) == 0);
public:
    bool Push(const T& v) noexcept {
        const size_t h = head_.load(std::memory_order_relaxed);
        if (h - tail_.load(std::memory_order_acquire) >= N) return false;
        buf_[h & (N - 1)] = v;
        head_.store(h + 1, std::memory_order_release);
        return true;
    }
    bool Pop(T& v) noexcept {
        const size_t t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) return false;
        v = buf_[t & (N - 1)];
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
private:
    std::array<T, N> buf_{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

class Telemetry {
public:
    void PushFrame(const FrameSample& s) noexcept { frames_.Push(s); }
    void PublishStatus(AppStatus s) {
        std::unique_lock<std::mutex> lk(m_, std::try_to_lock);
        if (!lk) return;
        status_ = std::move(s);
        statusSeq_++;
    }
    int PopKey() noexcept { int vk = 0; keys_.Pop(vk); return vk; }
    bool PopSetting(SettingCmd& c) noexcept { return cmds_.Pop(c); }
    void PublishSettings(std::vector<SettingItem> items) {
        std::lock_guard<std::mutex> lk(m_);
        settings_ = std::move(items);
        settingsSeq_++;
    }

    bool PopFrame(FrameSample& s) noexcept { return frames_.Pop(s); }
    bool Status(uint64_t& seq, AppStatus& out) const {
        std::lock_guard<std::mutex> lk(m_);
        if (statusSeq_ == seq) return false;
        out = status_;
        seq = statusSeq_;
        return true;
    }
    void PushKey(int vk) noexcept { keys_.Push(vk); }
    void PushSetting(const SettingCmd& c) noexcept { cmds_.Push(c); }
    bool Settings(uint64_t& seq, std::vector<SettingItem>& out) const {
        std::lock_guard<std::mutex> lk(m_);
        if (settingsSeq_ == seq) return false;
        out = settings_;
        seq = settingsSeq_;
        return true;
    }
private:
    SpscRing<FrameSample, 4096> frames_;
    SpscRing<int, 64> keys_;
    SpscRing<SettingCmd, 64> cmds_;
    mutable std::mutex m_;
    AppStatus status_;
    uint64_t statusSeq_ = 0;
    std::vector<SettingItem> settings_;
    uint64_t settingsSeq_ = 0;
};

}
