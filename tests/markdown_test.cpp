#include "check.h"
#include "gui/markdown.h"
#include "util/common.h"

using namespace cameravfx;

namespace {

bool HasSpan(const MdBlock& b, std::wstring_view text, unsigned style) {
    for (const MdSpan& s : b.spans)
        if (s.style == style && std::wstring_view(b.text).substr(s.start, s.length) == text) return true;
    return false;
}

bool TestBlocks() {
    const std::vector<MdBlock> b = ParseMarkdown(
        "# 标题 #\n"
        "第一段\n第二行\n"
        "\n"
        "- 项目一\n"
        "  续行\n"
        "  - 嵌套\n"
        "2. 第二项\n"
        "> 引用\n> 续\n"
        "---\n"
        "```cpp\nint a = 1;\n  **不解析**\n```\n"
        "| 名称 | 值 |\n|---|:-:|\n| a | 1 |\n");
    using K = MdBlock::Kind;
    return b.size() == 10 && b[0].kind == K::Heading && b[0].level == 1 && b[0].text == L"标题" && b[1].kind == K::Paragraph &&
           b[1].text == L"第一段\n第二行" && b[2].kind == K::ListItem && b[2].level == 0 && b[2].marker == L"•" && b[2].text == L"项目一\n续行" &&
           b[3].kind == K::ListItem && b[3].level == 1 && b[3].text == L"嵌套" && b[4].kind == K::ListItem && b[4].marker == L"2." &&
           b[5].kind == K::Quote && b[5].text == L"引用\n续" && b[6].kind == K::Rule && b[7].kind == K::Code &&
           b[7].text == L"int a = 1;\n  **不解析**" && b[7].spans.empty() && b[8].kind == K::TableRow && b[8].tableHeader &&
           b[8].text == L"名称  │  值" && b[9].kind == K::TableRow && !b[9].tableHeader && b[9].text == L"a  │  1";
}

bool TestInline() {
    const std::vector<MdBlock> b = ParseMarkdown("这是**粗体**、*斜体*、`代码 *原样*`、[链接](https://example.com)、~~删除~~ 和 ***粗斜***。");
    if (b.size() != 1) return false;
    const MdBlock& p = b[0];
    return p.text == L"这是粗体、斜体、代码 *原样*、链接、删除 和 粗斜。" && HasSpan(p, L"粗体", MdSpan::kBold) && HasSpan(p, L"斜体", MdSpan::kItalic) &&
           HasSpan(p, L"代码 *原样*", MdSpan::kCode) && HasSpan(p, L"链接", MdSpan::kLink) && HasSpan(p, L"删除", MdSpan::kStrike) &&
           HasSpan(p, L"粗斜", MdSpan::kBold) && HasSpan(p, L"粗斜", MdSpan::kItalic);
}

bool TestLiterals() {
    const std::vector<MdBlock> b = ParseMarkdown("2 * 3 * 4，snake_case_name，\\*转义\\*，没闭合的 **星号，a<br>b");
    return b.size() == 1 && b[0].spans.empty() && b[0].text == L"2 * 3 * 4，snake_case_name，*转义*，没闭合的 **星号，a\nb";
}

}

int main() {
    SetLogConsole(false);
    check::Expect(TestBlocks(), "markdown: headings, paragraphs, lists, quotes, rules, code fences, tables");
    check::Expect(TestInline(), "markdown: bold, italic, code, links, strikethrough");
    check::Expect(TestLiterals(), "markdown: stray marks stay literal");
    LogShutdown();
    return check::Summary();
}
