#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace cameravfx {

struct MdSpan {
    enum Style : unsigned { kBold = 1, kItalic = 2, kCode = 4, kLink = 8, kStrike = 16 };
    size_t start = 0;
    size_t length = 0;
    unsigned style = 0;
};

struct MdBlock {
    enum class Kind { Paragraph, Heading, ListItem, Quote, Code, Rule, TableRow };
    Kind kind = Kind::Paragraph;
    int level = 0;
    std::wstring marker;
    std::wstring text;
    std::vector<MdSpan> spans;
    bool tableHeader = false;
};

// The subset of Markdown a chat answer uses: headings, emphasis, inline code, links, lists, quotes, fenced code,
// rules and simple tables. Span offsets count UTF-16 units of MdBlock::text, which holds no markup any more.
std::vector<MdBlock> ParseMarkdown(std::string_view utf8);

}
