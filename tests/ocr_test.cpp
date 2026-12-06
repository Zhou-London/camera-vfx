#include "check.h"
#include "ocr/ocr_service.h"
#include <cstdio>
#include <filesystem>

using namespace cameravfx;

namespace {

bool TestWithoutPictures() {
    const std::string page = "\r\n# 标题\r\n\r\n![](outputs/input/imgs/0_0.png)\r\n\r\n正文 $E=mc^2$，行内的 ![图](a.png) 留着\n\n\n\n"
                             "  ![说明](imgs/0_1.png)  \n| 列 | 值 |\n| --- | --- |\n\n```md\n![](代码里的.png)\n\n\n结尾\n```\n\n";
    return WithoutPictures(page) == "# 标题\n\n正文 $E=mc^2$，行内的 ![图](a.png) 留着\n\n| 列 | 值 |\n| --- | --- |\n\n```md\n![](代码里的.png)\n\n\n结尾\n```" &&
           WithoutPictures("![](outputs/input/imgs/0_0.png)\n").empty() && WithoutPictures("").empty() && WithoutPictures("![不是链接]\n") == "![不是链接]";
}

bool TestUnreachable() {
    const std::filesystem::path picture = std::filesystem::path(ExeDir()) / L"ocr_test 图.png";
    if (FILE* f = _wfopen(picture.c_str(), L"wb")) {
        fputs("\x89PNG\r\n\x1a\n", f);
        fclose(f);
    }
    OcrService service(OcrOptions{"http://127.0.0.1:9/v1", 5});
    const OcrText missing = service.Read(std::filesystem::path(ExeDir()) / L"没有这个文件.png");
    const OcrText text = service.Read(picture);
    std::error_code ec;
    std::filesystem::remove(picture, ec);
    std::filesystem::path markdown = picture;
    const bool wrote = std::filesystem::exists(markdown.replace_extension(L".md"), ec);
    return !missing.error.empty() && missing.markdown.empty() && text.error.find("127.0.0.1:9") != std::string::npos && text.markdown.empty() &&
           text.file.empty() && !wrote && service.State() == OcrState::Unreachable;
}

}

int main() {
    SetLogConsole(false);
    check::Expect(TestWithoutPictures(), "markdown: picture-only lines go, text, tables, formulas and fenced code stay");
    check::Expect(TestUnreachable(), "service: no service or no readable picture is an error, never text");
    LogShutdown();
    return check::Summary();
}
