#include "json.h"
#include <charconv>
#include <cstdio>

namespace cameravfx {

namespace {
constexpr int kMaxDepth = 64;
constexpr unsigned kHighSurrogateFirst = 0xD800, kLowSurrogateFirst = 0xDC00, kLowSurrogateLast = 0xDFFF;

void AppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}
}

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : p_(text.data()), end_(text.data() + text.size()) {}

    std::optional<Json> Document() {
        Json value;
        if (!Value(value, 0)) return std::nullopt;
        SkipSpace();
        if (p_ != end_) return std::nullopt;
        return value;
    }

private:
    void SkipSpace() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r')) p_++;
    }

    bool Literal(std::string_view word) {
        if ((size_t)(end_ - p_) < word.size() || std::string_view(p_, word.size()) != word) return false;
        p_ += word.size();
        return true;
    }

    bool Hex4(unsigned& out) {
        if (end_ - p_ < 4) return false;
        const auto parsed = std::from_chars(p_, p_ + 4, out, 16);
        if (parsed.ec != std::errc() || parsed.ptr != p_ + 4) return false;
        p_ += 4;
        return true;
    }

    bool String(std::string& out) {
        if (p_ >= end_ || *p_ != '"') return false;
        p_++;
        while (p_ < end_ && *p_ != '"') {
            if (*p_ != '\\') {
                out += *p_++;
                continue;
            }
            if (++p_ >= end_) return false;
            const char escape = *p_++;
            switch (escape) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (!Hex4(cp)) return false;
                if (cp >= kHighSurrogateFirst && cp < kLowSurrogateFirst && end_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                    const char* afterHigh = p_;
                    p_ += 2;
                    unsigned low = 0;
                    if (Hex4(low) && low >= kLowSurrogateFirst && low <= kLowSurrogateLast) cp = 0x10000 + ((cp - kHighSurrogateFirst) << 10) + (low - kLowSurrogateFirst);
                    else p_ = afterHigh;
                }
                AppendUtf8(out, cp);
                break;
            }
            default: return false;
            }
        }
        if (p_ >= end_) return false;
        p_++;
        return true;
    }

    bool Number(Json& out) {
        const char* start = p_;
        while (p_ < end_ && (*p_ == '-' || *p_ == '+' || *p_ == '.' || *p_ == 'e' || *p_ == 'E' || (*p_ >= '0' && *p_ <= '9'))) p_++;
        const auto parsed = std::from_chars(start, p_, out.number_);
        out.type_ = Json::Type::Number;
        return parsed.ec == std::errc() && parsed.ptr == p_ && p_ != start;
    }

    bool Value(Json& out, int depth) {
        if (depth > kMaxDepth) return false;
        SkipSpace();
        if (p_ >= end_) return false;
        switch (*p_) {
        case '{': {
            p_++;
            out.type_ = Json::Type::Object;
            SkipSpace();
            if (p_ < end_ && *p_ == '}') return p_++, true;
            for (;;) {
                SkipSpace();
                std::string key;
                if (!String(key)) return false;
                SkipSpace();
                if (p_ >= end_ || *p_++ != ':') return false;
                Json member;
                if (!Value(member, depth + 1)) return false;
                out.members_.emplace_back(std::move(key), std::move(member));
                SkipSpace();
                if (p_ >= end_) return false;
                if (*p_ == ',') { p_++; continue; }
                return *p_++ == '}';
            }
        }
        case '[': {
            p_++;
            out.type_ = Json::Type::Array;
            SkipSpace();
            if (p_ < end_ && *p_ == ']') return p_++, true;
            for (;;) {
                Json item;
                if (!Value(item, depth + 1)) return false;
                out.items_.push_back(std::move(item));
                SkipSpace();
                if (p_ >= end_) return false;
                if (*p_ == ',') { p_++; continue; }
                return *p_++ == ']';
            }
        }
        case '"':
            out.type_ = Json::Type::String;
            return String(out.string_);
        case 't':
            out.type_ = Json::Type::Bool;
            out.bool_ = true;
            return Literal("true");
        case 'f':
            out.type_ = Json::Type::Bool;
            return Literal("false");
        case 'n': return Literal("null");
        default: return Number(out);
        }
    }

    const char* p_;
    const char* end_;
};

std::optional<Json> Json::Parse(std::string_view text) { return JsonParser(text).Document(); }

const Json& Json::operator[](std::string_view key) const {
    static const Json kNull;
    for (const auto& [name, value] : members_)
        if (name == key) return value;
    return kNull;
}

std::string JsonQuote(std::string_view utf8) {
    std::string out = "\"";
    for (const char ch : utf8) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if ((unsigned char)ch < 0x20) {
                char escaped[8];
                snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)(unsigned char)ch);
                out += escaped;
            } else {
                out += ch;
            }
        }
    }
    return out + "\"";
}

}
