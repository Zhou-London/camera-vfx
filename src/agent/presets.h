#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace cameravfx {

struct Preset {
    std::string label;
    std::string prompt;
};

// One preset per .md or .txt file in the folder: the whole file is the prompt, the file name without its
// leading number is the label and that number sets the order. Files starting with '_' are left out.
std::vector<Preset> LoadPresets(const std::filesystem::path& folder);

}
