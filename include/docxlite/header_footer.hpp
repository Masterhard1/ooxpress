#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"

namespace docxlite {

class Document;

DOCXLITE_SUPPRESS_C4251_PUSH

// Полноценный контейнер верхнего или нижнего колонтитула (<w:hdr> / <w:ftr>)
class DOCXLITE_API HeaderFooter {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    HeaderFooter() noexcept = default;
    explicit HeaderFooter(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    HeaderFooter(detail::XmlNodeHandle handle, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_handle.internal_ptr, m_dom_epoch));
    }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;
    void clear();

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Добавляет абзац в конец колонтитула. Текст со встроенным '\0' — некорректный аргумент:
    // абзац не создаётся, возвращается невалидный Paragraph и ErrorCode::InvalidArgument
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    // Добавляет таблицу в конец колонтитула; за ней добавляется замыкающий пустой <w:p>,
    // как того требует Word для истории, оканчивающейся таблицей
    Table add_table(size_t rows, size_t cols);

    // Добавление абзаца с динамической нумерацией (например, "Страница " / " из ")
    Paragraph add_page_number(Alignment align = Alignment::Right,
                              std::string_view prefix = "",
                              std::string_view infix = "",
                              std::string_view suffix = "",
                              const TextStyle& style = {});
};

DOCXLITE_SUPPRESS_C4251_POP

using Header = HeaderFooter;
using Footer = HeaderFooter;

} // namespace docxlite