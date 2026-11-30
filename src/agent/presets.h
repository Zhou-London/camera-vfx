#pragma once
#include <string>
#include <vector>

namespace cameravfx {

struct Preset {
    std::string label;
    std::string prompt;
};

std::vector<Preset> LoadPresets(const std::wstring& path);

}
