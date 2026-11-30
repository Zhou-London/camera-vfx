#pragma once
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace cameravfx {

enum class SettingId : uint16_t {
    CapFormat, CapMode, Matrix, Range,
    Fg, FgQuality, FgMultiplier, FgThreshold,
    Sr, SrQuality,
    Mute, AudioVolume,
    Timecode, PrintStats, ResetStats, Save,
    Count
};
inline const char* SettingName(SettingId id) {
    static const char* const kNames[] = {"format", "capture", "matrix", "range", "fg", "fg-quality", "fg-multiplier", "fg-threshold",
                                         "sr", "sr-quality", "mute", "audio-volume", "timecode", "print-stats", "reset-stats", "save"};
    static_assert(std::size(kNames) == (size_t)SettingId::Count);
    return kNames[(size_t)id];
}

struct SettingItem {
    enum class Kind : uint8_t { Toggle, Choice, Action };
    SettingId id = SettingId::Count;
    Kind kind = Kind::Choice;
    std::string group, label;
    std::vector<std::string> choices;
    std::vector<std::string> choiceNotes;
    int value = 0;
    bool pausesPlayback = false;
    bool saved = false;
    bool enabled = true;
    std::string note;
};

struct SettingCmd {
    SettingId id = SettingId::Count;
    int value = 0;
};

}
