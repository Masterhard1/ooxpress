#include <cassert>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <unordered_map>

#include "docxlite/document.hpp"

int main() {
    using namespace docxlite;

    Document doc;
    doc.create_empty();

    // 1. Создаем абзац с "разорванным" плейсхолдером {{CLIENT_NAME}}, имитируя поведение MS Word:
    //    <w:r><w:t>Клиент: </w:t></w:r>
    //    <w:r><w:rPr><w:b/><w:color w:val="1F4E79"/></w:rPr><w:t>{{</w:t></w:r>
    //    <w:r><w:t>CLIENT</w:t></w:r>
    //    <w:r><w:t>_NAME}}</w:t></w:r>
    //    <w:r><w:t> (договор </w:t></w:r>
    //    <w:r><w:t>{CONTRACT_ID</w:t></w:r>
    //    <w:r><w:t>})</w:t></w:r>
    Paragraph p = doc.add_paragraph();
    p.add_run("Клиент: ");
    p.add_run("{{", {.bold = true, .color_hex = "1F4E79"});
    p.raw_node().append_child("w:proofErr").append_attribute("w:type") = "spellStart";
    p.add_run("CLIENT");
    p.raw_node().append_child("w:proofErr").append_attribute("w:type") = "spellEnd";
    p.add_run("_NAME}}");
    p.add_run(" (договор ");
    p.add_run("{CONTRACT_ID");
    p.add_run("})");

    // 2. Плейсхолдер в таблице
    Table tbl = doc.add_table(1, 2);
    Paragraph cell_p = tbl.cell(0, 0).paragraphs().front();
    cell_p.add_run("Сумма: {{");
    cell_p.add_run("TOTAL_AMOUNT");
    cell_p.add_run("}} руб.");

    // 3. Плейсхолдер в текстовом поле (TextBox: <wps:txbx><w:txbxContent><w:p>)
    TextBox tbx = doc.add_text_box();
    Paragraph tbx_p = tbx.add_paragraph();
    tbx_p.add_run("Статус: {{");
    tbx_p.add_run("STATUS}}");

    // 4. Плейсхолдер в верхнем и нижнем колонтитулах
    Header hdr = doc.header();
    Paragraph hdr_p = hdr.add_paragraph();
    hdr_p.add_run("Документ для {{");
    hdr_p.add_run("CLIENT_NAME}}");

    Footer ftr = doc.footer();
    Paragraph ftr_p = ftr.add_paragraph();
    ftr_p.add_run("Подпись: {SIGNER}");

    // Выполняем пакетную замену через фасад Document::replace_all
    const std::unordered_map<std::string, std::string> tags = {
        {"{{CLIENT_NAME}}", "ООО «Вектор Плюс»"},
        {"{CONTRACT_ID}", "№ 42-2026/А"},
        {"{{TOTAL_AMOUNT}}", " 1 250 000 "}, // Ведущий и замыкающий пробелы для проверки xml:space="preserve"
        {"{{STATUS}}", "СОГЛАСОВАНО"},
        {"{SIGNER}", "И. И. Иванов"}
    };

    const std::size_t total_replacements = doc.replace_all(tags);
    assert(total_replacements == 6);

    // Проверяем корректность склейки текста и сохранение исходного стиля первого фрагмента плейсхолдера
    assert(p.text() == "Клиент: ООО «Вектор Плюс» (договор № 42-2026/А)");
    const auto p_runs = p.runs();
    assert(p_runs.size() >= 2);
    assert(p_runs[1].text() == "ООО «Вектор Плюс»");
    assert(p_runs[1].style().bold == true);
    assert(p_runs[1].style().color_hex == "1F4E79");

    // Проверяем таблицу и атрибут xml:space="preserve"
    // Используем cell_p.text() и явные \x20, чтобы избежать подмены двойного пробела на NBSP (U+00A0) при копировании
    // и не зависеть от возможного разделителя '\n' внутри TableCell::text()
    const std::string expected_cell_text = "Сумма:\x20\x20" "1 250 000\x20\x20" "руб.";
    assert(cell_p.text() == expected_cell_text);
    assert(tbl.cell(0, 0).text().starts_with(expected_cell_text));
    pugi::xml_node cell_t = cell_p.raw_node().select_node(".//w:t").node();
    assert(std::string_view(cell_t.attribute("xml:space").as_string()) == "preserve");

    // Проверяем TextBox и колонтитулы
    assert(tbx_p.text() == "Статус: СОГЛАСОВАНО");
    assert(hdr_p.text() == "Документ для ООО «Вектор Плюс»");
    assert(ftr_p.text() == "Подпись: И. И. Иванов");

    // Проверяем сохранение и повторное чтение архива (Round-Trip)
    const std::filesystem::path out_path = "test_mail_merge.docx";
    assert(doc.save(out_path));

    Document reopened;
    assert(reopened.open(out_path));
    assert(reopened.paragraphs().front().text() == "Клиент: ООО «Вектор Плюс» (договор № 42-2026/А)");

    std::error_code ec;
    std::filesystem::remove(out_path, ec);

    std::puts("[OK] Все тесты шаблонизатора разорванных плейсхолдеров успешно пройдены!");
    return 0;
}