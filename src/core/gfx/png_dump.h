#pragma once
#include "device.h"
#include <filesystem>
#include <functional>

namespace cameravfx {

// Copies an RGBA8 texture now (in GPU order) and writes it as a PNG on a background thread, so the render loop
// never waits for the readback or the encoder. Failures are logged. done, when given, runs on that background thread
// (or at once when nothing could be started).
void SavePngAsync(Device& dev, const Device::Tex& tex, const std::filesystem::path& path, std::function<void(bool saved)> done = {});

}
