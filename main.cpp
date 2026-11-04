#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Заголовок документа
    auto h1 = doc.add_paragraph("DocxLite: Текстовые поля, формулы и символы");
    h1.set_heading_level(1);
    h1.set_spacing(0.0, 10.0);

    // 2. Демонстрация ТЕКСТОВОГО ПОЛЯ (TextBox)
    auto p_desc = doc.add_paragraph("Ниже расположено плавающее текстовое поле с рамкой, заливкой и таблицей внутри:");
    p_desc.set_spacing(0.0, 8.0);

    auto tb = doc.add_text_box({
        .width_pt = 320.0,
        .height_pt = 85.0,
        .fill_color_hex = "F2F4F8",
        .border_color_hex = "1F4E79",
        .border_size_pt = 1.5,
        .rounded_corners = true,
        .internal_margin_pt = 8.0
    });

    auto p_tb = tb.add_paragraph("Врезка: Важная информация текстового блока", {
        .bold = true,
        .font_size_pt = 10.5,
        .color_hex = "1F4E79"
    });
    p_tb.set_spacing(0.0, 4.0);

    auto p_tb2 = tb.add_paragraph("Текстовое поле может содержать форматированный многострочный текст "
                                  "и независимые таблицы внутри тела документа.");
    p_tb2.runs().front().set_font_size(9.5);

    // 3. Демонстрация МАТЕМАТИЧЕСКИХ УРАВНЕНИЙ Office Math ML (<m:oMath>)
    auto h2 = doc.add_paragraph("Математические уравнения (Office Math ML)");
    h2.set_heading_level(2);
    h2.set_spacing(16.0, 8.0);

    // Формула 1: Дробь и квадратный корень (Квадратное уравнение)
    // x = (-b ± √(b² - 4ac)) / (2a)
    auto eq1 = doc.add_equation();
    eq1.add_text("x = ");
    eq1.add_fraction("-b ± √(b² - 4ac)", "2a");

    // Формула 2: Определенный интеграл и степень
    auto eq2 = doc.add_equation();
    eq2.add_integral("0", "∞", "e^(-x²) dx = ");
    eq2.add_fraction("√π", "2");

    // Формула 3: Матрица 2x2
    auto eq3 = doc.add_equation();
    eq3.add_text("A = ");
    eq3.add_matrix(2, 2, {"cos(θ)", "-sin(θ)", "sin(θ)", "cos(θ)"});

    // 4. Демонстрация СПЕЦИАЛЬНЫХ СИМВОЛОВ (Символы типографики, математики, Wingdings)
    auto h3 = doc.add_paragraph("Типографические и специальные символы");
    h3.set_heading_level(2);
    h3.set_spacing(16.0, 8.0);

    auto p_sym = doc.add_paragraph();
    p_sym.add_run("Математика: ");
    p_sym.add_symbol(docxlite::Symbol::Infinity);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::AlmostEqual);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::LessOrEqual);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::PlusMinus);
    p_sym.add_run("\nЮникод-маркеры: ");
    p_sym.add_symbol(docxlite::Symbol::Checkmark, {.color_hex = "2E75B5"});
    p_sym.add_run(" Успешно  ");
    p_sym.add_symbol(docxlite::Symbol::BallotBoxCheck, {.color_hex = "2E75B5"});
    p_sym.add_run(" Выполнено\nВалюты и права: ");
    p_sym.add_symbol(docxlite::Symbol::Ruble);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::Euro);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::Copyright);
    p_sym.add_run("  ");
    p_sym.add_symbol(docxlite::Symbol::Trademark);

    // Родной символ OpenXML Wingdings (колокольчик или смайлик)
    p_sym.add_run("\nСимвол шрифта Wingdings: ");
    p_sym.add_symbol("Wingdings", "F04A", {.font_size_pt = 14.0, .color_hex = "1F4E79"});

    // 5. Безопасное сохранение с расширенной диагностикой ошибок
    if (doc.save("output.docx")) {
        std::cout << "Документ с текстовым полем, уравнениями и символами успешно сохранен в output.docx!\n";
    } else {
        const auto& err = doc.last_error_info();
        std::cerr << "Сбой при сохранении!\n";
        std::cerr << "Код ошибки: " << static_cast<int>(err.code) << "\n";
        std::cerr << "Сообщение:   " << err.message << "\n";
        if (!err.target_path.empty()) {
            std::cerr << "Целевой путь: " << err.target_path << "\n";
        }
        return 1;
    }

    return 0;
}