#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "docxlite/text_run.hpp"
#include "docxlite/objects.hpp"

namespace docxlite {

class Document;

// Легковесная обертка над узлом <w:p> (Paragraph — абзац документа)
class DOCXLITE_API Paragraph {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchorPtr m_doc_anchor = nullptr;

public:
    constexpr Paragraph() noexcept = default;
    constexpr Paragraph(detail::XmlNodeHandle handle, detail::DocumentAnchorPtr anchor) noexcept
        : m_handle(handle), m_doc_anchor(anchor) {}
    explicit Paragraph(detail::XmlNodeHandle handle, Document* doc = nullptr) noexcept;

    [[nodiscard]] constexpr detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] constexpr detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] constexpr Document* document() const noexcept { return m_doc_anchor ? *m_doc_anchor : nullptr; }
    [[nodiscard]] constexpr detail::DocumentAnchorPtr doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return m_handle.is_valid() && (!m_doc_anchor || *m_doc_anchor != nullptr);
    }
    constexpr explicit operator bool() const noexcept { return is_valid(); }

    // Склеивает весь текст абзаца (включая переносы строк и табуляции)
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }

    // Возвращает список всех форматированных фрагментов внутри абзаца
    [[nodiscard]] std::vector<TextRun> runs() const;

    // Добавляет новый фрагмент текста в конец абзаца
    TextRun add_run(std::string_view text = "", const TextStyle& style = {});

    // Удаляет указанный фрагмент из абзаца
    bool remove_run(const TextRun& run);

    // Полностью очищает содержимое абзаца и записывает новый текст
    void set_text(std::string_view text, const TextStyle& style = {});

    // Очищает шумовые маркеры Word (<w:proofErr>, пустые раны) и склеивает соседние <w:r> с идентичным <w:rPr>
    void coalesce_runs() noexcept;

    // Заменяет все вхождения плейсхолдера внутри абзаца (включая разорванные между несколькими <w:r>/<w:t>,
    // с поддержкой переводов строк '\n' -> <w:br/> и сохранением <w:rPr> первого рана)
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);

    // Пакетная замена набора плейсхолдеров за один проход нормализации DOM и сборки буфера (пункт 4.3)
    std::size_t replace_all(std::span<const std::pair<std::string_view, std::string_view>> replacements);

    // Выравнивание абзаца (Left, Center, Right, Justify)
    [[nodiscard]] Alignment alignment() const noexcept;
    [[nodiscard]] Alignment get_alignment() const noexcept { return alignment(); }
    void set_alignment(Alignment align);

    // Уровень заголовка (0 = обычный текст, 1..6 = Heading 1..6)
    [[nodiscard]] int heading_level() const noexcept;
    [[nodiscard]] int get_heading_level() const noexcept { return heading_level(); }
    void set_heading_level(int level);

    // Именованный стиль абзаца из word/styles.xml (<w:pStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Маркированные и нумерованные списки (level: 0..8 — уровень вложенности списка)
    [[nodiscard]] ListType list_type() const noexcept;
    [[nodiscard]] int list_level() const noexcept;
    void set_list(ListType type, int level = 0);

    // Сноски (Footnotes), концевые сноски (Endnotes) и комментарии рецензирования (Comments)
    int add_footnote(std::string_view text, const TextStyle& style = {});
    int add_endnote(std::string_view text, const TextStyle& style = {});
    int add_comment(std::string_view text,
                    std::string_view author = "DocxLite",
                    std::string_view initials = "DL",
                    std::string_view date_iso8601 = "2026-11-07T00:00:00Z");

    // Вставка векторной фигуры в абзац
    TextRun add_shape(const ShapeInfo& shape);

    // Вставка независимого текстового поля в абзац
    TextBox add_text_box(const TextBoxOptions& options = {});
    [[nodiscard]] std::vector<TextBox> text_boxes() const;

    // Вставка математического уравнения Office Math ML
    Equation add_equation();
    [[nodiscard]] std::vector<Equation> equations() const;

    // Вставка специального типографического или математического символа
    TextRun add_symbol(Symbol sym, const TextStyle& style = {});

    // Вставка символа из специфического шрифта OpenXML (Wingdings, Symbol, Webdings)
    TextRun add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style = {});

    // Возвращает все фигуры и изображения внутри абзаца
    [[nodiscard]] std::vector<ImageInfo> images() const;
    [[nodiscard]] std::vector<ShapeInfo> shapes() const;
    [[nodiscard]] std::vector<ChartInfo> charts() const;

    // Отступы до и после абзаца (в пунктах) и множитель межстрочного интервала (например, 1.15 или 1.5)
    void set_spacing(double before_pt, double after_pt, double line_multiplier = 1.15);

    // Управление межстрочным интервалом (кратный, точный в пунктах, или минимум)
    void set_line_spacing(double value, LineSpacingRule rule = LineSpacingRule::Multiple);

    // Фоновая заливка (shading) всего абзаца
    void set_shading(std::string_view hex_color, ThemeColor theme_color = ThemeColor::None);

    // Управление границами абзаца (верхняя, нижняя, левая, правая, междустрочная)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Управление разрывами страницы, колонок и контролем потока абзаца
    void add_page_break();
    void add_break(BreakType type);
    [[nodiscard]] bool has_page_break() const noexcept;

    // Принудительно начинать этот абзац с новой страницы (<w:pageBreakBefore/>)
    void set_page_break_before(bool enable = true);
    [[nodiscard]] bool page_break_before() const noexcept;

    // Не отрывать этот абзац от следующего (полезно для заголовков перед таблицами/текстом)
    void set_keep_with_next(bool enable = true);
    [[nodiscard]] bool keep_with_next() const noexcept;

    // Не разрывать строки внутри самого абзаца при переходе страницы
    void set_keep_lines_together(bool enable = true);
    [[nodiscard]] bool keep_lines_together() const noexcept;

    // Внутренние закладки (Bookmarks: <w:bookmarkStart w:id="..." w:name="..."/> и <w:bookmarkEnd w:id="..."/>)
    int add_bookmark(std::string_view name, int bookmark_id = -1);
    TextRun add_bookmarked_run(std::string_view bookmark_name,
                               std::string_view text,
                               const TextStyle& style = {},
                               int bookmark_id = -1);
    [[nodiscard]] std::vector<BookmarkInfo> bookmarks() const;

    // Внутренние и внешние гиперссылки внутри абзаца (<w:hyperlink w:anchor="..."/> и <w:hyperlink r:id="..."/>)
    TextRun add_internal_hyperlink(std::string_view anchor,
                                   std::string_view text,
                                   const TextStyle& style = {},
                                   std::string_view tooltip = "");
    TextRun add_external_hyperlink_with_rel(std::string_view rel_id,
                                            std::string_view text,
                                            const TextStyle& style = {},
                                            std::string_view tooltip = "");
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Динамическая нумерация страниц (поля OpenXML PAGE и NUMPAGES)
    TextRun add_page_number(const TextStyle& style = {});
    TextRun add_total_pages(const TextStyle& style = {});
    void add_page_number_fields(std::string_view prefix = "",
                                std::string_view infix = "",
                                std::string_view suffix = "",
                                const TextStyle& style = {});

    // Отступы слева, справа и красной строки (в пунктах)
    void set_indent(double left_pt, double right_pt = 0.0, double first_line_pt = 0.0);
};

} // namespace docxlite