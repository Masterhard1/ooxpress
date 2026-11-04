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

    // 6. Заголовок первого уровня
    auto h1 = doc.add_paragraph("DocxLite: Подложка, фон и верстка страницы");
    h1.set_heading_level(1);
    h1.set_spacing(10.0, 10.0);

    auto p1 = doc.add_paragraph("На этой странице применены нативные параметры верстки Microsoft Word:\n"
                                "• Настоящая подложка в колонтитуле (Watermark)\n"
                                "• Цвет фона страницы (Page Background Color)\n"
                                "• Двойная рамка по периметру листа (Page Borders)\n"
                                "• Динамическая нумерация страниц в нижнем колонтитуле");
    p1.set_spacing(0.0, 12.0);

    // 7. Текстовое поле внутри оформленного документа
    auto tb = doc.add_text_box({
        .width_pt = 340.0,
        .height_pt = 75.0,
        .fill_color_hex = "FFFFFF",
        .border_color_hex = "2E75B5",
        .border_size_pt = 1.0,
        .rounded_corners = true
    });
    tb.add_paragraph("Текстовый блок поверх фона документа", {
        .bold = true,
        .color_hex = "1F4E79"
    });
    tb.add_paragraph("Все элементы страницы гармонично сочетаются с подложкой.");

    // 8. Формула и кликабельная гиперссылка
    auto h2 = doc.add_paragraph("Математический блок");
    h2.set_heading_level(2);
    h2.set_spacing(16.0, 8.0);

    auto eq = doc.add_equation();
    eq.add_text("f(x) = ");
    eq.add_integral("0", "1", "x² dx = ");
    eq.add_fraction("1", "3");

    doc.add_hyperlink("Перейти на репозиторий проекта на GitHub", "https://github.com/Masterhard1/DocxLite");

    // 9. Сохранение файла
    if (doc.save("output.docx")) {
        std::cout << "Документ с подложкой, колонтитулами, фоном и рамками успешно сохранен в output.docx!\n";
    } else {
        const auto& err = doc.last_error_info();
        std::cerr << "Сбой при сохранении: " << err.message << "\n";
        return 1;
    }

    return 0;
}