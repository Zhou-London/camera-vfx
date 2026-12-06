// Unit tests for camss-ocr. No test framework: each CHECK that fails is
// reported and the process exits non-zero. The client is exercised against an
// in-process HTTP server that stands in for the OXR service.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "ocr/ocr.h"
#include "ocr/detail.h"

#include <httplib/httplib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace camss::ocr;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

// Same shape as the service's documented /parse/sync success response.
const char* const kSuccessBody = R"json({
  "code": 0,
  "message": "任务成功",
  "warnings": ["feature_config.title_level is ignored"],
  "data": {
    "task_id": "7536c9d4c01341a3855a7deeb591b5ad",
    "error": null,
    "result": {
      "file_name": "input.png",
      "outputs": {
        "markdown": "# 二次方程\n\n求根公式如下：\n\n$$x = \\frac{-b \\pm \\sqrt{b^2 - 4ac}}{2a}$$\n",
        "json": {
          "pages": [
            {
              "page_num": 0,
              "page_size": {"h": 225, "w": 770},
              "merge_content_from_pre_page": false,
              "blocks": [
                {"idx": 1, "type": "Title", "bbox": [41.31, 57.67, 389.58, 104.5],
                 "content": "二次方程", "format": "text"},
                {"idx": 2, "type": "Text", "bbox": [41.39, 125.45, 417.2, 160.12],
                 "content": "求根公式如下：", "format": "text"},
                {"idx": 3, "type": "Formula", "bbox": [120, 170, 640, 215],
                 "content": "x = \\frac{-b \\pm \\sqrt{b^2 - 4ac}}{2a}", "format": "latex"},
                {"idx": 4, "type": "Table", "bbox": [10, 20, 30, 40],
                 "content": "<table><tr><td>1</td></tr></table>", "format": "html"},
                {"idx": 5, "type": "Page-footer", "bbox": [0, 0, 1, 1], "content": "1", "format": "text"},
                {"idx": 6, "type": "Hologram", "bbox": [0, 0], "format": "hologram"}
              ]
            }
          ]
        }
      }
    },
    "metadata": {"file_type": ".png", "page_num": 1, "processing_time_ms": 205}
  }
})json";

const std::string kPng = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0');

void test_parse_success() {
    Result result;
    const Error error = detail::parse_response(200, kSuccessBody, result);
    CHECK(error.ok());
    CHECK(result.markdown.find("\\frac{-b") != std::string::npos);
    CHECK(result.markdown.find("二次方程") != std::string::npos);
    CHECK(result.warnings.size() == 1);
    CHECK(result.processing_time_ms == 205);
    CHECK(result.pages.size() == 1);
    if (result.pages.size() != 1) return;

    const Page& page = result.pages[0];
    CHECK(page.page_num == 0);
    CHECK(page.width == 770 && page.height == 225);
    CHECK(page.blocks.size() == 6);
    if (page.blocks.size() != 6) return;

    CHECK(page.blocks[0].type == BlockType::Title);
    CHECK(page.blocks[0].content == "二次方程");
    CHECK(page.blocks[0].format == ContentFormat::Text);
    CHECK(page.blocks[0].bbox.x1 == 41.31 && page.blocks[0].bbox.y2 == 104.5);

    CHECK(page.blocks[2].index == 3);
    CHECK(page.blocks[2].type == BlockType::Formula);
    CHECK(page.blocks[2].format == ContentFormat::Latex);
    CHECK(page.blocks[2].content == "x = \\frac{-b \\pm \\sqrt{b^2 - 4ac}}{2a}");

    CHECK(page.blocks[3].type == BlockType::Table && page.blocks[3].format == ContentFormat::Html);
    CHECK(page.blocks[4].type == BlockType::PageFooter && page.blocks[4].type_name == "Page-footer");

    // Labels this library does not know are kept, not dropped; a short bbox is ignored.
    CHECK(page.blocks[5].type == BlockType::Unknown && page.blocks[5].type_name == "Hologram");
    CHECK(page.blocks[5].format == ContentFormat::Unknown);
    CHECK(page.blocks[5].content.empty() && page.blocks[5].bbox.x2 == 0);
}

void test_parse_errors() {
    Result result;
    result.markdown = "stale";

    // Parameter errors arrive as HTTP 200 with a non-zero code.
    Error error = detail::parse_response(
        200, R"({"code":1133,"message":"output_formats=zip is not supported","warnings":[],"data":null})", result);
    CHECK(error.code == ErrorCode::Api && error.api_code == 1133);
    CHECK(error.message == "output_formats=zip is not supported");
    CHECK(result.markdown.empty());

    error = detail::parse_response(502, "<html>Bad Gateway</html>", result);
    CHECK(error.code == ErrorCode::Http && error.http_status == 502);

    error = detail::parse_response(422, R"({"detail":[{"loc":["body","file"],"msg":"Field required"}]})", result);
    CHECK(error.code == ErrorCode::Http && error.http_status == 422);
    CHECK(error.message.find("Field required") != std::string::npos);

    error = detail::parse_response(429, R"({"code":429,"message":"task in progress"})", result);
    CHECK(error.code == ErrorCode::Api && error.http_status == 429 && error.api_code == 429);

    error = detail::parse_response(200, "not json", result);
    CHECK(error.code == ErrorCode::Parse);

    error = detail::parse_response(200, R"([1,2,3])", result);
    CHECK(error.code == ErrorCode::Parse);

    error = detail::parse_response(200, R"({"code":0,"data":null})", result);
    CHECK(error.code == ErrorCode::Parse);

    error = detail::parse_response(200, R"({"code":0,"data":{"error":"layout service failed","result":null}})", result);
    CHECK(error.code == ErrorCode::Api && error.message == "layout service failed");

    // Wrong types inside an otherwise valid body must not throw or crash.
    error = detail::parse_response(
        200, R"({"code":0,"data":{"result":{"outputs":{"markdown":7,"json":{"pages":[3,{"blocks":"x"}]}}}}})", result);
    CHECK(error.ok() && result.markdown.empty() && result.pages.size() == 1 && result.pages[0].blocks.empty());
}

void test_names() {
    CHECK(detail::block_type_from_name("Formula") == BlockType::Formula);
    CHECK(detail::block_type_from_name("title") == BlockType::Title);
    CHECK(detail::block_type_from_name("Page-header") == BlockType::PageHeader);
    CHECK(detail::block_type_from_name("Chemical Structure") == BlockType::ChemicalStructure);
    CHECK(detail::block_type_from_name("Chemical Equation") == BlockType::ChemicalEquation);
    CHECK(detail::block_type_from_name("Code Block") == BlockType::CodeBlock);
    CHECK(detail::block_type_from_name("") == BlockType::Unknown);
    CHECK(detail::content_format_from_name("LaTeX") == ContentFormat::Latex);
    CHECK(detail::content_format_from_name("smiles") == ContentFormat::Unknown);
}

void test_sniff() {
    auto ext = [](const std::string& bytes) -> std::string {
        const detail::FileKind* kind = detail::sniff_file_kind(bytes.data(), bytes.size());
        return kind ? kind->extension : "";
    };
    CHECK(ext(kPng) == ".png");
    CHECK(ext(std::string("\xFF\xD8\xFF\xE0", 4) + "JFIF") == ".jpg");
    CHECK(ext("%PDF-1.7\n") == ".pdf");
    CHECK(ext(std::string("II*\0", 4) + "abcd") == ".tiff");
    CHECK(ext(std::string("MM\0*", 4) + "abcd") == ".tiff");
    CHECK(ext(std::string("RIFF\x10\0\0\0WEBPVP8 ", 16)) == ".webp");
    CHECK(ext(std::string("BM", 2) + std::string(20, '\0')) == ".bmp");
    CHECK(ext("GIF89a........") == "");
    CHECK(ext("") == "");
    CHECK(detail::sniff_file_kind(nullptr, 10) == nullptr);
}

void test_base_url() {
    detail::Url url;
    CHECK(detail::parse_base_url("http://127.0.0.1:8000/v1", url).ok());
    CHECK(url.host == "127.0.0.1" && url.port == 8000 && url.path_prefix == "/v1");

    CHECK(detail::parse_base_url("http://ocr-box/api/v1/", url).ok());
    CHECK(url.host == "ocr-box" && url.port == 80 && url.path_prefix == "/api/v1");

    CHECK(detail::parse_base_url("http://localhost:9000", url).ok());
    CHECK(url.host == "localhost" && url.port == 9000 && url.path_prefix.empty());

    CHECK(detail::parse_base_url("http://[::1]:8000/v1", url).ok());
    CHECK(url.host == "::1" && url.port == 8000 && url.path_prefix == "/v1");

    CHECK(detail::parse_base_url("http://[::1]", url).ok());
    CHECK(url.host == "::1" && url.port == 80);

    CHECK(detail::parse_base_url("https://example.com/v1", url).code == ErrorCode::InvalidArgument);
    CHECK(detail::parse_base_url("127.0.0.1:8000", url).code == ErrorCode::InvalidArgument);
    CHECK(detail::parse_base_url("http://:8000", url).code == ErrorCode::InvalidArgument);
    CHECK(detail::parse_base_url("http://host:", url).code == ErrorCode::InvalidArgument);
    CHECK(detail::parse_base_url("http://host:abc/v1", url).code == ErrorCode::InvalidArgument);
    CHECK(detail::parse_base_url("http://host:99999", url).code == ErrorCode::InvalidArgument);
}

// Stands in for the OXR service on an ephemeral local port.
class MockService {
public:
    using Handler = std::function<void(const httplib::Request&, httplib::Response&)>;

    explicit MockService(Handler handler) {
        server_.Post("/v1/parse/sync", std::move(handler));
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~MockService() {
        server_.stop();
        thread_.join();
    }
    Options options() const {
        Options o;
        o.base_url = "http://127.0.0.1:" + std::to_string(port_) + "/v1";
        return o;
    }
    int port() const { return port_; }

private:
    httplib::Server server_;
    std::thread thread_;
    int port_ = 0;
};

struct Captured {
    std::mutex mutex;
    bool multipart = false;
    std::string file_bytes, file_name, file_type, api_key, element_formats, feature_config;
    std::vector<std::string> output_formats;
    bool has_element_formats = false, has_feature_config = false;

    void capture(const httplib::Request& req) {
        std::lock_guard<std::mutex> lock(mutex);
        multipart = req.is_multipart_form_data();
        const httplib::FormData file = req.form.get_file("file");
        file_bytes = file.content;
        file_name = file.filename;
        file_type = file.content_type;
        api_key = req.form.get_field("api_key");
        output_formats = req.form.get_fields("output_formats");
        has_element_formats = req.form.has_field("element_formats");
        element_formats = req.form.get_field("element_formats");
        has_feature_config = req.form.has_field("feature_config");
        feature_config = req.form.get_field("feature_config");
    }
};

void test_client_success() {
    Captured captured;
    MockService service([&](const httplib::Request& req, httplib::Response& res) {
        captured.capture(req);
        res.set_content(kSuccessBody, "application/json");
    });

    const Client client(service.options());
    CHECK(client.ping().ok());

    Result result;
    Error error = client.recognize(kPng.data(), kPng.size(), result);
    CHECK(error.ok());
    CHECK(result.pages.size() == 1 && result.pages[0].blocks.size() == 6);
    CHECK(captured.multipart);
    CHECK(captured.file_bytes == kPng);
    CHECK(captured.file_name == "input.png");
    CHECK(captured.file_type == "image/png");
    CHECK(captured.api_key == "dummy");
    CHECK(captured.output_formats == (std::vector<std::string>{"markdown", "json"}));
    CHECK(!captured.has_element_formats);
    CHECK(!captured.has_feature_config);

    Options options = service.options();
    options.table_format = TableFormat::Markdown;
    options.keep_header_footer = true;
    options.api_key = "secret";
    error = Client(options).recognize(kPng.data(), kPng.size(), result);
    CHECK(error.ok());
    CHECK(captured.api_key == "secret");
    CHECK(captured.element_formats == R"({"table":"markdown"})");
    CHECK(captured.feature_config == R"({"keep_header_footer":true})");
}

void test_client_file() {
    Captured captured;
    MockService service([&](const httplib::Request& req, httplib::Response& res) {
        captured.capture(req);
        res.set_content(kSuccessBody, "application/json");
    });
    const Client client(service.options());

    // A non-ASCII file name must survive on Windows, where narrow paths would not.
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / std::filesystem::path(u8"camss_ocr_测试_公式.png");
    {
        std::ofstream file(path, std::ios::binary);
        file.write(kPng.data(), static_cast<std::streamsize>(kPng.size()));
    }
    Result result;
    Error error = client.recognize_file(path, result);
    CHECK(error.ok());
    CHECK(captured.file_bytes == kPng);
    // The local file name is never sent to the service.
    CHECK(captured.file_name == "input.png");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    error = client.recognize_file(path, result);
    CHECK(error.code == ErrorCode::Io);
}

void test_client_batch() {
    std::mutex mutex;
    int in_flight = 0, peak = 0;
    MockService service([&](const httplib::Request& req, httplib::Response& res) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            peak = std::max(peak, ++in_flight);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::string bytes = req.form.get_file("file").content;
        {
            std::lock_guard<std::mutex> lock(mutex);
            --in_flight;
        }
        // Each file ends in its own digit, which comes back as its text.
        res.set_content(R"({"code":0,"data":{"result":{"outputs":{"markdown":"page )" + bytes.substr(bytes.size() - 1) + R"("}}}})",
                        "application/json");
    });
    const Client client(service.options());

    const std::filesystem::path folder = std::filesystem::temp_directory_path();
    std::vector<std::filesystem::path> paths;
    for (const char* digit : {"1", "2", "3"}) {
        paths.push_back(folder / (std::string("camss_ocr_batch_") + digit + ".png"));
        std::ofstream file(paths.back(), std::ios::binary);
        file << kPng << digit;
    }
    paths.insert(paths.begin() + 1, folder / "camss_ocr_batch_missing.png");

    // All at once, answers in the order of the paths; the missing file fails alone.
    std::vector<BatchItem> items = client.recognize_files(paths, 3);
    CHECK(items.size() == 4);
    if (items.size() == 4) {
        CHECK(items[0].error.ok() && items[0].result.markdown == "page 1");
        CHECK(items[1].error.code == ErrorCode::Io && items[1].result.markdown.empty());
        CHECK(items[2].error.ok() && items[2].result.markdown == "page 2");
        CHECK(items[3].error.ok() && items[3].result.markdown == "page 3");
    }
    CHECK(peak == 3);

    peak = 0;
    items = client.recognize_files(paths, 1);
    CHECK(peak == 1 && items.size() == 4 && items[3].result.markdown == "page 3");
    peak = 0;
    items = client.recognize_files(paths, 0);
    CHECK(peak == 1 && items.size() == 4 && items[0].error.ok());

    CHECK(client.recognize_files({}, 4).empty());
    std::error_code ignored;
    for (const std::filesystem::path& path : paths) std::filesystem::remove(path, ignored);
}

void test_client_failures() {
    Result result;

    {
        int calls = 0;
        MockService service([&](const httplib::Request&, httplib::Response& res) {
            ++calls;
            res.set_content(R"({"code":1133,"message":"bad parameter","warnings":[],"data":null})",
                            "application/json");
        });
        const Client client(service.options());

        Error error = client.recognize(kPng.data(), kPng.size(), result);
        CHECK(error.code == ErrorCode::Api && error.api_code == 1133 && error.message == "bad parameter");

        // Invalid input is rejected before anything is sent.
        const int before = calls;
        CHECK(client.recognize(nullptr, 0, result).code == ErrorCode::InvalidArgument);
        CHECK(client.recognize("GIF89a....", 10, result).code == ErrorCode::InvalidArgument);
        CHECK(calls == before);
    }

    {
        MockService service([](const httplib::Request&, httplib::Response& res) {
            res.status = 500;
            res.set_content("Internal Server Error", "text/plain");
        });
        const Error error = Client(service.options()).recognize(kPng.data(), kPng.size(), result);
        CHECK(error.code == ErrorCode::Http && error.http_status == 500);
    }

    {
        MockService service([](const httplib::Request&, httplib::Response& res) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            res.set_content(kSuccessBody, "application/json");
        });
        Options options = service.options();
        options.request_timeout_ms = 300;
        const auto started = std::chrono::steady_clock::now();
        const Error error = Client(options).recognize(kPng.data(), kPng.size(), result);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        CHECK(error.code == ErrorCode::Timeout);
        CHECK(elapsed < std::chrono::milliseconds(1400));
        CHECK(result.pages.empty());
    }

    {
        // Take a port that was just in use and is now closed.
        int dead_port = 0;
        {
            MockService service([](const httplib::Request&, httplib::Response&) {});
            dead_port = service.port();
        }
        Options options;
        options.base_url = "http://127.0.0.1:" + std::to_string(dead_port) + "/v1";
        options.connect_timeout_ms = 2000;
        const Client client(options);
        Error error = client.recognize(kPng.data(), kPng.size(), result);
        CHECK(error.code == ErrorCode::Connection || error.code == ErrorCode::Timeout);
        CHECK(!client.ping().ok());
    }

    {
        Options options;
        options.base_url = "https://127.0.0.1:8000/v1";
        const Client client(options);
        CHECK(client.recognize(kPng.data(), kPng.size(), result).code == ErrorCode::InvalidArgument);
        CHECK(client.ping().code == ErrorCode::InvalidArgument);
    }
}

}  // namespace

int main() {
    test_parse_success();
    test_parse_errors();
    test_names();
    test_sniff();
    test_base_url();
    test_client_success();
    test_client_file();
    test_client_batch();
    test_client_failures();

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
