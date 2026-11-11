#include "docxlite/objects.hpp"
#include "docxlite/document.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"
#include "detail/xml_utils.hpp"

namespace docxlite {

using namespace detail;

// ============================================================================
// TextBox Implementation
// ============================================================================

TextBox::TextBox(detail::XmlNodeHandle shape, detail::XmlNodeHandle content, Document* doc) noexcept
    : m_shape_handle(shape),
      m_content_handle(content),
      m_doc_anchor(doc ? doc->self_anchor() : nullptr) {}

std::string TextBox::text() const {
    std::string res;
    for (const auto& p : paragraphs()) {
        res += p.text();
        res += '\n';
    }
    for (const auto& tbl : tables()) {
        for (const auto& row : tbl.rows()) {
            for (const auto& cell : row.cells()) {
                res += cell.text();
            }
        }
    }
    return res;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> res;
    pugi::xml_node content_node = to_node(m_content_handle);
    if (!content_node) return res;
    for (pugi::xml_node p : content_node.children("w:p")) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node content_node = to_node(m_content_handle);
    if (!content_node) return Paragraph{};
    pugi::xml_node first_p = content_node.child("w:p");
    if (first_p && !first_p.next_sibling() && !first_p.first_child() && !first_p.first_attribute()) {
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
    pugi::xml_node content_node = to_node(m_content_handle);
    if (!content_node) return res;
    for (pugi::xml_node tbl : content_node.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    pugi::xml_node content_node = to_node(m_content_handle);
    if (!content_node) return Table{};
    pugi::xml_node tbl = content_node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    return Table(to_handle(tbl), m_doc_anchor);
}

// ============================================================================
// Equation Implementation (Office Math ML)
// ============================================================================

Equation::Equation(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : nullptr) {}

Equation& Equation::add_text(std::string_view text) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node r = node.append_child("m:r");
    r.append_child("m:t").text().set(text.data(), text.size());
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node f = node.append_child("m:f");
    f.append_child("m:num").append_child("m:r").append_child("m:t").text().set(num.data(), num.size());
    f.append_child("m:den").append_child("m:r").append_child("m:t").text().set(den.data(), den.size());
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rad = node.append_child("m:rad");
    pugi::xml_node radPr = rad.append_child("m:radPr");
    pugi::xml_node deg_node = rad.append_child("m:deg");
    pugi::xml_node e_node = rad.append_child("m:e");
    if (!degree.empty()) {
        deg_node.append_child("m:r").append_child("m:t").text().set(degree.data(), degree.size());
    } else {
        ensure_attr(radPr.append_child("m:degHide"), "m:val") = "1";
    }
    e_node.append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    return *this;
}

Equation& Equation::add_superscript(std::string_view base, std::string_view exponent) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node sSup = node.append_child("m:sSup");
    sSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node sSub = node.append_child("m:sSub");
    sSub.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSub.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node sSubSup = node.append_child("m:sSubSup");
    sSubSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSubSup.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    sSubSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node d = node.append_child("m:d");
    d.append_child("m:e").append_child("m:r").append_child("m:t").text().set(expression.data(), expression.size());
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node nary = node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∫";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(integrand.data(), integrand.size());
    return *this;
}

Equation& Equation::add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node nary = node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∑";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(term.data(), term.size());
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    if (!is_valid()) return *this;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node m = node.append_child("m:m");
    std::size_t idx = 0;
    for (std::size_t r = 0; r < rows; ++r) {
        pugi::xml_node mr = m.append_child("m:mr");
        for (std::size_t c = 0; c < cols; ++c) {
            std::string_view val = (idx < cells.size()) ? std::string_view(cells[idx++]) : std::string_view{};
            mr.append_child("m:e").append_child("m:r").append_child("m:t").text().set(val.data(), val.size());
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