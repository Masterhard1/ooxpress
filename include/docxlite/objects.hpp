#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include "pugixml.hpp"
#include "docxlite/types.hpp"

namespace docxlite {

class Paragraph;
class Table;

// Полноценный контейнер текстового поля (TextBox), внутри которого можно размещать
// форматированные абзацы, списки и таблицы
class TextBox {
    pugi::xml_node m_shape_node;
    pugi::xml_node m_content_node; // <w:txbxContent>

public:
    TextBox() noexcept = default;
    TextBox(pugi::xml_node shape, pugi::xml_node content) noexcept
        : m_shape_node(shape), m_content_node(content) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_shape_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_content_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
};

// Полноценная работа с математическими уравнениями Office Math ML (<m:oMath>)
class Equation {
    pugi::xml_node m_node; // <m:oMath>

public:
    Equation() noexcept = default;
    explicit Equation(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    // Добавление обычного математического текста/переменных (x, y, sin, cos)
    Equation& add_text(std::string_view text);

    // Дробь вида: числитель / знаменатель
    Equation& add_fraction(std::string_view numerator, std::string_view denominator);

    // Корень n-й степени (если degree пустое — квадратный корень)
    Equation& add_radical(std::string_view base, std::string_view degree = "");

    // Верхний индекс (степень: x^2)
    Equation& add_superscript(std::string_view base, std::string_view exponent);

    // Нижний индекс (x_i)
    Equation& add_subscript(std::string_view base, std::string_view subscript);

    // Одновременный нижний и верхний индексы (x_i^2)
    Equation& add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent);

    // Скобки вокруг выражения (автоматически растягиваются по высоте)
    Equation& add_parentheses(std::string_view expression);

    // Определенный интеграл от lower до upper
    Equation& add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand);

    // Сумма от lower до upper
    Equation& add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term);

    // Матрица размерности rows x cols
    Equation& add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells);

    // Текстовое представление формулы
    [[nodiscard]] std::string to_text() const;

    // Сырой XML-код уравнения
    [[nodiscard]] std::string raw_xml() const;
};

} // namespace docxlite