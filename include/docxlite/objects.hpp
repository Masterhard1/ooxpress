#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"

namespace docxlite {

class Document;
class Paragraph;
class Table;

DOCXLITE_SUPPRESS_C4251_PUSH

// Полноценный контейнер текстового поля (TextBox), внутри которого можно размещать
// форматированные абзацы, списки и таблицы
class DOCXLITE_API TextBox {
    detail::XmlNodeHandle m_shape_handle;
    detail::XmlNodeHandle m_content_handle; // <w:txbxContent>
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    TextBox() noexcept = default;
    TextBox(detail::XmlNodeHandle shape,
            detail::XmlNodeHandle content,
            detail::DocumentAnchor anchor = {}) noexcept
        : m_shape_handle(shape),
          m_content_handle(content),
          m_doc_anchor(std::move(anchor)),
          m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    TextBox(detail::XmlNodeHandle shape, detail::XmlNodeHandle content, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_shape_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_shape_handle; }
    [[nodiscard]] detail::XmlNodeHandle content_handle() const noexcept { return m_content_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_content_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_content_handle.internal_ptr, m_dom_epoch));
    }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Добавляет абзац в текстовое поле. Текст со встроенным '\0' — некорректный аргумент:
    // абзац не создаётся, возвращается невалидный Paragraph и ErrorCode::InvalidArgument
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
};

// Полноценная работа с математическими уравнениями Office Math ML (<m:oMath>)
class DOCXLITE_API Equation {
    detail::XmlNodeHandle m_handle; // <m:oMath>
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    Equation() noexcept = default;
    explicit Equation(detail::XmlNodeHandle handle,
                      detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    Equation(detail::XmlNodeHandle handle, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_handle.internal_ptr, m_dom_epoch));
    }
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

    // Матрица размерности rows x cols (при rows == 0 или cols == 0 операция игнорируется и фиксируется ошибка)
    Equation& add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells);

    // Текстовое представление формулы
    [[nodiscard]] std::string to_text() const;

    // Сырой XML-код уравнения
    [[nodiscard]] std::string raw_xml() const;
};

DOCXLITE_SUPPRESS_C4251_POP

} // namespace docxlite