#include "docxlite/objects.hpp"
#include "docxlite/document.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"
#include "detail/xml_utils.hpp"

#include <cstring>

namespace docxlite {

using namespace detail;

namespace {

// Записывает математический прогон <m:r><m:t> с сохранением краевых пробелов (xml:space="preserve").
// Текст со встроенным NUL отклоняется целиком: <m:r> не создаётся, вызывающий метод сообщает
// об ошибке (CORRECTIONS.md, пункт 10)
void append_math_run(pugi::xml_node container, std::string_view text, const DocumentAnchor& anchor) {
    if (text.find('\0') != std::string_view::npos) {
        if (Document* doc = anchor.owner()) {
            doc->report_error(ErrorCode::InvalidArgument, "text contains embedded NUL character (\\0)");
        }
        return;
    }
    pugi::xml_node t = container.append_child("m:r").append_child("m:t");
    t.text().set(text.data(), text.size());
    if (needs_xml_space_preserve(text)) {
        ensure_attr(t, "xml:space") = "preserve";
    }
}

} // namespace

// ============================================================================
// TextBox Implementation
// ============================================================================

TextBox::TextBox(detail::XmlNodeHandle shape, detail::XmlNodeHandle content, Document* doc) noexcept
    : m_shape_handle(shape),
      m_content_handle(content),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

std::string TextBox::text() const {
    std::string res;
    if (is_valid()) {
        collect_block_container_text(to_node(m_content_handle), m_doc_anchor, res);
    }
    return res;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> res;
    if (!is_valid()) return res;
    pugi::xml_node content_node = to_node(m_content_handle);
    const auto range = content_node.children("w:p");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node p : range) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return Paragraph{};
    // Текст со встроенным NUL отклоняется целиком: абзац не создаётся (ErrorCode::InvalidArgument)
    if (report_embedded_nul(text, m_doc_anchor)) return Paragraph{};
    pugi::xml_node content_node = to_node(m_content_handle);
    pugi::xml_node first_p = content_node.child("w:p");
    if (first_p && !first_p.next_sibling() && !first_p.previous_sibling() &&
        !first_p.first_child() && !first_p.first_attribute()) {
        Paragraph para(to_handle(first_p), m_doc_anchor);
        if (!text.empty()) {
            para.add_run(text, style);
        } else {
            ensure_pPr(first_p);
        }
        return para;
    }
    pugi::xml_node p = content_node.append_child("w:p");
    Paragraph para(to_handle(p), m_doc_anchor);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> TextBox::tables() const {
    std::vector<Table> res;
    if (!is_valid()) return res;
    pugi::xml_node content_node = to_node(m_content_handle);
    const auto range = content_node.children("w:tbl");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node tbl : range) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    if (!is_valid()) return Table{};
    const SecurityLimits* limits = nullptr;
    if (Document* doc = document()) {
        limits = &doc->security_limits();
    }
    if (!validate_table_dimensions(rows, cols, m_doc_anchor, limits, "table inside text box")) {
        return Table{};
    }

    pugi::xml_node content_node = to_node(m_content_handle);
    // По спецификации ECMA-376 (CT_TxbxContent) контейнер обязан завершаться элементом <w:p> после таблицы.
    pugi::xml_node last = content_node.last_child();
    pugi::xml_node tbl;
    if (last && std::strcmp(last.name(), "w:p") == 0 && !last.first_child() && !last.first_attribute()) {
        tbl = content_node.insert_child_before("w:tbl", last);
    } else {
        tbl = content_node.append_child("w:tbl");
        content_node.append_child("w:p");
    }

    init_table_structure(tbl, rows, cols);
    return Table(to_handle(tbl), m_doc_anchor);
}

// ============================================================================
// Equation Implementation (Office Math ML)
// ============================================================================

Equation::Equation(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

Equation& Equation::add_text(std::string_view text) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(text, m_doc_anchor)) return *this;
    append_math_run(to_node(m_handle), text, m_doc_anchor);
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(num, m_doc_anchor) || report_embedded_nul(den, m_doc_anchor)) return *this;
    pugi::xml_node f = to_node(m_handle).append_child("m:f");
    append_math_run(f.append_child("m:num"), num, m_doc_anchor);
    append_math_run(f.append_child("m:den"), den, m_doc_anchor);
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(degree, m_doc_anchor)) return *this;
    pugi::xml_node rad = to_node(m_handle).append_child("m:rad");
    pugi::xml_node radPr = rad.append_child("m:radPr");
    pugi::xml_node deg_node = rad.append_child("m:deg");
    pugi::xml_node e_node = rad.append_child("m:e");
    if (!degree.empty()) {
        append_math_run(deg_node, degree, m_doc_anchor);
    } else {
        ensure_attr(radPr.append_child("m:degHide"), "m:val") = "1";
    }
    append_math_run(e_node, base, m_doc_anchor);
    return *this;
}

Equation& Equation::add_superscript(std::string_view base, std::string_view exponent) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(exponent, m_doc_anchor)) return *this;
    pugi::xml_node sSup = to_node(m_handle).append_child("m:sSup");
    append_math_run(sSup.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSup.append_child("m:sup"), exponent, m_doc_anchor);
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(subscript, m_doc_anchor)) return *this;
    pugi::xml_node sSub = to_node(m_handle).append_child("m:sSub");
    append_math_run(sSub.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSub.append_child("m:sub"), subscript, m_doc_anchor);
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(subscript, m_doc_anchor) ||
        report_embedded_nul(exponent, m_doc_anchor)) return *this;
    pugi::xml_node sSubSup = to_node(m_handle).append_child("m:sSubSup");
    append_math_run(sSubSup.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSubSup.append_child("m:sub"), subscript, m_doc_anchor);
    append_math_run(sSubSup.append_child("m:sup"), exponent, m_doc_anchor);
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(expression, m_doc_anchor)) return *this;
    pugi::xml_node d = to_node(m_handle).append_child("m:d");
    append_math_run(d.append_child("m:e"), expression, m_doc_anchor);
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(lower_limit, m_doc_anchor) || report_embedded_nul(upper_limit, m_doc_anchor) ||
        report_embedded_nul(integrand, m_doc_anchor)) return *this;
    pugi::xml_node nary = to_node(m_handle).append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∫";
    append_math_run(nary.append_child("m:sub"), lower_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:sup"), upper_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:e"), integrand, m_doc_anchor);
    return *this;
}

Equation& Equation::add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(lower_limit, m_doc_anchor) || report_embedded_nul(upper_limit, m_doc_anchor) ||
        report_embedded_nul(term, m_doc_anchor)) return *this;
    pugi::xml_node nary = to_node(m_handle).append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∑";
    append_math_run(nary.append_child("m:sub"), lower_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:sup"), upper_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:e"), term, m_doc_anchor);
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    if (!is_valid()) return *this;
    if (rows == 0 || cols == 0) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidArgument, "OMML matrix must have at least 1 row and 1 column");
        }
        return *this;
    }
    for (const auto& cell_text : cells) {
        if (report_embedded_nul(cell_text, m_doc_anchor)) return *this;
    }
    pugi::xml_node m = to_node(m_handle).append_child("m:m");
    std::size_t idx = 0;
    for (std::size_t r = 0; r < rows; ++r) {
        pugi::xml_node mr = m.append_child("m:mr");
        for (std::size_t c = 0; c < cols; ++c) {
            std::string_view val = (idx < cells.size()) ? std::string_view(cells[idx++]) : std::string_view{};
            append_math_run(mr.append_child("m:e"), val, m_doc_anchor);
        }
    }
    return *this;
}

std::string Equation::to_text() const {
    std::string res;
    if (is_valid()) {
        collect_math_text(to_node(m_handle), res);
    }
    return res;
}

std::string Equation::raw_xml() const {
    StringXmlWriter writer;
    if (is_valid()) {
        to_node(m_handle).print(writer);
    }
    return writer.xml;
}

} // namespace docxlite