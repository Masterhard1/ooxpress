#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"

#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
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

} // namespace

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Имитация разорванного в настольном Word плейсхолдера {{client_name}}
    // с маркерами проверки орфографии <w:proofErr/> и атрибутами ревизий w:rsidR
    auto p_split = doc.add_paragraph();
    pugi::xml_node raw_p = p_split.raw_node();
    raw_p.append_attribute("w:rsidR") = "00A1B2C3";

    auto r1 = p_split.add_run("Договор с {{", {.bold = true, .color_hex = "1F4E79"});
    r1.raw_node().append_attribute("w:rsidR") = "00A1B2C3";

    pugi::xml_node proof_start = raw_p.append_child("w:proofErr");
    proof_start.append_attribute("w:type") = "spellStart";

    auto r2 = p_split.add_run("client_", {.italic = true});
    r2.raw_node().child("w:rPr").append_child("w:lang").append_attribute("w:val") = "en-US";

    auto r3 = p_split.add_run("name", {.underline = true});
    (void)r3;

    pugi::xml_node proof_end = raw_p.append_child("w:proofErr");
    proof_end.append_attribute("w:type") = "spellEnd";

    p_split.add_run("}} от {{contract_date}}.");

    // 2. Плейсхолдер с многострочным значением ('\n' -> <w:br/>)
    auto p_addr = doc.add_paragraph("Адрес доставки: {{shipping_address}}");

    // 3. Глобальная область видимости: колонтитулы, TextBox и VML-водяной знак
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    hdr.add_paragraph("Счет № {{invoice_id}} | Клиент: {{client_name}}");

    auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
    ftr.add_paragraph("Подписант: {{signer_name}}");

    auto tb = doc.add_text_box();
    tb.add_paragraph("Примечание в TextBox: {{box_note}}");

    doc.set_watermark("{{watermark_status}}");

    // 4. Табличный Mail Merge ({{#items}} ... {{/items}}) с вложенной таблицей внутри клонируемой строки
    // (регрессионный тест против Heap Use-After-Free и Second-Order Template Injection)
    auto tbl = doc.add_table(2, 3);
    tbl.set_column_widths({200.0, 80.0, 120.0});
    tbl.cell(0, 0).set_text("Наименование", {.bold = true});
    tbl.cell(0, 1).set_text("Кол-во", {.bold = true});
    tbl.cell(0, 2).set_text("Сумма", {.bold = true});

    auto cell_item = tbl.cell(1, 0);
    auto p_item = cell_item.paragraphs()[0];
    p_item.add_run("{{#");
    p_item.add_run("items}}{{title}}");

    // Вкладываем дочернюю таблицу внутрь ячейки шаблонной строки
    auto inner_tbl = cell_item.add_table(1, 1);
    inner_tbl.cell(0, 0).set_text("Спецификация: {{spec_code}}");

    tbl.cell(1, 1).set_text("{{qty}}");
    tbl.cell(1, 2).set_text("{{price}}{{/items}}");

    std::unordered_map<std::string, std::string> globals = {
        {"{{client_name}}", "ООО «Вектор Плюс»"},
        {"{{contract_date}}", "07.11.2026"},
        {"{{shipping_address}}", "г. Москва\nул. Строителей, д. 15\nофис 404"},
        {"{{invoice_id}}", "INV-2026-99"},
        {"{{signer_name}}", "Иванов И.И."},
        {"{{box_note}}", "Оплата в течение 5 банковских дней"},
        {"{{watermark_status}}", "ОПЛАЧЕНО"},
        {"{{injected_secret}}", "DO_NOT_LEAK_GLOBAL_SECRET"}
    };

    std::vector<docxlite::TemplateRowData> items_rows = {
        {{"title", "Серверный узел связи"}, {"spec_code", "SRV-01"}, {"qty", "2"}, {"price", "240 000 ₽"}},
        // Вторая строка содержит строку "{{injected_secret}}", которая НЕ должна замениться глобальным словарем
        {{"title", "Тест инъекции {{injected_secret}}"}, {"spec_code", "SEC-02"}, {"qty", "8"}, {"price", "32 000 ₽"}},
        {{"title", "Монтажный комплект\n(стойка 42U)"}, {"spec_code", "RACK-42"}, {"qty", "1"}, {"price", "45 000 ₽"}}
    };

    const std::size_t ops = doc.render_template(globals, {{"items", items_rows}});
    TEST_CHECK(ops > 0);

    // Проверяем результат склейки разорванного плейсхолдера и сохранения стиля первого рана
    TEST_CHECK(p_split.text() == "Договор с ООО «Вектор Плюс» от 07.11.2026.");
    TEST_CHECK(!raw_p.child("w:proofErr"));
    TEST_CHECK(p_split.runs().front().is_bold());
    TEST_CHECK(p_split.runs().front().color() == "1F4E79");

    // Проверяем конвертацию '\n' -> <w:br/> в многострочной замене
    TEST_CHECK(p_addr.text() == "Адрес доставки: г. Москва\nул. Строителей, д. 15\nофис 404");
    int br_count = 0;
    for (const auto& xp : p_addr.raw_node().select_nodes(".//w:br")) {
        (void)xp;
        ++br_count;
    }
    TEST_CHECK(br_count == 2);

    // Проверяем замену в колонтитулах и TextBox
    TEST_CHECK(hdr.text().find("INV-2026-99") != std::string::npos);
    TEST_CHECK(hdr.text().find("ООО «Вектор Плюс»") != std::string::npos);
    TEST_CHECK(ftr.text().find("Иванов И.И.") != std::string::npos);
    TEST_CHECK(tb.text().find("Оплата в течение 5 банковских дней") != std::string::npos);

    // Проверяем клонирование строк таблицы, вложенной таблицы и защиту от Second-Order Template Injection
    TEST_CHECK(tbl.row_count() == 4);
    TEST_CHECK(tbl.cell(1, 0).text().find("Серверный узел связи") != std::string::npos);
    TEST_CHECK(tbl.cell(1, 0).text().find("Спецификация: SRV-01") != std::string::npos);
    TEST_CHECK(tbl.cell(2, 0).text().find("Тест инъекции {{injected_secret}}") != std::string::npos);
    TEST_CHECK(tbl.cell(2, 0).text().find("DO_NOT_LEAK_GLOBAL_SECRET") == std::string::npos);
    TEST_CHECK(tbl.cell(2, 1).text() == "8\n");
    TEST_CHECK(tbl.cell(3, 0).text().find("Монтажный комплект\n(стойка 42U)") != std::string::npos);
    TEST_CHECK(tbl.cell(3, 2).text() == "45 000 ₽\n");

    if (g_failures == 0) {
        const char* ok = "[PASS] test_template_engine passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}