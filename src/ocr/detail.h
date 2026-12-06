// Internal helpers shared by the client and the tests. Not part of the public API.
#pragma once

#include "ocr.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace camss::ocr::detail {

struct Url {
    std::string host;
    int port = 80;
    std::string path_prefix;  // "" or "/v1"; never ends with '/'
};

// Accepts "http://host[:port][/prefix]". Rejects https and anything else.
Error parse_base_url(const std::string& base_url, Url& out);

struct FileKind {
    const char* extension;     // ".png"
    const char* content_type;  // "image/png"
};

// Identifies png, jpg, bmp, tiff, webp and pdf by magic bytes; nullptr otherwise.
const FileKind* sniff_file_kind(const void* data, std::size_t size);

// Turns one HTTP response from /parse/sync into a Result or an Error.
Error parse_response(int http_status, std::string_view body, Result& out);

BlockType block_type_from_name(std::string_view name);
ContentFormat content_format_from_name(std::string_view name);

inline Error make_error(ErrorCode code, std::string message, int http_status = 0, int api_code = 0) {
    Error e;
    e.code = code;
    e.http_status = http_status;
    e.api_code = api_code;
    e.message = std::move(message);
    return e;
}

}  // namespace camss::ocr::detail
