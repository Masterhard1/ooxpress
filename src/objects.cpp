#include "docxlite/objects.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"
#include "detail/xml_utils.hpp"

namespace docxlite {

using namespace detail;

// ============================================================================
// TextBox Implementation
// ============================================================================

std::string TextBox::text() const {
    std::string res;
    for (const auto& p : paragraphs()) {
        res += p.text();
        res += '\n';
    }
    return res;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> res;
    if (!m_content_node) return res;
    for (pugi::xml_node p : m_content_node.children("w:p")) {
        res.emplace_back(p);
    }
    return res;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_content_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> TextBox::tables() const {
    std::vector<Table> res;
    if (!m_content_node) return res;
    for (pugi::xml_node tbl : m_content_node.children("w:tbl")) {
        res.emplace_back(tbl);
    }
    return res;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    pugi::xml_node tbl = m_content_node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    return Table(tbl);
}

// ============================================================================
// Equation Implementation (Office Math ML)
// ============================================================================

Equation& Equation::add_text(std::string_view text) {
    pugi::xml_node r = m_node.append_child("m:r");
    r.append_child("m:t").text().set(text.data(), text.size());
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    pugi::xml_node f = m_node.append_child("m:f");
    f.append_child("m:num").append_child("m:r").append_child("m:t").text().set(num.data(), num.size());
    f.append_child("m:den").append_child("m:r").append_child("m:t").text().set(den.data(), den.size());
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    pugi::xml_node rad = m_node.append_child("m:rad");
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
    pugi::xml_node sSup = m_node.append_child("m:sSup");
    sSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    pugi::xml_node sSub = m_node.append_child("m:sSub");
    sSub.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSub.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    pugi::xml_node sSubSup = m_node.append_child("m:sSubSup");
    sSubSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSubSup.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    sSubSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    pugi::xml_node d = m_node.append_child("m:d");
    d.append_child("m:e").append_child("m:r").append_child("m:t").text().set(expression.data(), expression.size());
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∫";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(integrand.data(), integrand.size());
    return *this;
}

Equation& Equation::add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∑";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(term.data(), term.size());
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    pugi::xml_node m = m_node.append_child("m:m");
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
    collect_math_text(m_node, res);
    return res;
}

std::string Equation::raw_xml() const {
    StringXmlWriter writer;
    m_node.print(writer);
    return writer.xml;
}

} // namespace docxlite