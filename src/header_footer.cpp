#include "docxlite/header_footer.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

namespace docxlite {

using namespace detail;

HeaderFooter::HeaderFooter(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle), m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}) {}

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
        node.remove_child(c);
    }
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node p : node.children("w:p")) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return Paragraph{};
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
    for (pugi::xml_node tbl : node.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    if (!is_valid()) return Table{};
    if (rows == 0 || cols == 0) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidArgument, "Таблица в колонтитуле должна иметь минимум 1 строку и 1 колонку");
        }
        return Table{};
    }
    pugi::xml_node node = to_node(m_handle);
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