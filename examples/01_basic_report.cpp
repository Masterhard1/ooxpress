#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <format>
#include <string>

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Метаданные пакета (docProps/core.xml и docProps/app.xml)
    doc.set_properties({
        .title = "Технический регламент архитектуры",
        .subject = "Стандарт ECMA-376 Office Open XML",
        .author = "Инженерный департамент",
        .keywords = "C++20, DocxLite, OpenXML, Отчет",
        .description = "Пример генерации документа с оглавлением, закладками и колонтитулами",
        .revision = 1,
        .company = "DocxLite Engineering"
    });

    // 2. Титульный лист и водяной знак
    doc.add_cover_page({
        .title = "Технический регламент",
        .subtitle = "Высокоскоростная генерация документов в C++20",
        .author = "Инженерный департамент",
        .organization = "DocxLite Engineering",
        .date = "07.11.2026",
        .abstract_text = "Документ сформирован автоматически без внешних зависимостей.",
        .style = docxlite::CoverPageStyle::Modern
    });

    doc.set_watermark("УТВЕРЖДЕНО", "E0E6ED", docxlite::WatermarkLayout::Diagonal);

    // 3. Верхний и нижний колонтитулы с нумерацией страниц
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    auto hp = hdr.add_paragraph("Технический регламент — DocxLite", {.italic = true, .color_hex = "595959"});
    hp.set_alignment(docxlite::Alignment::Right);

    auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
    ftr.add_page_number(docxlite::Alignment::Center, "Стр. ", " из ", "");

    // 4. Автоматическое оглавление (TOC \o "1-3" \h \z \u + w:updateFields)
    doc.add_table_of_contents("Оглавление", 3);
    doc.add_page_break();

    // 5. Разделы с внутренними закладками и ссылками
    auto h1 = doc.add_paragraph("1. Общие положения");
    h1.set_heading_level(1);
    h1.set_keep_with_next(true);
    doc.add_bookmark(h1, "sec_general");

    auto p1 = doc.add_paragraph(
        "Библиотека DocxLite обеспечивает детерминированную генерацию XML-узлов в строгом соответствии со схемой ECMA-376."
    );
    p1.set_alignment(docxlite::Alignment::Justify);
    p1.set_indent(0.0, 0.0, 24.0);

    auto h2 = doc.add_paragraph("1.1. Поддерживаемые примитивы");
    h2.set_heading_level(2);

    auto li1 = doc.add_paragraph("Склейка разорванных фрагментов текста (Split-Run Coalescing)");
    li1.set_list(docxlite::ListType::Bulleted, 0);
    auto li2 = doc.add_paragraph("Табличный Mail Merge и многострочные подстановки");
    li2.set_list(docxlite::ListType::Bulleted, 0);

    auto p_nav = doc.add_paragraph("Навигация: ");
    doc.add_internal_hyperlink(p_nav, "Вернуться к разделу 1", "sec_general");
    p_nav.add_run(" | ");
    doc.add_hyperlink(p_nav, "Спецификация ECMA-376", "https://www.ecma-international.org/publications-and-standards/standards/ecma-376/");

    if (!doc.save("01_basic_report.docx")) {
        std::string err = std::format("Ошибка сохранения: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "Файл 01_basic_report.docx успешно создан.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}