#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"

#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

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

int rpr_tag_rank(std::string_view name) noexcept {
    if (name == "w:rStyle")    return 10;
    if (name == "w:rFonts")    return 20;
    if (name == "w:b")         return 30;
    if (name == "w:bCs")       return 35;
    if (name == "w:i")         return 40;
    if (name == "w:iCs")       return 45;
    if (name == "w:strike")    return 60;
    if (name == "w:color")     return 110;
    if (name == "w:sz")        return 140;
    if (name == "w:szCs")      return 145;
    if (name == "w:highlight") return 150;
    if (name == "w:u")         return 160;
    if (name == "w:shd")       return 180;
    if (name == "w:vertAlign") return 190;
    if (name == "w:lang")      return 210;
    return 999;
}

} // namespace

int main() {
    docxlite::Document doc;
    doc.create_empty();

    auto p = doc.add_paragraph();

    // 1. Проверка установки свойств в произвольном порядке, символьного стиля <w:rStyle> и строгой сортировки sort_rPr (CT_RPr)
    auto run = p.add_run("Formatted Run");
    run.set_vertical_align(docxlite::VerticalAlign::Superscript);
    run.set_background("EFEFEF");
    run.set_underline(true);
    run.set_highlight("yellow");
    run.set_font_size(14.5);
    run.set_color("#1F4E79");
    run.set_strikethrough(true);
    run.set_italic(true);
    run.set_bold(true);
    run.set_font_family("Calibri");
    run.set_style_id("CodeInline");

    TEST_CHECK(run.style_id() == "CodeInline");
    TEST_CHECK(run.style().style_id == "CodeInline");
    TEST_CHECK(run.is_bold());
    TEST_CHECK(run.is_italic());
    TEST_CHECK(run.is_underline());
    TEST_CHECK(run.is_strikethrough());
    TEST_CHECK(run.vertical_align() == docxlite::VerticalAlign::Superscript);
    TEST_CHECK(run.font_size() == 14.5);
    TEST_CHECK(run.color() == "1F4E79");
    TEST_CHECK(run.font_family() == "Calibri");
    TEST_CHECK(run.highlight() == "yellow");
    TEST_CHECK(run.background() == "EFEFEF");

    pugi::xml_node rPr = run.raw_node().child("w:rPr");
    TEST_CHECK(static_cast<bool>(rPr));
    TEST_CHECK(static_cast<bool>(rPr.child("w:rStyle")));
    TEST_CHECK(static_cast<bool>(rPr.child("w:bCs")));
    TEST_CHECK(static_cast<bool>(rPr.child("w:iCs")));
    TEST_CHECK(std::strcmp(rPr.child("w:rFonts").attribute("w:eastAsia").as_string(), "Calibri") == 0);

    int prev_rank = -1;
    for (pugi::xml_node child : rPr.children()) {
        const int current_rank = rpr_tag_rank(child.name());
        TEST_CHECK(current_rank >= prev_rank);
        prev_rank = current_rank;
    }

    // Проверяем, что вызов set_style({}) сохраняет сторонние неуправляемые дочерние узлы в <w:rPr> (например, <w:lang>)
    rPr.append_child("w:lang").append_attribute("w:val") = "ru-RU";
    run.set_style({});
    TEST_CHECK(static_cast<bool>(run.raw_node().child("w:rPr").child("w:lang")));
    TEST_CHECK(!run.is_bold());
    TEST_CHECK(run.style_id().empty());

    // 2. Проверка xml:space="preserve" и переносов строк '\n' -> <w:br/>
    auto run_spaces = p.add_run("  leading and  double spaces\nand second line ");
    pugi::xml_node first_t = run_spaces.raw_node().child("w:t");
    TEST_CHECK(static_cast<bool>(first_t));
    TEST_CHECK(std::strcmp(first_t.attribute("xml:space").as_string(), "preserve") == 0);
    TEST_CHECK(static_cast<bool>(run_spaces.raw_node().child("w:br")));

    // 3. Проверка цветов темы Office, санитизации короткого HEX (#F00 -> FF0000) и символов <w:sym>
    auto run_theme = p.add_run("Accent Text");
    run_theme.set_theme_color(docxlite::ThemeColor::Accent1, "BF", "");
    TEST_CHECK(run_theme.theme_color() == docxlite::ThemeColor::Accent1);

    run_theme.set_color("#f0a");
    TEST_CHECK(run_theme.color() == "FF00AA");

    auto run_sym = p.add_symbol("Wingdings", "#F0FC");
    TEST_CHECK(run_sym.is_symbol());
    TEST_CHECK(run_sym.symbol_font() == "Wingdings");
    TEST_CHECK(run_sym.symbol_char() == "F0FC");

    if (g_failures == 0) {
        const char* ok = "[PASS] test_text_run passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}