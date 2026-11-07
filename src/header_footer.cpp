#include "docxlite/header_footer.hpp"
#include "detail/xml_utils.hpp"

namespace docxlite {

using namespace detail;

std::string HeaderFooter::text() const {
    std::string res;
    for (const auto& p : paragraphs()) {
        res += p.text();
        res += '\n';
    }
    return res;
}

void HeaderFooter::clear() {
    while (pugi::xml_node c = m_node.first_child()) {
        m_node.remove_child(c);
    }
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_node.children("w:p")) {
        res.emplace_back(p);
    }
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_node.children("w:tbl")) {
        res.emplace_back(tbl);
    }
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    pugi::xml_node tbl = m_node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    return Table(tbl);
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