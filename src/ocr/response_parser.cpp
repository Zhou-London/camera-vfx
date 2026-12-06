#include "detail.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstring>
#include <exception>

namespace camss::ocr {

const char* to_string(BlockType type) {
    switch (type) {
        case BlockType::Text: return "Text";
        case BlockType::Title: return "Title";
        case BlockType::Caption: return "Caption";
        case BlockType::Footnote: return "Footnote";
        case BlockType::Formula: return "Formula";
        case BlockType::Table: return "Table";
        case BlockType::Picture: return "Picture";
        case BlockType::PageHeader: return "PageHeader";
        case BlockType::PageFooter: return "PageFooter";
        case BlockType::Stamp: return "Stamp";
        case BlockType::ChemicalEquation: return "ChemicalEquation";
        case BlockType::ChemicalStructure: return "ChemicalStructure";
        case BlockType::CodeBlock: return "CodeBlock";
        case BlockType::Unknown: break;
    }
    return "Unknown";
}

const char* to_string(ContentFormat format) {
    switch (format) {
        case ContentFormat::Text: return "text";
        case ContentFormat::Latex: return "latex";
        case ContentFormat::Html: return "html";
        case ContentFormat::Markdown: return "markdown";
        case ContentFormat::Unknown: break;
    }
    return "unknown";
}

const char* to_string(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::Io: return "Io";
        case ErrorCode::Connection: return "Connection";
        case ErrorCode::Timeout: return "Timeout";
        case ErrorCode::Http: return "Http";
        case ErrorCode::Api: return "Api";
        case ErrorCode::Parse: return "Parse";
    }
    return "Unknown";
}

namespace detail {

namespace {

using nlohmann::json;

// Lower-cases and folds '-' / '_' to spaces, so "Page-header", "page_header"
// and "Page header" all compare equal. SoMark's hosted API uses lower-case
// labels where OXR uses title case.
std::string normalise(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if (c == '-' || c == '_') {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

const json* find(const json& parent, const char* key) {
    if (!parent.is_object()) return nullptr;
    auto it = parent.find(key);
    return it == parent.end() ? nullptr : &*it;
}

std::string string_or_empty(const json& parent, const char* key) {
    const json* v = find(parent, key);
    return v && v->is_string() ? v->get<std::string>() : std::string();
}

double number_or(const json& parent, const char* key, double fallback) {
    const json* v = find(parent, key);
    return v && v->is_number() ? v->get<double>() : fallback;
}

std::string truncated(std::string_view text, std::size_t limit = 300) {
    if (text.size() <= limit) return std::string(text);
    return std::string(text.substr(0, limit)) + "...";
}

bool is_success(int http_status) { return http_status >= 200 && http_status < 300; }

Block parse_block(const json& jb) {
    Block block;
    block.index = static_cast<int>(number_or(jb, "idx", 0));
    block.type_name = string_or_empty(jb, "type");
    block.type = block_type_from_name(block.type_name);
    block.content = string_or_empty(jb, "content");
    block.format = content_format_from_name(string_or_empty(jb, "format"));

    const json* bbox = find(jb, "bbox");
    if (bbox && bbox->is_array() && bbox->size() == 4) {
        double* fields[4] = {&block.bbox.x1, &block.bbox.y1, &block.bbox.x2, &block.bbox.y2};
        for (std::size_t i = 0; i < 4; ++i) {
            const json& v = (*bbox)[i];
            if (v.is_number()) *fields[i] = v.get<double>();
        }
    }
    return block;
}

Page parse_page(const json& jp) {
    Page page;
    page.page_num = static_cast<int>(number_or(jp, "page_num", 0));
    if (const json* size = find(jp, "page_size")) {
        page.width = number_or(*size, "w", 0);
        page.height = number_or(*size, "h", 0);
    }
    const json* blocks = find(jp, "blocks");
    if (blocks && blocks->is_array()) {
        page.blocks.reserve(blocks->size());
        for (const json& jb : *blocks) {
            if (jb.is_object()) page.blocks.push_back(parse_block(jb));
        }
    }
    return page;
}

Error parse_response_impl(int http_status, std::string_view body, Result& out) {
    const json root = json::parse(body.begin(), body.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        if (!is_success(http_status)) {
            return make_error(ErrorCode::Http,
                              "HTTP " + std::to_string(http_status) + ": " + truncated(body), http_status);
        }
        return make_error(ErrorCode::Parse, "response is not a JSON object: " + truncated(body), http_status);
    }

    // The service reports parameter and processing errors as HTTP 200 with a
    // non-zero code, so the code is checked before the HTTP status.
    const json* code = find(root, "code");
    if (code && code->is_number_integer() && code->get<int>() != 0) {
        std::string message = string_or_empty(root, "message");
        if (message.empty()) message = "service returned code " + std::to_string(code->get<int>());
        return make_error(ErrorCode::Api, std::move(message), http_status, code->get<int>());
    }

    if (!is_success(http_status)) {
        std::string message = string_or_empty(root, "message");
        if (message.empty()) {
            // FastAPI's own error bodies use "detail", which may be a string or a list.
            if (const json* detail = find(root, "detail")) {
                message = detail->is_string() ? detail->get<std::string>() : truncated(detail->dump());
            }
        }
        return make_error(ErrorCode::Http, "HTTP " + std::to_string(http_status) + ": " + message, http_status);
    }

    const json* data = find(root, "data");
    if (!data || !data->is_object()) {
        return make_error(ErrorCode::Parse, "response has no \"data\" object", http_status);
    }

    const std::string task_error = string_or_empty(*data, "error");
    if (!task_error.empty()) {
        return make_error(ErrorCode::Api, task_error, http_status);
    }

    const json* result = find(*data, "result");
    const json* outputs = result ? find(*result, "outputs") : nullptr;
    if (!outputs || !outputs->is_object()) {
        return make_error(ErrorCode::Parse, "response has no \"data.result.outputs\" object", http_status);
    }

    out.markdown = string_or_empty(*outputs, "markdown");

    if (const json* layout = find(*outputs, "json")) {
        const json* pages = find(*layout, "pages");
        if (pages && pages->is_array()) {
            out.pages.reserve(pages->size());
            for (const json& jp : *pages) {
                if (jp.is_object()) out.pages.push_back(parse_page(jp));
            }
        }
    }

    const json* warnings = find(root, "warnings");
    if (warnings && warnings->is_array()) {
        for (const json& w : *warnings) {
            if (w.is_string()) out.warnings.push_back(w.get<std::string>());
        }
    }

    if (const json* metadata = find(*data, "metadata")) {
        out.processing_time_ms = static_cast<int>(number_or(*metadata, "processing_time_ms", 0));
    }

    return {};
}

}  // namespace

BlockType block_type_from_name(std::string_view name) {
    static const struct {
        const char* name;
        BlockType type;
    } table[] = {
        {"text", BlockType::Text},
        {"title", BlockType::Title},
        {"caption", BlockType::Caption},
        {"footnote", BlockType::Footnote},
        {"formula", BlockType::Formula},
        {"table", BlockType::Table},
        {"picture", BlockType::Picture},
        {"page header", BlockType::PageHeader},
        {"page footer", BlockType::PageFooter},
        {"stamp", BlockType::Stamp},
        {"chemical equation", BlockType::ChemicalEquation},
        {"chemical structure", BlockType::ChemicalStructure},
        {"code block", BlockType::CodeBlock},
    };
    const std::string key = normalise(name);
    for (const auto& entry : table) {
        if (key == entry.name) return entry.type;
    }
    return BlockType::Unknown;
}

ContentFormat content_format_from_name(std::string_view name) {
    const std::string key = normalise(name);
    if (key == "text") return ContentFormat::Text;
    if (key == "latex") return ContentFormat::Latex;
    if (key == "html") return ContentFormat::Html;
    if (key == "markdown") return ContentFormat::Markdown;
    return ContentFormat::Unknown;
}

const FileKind* sniff_file_kind(const void* data, std::size_t size) {
    static const FileKind png{".png", "image/png"};
    static const FileKind jpg{".jpg", "image/jpeg"};
    static const FileKind bmp{".bmp", "image/bmp"};
    static const FileKind tiff{".tiff", "image/tiff"};
    static const FileKind webp{".webp", "image/webp"};
    static const FileKind pdf{".pdf", "application/pdf"};

    const auto* p = static_cast<const unsigned char*>(data);
    auto starts_with = [&](const char* magic, std::size_t n) { return size >= n && std::memcmp(p, magic, n) == 0; };

    if (!p) return nullptr;
    if (starts_with("\x89PNG\r\n\x1a\n", 8)) return &png;
    if (starts_with("\xFF\xD8\xFF", 3)) return &jpg;
    if (starts_with("%PDF-", 5)) return &pdf;
    if (starts_with("II*\0", 4) || starts_with("MM\0*", 4)) return &tiff;
    if (size >= 12 && std::memcmp(p, "RIFF", 4) == 0 && std::memcmp(p + 8, "WEBP", 4) == 0) return &webp;
    if (starts_with("BM", 2) && size >= 14) return &bmp;
    return nullptr;
}

Error parse_response(int http_status, std::string_view body, Result& out) {
    out = Result{};
    try {
        Error error = parse_response_impl(http_status, body, out);
        if (error) out = Result{};
        return error;
    } catch (const std::exception& e) {
        out = Result{};
        return make_error(ErrorCode::Parse, std::string("unexpected response shape: ") + e.what(), http_status);
    }
}

}  // namespace detail
}  // namespace camss::ocr
