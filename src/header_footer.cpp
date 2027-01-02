#include "ooxpress/header_footer.hpp"
#include "ooxpress/document.hpp"
#include "detail/xml_utils.hpp"
#include "detail/table_cache.hpp"

namespace ooxpress {

using namespace detail;

HeaderFooter::HeaderFooter(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

std::string HeaderFooter::text() const {
    std::string res;
    if (is_valid()) {
        collect_block_container_text(to_node(m_handle), m_doc_anchor, res);
    }
    return res;
}

void HeaderFooter::clear() {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    while (pugi::xml_node c = node.first_child()) {
        // Tombstone every removed child BEFORE remove_child: paragraphs/runs/tables wrappers
        // created earlier become invalid instead of dangling (H-1)
        anchor_retire_subtree(m_doc_anchor.raw_block(), c);
        node.remove_child(c);
    }
    // Tables of the header/footer (HeaderFooter::tables()) are destroyed together with the content
    detail::invalidate_table_structure_cache(document());
    detail::invalidate_comment_cache(document());
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    const auto range = node.children("w:p");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node p : range) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return Paragraph{};
    // Text with an embedded NUL is rejected entirely: no paragraph is created (ErrorCode::InvalidArgument)
    if (report_embedded_nul(text, m_doc_anchor)) return Paragraph{};
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node p = node.append_child("w:p");
    Paragraph para(to_handle(p), m_doc_anchor);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    const auto range = node.children("w:tbl");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node tbl : range) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    if (!is_valid()) return Table{};
    const SecurityLimits* limits = nullptr;
    if (Document* doc = document()) {
        limits = &doc->security_limits();
    }
    if (!validate_table_dimensions(rows, cols, m_doc_anchor, limits, "table in header/footer")) {
        return Table{};
    }
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node tbl = node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    // As in TableCell::add_table / TextBox::add_table: after a table we append a trailing <w:p> —
    // Word requires a paragraph after a table at the end of a header/footer
    node.append_child("w:p");
    return Table(to_handle(tbl), m_doc_anchor);
}

Paragraph HeaderFooter::add_page_number(Alignment align,
                                        std::string_view prefix,
                                        std::string_view infix,
                                        std::string_view suffix,
                                        const TextStyle& style) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_page_number_fields(prefix, infix, suffix, style);
    return p;
}

} // namespace ooxpress