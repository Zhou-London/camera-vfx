#pragma once
#include "device.h"
#include <filesystem>

namespace cameravfx {

// Copies an RGBA8 texture now (in GPU order) and writes it as a PNG on a background thread, so the render loop
// never waits for the readback or the encoder. Failures are logged.
void SavePngAsync(Device& dev, const Device::Tex& tex, const std::filesystem::path& path);

}
