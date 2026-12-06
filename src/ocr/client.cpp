#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "ocr.h"
#include "detail.h"

#include <httplib/httplib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <fstream>
#include <iterator>
#include <thread>

namespace camss::ocr {

namespace detail {

Error parse_base_url(const std::string& base_url, Url& out) {
    static const std::string http = "http://";
    if (base_url.compare(0, 8, "https://") == 0) {
        return make_error(ErrorCode::InvalidArgument, "https is not supported; use an http:// base_url");
    }
    if (base_url.compare(0, http.size(), http) != 0) {
        return make_error(ErrorCode::InvalidArgument, "base_url must start with http://: " + base_url);
    }

    const std::size_t authority_begin = http.size();
    const std::size_t path_begin = base_url.find('/', authority_begin);
    const std::string authority = base_url.substr(
        authority_begin, path_begin == std::string::npos ? std::string::npos : path_begin - authority_begin);

    std::string host;
    std::string port_text;
    bool has_port = false;
    if (!authority.empty() && authority.front() == '[') {  // IPv6 literal: [::1]:8000
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) {
            return make_error(ErrorCode::InvalidArgument, "malformed IPv6 host in base_url: " + base_url);
        }
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                return make_error(ErrorCode::InvalidArgument, "malformed host in base_url: " + base_url);
            }
            has_port = true;
            port_text = authority.substr(close + 2);
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        host = authority.substr(0, colon);
        if (colon != std::string::npos) {
            has_port = true;
            port_text = authority.substr(colon + 1);
        }
    }

    if (host.empty()) {
        return make_error(ErrorCode::InvalidArgument, "base_url has no host: " + base_url);
    }

    int port = 80;
    if (has_port) {
        if (port_text.empty() || port_text.size() > 5 ||
            port_text.find_first_not_of("0123456789") != std::string::npos) {
            return make_error(ErrorCode::InvalidArgument, "malformed port in base_url: " + base_url);
        }
        port = std::stoi(port_text);
        if (port < 1 || port > 65535) {
            return make_error(ErrorCode::InvalidArgument, "port out of range in base_url: " + base_url);
        }
    }

    std::string prefix = path_begin == std::string::npos ? std::string() : base_url.substr(path_begin);
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();

    out.host = std::move(host);
    out.port = port;
    out.path_prefix = std::move(prefix);
    return {};
}

}  // namespace detail

namespace {

using detail::make_error;

// path.u8string() returns std::string in C++17 and std::u8string in C++20;
// copying through iterators keeps this source valid under both.
std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

void split_ms(int ms, time_t& sec, time_t& usec) {
    if (ms < 0) ms = 0;
    sec = ms / 1000;
    usec = static_cast<time_t>(ms % 1000) * 1000;
}

httplib::Client make_http_client(const detail::Url& url, const Options& options) {
    httplib::Client http(url.host, url.port);
    time_t sec = 0, usec = 0;
    split_ms(options.connect_timeout_ms, sec, usec);
    http.set_connection_timeout(sec, usec);
    // The service sends nothing until inference is finished, so the per-read
    // timeout has to cover the whole request as well.
    split_ms(options.request_timeout_ms, sec, usec);
    http.set_read_timeout(sec, usec);
    http.set_write_timeout(sec, usec);
    http.set_max_timeout(static_cast<time_t>(options.request_timeout_ms));
    http.set_keep_alive(false);
    return http;
}

Error transport_error(httplib::Error error, const detail::Url& url, bool deadline_passed) {
    const std::string where = " (" + url.host + ":" + std::to_string(url.port) + ")";
    const std::string what = httplib::to_string(error) + where;
    switch (error) {
        case httplib::Error::ConnectionTimeout:
        case httplib::Error::Timeout:
            return make_error(ErrorCode::Timeout, "timed out: " + what);
        case httplib::Error::Read:
        case httplib::Error::Write:
            // A stalled socket surfaces as a plain read/write failure.
            if (deadline_passed) return make_error(ErrorCode::Timeout, "timed out: " + what);
            return make_error(ErrorCode::Connection, "connection lost: " + what);
        default:
            return make_error(ErrorCode::Connection, "cannot reach OXR service: " + what);
    }
}

}  // namespace

Client::Client(Options options) : options_(std::move(options)) {}

Error Client::recognize(const void* data, std::size_t size, Result& out) const {
    out = Result{};
    if (!data || size == 0) {
        return make_error(ErrorCode::InvalidArgument, "input is empty");
    }
    const detail::FileKind* kind = detail::sniff_file_kind(data, size);
    if (!kind) {
        return make_error(ErrorCode::InvalidArgument,
                          "unrecognised input format; expected png, jpg, bmp, tiff, webp or pdf");
    }
    if (options_.request_timeout_ms <= 0 || options_.connect_timeout_ms <= 0) {
        return make_error(ErrorCode::InvalidArgument, "timeouts must be positive");
    }
    detail::Url url;
    if (Error error = detail::parse_base_url(options_.base_url, url)) return error;

    httplib::UploadFormDataItems items;
    items.push_back({"file", std::string(static_cast<const char*>(data), size),
                     std::string("input") + kind->extension, kind->content_type});
    items.push_back({"api_key", options_.api_key, "", ""});
    items.push_back({"output_formats", "markdown", "", ""});
    items.push_back({"output_formats", "json", "", ""});
    if (options_.table_format == TableFormat::Markdown) {
        items.push_back({"element_formats", R"({"table":"markdown"})", "", ""});
    }
    if (options_.keep_header_footer) {
        items.push_back({"feature_config", R"({"keep_header_footer":true})", "", ""});
    }

    httplib::Client http = make_http_client(url, options_);
    const auto started = std::chrono::steady_clock::now();
    const httplib::Result response = http.Post(url.path_prefix + "/parse/sync", httplib::Headers{}, items);
    if (!response) {
        const auto elapsed = std::chrono::steady_clock::now() - started;
        const bool deadline_passed = elapsed >= std::chrono::milliseconds(options_.request_timeout_ms);
        return transport_error(response.error(), url, deadline_passed);
    }
    return detail::parse_response(response->status, response->body, out);
}

Error Client::recognize_file(const std::filesystem::path& path, Result& out) const {
    out = Result{};
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return make_error(ErrorCode::Io, "cannot open file: " + utf8(path));
    }
    const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (file.bad()) {
        return make_error(ErrorCode::Io, "cannot read file: " + utf8(path));
    }
    if (bytes.empty()) {
        return make_error(ErrorCode::Io, "file is empty: " + utf8(path));
    }
    return recognize(bytes.data(), bytes.size(), out);
}

std::vector<BatchItem> Client::recognize_files(const std::vector<std::filesystem::path>& paths, int max_parallel) const {
    std::vector<BatchItem> items(paths.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < paths.size();) {
            items[i].error = recognize_file(paths[i], items[i].result);
        }
    };
    const std::size_t workers = std::min(paths.size(), static_cast<std::size_t>(max_parallel < 1 ? 1 : max_parallel));
    std::vector<std::thread> helpers;
    try {
        for (std::size_t i = 1; i < workers; ++i) helpers.emplace_back(work);
    } catch (const std::exception&) {
        // No more threads to be had: the ones that did start and this one share the work.
    }
    work();
    for (std::thread& helper : helpers) helper.join();
    return items;
}

Error Client::ping() const {
    detail::Url url;
    if (Error error = detail::parse_base_url(options_.base_url, url)) return error;

    Options quick = options_;
    quick.request_timeout_ms = options_.connect_timeout_ms;
    httplib::Client http = make_http_client(url, quick);
    // Any HTTP answer proves the service is up; a GET on the POST-only parsing
    // route is rejected immediately without starting any work.
    const httplib::Result response = http.Get(url.path_prefix + "/parse/sync");
    if (!response) return transport_error(response.error(), url, false);
    return {};
}

}  // namespace camss::ocr
