#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Создание красивой титульной страницы
    doc.add_cover_page({
        .title = "Руководство пользователя DocxLite",
        .subtitle = "Комплексный C++20 модуль работы с колонтитулами и версткой",
        .author = "Разработчики DocxLite",
        .organization = "Open Source Community",
        .date = "2026 год",
        .abstract_text = "Демонстрация работы с верхними и нижними колонтитулами, разделительными линиями, "
                         "динамической нумерацией страниц 'Страница X из Y' и особым титульным листом.",
        .style = docxlite::CoverPageStyle::Modern
    });

    // 2. Настройка ВЕРХНЕГО КОЛОНТИТУЛА (Header)
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    auto p_hdr = hdr.add_paragraph("DocxLite C++20 Library — Документация системы");
    p_hdr.set_alignment(docxlite::Alignment::Right);
    p_hdr.set_spacing(0.0, 6.0);
    p_hdr.set_border(docxlite::BorderPosition::Bottom, {
        .style = docxlite::BorderStyle::Single,
        .size_pt = 0.75,
        .color_hex = "1F4E79",
        .space_pt = 4.0
    });
    for (auto& r : p_hdr.runs()) {
        r.set_font_size(9.0);
        r.set_color("595959");
    }

    // 3. Настройка НИЖНЕГО КОЛОНТИТУЛА (Footer)
    auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
    auto p_ftr = ftr.add_paragraph();
    p_ftr.set_alignment(docxlite::Alignment::Right);
    p_ftr.set_spacing(6.0, 0.0);
    p_ftr.set_border(docxlite::BorderPosition::Top, {
        .style = docxlite::BorderStyle::Single,
        .size_pt = 0.5,
        .color_hex = "D9D9D9",
        .space_pt = 4.0
    });

    docxlite::TextStyle ftr_style{
        .font_size_pt = 9.5,
        .color_hex = "595959",
        .font_family = "Calibri"
    };
    p_ftr.add_page_number_fields("Страница ", " из ", "", ftr_style);

    // 4. Основной контент документа
    auto h1 = doc.add_paragraph("Раздел 1: Динамические колонтитулы");
    h1.set_heading_level(1);

    auto p1 = doc.add_paragraph("Благодаря интеграции полей OpenXML PAGE и NUMPAGES, нумерация страниц "
                                "вычисляется самим текстовым редактором при открытии и печати. "
                                "Титульная страница автоматически исключена из отображения стандартных колонтитулов.");
    p1.set_spacing(10.0, 10.0);

    doc.add_page_break();

    auto h2 = doc.add_paragraph("Раздел 2: Вторая страница документа");
    h2.set_heading_level(1);

    auto p2 = doc.add_paragraph("На этой странице верхний и нижний колонтитулы также отображаются автоматически, "
                                "а номер страницы внизу динамически обновится до 3.");
    p2.set_spacing(10.0, 10.0);

    // 5. Сохранение документа
    if (doc.save("output.docx")) {
        std::cout << "Документ с колонтитулами и нумерацией страниц успешно сохранен в output.docx!\n";
        std::cout << "Текст верхнего колонтитула: " << hdr.text();
        std::cout << "Текст нижнего колонтитула: " << ftr.text();
    } else {
        std::cerr << "Ошибка при сохранении документа: " << doc.last_error() << "\n";
        return 1;
    }

    return 0;
}