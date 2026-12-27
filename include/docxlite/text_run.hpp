#pragma once

#include <string>
#include <string_view>
#include <utility>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"

namespace docxlite {

class Document;

DOCXLITE_SUPPRESS_C4251_PUSH

// Легковесная обертка над узлом <w:r> (Run — фрагмент текста с единым стилем).
// Хранит непрозрачный дескриптор detail::XmlNodeHandle и ref-counted якорь владельца
// detail::DocumentAnchor для защиты от Use-After-Free после ~Document() или переоткрытия.
class DOCXLITE_API TextRun {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    TextRun() noexcept = default;
    explicit TextRun(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    TextRun(detail::XmlNodeHandle handle, Document* doc) noexcept;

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

    // Возвращает полный текст прогона, включая переносы строк <w:br/> ('\n') и табуляции <w:tab/> ('\t')
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }
    // Заменяет содержимое прогона: '\n' -> <w:br/>, '\t' -> <w:tab/>, '\r' отбрасывается (нормализация CRLF).
    // Управляющие символы, недопустимые в XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F), удаляются;
    // невалидные UTF-8 последовательности (суррогаты, усечённые байты, U+FFFE/U+FFFF) заменяются
    // на U+FFFD — иначе Word и LibreOffice отказываются открывать файл. Текст со встроенным '\0'
    // не записывается: прогон не изменяется, а document()->last_error_code() получает ErrorCode::InvalidArgument
    void set_text(std::string_view new_text);

    [[nodiscard]] TextStyle style() const;
    [[nodiscard]] TextStyle get_style() const { return style(); }
    void set_style(const TextStyle& style);

    // Именованный символьный стиль из word/styles.xml (<w:rStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Логические атрибуты форматирования (toggle-флаги OpenXML). Сеттеры со значением true снимают
    // явное отключение w:val="0"/"false"/"off", оставшееся от исходного файла Word, поэтому
    // set_bold(true) гарантированно включает свойство и на открытых документах
    [[nodiscard]] bool is_bold() const noexcept;
    void set_bold(bool enable);

    [[nodiscard]] bool is_italic() const noexcept;
    void set_italic(bool enable);

    [[nodiscard]] bool is_underline() const noexcept;
    void set_underline(bool enable);

    [[nodiscard]] bool is_strikethrough() const noexcept;
    void set_strikethrough(bool enable);

    // Верхний индекс (степень) и нижний индекс
    [[nodiscard]] VerticalAlign vertical_align() const noexcept;
    void set_vertical_align(VerticalAlign align);

    [[nodiscard]] double font_size() const noexcept;
    void set_font_size(double size_pt);

    [[nodiscard]] std::string color() const;
    void set_color(std::string_view hex_rgb);

    [[nodiscard]] std::string font_family() const;
    void set_font_family(std::string_view font_name);

    [[nodiscard]] std::string highlight() const;
    void set_highlight(std::string_view highlight_name);

    // Цвет темы и фоновая заливка фрагмента текста
    [[nodiscard]] ThemeColor theme_color() const noexcept;
    void set_theme_color(ThemeColor color, std::string_view shade = "", std::string_view tint = "");

    [[nodiscard]] std::string background() const;
    void set_background(std::string_view hex_rgb);

    void add_break();
    void add_tab();

    // Поддержка специальных символов шрифтов OpenXML (<w:sym>)
    [[nodiscard]] bool is_symbol() const noexcept;
    [[nodiscard]] std::string symbol_font() const;
    [[nodiscard]] std::string symbol_char() const;
    void set_symbol(std::string_view font_name, std::string_view char_hex);

    // Проверка и чтение картинки/фигуры внутри этого прогона <w:r>
    [[nodiscard]] bool has_image() const noexcept;
    [[nodiscard]] ImageInfo image_info() const;

    [[nodiscard]] bool has_shape() const noexcept;
    [[nodiscard]] ShapeInfo shape_info() const;

    // Проверка и метаданные диаграммы внутри прогона
    [[nodiscard]] bool has_chart() const noexcept;
    [[nodiscard]] ChartInfo chart_info() const;
};

DOCXLITE_SUPPRESS_C4251_POP

} // namespace docxlite