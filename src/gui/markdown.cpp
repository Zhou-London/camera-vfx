#include "markdown.h"
#include "util/common.h"
#include <cwctype>
#include <optional>

namespace cameravfx {

namespace {
constexpr int kMaxHeadingLevel = 6;
constexpr int kMaxListLevel = 4;
constexpr size_t kSpacesPerListLevel = 2;
constexpr size_t kMinRuleMarks = 3;
constexpr wchar_t kBullet[] = L"•";
constexpr wchar_t kCellSeparator[] = L"  │  ";
constexpr std::wstring_view kEscapable = L"\\`*_{}[]()#+-.!|~>";

std::wstring_view TrimRight(std::wstring_view s) {
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r')) s.remove_suffix(1);
    return s;
}

std::wstring_view TrimLeft(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    return s;
}

std::wstring_view Trim(std::wstring_view s) { return TrimLeft(TrimRight(s)); }

bool IsWordChar(wchar_t c) { return std::iswalnum(c) != 0; }

bool IsRule(std::wstring_view line) {
    if (line.empty() || (line[0] != L'-' && line[0] != L'*' && line[0] != L'_')) return false;
    size_t marks = 0;
    for (const wchar_t c : line) {
        if (c == line[0]) marks++;
        else if (c != L' ') return false;
    }
    return marks >= kMinRuleMarks;
}

bool IsTableSeparator(std::wstring_view line) {
    bool dashes = false;
    for (const wchar_t c : line) {
        if (c == L'-') dashes = true;
        else if (c != L'|' && c != L':' && c != L' ') return false;
    }
    return dashes;
}

struct ListMarker {
    std::wstring marker;
    size_t length = 0;
};

ListMarker ParseListMarker(std::wstring_view line) {
    if (line.size() >= 2 && (line[0] == L'-' || line[0] == L'*' || line[0] == L'+') && line[1] == L' ') return {kBullet, 2};
    size_t digits = 0;
    while (digits < line.size() && std::iswdigit(line[digits])) digits++;
    if (digits && digits + 1 < line.size() && (line[digits] == L'.' || line[digits] == L')') && line[digits + 1] == L' ')
        return {std::wstring(line.substr(0, digits)) + L".", digits + 2};
    return {};
}

class Inline {
public:
    Inline(std::wstring_view src, MdBlock& block) : src_(src), block_(block) {}

    void Run() {
        for (size_t i = 0; i < src_.size();) i = Step(i);
        for (unsigned style : {MdSpan::kBold, MdSpan::kItalic, MdSpan::kStrike}) Close(style);
    }

private:
    std::wstring& Out() { return block_.text; }

    void Open(unsigned style) {
        open_ |= style;
        Start(style) = Out().size();
    }

    void Close(unsigned style) {
        if (!(open_ & style)) return;
        open_ &= ~style;
        if (Out().size() > Start(style)) block_.spans.push_back({Start(style), Out().size() - Start(style), style});
    }

    size_t& Start(unsigned style) { return style == MdSpan::kBold ? boldStart_ : style == MdSpan::kItalic ? italicStart_ : strikeStart_; }

    bool Toggle(unsigned style, std::wstring_view mark, size_t i) {
        const size_t after = i + mark.size();
        if (open_ & style) {
            Close(style);
            return true;
        }
        const bool opens = after < src_.size() && src_[after] != L' ' && src_.find(mark, after + 1) != std::wstring_view::npos;
        if (opens) Open(style);
        return opens;
    }

    size_t Link(size_t i) {
        const size_t close = src_.find(L']', i + 1);
        if (close == std::wstring_view::npos || close + 1 >= src_.size() || src_[close + 1] != L'(') return 0;
        const size_t end = src_.find(L')', close + 2);
        if (end == std::wstring_view::npos) return 0;
        const size_t start = Out().size();
        Out() += src_.substr(i + 1, close - i - 1);
        if (Out().size() > start) block_.spans.push_back({start, Out().size() - start, MdSpan::kLink});
        return end + 1;
    }

    size_t Step(size_t i) {
        const wchar_t c = src_[i];
        const std::wstring_view rest = src_.substr(i);
        if (c == L'\\' && i + 1 < src_.size() && kEscapable.find(src_[i + 1]) != std::wstring_view::npos) {
            Out() += src_[i + 1];
            return i + 2;
        }
        if (c == L'`') {
            const size_t ticks = rest.starts_with(L"``") ? 2 : 1;
            const size_t close = src_.find(rest.substr(0, ticks), i + ticks);
            if (close != std::wstring_view::npos) {
                const std::wstring_view code = Trim(src_.substr(i + ticks, close - i - ticks));
                block_.spans.push_back({Out().size(), code.size(), MdSpan::kCode});
                Out() += code;
                return close + ticks;
            }
        }
        if (rest.starts_with(L"**") && Toggle(MdSpan::kBold, L"**", i)) return i + 2;
        if (rest.starts_with(L"~~") && Toggle(MdSpan::kStrike, L"~~", i)) return i + 2;
        if (c == L'*' && !rest.starts_with(L"**") && Toggle(MdSpan::kItalic, L"*", i)) return i + 1;
        if (c == L'_') {
            const bool insideWord = i > 0 && IsWordChar(src_[i - 1]) && i + 1 < src_.size() && IsWordChar(src_[i + 1]);
            const std::wstring_view mark = rest.starts_with(L"__") ? L"__" : L"_";
            if (!insideWord && Toggle(mark.size() == 2 ? MdSpan::kBold : MdSpan::kItalic, mark, i)) return i + mark.size();
        }
        if (c == L'!' && rest.starts_with(L"![")) {
            if (const size_t next = Link(i + 1)) return next;
        }
        if (c == L'[') {
            if (const size_t next = Link(i)) return next;
        }
        if (rest.starts_with(L"<br>")) {
            Out() += L'\n';
            return i + 4;
        }
        Out() += c;
        return i + 1;
    }

    std::wstring_view src_;
    MdBlock& block_;
    unsigned open_ = 0;
    size_t boldStart_ = 0, italicStart_ = 0, strikeStart_ = 0;
};

class Parser {
public:
    std::vector<MdBlock> Run(std::wstring_view text) {
        while (!text.empty()) {
            const size_t eol = text.find(L'\n');
            Line(TrimRight(text.substr(0, eol)));
            text.remove_prefix(eol == std::wstring_view::npos ? text.size() : eol + 1);
        }
        Flush();
        return std::move(blocks_);
    }

private:
    void Flush() {
        if (!open_) return;
        MdBlock block = std::move(*open_);
        open_.reset();
        if (block.kind != MdBlock::Kind::Code) {
            const std::wstring source = std::move(block.text);
            block.text.clear();
            Inline(source, block).Run();
        }
        blocks_.push_back(std::move(block));
    }

    void Begin(MdBlock::Kind kind, std::wstring_view text, int level = 0, std::wstring marker = {}) {
        Flush();
        open_ = MdBlock{kind, level, std::move(marker), std::wstring(text)};
    }

    void Continue(std::wstring_view text) {
        open_->text += L'\n';
        open_->text += text;
    }

    void TableRow(std::wstring_view line) {
        if (IsTableSeparator(line)) {
            if (!blocks_.empty() && blocks_.back().kind == MdBlock::Kind::TableRow) blocks_.back().tableHeader = true;
            return;
        }
        if (line.front() == L'|') line.remove_prefix(1);
        if (!line.empty() && line.back() == L'|') line.remove_suffix(1);
        std::wstring cells;
        while (true) {
            const size_t bar = line.find(L'|');
            cells += Trim(line.substr(0, bar));
            if (bar == std::wstring_view::npos) break;
            cells += kCellSeparator;
            line.remove_prefix(bar + 1);
        }
        Begin(MdBlock::Kind::TableRow, cells);
        Flush();
    }

    void Line(std::wstring_view raw) {
        const std::wstring_view line = TrimLeft(raw);
        const size_t indent = raw.size() - line.size();
        const bool fence = line.starts_with(L"```") || line.starts_with(L"~~~");
        if (open_ && open_->kind == MdBlock::Kind::Code) {
            if (fence) {
                Flush();
            } else {
                if (codeStarted_) open_->text += L'\n';
                open_->text += raw;
                codeStarted_ = true;
            }
            return;
        }
        if (fence) {
            Begin(MdBlock::Kind::Code, {});
            codeStarted_ = false;
            return;
        }
        if (line.empty()) {
            Flush();
            return;
        }
        size_t hashes = 0;
        while (hashes < line.size() && line[hashes] == L'#') hashes++;
        if (hashes && hashes <= (size_t)kMaxHeadingLevel && hashes < line.size() && line[hashes] == L' ') {
            std::wstring_view title = Trim(line.substr(hashes));
            while (!title.empty() && title.back() == L'#') title.remove_suffix(1);
            Begin(MdBlock::Kind::Heading, TrimRight(title), (int)hashes);
            Flush();
            return;
        }
        if (IsRule(line)) {
            Begin(MdBlock::Kind::Rule, {});
            Flush();
            return;
        }
        if (line.front() == L'>') {
            const std::wstring_view quoted = TrimLeft(line.substr(1));
            if (open_ && open_->kind == MdBlock::Kind::Quote) Continue(quoted);
            else Begin(MdBlock::Kind::Quote, quoted);
            return;
        }
        if (line.front() == L'|') {
            Flush();
            TableRow(line);
            return;
        }
        if (const ListMarker item = ParseListMarker(line); item.length) {
            Begin(MdBlock::Kind::ListItem, TrimLeft(line.substr(item.length)), (int)std::min(indent / kSpacesPerListLevel, (size_t)kMaxListLevel), item.marker);
            return;
        }
        if (open_ && (open_->kind == MdBlock::Kind::Paragraph || (open_->kind == MdBlock::Kind::ListItem && indent > 0))) Continue(line);
        else Begin(MdBlock::Kind::Paragraph, line);
    }

    std::vector<MdBlock> blocks_;
    std::optional<MdBlock> open_;
    bool codeStarted_ = false;
};
}

std::vector<MdBlock> ParseMarkdown(std::string_view utf8) {
    const std::wstring wide = Utf8ToWide(std::string(utf8).c_str());
    return Parser().Run(wide);
}

}
