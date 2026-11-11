#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"

#include <cstdio>
#include <cstring>
#include <format>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view expr, int line) noexcept {
    if (!condition) {
        std::string msg = std::format("[FAIL] Line {}: {}\n", line, expr);
        std::fwrite(msg.data(), 1, msg.size(), stderr);
        ++g_failures;
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)

int ppr_tag_rank(std::string_view name) noexcept {
    if (name == "w:pStyle")          return 10;
    if (name == "w:keepNext")        return 20;
    if (name == "w:keepLines")       return 30;
    if (name == "w:pageBreakBefore") return 40;
    if (name == "w:numPr")           return 70;
    if (name == "w:pBdr")            return 90;
    if (name == "w:shd")             return 100;
    if (name == "w:spacing")         return 220;
    if (name == "w:ind")             return 230;
    if (name == "w:jc")              return 270;
    if (name == "w:outlineLvl")      return 310;
    return 999;
}

} // namespace

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Свойства абзаца и проверка XSD-порядка в <w:pPr>
    auto p = doc.add_paragraph("1. Архитектура подсистемы");
    p.set_indent(18.0, 12.0, 24.0);
    p.set_alignment(docxlite::Alignment::Justify);
    p.set_spacing(12.0, 6.0, 1.25);
    p.set_shading("F2F4F8", docxlite::ThemeColor::Accent1);
    p.set_border(docxlite::BorderPosition::Left, {
        .style = docxlite::BorderStyle::Single,
        .size_pt = 3.0,
        .color_hex = "1F4E79",
        .space_pt = 6.0
    });
    p.set_list(docxlite::ListType::Numbered, 2);
    p.set_page_break_before(true);
    p.set_keep_lines_together(true);
    p.set_keep_with_next(true);
    p.set_heading_level(2);

    TEST_CHECK(p.alignment() == docxlite::Alignment::Justify);
    TEST_CHECK(p.heading_level() == 2);
    TEST_CHECK(p.list_type() == docxlite::ListType::Numbered);
    TEST_CHECK(p.list_level() == 2);
    TEST_CHECK(p.keep_with_next());
    TEST_CHECK(p.keep_lines_together());
    TEST_CHECK(p.page_break_before());
    TEST_CHECK(p.has_page_break());

    pugi::xml_node pPr = p.raw_node().child("w:pPr");
    TEST_CHECK(static_cast<bool>(pPr));
    int prev_rank = -1;
    for (pugi::xml_node child : pPr.children()) {
        const int current_rank = ppr_tag_rank(child.name());
        TEST_CHECK(current_rank >= prev_rank);
        prev_rank = current_rank;
    }

    // 2. Закладки (Bookmarks) и внутренние/внешние гиперссылки
    const int bm_id = doc.add_bookmark(p, "sec_architecture");
    TEST_CHECK(bm_id > 0);

    auto p_links = doc.add_paragraph("См. также: ");
    doc.add_internal_hyperlink(p_links, "Перейти к архитектуре", "sec_architecture", {}, "Внутренний переход");
    p_links.add_run(" | ");
    doc.add_hyperlink(p_links, "Стандарт ECMA-376", "https://www.ecma-international.org", {}, "Официальный сайт");

    auto bookmarks = doc.bookmarks();
    TEST_CHECK(bookmarks.size() == 1);
    TEST_CHECK(bookmarks[0].name == "sec_architecture");
    TEST_CHECK(bookmarks[0].id == bm_id);

    auto links = doc.hyperlinks();
    TEST_CHECK(links.size() == 2);
    TEST_CHECK(links[0].anchor == "sec_architecture");
    TEST_CHECK(links[0].text == "Перейти к архитектуре");
    TEST_CHECK(links[1].url == "https://www.ecma-international.org");
    TEST_CHECK(!links[1].relationship_id.empty());

    if (g_failures == 0) {
        const char* ok = "[PASS] test_paragraph passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}