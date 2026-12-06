// Command-line front end for the OXR client: sends images or PDFs to the
// service and prints the results as Markdown or as lists of blocks. Several
// inputs go as one batch, and the time they took is reported.
#include "ocr/ocr.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

void print_usage() {
    std::fputs(
        "usage: ocr_cli [options] <image-or-pdf>...\n"
        "       ocr_cli [--url URL] --ping\n"
        "\n"
        "  --url URL             service base URL (default http://127.0.0.1:8000/v1)\n"
        "  --timeout-ms N        whole-request timeout (default 180000)\n"
        "  --parallel N          requests in flight when there are several inputs (default 4)\n"
        "  --blocks              print each block with type and bounding box\n"
        "                        instead of the Markdown document\n"
        "  --table-markdown      return tables as Markdown instead of HTML\n"
        "  --keep-header-footer  keep page headers and footers\n"
        "  --ping                only check that the service is reachable\n",
        stderr);
}

int fail(const camss::ocr::Error& error) {
    std::fprintf(stderr, "error [%s", camss::ocr::to_string(error.code));
    if (error.http_status) std::fprintf(stderr, ", http %d", error.http_status);
    if (error.api_code) std::fprintf(stderr, ", code %d", error.api_code);
    std::fprintf(stderr, "]: %s\n", error.message.c_str());
    return 1;
}

void print_result(const camss::ocr::Result& result, bool blocks) {
    for (const std::string& warning : result.warnings) {
        std::fprintf(stderr, "warning: %s\n", warning.c_str());
    }

    if (!blocks) {
        std::fwrite(result.markdown.data(), 1, result.markdown.size(), stdout);
        if (result.markdown.empty() || result.markdown.back() != '\n') std::fputc('\n', stdout);
        return;
    }

    for (const camss::ocr::Page& page : result.pages) {
        std::printf("== page %d (%.0f x %.0f), %zu blocks\n", page.page_num, page.width, page.height,
                    page.blocks.size());
        for (const camss::ocr::Block& block : page.blocks) {
            std::printf("[%d] %s (%s) bbox=(%.1f, %.1f, %.1f, %.1f)\n", block.index,
                        camss::ocr::to_string(block.type), camss::ocr::to_string(block.format), block.bbox.x1,
                        block.bbox.y1, block.bbox.x2, block.bbox.y2);
            std::printf("%s\n\n", block.content.c_str());
        }
    }
}

int run(const std::vector<std::string>& args) {
    camss::ocr::Options options;
    std::vector<std::filesystem::path> inputs;
    int parallel = 4;
    bool blocks = false;
    bool ping = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto value = [&]() -> const std::string* { return i + 1 < args.size() ? &args[++i] : nullptr; };
        if (arg == "--url") {
            const std::string* v = value();
            if (!v) return print_usage(), 2;
            options.base_url = *v;
        } else if (arg == "--timeout-ms") {
            const std::string* v = value();
            if (!v) return print_usage(), 2;
            options.request_timeout_ms = std::atoi(v->c_str());
        } else if (arg == "--parallel") {
            const std::string* v = value();
            if (!v) return print_usage(), 2;
            parallel = std::atoi(v->c_str());
        } else if (arg == "--blocks") {
            blocks = true;
        } else if (arg == "--table-markdown") {
            options.table_format = camss::ocr::TableFormat::Markdown;
        } else if (arg == "--keep-header-footer") {
            options.keep_header_footer = true;
        } else if (arg == "--ping") {
            ping = true;
        } else if (arg == "-h" || arg == "--help") {
            return print_usage(), 0;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
            return print_usage(), 2;
        } else {
            inputs.emplace_back(std::u8string(arg.begin(), arg.end()));
        }
    }

    const camss::ocr::Client client(options);

    if (ping) {
        if (camss::ocr::Error error = client.ping()) return fail(error);
        std::printf("ok: %s\n", options.base_url.c_str());
        return 0;
    }
    if (inputs.empty()) return print_usage(), 2;

    const auto started = std::chrono::steady_clock::now();
    const std::vector<camss::ocr::BatchItem> items = client.recognize_files(inputs, parallel);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);

    int failures = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items.size() > 1) {
            const auto name = inputs[i].filename().u8string();
            std::printf("==== %zu/%zu %s (%d ms in the service)\n", i + 1, items.size(),
                        std::string(name.begin(), name.end()).c_str(), items[i].result.processing_time_ms);
        }
        if (items[i].error) {
            failures += fail(items[i].error);
            continue;
        }
        print_result(items[i].result, blocks);
    }
    if (items.size() > 1) {
        std::fprintf(stderr, "%zu files in %lld ms, %d at a time, %d failed\n", items.size(),
                     static_cast<long long>(elapsed.count()), parallel, failures);
    }
    return failures ? 1 : 0;
}

}  // namespace

#ifdef _WIN32
// wmain keeps non-ASCII paths intact; everything past this point is UTF-8.
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        const auto text = std::filesystem::path(argv[i]).u8string();
        args.emplace_back(text.begin(), text.end());
    }
    return run(args);
}
#else
int main(int argc, char** argv) {
    return run(std::vector<std::string>(argv + 1, argv + argc));
}
#endif
