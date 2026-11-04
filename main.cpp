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

    // Сохраняем результат
    if (doc.save("output.docx")) {
        std::cout << "\nДокумент успешно сохранен в output.docx!\n";
    } else {
        std::cerr << "\nОшибка при сохранении документа!\n";
        return 1;
    }

    return 0;
}