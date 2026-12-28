#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"

namespace ooxpress {

class Document;
class Paragraph;
class Table;

OOXPRESS_SUPPRESS_C4251_PUSH

// Full-featured text box container (TextBox), inside which you can place
// formatted paragraphs, lists, and tables
class OOXPRESS_API TextBox {
    detail::XmlNodeHandle m_shape_handle;
    detail::XmlNodeHandle m_content_handle; // <w:txbxContent>
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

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
    // Appends a paragraph to the text box. Text with an embedded '\0' is an invalid argument:
    // no paragraph is created, an invalid Paragraph is returned and ErrorCode::InvalidArgument is set
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
};

struct EquationFraction;
struct EquationRadical;
struct EquationScript;
struct EquationSubSuperscript;
struct EquationDelimiter;
struct EquationNary;

// Full support for Office Math ML equations (<m:oMath>).
// The zero-argument overloads of the structured builders return slot handles for composing
// nested formulas, e.g. eq.add_fraction().numerator.add_superscript("a", "2")
class OOXPRESS_API Equation {
    detail::XmlNodeHandle m_handle; // <m:oMath>
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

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

    // Add plain math text/variables (x, y, sin, cos)
    Equation& add_text(std::string_view text);

    // Fraction: numerator / denominator
    Equation& add_fraction(std::string_view numerator, std::string_view denominator);

    // n-th root (if degree is empty — square root)
    Equation& add_radical(std::string_view base, std::string_view degree = "");

    // Superscript (power: x^2)
    Equation& add_superscript(std::string_view base, std::string_view exponent);

    // Subscript (x_i)
    Equation& add_subscript(std::string_view base, std::string_view subscript);

    // Simultaneous subscript and superscript (x_i^2)
    Equation& add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent);

    // Parentheses around an expression (stretch automatically with height)
    Equation& add_parentheses(std::string_view expression);

    // Definite integral from lower to upper
    Equation& add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand);

    // Sum from lower to upper
    Equation& add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term);

    // Matrix of size rows x cols. The operation is ignored and ErrorCode::InvalidArgument is recorded
    // (no nodes are created) if rows == 0 or cols == 0, if rows * cols exceeds 1 000 000 cells, or if
    // the minimal matrix XML does not fit within SecurityLimits::max_single_part_bytes
    Equation& add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells);

    // Nested builders: create an empty structure and return handles to its slots for
    // arbitrary nesting (fractions inside radicals, superscripts inside numerators, etc.)
    EquationFraction add_fraction();
    EquationRadical add_radical();
    EquationScript add_superscript();
    EquationScript add_subscript();
    EquationSubSuperscript add_sub_superscript();
    EquationDelimiter add_parentheses();
    EquationNary add_integral();
    EquationNary add_summation();

    // Text representation of the equation
    [[nodiscard]] std::string to_text() const;

    // Raw XML of the equation
    [[nodiscard]] std::string raw_xml() const;
};

// Slot handles of nested OMML structures (each slot is a valid Equation container for all builders)
struct EquationFraction {
    Equation numerator;
    Equation denominator;
};

struct EquationRadical {
    Equation degree;
    Equation base;
};

struct EquationScript {
    Equation base;
    Equation script;
};

struct EquationSubSuperscript {
    Equation base;
    Equation subscript;
    Equation superscript;
};

struct EquationDelimiter {
    Equation content;
};

struct EquationNary {
    Equation lower;
    Equation upper;
    Equation body;
};

OOXPRESS_SUPPRESS_C4251_POP

} // namespace ooxpress