#pragma once

#include <string>
#include <string_view>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"

namespace docxlite {

class Document;

// Легковесная обертка над узлом <w:r> (Run — фрагмент текста с единым стилем).
// Хранит только непрозрачный дескриптор detail::XmlNodeHandle без заголовков pugixml (ровно sizeof(void*)).
class DOCXLITE_API TextRun {
    detail::XmlNodeHandle m_handle;

public:
    constexpr TextRun() noexcept = default;
    constexpr explicit TextRun(detail::XmlNodeHandle handle) noexcept : m_handle(handle) {}

    [[nodiscard]] constexpr detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] constexpr detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] constexpr bool is_valid() const noexcept { return m_handle.is_valid(); }
    constexpr explicit operator bool() const noexcept { return is_valid(); }

    // Возвращает полный текст прогона, включая переносы строк <w:br/> ('\n') и табуляции <w:tab/> ('\t')
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }
    void set_text(std::string_view new_text);

    [[nodiscard]] TextStyle style() const;
    [[nodiscard]] TextStyle get_style() const { return style(); }
    void set_style(const TextStyle& style);

    // Именованный символьный стиль из word/styles.xml (<w:rStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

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

} // namespace docxlite