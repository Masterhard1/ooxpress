#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Создание красивой титульной страницы в стиле Modern
    doc.add_cover_page({
        .title = "Система управления документами DocxLite",
        .subtitle = "Продвинутый C++20 модуль форматирования, стилей и верстки",
        .author = "Команда разработки DocxLite",
        .organization = "Open Source Community",
        .date = "2026 год",
        .abstract_text = "Данный документ демонстрирует возможности работы с титульными страницами, "
                         "управлением межстрочными интервалами, границами абзацев, заливками, "
                         "цветами темы Office и интерактивными гиперссылками.",
        .style = docxlite::CoverPageStyle::Modern
    });

    // 2. Вставка пустой страницы для демонстрации
    doc.add_empty_page();

    // 3. Основной раздел документа (начинается на странице 3)
    auto h1 = doc.add_paragraph("Расширенные параметры верстки");
    h1.set_heading_level(1);

    // 4. Демонстрация точного и кратного межстрочного интервала
    auto p_spacing = doc.add_paragraph();
    p_spacing.set_line_spacing(1.5, docxlite::LineSpacingRule::Multiple);
    p_spacing.add_run("Этот абзац имеет полуторный межстрочный интервал (1.5 строки). "
                      "Он читается легче в больших текстовых блоках редактора.");

    auto p_exact = doc.add_paragraph();
    p_exact.set_line_spacing(24.0, docxlite::LineSpacingRule::Exact); // Точно 24 пт
    p_exact.add_run("А этот абзац использует фиксированный интервал ровно 24 пт независимо от размера шрифта.");

    // 5. Демонстрация границ (Borders) и фоновой заливки (Shading)
    auto callout = doc.add_paragraph();
    callout.set_spacing(14.0, 14.0);
    callout.set_shading("EBF1F5"); // Нежно-голубой фон выноски
    callout.set_border(docxlite::BorderPosition::Left, {
        .style = docxlite::BorderStyle::Thick,
        .size_pt = 3.5,
        .color_hex = "1F4E79",
        .space_pt = 10.0
    });
    callout.set_indent(12.0, 12.0);
    callout.add_run("ВНИМАНИЕ: ", {.bold = true, .color_hex = "1F4E79"});
    callout.add_run("Блок-выноска оформлен с помощью левой утолщенной границы и фоновой заливки абзаца.");

    // Абзац с двойными границами сверху и снизу
    auto bordered = doc.add_paragraph("Текст внутри двойных рамок сверху и снизу");
    bordered.set_alignment(docxlite::Alignment::Center);
    bordered.set_spacing(16.0, 16.0);
    bordered.set_border(docxlite::BorderPosition::Top, {.style = docxlite::BorderStyle::Double, .size_pt = 1.5, .color_hex = "333333"});
    bordered.set_border(docxlite::BorderPosition::Bottom, {.style = docxlite::BorderStyle::Double, .size_pt = 1.5, .color_hex = "333333"});

    // 6. Демонстрация цвета темы (ThemeColor) и индивидуальной заливки текста
    auto p_theme = doc.add_paragraph();
    p_theme.add_run("Цвет текста из системной палитры темы Office: ");
    p_theme.add_run("Accent 1 с тенью", {
        .bold = true,
        .theme_color = docxlite::ThemeColor::Accent1,
        .theme_shade = "BF"
    });
    p_theme.add_run(", а здесь фрагмент с ");
    p_theme.add_run("желтым фоновым шейдингом", {
        .bold = true,
        .background_hex = "FFF2CC"
    });
    p_theme.add_run(".");

    // 7. Интерактивные внешние гиперссылки
    auto p_links = doc.add_paragraph("Полезные ссылки для проекта: ");
    doc.add_hyperlink(p_links, "Репозиторий DocxLite на GitHub", "https://github.com/Masterhard1/DocxLite");
    p_links.add_run(" и ");
    doc.add_hyperlink(p_links, "Документация OpenXML", "https://learn.microsoft.com/en-us/office/openxml/");
    p_links.add_run(".");

    // 8. Сохранение файла
    if (doc.save("output.docx")) {
        std::cout << "Документ с титульной страницей, границами и ссылками успешно сохранен в output.docx!\n";

        // Проверяем чтение созданных гиперссылок
        std::cout << "\nНайденные гиперссылки в документе:\n";
        for (const auto& link : doc.hyperlinks()) {
            std::cout << " - " << link.text << " -> " << link.url << " [" << link.relationship_id << "]\n";
        }
    } else {
        std::cerr << "Ошибка при сохранении документа!\n";
        return 1;
    }

    return 0;
}