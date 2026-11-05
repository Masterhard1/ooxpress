#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Управление размером страницы (А4), ориентацией (Portrait) и полями (Normal: 2.54 см)
    doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
    doc.set_page_margins(docxlite::PageMarginPreset::Normal);

    // 2. Установка цвета фона страницы (светло-серый оттенок бумаги)
    doc.set_page_color("F8F9FA");

    // 3. Установка декоративной двойной границы страницы
    doc.set_page_borders({
        .style = docxlite::BorderStyle::Double,
        .size_pt = 1.5,
        .color_hex = "1F4E79",
        .space_pt = 24.0
    }, docxlite::PageBorderOffset::Page);

    // 4. Добавление диагональной полупрозрачной подложки (Watermark)
    doc.set_watermark("КОНФИДЕНЦИАЛЬНО", "D0D7DE", docxlite::WatermarkLayout::Diagonal);

    // 5. Настройка верхнего и нижнего колонтитулов
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    auto hp = hdr.add_paragraph("DocxLite Library — Официальный релиз", {.bold = true, .color_hex = "595959"});
    hp.set_alignment(docxlite::Alignment::Right);

    auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
    ftr.add_page_number(docxlite::Alignment::Center, "Страница ", " из ", "");

    // 6. Заголовок первого уровня и маркированный список (теперь с полной поддержкой word/numbering.xml!)
    auto h1 = doc.add_paragraph("DocxLite: Подложка, фон и верстка страницы");
    h1.set_heading_level(1);
    h1.set_spacing(10.0, 10.0);

    auto p_intro = doc.add_paragraph("На этой странице применены нативные параметры верстки Microsoft Word:");
    p_intro.set_spacing(0.0, 6.0);

    const char* list_items[] = {
        "Настоящая VML-подложка в колонтитуле (Watermark)",
        "Цвет фона страницы (Page Background Color)",
        "Двойная рамка по периметру листа (Page Borders)",
        "Полноценные списки с генерацией word/numbering.xml",
        "Динамическая нумерация страниц в нижнем колонтитуле"
    };
    for (const char* item : list_items) {
        auto li = doc.add_paragraph(item);
        li.set_list(docxlite::ListType::Bulleted, 0);
        li.set_spacing(0.0, 4.0);
    }

    // 7. Текстовое поле внутри оформленного документа
    auto tb = doc.add_text_box({
        .width_pt = 360.0,
        .height_pt = 75.0,
        .fill_color_hex = "FFFFFF",
        .border_color_hex = "2E75B5",
        .border_size_pt = 1.0,
        .rounded_corners = true,
        .internal_margin_pt = 8.0
    });
    tb.add_paragraph("Текстовый блок поверх фона документа", {
        .bold = true,
        .color_hex = "1F4E79"
    });
    tb.add_paragraph("Все элементы страницы гармонично сочетаются с подложкой и внутренними отступами.");

    // 8. Формула и кликабельная гиперссылка
    auto h2 = doc.add_paragraph("Математический блок");
    h2.set_heading_level(2);
    h2.set_spacing(16.0, 8.0);

    auto eq = doc.add_equation();
    eq.add_text("f(x) = ");
    eq.add_integral("0", "1", "x² dx = ");
    eq.add_radical("9");
    eq.add_text(" ⋅ ");
    eq.add_fraction("1", "9");

    doc.add_hyperlink("Перейти на репозиторий проекта на GitHub", "https://github.com/Masterhard1/DocxLite");

    // 9. Демонстрация управления разрывами страниц и смены ориентации (Книжная -> Альбомная) внутри документа
    doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);

    auto h_land = doc.add_paragraph("Страница 2: Альбомная ориентация (Landscape)");
    h_land.set_heading_level(1);
    h_land.set_keep_with_next(true); // Не отрывать заголовок от таблицы

    doc.add_paragraph("Эта страница автоматически развернута в альбомную ориентацию через разрыв раздела (Section Break).");

    auto tbl = doc.add_table(3, 4);
    tbl.cell(0, 0).set_text("Модуль", {.bold = true});
    tbl.cell(0, 1).set_text("Статус", {.bold = true});
    tbl.cell(0, 2).set_text("Ориентация", {.bold = true});
    tbl.cell(0, 3).set_text("Примечание", {.bold = true});

    tbl.cell(1, 0).set_text("Watermark VML");
    tbl.cell(1, 1).set_text("Исправлено");
    tbl.cell(1, 2).set_text("Центрирование по листу");
    tbl.cell(1, 3).set_text("Без искажения пропорций букв");

    tbl.cell(2, 0).set_text("Section Breaks");
    tbl.cell(2, 1).set_text("Готово");
    tbl.cell(2, 2).set_text("Portrait / Landscape");
    tbl.cell(2, 3).set_text("Поддержка мульти-секций");

    // 10. Сохранение файла
    if (doc.save("output.docx")) {
        std::cout << "Документ успешно сохранен в output.docx!\n";
    } else {
        const auto& err = doc.last_error_info();
        std::cerr << "Сбой при сохранении: " << err.message << "\n";
        return 1;
    }

    return 0;
}