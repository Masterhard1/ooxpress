#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include "pugixml.hpp"
#include "docxlite/types.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"

namespace docxlite {

class Document;

// Полноценный контейнер верхнего или нижнего колонтитула (<w:hdr> / <w:ftr>)
class HeaderFooter {
    pugi::xml_node m_node;
    Document* m_document = nullptr;

public:
    HeaderFooter() noexcept = default;
    explicit HeaderFooter(pugi::xml_node node, Document* doc = nullptr) noexcept
        : m_node(node), m_document(doc) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] Document* document() const noexcept { return m_document; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;
    void clear();

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);

    // Добавление абзаца с динамической нумерацией (например, "Страница " / " из ")
    Paragraph add_page_number(Alignment align = Alignment::Right,
                              std::string_view prefix = "",
                              std::string_view infix = "",
                              std::string_view suffix = "",
                              const TextStyle& style = {});
};

using Header = HeaderFooter;
using Footer = HeaderFooter;

} // namespace docxlite