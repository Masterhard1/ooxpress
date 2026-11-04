#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;

    if (!doc.open("test.docx")) {
        std::cout << "Файл test.docx не найден. Создаем богатый документ с нуля...\n";
        doc.create_empty();
    } else {
        std::cout << "=== Исходное содержимое test.docx ===\n";
        std::cout << doc.get_text() << "\n";
    }

    // 1. Заголовок по центру с крупным шрифтом и цветом
    auto title = doc.add_paragraph("Отчет текстового редактора DocxLite", {
        .bold = true,
        .font_size_pt = 18.0,
        .color_hex = "1F4E79",
        .font_family = "Arial"
    });
    title.set_alignment(docxlite::Alignment::Center);
    title.set_heading_level(1);
    title.set_spacing(6.0, 12.0, 1.15);

    // 2. Абзац с выравниванием по ширине, красной строкой и богатым форматированием
    auto p = doc.add_paragraph();
    p.set_alignment(docxlite::Alignment::Justify);
    p.set_indent(0.0, 0.0, 25.0); // Красная строка 25 пт
    p.add_run("Библиотека поддерживает ", {.font_size_pt = 12.0, .font_family = "Times New Roman"});
    p.add_run("цветной текст", {.bold = true, .font_size_pt = 12.0, .color_hex = "C00000"});
    p.add_run(", ", {.font_size_pt = 12.0});
    p.add_run("выделение маркером", {.font_size_pt = 12.0, .highlight_color = "yellow"});
    p.add_run(" и даже ", {.font_size_pt = 12.0});
    p.add_run("зачеркивание", {.strikethrough = true, .font_size_pt = 12.0});
    p.add_run(".", {.font_size_pt = 12.0});

    // 3. Вставка абзаца сразу после заголовка
    auto subtitle = doc.insert_paragraph_after(title, "Автоматически сгенерированный документ C++20", {
        .italic = true,
        .font_size_pt = 11.0,
        .color_hex = "595959"
    });
    subtitle.set_alignment(docxlite::Alignment::Center);

    // 4. Создание и заполнение таблицы 3x3
    auto table = doc.add_table(3, 3);
    table.cell(0, 0).set_text("Модуль", {.bold = true});
    table.cell(0, 1).set_text("Статус", {.bold = true});
    table.cell(0, 2).set_text("Память", {.bold = true});

    table.cell(1, 0).set_text("Чтение и запись ZIP");
    table.cell(1, 1).set_text("Готово", {.bold = true, .color_hex = "2E7D32"});
    table.cell(1, 2).set_text("RAII / Smart Pointers");

    table.cell(2, 0).set_text("Таблицы и стили");
    table.cell(2, 1).set_text("Готово", {.bold = true, .color_hex = "2E7D32"});
    table.cell(2, 2).set_text("Zero-Copy (8 байт)");

    // 5. Подзаголовок 2-го уровня и маркированный/нумерованный списки
    auto h2_lists = doc.add_paragraph("Поддержка списков и формул");
    h2_lists.set_heading_level(2);

    auto bullet1 = doc.add_paragraph("Маркированный пункт 1 (уровень 0)");
    bullet1.set_list(docxlite::ListType::Bulleted, 0);

    auto bullet2 = doc.add_paragraph("Вложенный подпункт списка (уровень 1)");
    bullet2.set_list(docxlite::ListType::Bulleted, 1);

    auto num1 = doc.add_paragraph("Первый шаг алгоритма (нумерованный список)");
    num1.set_list(docxlite::ListType::Numbered, 0);

    auto num2 = doc.add_paragraph("Второй шаг алгоритма (нумерованный список)");
    num2.set_list(docxlite::ListType::Numbered, 0);

    // 6. Демонстрация верхнего индекса (степени) и нижнего индекса
    auto formulas = doc.add_paragraph();
    formulas.add_run("Формулы с индексами и степенями: E = mc", {.bold = true, .font_size_pt = 12.0});
    formulas.add_run("2", {.bold = true, .vert_align = docxlite::VerticalAlign::Superscript, .font_size_pt = 12.0, .color_hex = "C00000"});
    formulas.add_run(", химическая формула воды: H", {.bold = true, .font_size_pt = 12.0});
    formulas.add_run("2", {.bold = true, .vert_align = docxlite::VerticalAlign::Subscript, .font_size_pt = 12.0, .color_hex = "1F4E79"});
    formulas.add_run("O.", {.bold = true, .font_size_pt = 12.0});

    // 7. Вставка векторной фигуры со скругленными углами и текстом внутри
    auto h2_media = doc.add_paragraph("Графика: фигуры и изображения");
    h2_media.set_heading_level(2);

    doc.add_shape({
        .type = docxlite::ShapeType::RoundedRectangle,
        .width_pt = 240.0,
        .height_pt = 50.0,
        .fill_color_hex = "E2EFDA",
        .stroke_color_hex = "375623",
        .stroke_weight_pt = 1.5,
        .text = "Векторная фигура DocxLite C++20"
    });

    // 8. Вставка встроенной PNG-картинки из памяти (минимальная иконка 2x2 пикселя для теста без внешних файлов)
    static constexpr unsigned char kSamplePng[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00,
        0x0C, 0x49, 0x44, 0x41, 0x54, 0x08, 0xD7, 0x63, 0x60, 0x60, 0xF8, 0x0F,
        0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0x27, 0x3E, 0x00, 0x00, 0x00,
        0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    auto img_para = doc.add_paragraph();
    img_para.set_alignment(docxlite::Alignment::Center);
    doc.add_image_from_memory(img_para, kSamplePng, sizeof(kSamplePng), "png", 80.0, 80.0);

    // 9. Вставка диаграмм и графиков (DrawingML Charts)
    auto h2_charts = doc.add_paragraph("Аналитика: диаграммы и графики");
    h2_charts.set_heading_level(2);

    // Столбчатая диаграмма сравнения квартальных показателей
    doc.add_chart({
        .title = "Сравнение выручки за 2025 и 2026 гг. (тыс. $)",
        .type = docxlite::ChartType::Bar,
        .categories = {"Q1", "Q2", "Q3", "Q4"},
        .series = {
            {.name = "2025", .values = {120.5, 145.0, 190.2, 230.8}},
            {.name = "2026 (план)", .values = {150.0, 180.5, 220.0, 290.4}}
        },
        .width_px = 460.0,
        .height_px = 260.0
    });

    // Круговая диаграмма распределения бюджета
    doc.add_chart({
        .title = "Структура расходов проекта",
        .type = docxlite::ChartType::Pie,
        .categories = {"Разработка", "Дизайн", "Инфраструктура", "Маркетинг"},
        .series = {
            {.name = "Доли", .values = {50.0, 20.0, 15.0, 15.0}}
        },
        .width_px = 420.0,
        .height_px = 240.0
    });

    // Сохраняем результат
    if (doc.save("output.docx")) {
        std::cout << "\nДокумент успешно сохранен в output.docx!\n";
    } else {
        std::cerr << "\nОшибка при сохранении документа!\n";
        return 1;
    }

    return 0;
}