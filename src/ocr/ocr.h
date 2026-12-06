// camss-ocr: C++ client for a self-hosted OXR-1.0 document parsing service.
//
// The model runs in a separate service (see tools/deploy_oxr_wsl.sh); this
// code uploads an image or PDF to it and returns the recognised blocks.
// All strings are UTF-8. No exceptions cross this interface.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace camss::ocr {

enum class BlockType {
    Text,
    Title,
    Caption,
    Footnote,
    Formula,
    Table,
    Picture,
    PageHeader,
    PageFooter,
    Stamp,
    ChemicalEquation,
    ChemicalStructure,
    CodeBlock,
    Unknown,
};

enum class ContentFormat {
    Text,
    Latex,     // formulas (KaTeX-flavoured LaTeX) and chemical equations (mhchem)
    Html,      // tables, by default
    Markdown,  // code blocks, and tables when TableFormat::Markdown is requested
    Unknown,
};

struct Rect {
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0;  // pixels in the page image, origin top-left
};

struct Block {
    int index = 0;  // reading-order index within the page, as numbered by the service
    BlockType type = BlockType::Unknown;
    std::string type_name;  // the service's own label, e.g. "Formula", "Page-header"
    Rect bbox;
    // Formula blocks hold bare LaTeX. Text blocks hold plain text in which
    // inline formulas appear as $...$.
    std::string content;
    ContentFormat format = ContentFormat::Unknown;
};

struct Page {
    int page_num = 0;  // zero-based
    double width = 0;
    double height = 0;
    std::vector<Block> blocks;  // in reading order
};

struct Result {
    std::string markdown;  // the whole document as Markdown, formulas as $...$ / $$...$$
    std::vector<Page> pages;
    std::vector<std::string> warnings;
    int processing_time_ms = 0;  // as reported by the service; 0 if absent
};

enum class ErrorCode {
    Ok,
    InvalidArgument,  // bad options or empty input
    Io,               // could not read the input file
    Connection,       // service unreachable
    Timeout,
    Http,             // non-2xx response; see Error::http_status
    Api,              // service answered with a non-zero code; see Error::api_code
    Parse,            // response was not the expected JSON
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    int http_status = 0;
    int api_code = 0;
    std::string message;

    bool ok() const { return code == ErrorCode::Ok; }
    explicit operator bool() const { return !ok(); }  // true when there IS an error
};

// One file of a batch: its result, or why it has none.
struct BatchItem {
    Result result;
    Error error;
};

enum class TableFormat { Html, Markdown };

struct Options {
    // Base URL of the parsing API, including the version prefix. Plain http only.
    std::string base_url = "http://127.0.0.1:8000/v1";
    // The self-hosted service does not validate this; it only has to be present.
    std::string api_key = "dummy";
    int connect_timeout_ms = 5000;
    // Upper bound for one whole request, upload and inference included.
    int request_timeout_ms = 180000;
    TableFormat table_format = TableFormat::Html;
    // Page headers and footers are dropped by the service unless this is set.
    bool keep_header_footer = false;
};

// Thread-safe: every call opens its own connection and shares no mutable state.
class Client {
public:
    explicit Client(Options options = {});

    // Recognises an encoded image (png, jpg, bmp, tiff, webp) or a PDF held in
    // memory. The container format is detected from the leading bytes.
    [[nodiscard]] Error recognize(const void* data, std::size_t size, Result& out) const;

    // Same, reading the bytes from a file. Non-ASCII paths are supported.
    [[nodiscard]] Error recognize_file(const std::filesystem::path& path, Result& out) const;

    // Recognises several files as one batch: the service takes one file per request, so up to
    // max_parallel requests are in flight at once and its model runs them together. The answers
    // come back in the order of paths, and a file that fails does not stop the others.
    [[nodiscard]] std::vector<BatchItem> recognize_files(const std::vector<std::filesystem::path>& paths,
                                                         int max_parallel = 4) const;

    // Checks that the service answers at all, without running any inference.
    [[nodiscard]] Error ping() const;

    const Options& options() const { return options_; }

private:
    Options options_;
};

const char* to_string(BlockType type);
const char* to_string(ContentFormat format);
const char* to_string(ErrorCode code);

}  // namespace camss::ocr
