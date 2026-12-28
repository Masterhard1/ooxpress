#include "ooxpress/objects.hpp"
#include "ooxpress/document.hpp"
#include "ooxpress/paragraph.hpp"
#include "ooxpress/table.hpp"
#include "detail/xml_utils.hpp"

#include <cstring>
#include <format>
#include <limits>
#include <string_view>

namespace ooxpress {

using namespace detail;

namespace {

// Writes a math run <m:r><m:t> preserving edge whitespace (xml:space="preserve").
// Text with an embedded NUL is rejected entirely: no <m:r> is created, the calling method reports
// the error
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

// A nested slot (m:deg/m:sub/m:sup) is created hidden so an empty square root/integral
// renders without an empty placeholder; as soon as content is added to the slot, the
// corresponding *Hide flag is cleared
void prepare_math_slot(pugi::xml_node node) {
    if (!node) return;
    const std::string_view name = node.name();
    pugi::xml_node parent = node.parent();
    if (!parent) return;
    const std::string_view parent_name = parent.name();
    if (parent_name == "m:rad" && name == "m:deg") {
        if (pugi::xml_node rad_pr = parent.child("m:radPr")) {
            rad_pr.remove_child("m:degHide");
        }
    } else if (parent_name == "m:nary") {
        if (pugi::xml_node nary_pr = parent.child("m:naryPr")) {
            if (name == "m:sub") nary_pr.remove_child("m:subHide");
            else if (name == "m:sup") nary_pr.remove_child("m:supHide");
        }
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
    // Text with an embedded NUL is rejected entirely: no paragraph is created (ErrorCode::InvalidArgument)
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
    // Per the ECMA-376 specification (CT_TxbxContent), the container must end with a <w:p> element after a table.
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
    prepare_math_slot(to_node(m_handle));
    append_math_run(to_node(m_handle), text, m_doc_anchor);
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(num, m_doc_anchor) || report_embedded_nul(den, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node f = to_node(m_handle).append_child("m:f");
    append_math_run(f.append_child("m:num"), num, m_doc_anchor);
    append_math_run(f.append_child("m:den"), den, m_doc_anchor);
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(degree, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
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
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node sSup = to_node(m_handle).append_child("m:sSup");
    append_math_run(sSup.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSup.append_child("m:sup"), exponent, m_doc_anchor);
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(subscript, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node sSub = to_node(m_handle).append_child("m:sSub");
    append_math_run(sSub.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSub.append_child("m:sub"), subscript, m_doc_anchor);
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(base, m_doc_anchor) || report_embedded_nul(subscript, m_doc_anchor) ||
        report_embedded_nul(exponent, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node sSubSup = to_node(m_handle).append_child("m:sSubSup");
    append_math_run(sSubSup.append_child("m:e"), base, m_doc_anchor);
    append_math_run(sSubSup.append_child("m:sub"), subscript, m_doc_anchor);
    append_math_run(sSubSup.append_child("m:sup"), exponent, m_doc_anchor);
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(expression, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node d = to_node(m_handle).append_child("m:d");
    append_math_run(d.append_child("m:e"), expression, m_doc_anchor);
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    if (!is_valid()) return *this;
    if (report_embedded_nul(lower_limit, m_doc_anchor) || report_embedded_nul(upper_limit, m_doc_anchor) ||
        report_embedded_nul(integrand, m_doc_anchor)) return *this;
    prepare_math_slot(to_node(m_handle));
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
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node nary = to_node(m_handle).append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∑";
    append_math_run(nary.append_child("m:sub"), lower_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:sup"), upper_limit, m_doc_anchor);
    append_math_run(nary.append_child("m:e"), term, m_doc_anchor);
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    if (!is_valid()) return *this;
    auto fail = [&](std::string_view msg) -> Equation& {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidArgument, msg);
        }
        return *this;
    };
    if (rows == 0 || cols == 0) {
        return fail("OMML matrix must have at least 1 row and 1 column");
    }
    // Same DoS protection as add_table()/validate_table_dimensions(): the cell count must be
    // bounded without overflow (rows * cols), and the minimal math XML skeleton must fit in
    // max_single_part_bytes. Without it add_matrix(SIZE_MAX, SIZE_MAX) hangs/exhausts memory (H-3)
    if (rows > kMaxTableCells || cols > kMaxTableCells || rows > kMaxTableCells / cols) {
        return fail(std::format("OMML matrix size ({}x{}) exceeds allowed limit of {} cells",
                                rows, cols, kMaxTableCells));
    }
    const SecurityLimits effective_limits =
        document() ? document()->security_limits() : SecurityLimits{};
    // Minimal XML per cell: <m:e><m:r><m:t/></m:r></m:e> (~32 bytes) + <m:mr/> per row
    const std::size_t min_row_xml_bytes = 14 + 40 * cols;
    const std::size_t cell_count = rows * cols;
    if (cell_count > effective_limits.max_single_part_bytes / 40 ||
        rows > effective_limits.max_single_part_bytes / min_row_xml_bytes) {
        return fail(std::format("OMML matrix size ({}x{}) exceeds safety limit max_single_part_bytes ({} bytes)",
                                rows, cols, effective_limits.max_single_part_bytes));
    }
    for (const auto& cell_text : cells) {
        if (report_embedded_nul(cell_text, m_doc_anchor)) return *this;
    }
    prepare_math_slot(to_node(m_handle));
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

EquationFraction Equation::add_fraction() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node f = to_node(m_handle).append_child("m:f");
    pugi::xml_node num = f.append_child("m:num");
    pugi::xml_node den = f.append_child("m:den");
    return EquationFraction{Equation(to_handle(num), m_doc_anchor), Equation(to_handle(den), m_doc_anchor)};
}

EquationRadical Equation::add_radical() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node rad = to_node(m_handle).append_child("m:rad");
    pugi::xml_node rad_pr = rad.append_child("m:radPr");
    ensure_attr(rad_pr.append_child("m:degHide"), "m:val") = "1";
    pugi::xml_node deg = rad.append_child("m:deg");
    pugi::xml_node base = rad.append_child("m:e");
    return EquationRadical{Equation(to_handle(deg), m_doc_anchor), Equation(to_handle(base), m_doc_anchor)};
}

EquationScript Equation::add_superscript() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node s_sup = to_node(m_handle).append_child("m:sSup");
    pugi::xml_node base = s_sup.append_child("m:e");
    pugi::xml_node sup = s_sup.append_child("m:sup");
    return EquationScript{Equation(to_handle(base), m_doc_anchor), Equation(to_handle(sup), m_doc_anchor)};
}

EquationScript Equation::add_subscript() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node s_sub = to_node(m_handle).append_child("m:sSub");
    pugi::xml_node base = s_sub.append_child("m:e");
    pugi::xml_node sub = s_sub.append_child("m:sub");
    return EquationScript{Equation(to_handle(base), m_doc_anchor), Equation(to_handle(sub), m_doc_anchor)};
}

EquationSubSuperscript Equation::add_sub_superscript() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node s_sub_sup = to_node(m_handle).append_child("m:sSubSup");
    pugi::xml_node base = s_sub_sup.append_child("m:e");
    pugi::xml_node sub = s_sub_sup.append_child("m:sub");
    pugi::xml_node sup = s_sub_sup.append_child("m:sup");
    return EquationSubSuperscript{
        Equation(to_handle(base), m_doc_anchor),
        Equation(to_handle(sub), m_doc_anchor),
        Equation(to_handle(sup), m_doc_anchor)
    };
}

EquationDelimiter Equation::add_parentheses() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node d = to_node(m_handle).append_child("m:d");
    pugi::xml_node content = d.append_child("m:e");
    return EquationDelimiter{Equation(to_handle(content), m_doc_anchor)};
}

EquationNary Equation::add_integral() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node nary = to_node(m_handle).append_child("m:nary");
    pugi::xml_node nary_pr = nary.append_child("m:naryPr");
    ensure_attr(nary_pr.append_child("m:chr"), "m:val") = "∫";
    ensure_attr(nary_pr.append_child("m:subHide"), "m:val") = "1";
    ensure_attr(nary_pr.append_child("m:supHide"), "m:val") = "1";
    pugi::xml_node lower = nary.append_child("m:sub");
    pugi::xml_node upper = nary.append_child("m:sup");
    pugi::xml_node body = nary.append_child("m:e");
    return EquationNary{
        Equation(to_handle(lower), m_doc_anchor),
        Equation(to_handle(upper), m_doc_anchor),
        Equation(to_handle(body), m_doc_anchor)
    };
}

EquationNary Equation::add_summation() {
    if (!is_valid()) return {};
    prepare_math_slot(to_node(m_handle));
    pugi::xml_node nary = to_node(m_handle).append_child("m:nary");
    pugi::xml_node nary_pr = nary.append_child("m:naryPr");
    ensure_attr(nary_pr.append_child("m:chr"), "m:val") = "∑";
    ensure_attr(nary_pr.append_child("m:subHide"), "m:val") = "1";
    ensure_attr(nary_pr.append_child("m:supHide"), "m:val") = "1";
    pugi::xml_node lower = nary.append_child("m:sub");
    pugi::xml_node upper = nary.append_child("m:sup");
    pugi::xml_node body = nary.append_child("m:e");
    return EquationNary{
        Equation(to_handle(lower), m_doc_anchor),
        Equation(to_handle(upper), m_doc_anchor),
        Equation(to_handle(body), m_doc_anchor)
    };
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

} // namespace ooxpress