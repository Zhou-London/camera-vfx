#pragma once
#include "util/common.h"
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cameravfx {

struct OcrOptions {
    std::string url = "http://127.0.0.1:8000/v1";
    double timeoutSec = 30;
};

struct OcrText {
    std::string markdown;
    std::filesystem::path file;
    std::string error;
    double seconds = 0;
};

enum class OcrState { Unknown, Ready, Unreachable };

// The service's Markdown without the lines that only link a picture it cut out (the link leads nowhere here), blank
// runs closed up and the ends trimmed. Fenced code keeps every line.
std::string WithoutPictures(std::string_view markdown);

// The OXR document parsing service, reached over HTTP through camss-ocr. A picture goes in and its text comes back
// as Markdown: tables as Markdown tables, formulas as LaTeX in $...$ / $$...$$. Pictures and charts are left out.
// The service itself runs elsewhere (WSL2, see camss-ocr/scripts/deploy_oxr_wsl.sh); this only talks to it and
// keeps asking whether it is there.
class OcrService {
public:
    explicit OcrService(OcrOptions options);
    ~OcrService();
    OcrService(const OcrService&) = delete;
    OcrService& operator=(const OcrService&) = delete;

    // Blocks for the whole recognition; any thread. Without an error there is text, and it is saved next to the
    // image under the same name with .md.
    OcrText Read(const std::filesystem::path& image);
    // The same for several pictures as one batch: they go to the service together, which takes about as long as
    // the slowest of them alone. One text per image, in their order; each fails or succeeds on its own.
    std::vector<OcrText> ReadAll(const std::vector<std::filesystem::path>& images);
    OcrState State() const { return state_.load(); }

private:
    void Probe();
    void SetState(OcrState state, const std::string& detail);

    const OcrOptions options_;
    std::atomic<OcrState> state_{OcrState::Unknown};
    std::atomic<int> reading_{0};
    std::mutex m_;
    std::condition_variable wake_;
    bool quit_ = false;
    std::thread probe_;
};

}
