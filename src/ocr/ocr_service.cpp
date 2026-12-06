#include "ocr_service.h"
#include "ocr.h"
#include <chrono>
#include <format>
#include <fstream>

namespace cameravfx {

namespace {
constexpr int kProbeConnectMs = 2000;
constexpr auto kProbeEvery = std::chrono::seconds(10);
constexpr int kMaxBatch = 9;

camss::ocr::Options ClientOptions(const OcrOptions& o) {
    camss::ocr::Options c;
    c.base_url = o.url;
    c.request_timeout_ms = (int)(o.timeoutSec * 1000);
    c.table_format = camss::ocr::TableFormat::Markdown;
    return c;
}

bool Unreachable(const camss::ocr::Error& error) {
    return error.code == camss::ocr::ErrorCode::Connection || error.code == camss::ocr::ErrorCode::Timeout;
}

std::string_view Trimmed(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const size_t first = text.find_first_not_of(kSpace);
    return first == std::string_view::npos ? std::string_view() : text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}

bool IsPictureLine(std::string_view line) {
    line = Trimmed(line);
    const size_t link = line.find("](");
    return line.starts_with("![") && line.ends_with(")") && link != std::string_view::npos && line.find(')', link) == line.size() - 1;
}

bool WriteText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text << '\n';
    return file.good();
}
}

std::string WithoutPictures(std::string_view markdown) {
    std::string out;
    bool fenced = false, blank = true;
    for (size_t at = 0; at < markdown.size();) {
        const size_t eol = std::min(markdown.find('\n', at), markdown.size());
        std::string_view line = markdown.substr(at, eol - at);
        at = eol + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::string_view content = Trimmed(line);
        if (content.starts_with("```") || content.starts_with("~~~")) fenced = !fenced;
        else if (!fenced && IsPictureLine(line)) continue;
        if (!fenced && content.empty()) {
            if (blank) continue;
            blank = true;
        } else {
            blank = false;
        }
        out.append(line).push_back('\n');
    }
    return std::string(Trimmed(out));
}

OcrService::OcrService(OcrOptions options) : options_(std::move(options)) {
    probe_ = std::thread([this] { Probe(); });
}

OcrService::~OcrService() {
    {
        std::lock_guard<std::mutex> lk(m_);
        quit_ = true;
    }
    wake_.notify_all();
    probe_.join();
}

void OcrService::SetState(OcrState state, const std::string& detail) {
    if (state_.exchange(state) == state) return;
    if (state == OcrState::Ready) LOGI("ocr: the OXR service answers at %s", options_.url.c_str());
    else LOGW("ocr: no OXR service at %s (%s); start it in WSL2 (camss-ocr/scripts/deploy_oxr_wsl.sh, or docker start oxr)", options_.url.c_str(), detail.c_str());
}

void OcrService::Probe() {
    SetThreadDescription(GetCurrentThread(), L"CameraVFX OCR probe");
    camss::ocr::Options quick = ClientOptions(options_);
    quick.connect_timeout_ms = kProbeConnectMs;
    const camss::ocr::Client client(quick);
    std::unique_lock<std::mutex> lk(m_);
    while (!quit_) {
        lk.unlock();
        // A recognition in flight says more than a ping, and the service may not answer one while it is busy.
        if (!reading_) {
            const camss::ocr::Error error = client.ping();
            if (!error) SetState(OcrState::Ready, {});
            else if (!reading_) SetState(OcrState::Unreachable, error.message);
        }
        lk.lock();
        wake_.wait_for(lk, kProbeEvery, [&] { return quit_; });
    }
}

OcrText OcrService::Read(const std::filesystem::path& image) { return std::move(ReadAll({image}).front()); }

std::vector<OcrText> OcrService::ReadAll(const std::vector<std::filesystem::path>& images) {
    const int64_t t0 = Qpc::Now();
    reading_++;
    const std::vector<camss::ocr::BatchItem> items = camss::ocr::Client(ClientOptions(options_)).recognize_files(images, kMaxBatch);
    const double seconds = Qpc::ToSec(Qpc::Now() - t0);
    const auto unreachable = std::find_if(items.begin(), items.end(), [](const camss::ocr::BatchItem& item) { return Unreachable(item.error); });
    if (unreachable != items.end()) SetState(OcrState::Unreachable, unreachable->error.message);
    else if (std::any_of(items.begin(), items.end(), [](const camss::ocr::BatchItem& item) { return item.error.ok(); })) SetState(OcrState::Ready, {});
    reading_--;

    std::vector<OcrText> texts(images.size());
    for (size_t i = 0; i < images.size(); i++) {
        const std::string name = WideToUtf8(images[i].filename().c_str());
        const camss::ocr::Error& error = items[i].error;
        OcrText& text = texts[i];
        text.seconds = seconds;
        if (error) {
            LOGW("ocr: %s: %s (%s)", name.c_str(), error.message.c_str(), camss::ocr::to_string(error.code));
            text.error = error.code == camss::ocr::ErrorCode::Connection ? "连不上 OCR 服务（" + options_.url + "）"
                       : error.code == camss::ocr::ErrorCode::Timeout    ? std::format("OCR 服务 {:.0f} 秒内没有答复", options_.timeoutSec)
                                                                         : "OCR 出错：" + error.message;
            continue;
        }
        for (const std::string& warning : items[i].result.warnings) LOGW("ocr: %s: %s", name.c_str(), warning.c_str());
        text.markdown = WithoutPictures(items[i].result.markdown);
        if (text.markdown.empty()) {
            LOGI("ocr: %s has no text", name.c_str());
            text.error = "截图里没有识别到文字";
            continue;
        }
        text.file = images[i];
        text.file.replace_extension(L".md");
        if (!WriteText(text.file, text.markdown)) {
            LOGW("ocr: cannot write %s", WideToUtf8(text.file.c_str()).c_str());
            text.error = "识别结果存不下来：" + WideToUtf8(text.file.c_str());
            text.file.clear();
            continue;
        }
        LOGI("ocr: %s -> %s, %zu bytes of Markdown", name.c_str(), WideToUtf8(text.file.filename().c_str()).c_str(), text.markdown.size());
    }
    LOGI("ocr: %zu picture(s) read in %.2f s", images.size(), seconds);
    return texts;
}

}