#include "docxlite/header_footer.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

namespace docxlite {

using namespace detail;

HeaderFooter::HeaderFooter(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle), m_doc_anchor(doc ? doc->self_anchor() : nullptr) {}

std::string HeaderFooter::text() const {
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

void HeaderFooter::clear() {
    pugi::xml_node node = to_node(m_handle);
    while (pugi::xml_node c = node.first_child()) {
        node.remove_child(c);
    }
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node p : node.children("w:p")) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return Paragraph{};
    pugi::xml_node p = node.append_child("w:p");
    Paragraph para(to_handle(p), m_doc_anchor);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node tbl : node.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return Table{};
    pugi::xml_node tbl = node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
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

} // namespace docxlite