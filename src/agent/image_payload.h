#pragma once
#include <filesystem>
#include <optional>
#include <string>

namespace cameravfx {

// The image as base64 JPEG, scaled down so its longer edge is at most maxEdge. Needs COM on the calling thread.
std::optional<std::string> EncodeJpegBase64(const std::filesystem::path& image, unsigned maxEdge);

}
