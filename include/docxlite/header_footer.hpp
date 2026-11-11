#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"

namespace docxlite {

class Document;

// Полноценный контейнер верхнего или нижнего колонтитула (<w:hdr> / <w:ftr>)
class DOCXLITE_API HeaderFooter {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchorPtr m_doc_anchor = nullptr;

public:
    constexpr HeaderFooter() noexcept = default;
    constexpr HeaderFooter(detail::XmlNodeHandle handle, detail::DocumentAnchorPtr anchor) noexcept
        : m_handle(handle), m_doc_anchor(anchor) {}
    explicit HeaderFooter(detail::XmlNodeHandle handle, Document* doc = nullptr) noexcept;

    [[nodiscard]] constexpr detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] constexpr detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] constexpr Document* document() const noexcept { return m_doc_anchor ? *m_doc_anchor : nullptr; }
    [[nodiscard]] constexpr detail::DocumentAnchorPtr doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return m_handle.is_valid() && (!m_doc_anchor || *m_doc_anchor != nullptr);
    }
    constexpr explicit operator bool() const noexcept { return is_valid(); }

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