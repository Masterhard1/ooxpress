#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "pugixml.hpp"
#include "docxlite/types.hpp"
#include "docxlite/text_run.hpp"
#include "docxlite/objects.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"
#include "docxlite/header_footer.hpp"

namespace docxlite {

namespace detail {
class ZipReaderGuard;
class ZipWriterGuard;
} // namespace detail

using TemplateRowData = std::unordered_map<std::string, std::string>;

// C++20 Concept для проверки строковых типов в шаблонизаторе
template <typename T>
concept StringLike = std::convertible_to<T, std::string_view>;

class Document {
    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    std::filesystem::path m_source_path;
    std::vector<std::byte> m_source_memory_archive; // Исходный архив в RAM для Zero-RAM стриминга при open_from_memory
    SecurityLimits m_security_limits{};
    mutable ErrorInfo m_last_error_info;

    // Сохраненные DOM-деревья служебных пакетов OPC для предотвращения потери связей при редактировании
    pugi::xml_document m_rels_doc;
    bool m_has_rels_doc = false;

    pugi::xml_document m_content_types_doc;
    bool m_has_content_types_doc = false;

    pugi::xml_document m_settings_doc;
    bool m_has_settings_doc = false;

    pugi::xml_document m_styles_doc;
    bool m_has_styles_doc = false;

    pugi::xml_document m_footnotes_doc;
    bool m_has_footnotes_doc = false;

    pugi::xml_document m_endnotes_doc;
    bool m_has_endnotes_doc = false;

    pugi::xml_document m_comments_doc;
    bool m_has_comments_doc = false;

    pugi::xml_document m_core_props_doc;
    bool m_has_core_props_doc = false;

    pugi::xml_document m_app_props_doc;
    bool m_has_app_props_doc = false;

    DocumentProperties m_properties;
    bool m_update_fields_on_open = false;

    struct EmbeddedMedia {
        std::string rel_id;
        std::string filename;
        std::string target_in_word;
        std::string archive_path;
        std::string content_type;
        std::string extension;
        std::vector<std::uint8_t> data;
        bool is_lazy_in_source = false; // Флаг потокового хранения в исходном архиве без загрузки в RAM
    };

    struct EmbeddedChart {
        std::string rel_id;
        std::string target_in_word;
        std::string archive_path;
        std::string xml_content;
    };

    struct EmbeddedHyperlink {
        std::string rel_id;
        std::string url;
    };

    struct HeaderFooterEntry {
        bool is_header = true;
        HeaderFooterType type = HeaderFooterType::Default;
        std::string rel_id;
        std::string filename;
        std::string archive_path;
        std::shared_ptr<pugi::xml_document> xml_doc;
    };

    std::vector<EmbeddedMedia> m_media;
    std::vector<EmbeddedChart> m_charts;
    std::vector<EmbeddedHyperlink> m_hyperlinks;
    std::vector<HeaderFooterEntry> m_header_footers;
    std::unordered_map<std::string, std::string> m_known_rels;
    std::size_t m_next_docpr_id = 100;
    int m_next_bookmark_id = 1;
    int m_next_footnote_id = 1;
    int m_next_endnote_id = 1;
    int m_next_comment_id = 1;
    bool m_different_odd_even = false;

    void reset_state();
    void ensure_namespaces();
    void ensure_styles_initialized();
    void ensure_footnotes_initialized();
    void ensure_endnotes_initialized();
    void ensure_comments_initialized();
    bool load_from_zip_reader(detail::ZipReaderGuard& reader, std::string_view source_label);
    bool write_to_zip_writer(detail::ZipWriterGuard& writer, std::string_view target_label) const;
    void set_error(ErrorCode code, std::string_view msg, std::string_view target = "", int sys_code = 0) const;

public:
    Document() = default;

    // Генераторы уникальных идентификаторов для графических объектов, закладок, сносок и комментариев
    [[nodiscard]] std::size_t next_docpr_id() noexcept { return ++m_next_docpr_id; }
    [[nodiscard]] int next_bookmark_id() noexcept { return ++m_next_bookmark_id; }
    [[nodiscard]] int next_footnote_id() noexcept { return m_next_footnote_id++; }
    [[nodiscard]] int next_endnote_id() noexcept { return m_next_endnote_id++; }
    [[nodiscard]] int next_comment_id() noexcept { return m_next_comment_id++; }

    // Управление лимитами безопасности парсера (защита от ZIP-бомб и переполнения памяти)
    void set_security_limits(const SecurityLimits& limits) noexcept { m_security_limits = limits; }
    [[nodiscard]] const SecurityLimits& security_limits() const noexcept { return m_security_limits; }

    // Запись ошибки из дочерних компонентов (например, Table при выходе за границы сетки)
    void report_error(ErrorCode code, std::string_view msg) const { set_error(code, msg); }

    // Получение описания последней ошибки при открытии или сохранении
    [[nodiscard]] std::string last_error() const noexcept { return m_last_error_info.message; }
    [[nodiscard]] ErrorCode last_error_code() const noexcept { return m_last_error_info.code; }
    [[nodiscard]] const ErrorInfo& last_error_info() const noexcept { return m_last_error_info; }

    // Открывает существующий .docx с диска, из буфера в памяти или создает пустой документ
    bool open(const std::filesystem::path& file_path);
    bool open_from_memory(std::span<const std::byte> buffer);
    bool open_from_memory(std::span<const std::uint8_t> buffer);
    void create_empty();

    // Сохраняет документ в файл на диске или напрямую в буфер оперативной памяти
    bool save(const std::filesystem::path& file_path = {}) const;
    bool save_to_memory(std::vector<std::byte>& out_buffer) const;
    bool save_to_memory(std::vector<std::uint8_t>& out_buffer) const;

    // Полностью очищает содержимое тела документа (оставляя настройки страницы)
    void clear();

    // Разрыв страницы, колонки и вставка полностью пустой страницы
    void add_page_break();
    void add_break(BreakType type);
    void add_empty_page();

    // Вставка разрыва раздела (позволяет менять ориентацию Portrait <-> Landscape или колонки прямо внутри документа)
    void add_section_break(SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);

    // Генерация встроенной титульной страницы с выбором стиля
    void add_cover_page(const CoverPageData& data);

    // Автоматическое оглавление (Table of Contents: инструкция TOC \o "1-N" \h \z \u и <w:updateFields w:val="true"/>)
    void add_table_of_contents(std::string_view title = "Оглавление",
                               int max_level = 3,
                               const TextStyle& title_style = {.bold = true, .font_size_pt = 16.0, .color_hex = "1F4E79"});

    // Управление принудительным обновлением полей (TOC, PAGE, NUMPAGES) при открытии документа в Word
    void set_update_fields_on_open(bool enable = true) noexcept { m_update_fields_on_open = enable; }
    [[nodiscard]] bool update_fields_on_open() const noexcept { return m_update_fields_on_open; }

    // Метаданные пакета документа (docProps/core.xml и docProps/app.xml) с поддержкой Round-Trip
    void set_properties(const DocumentProperties& props);
    [[nodiscard]] const DocumentProperties& properties() const noexcept { return m_properties; }

    // Управление таблицей стилей (word/styles.xml): глобальный шрифт по умолчанию (<w:docDefaults>) и пользовательские стили
    void set_default_font(std::string_view font_family, double font_size_pt = 11.0, std::string_view color_hex = "");
    [[nodiscard]] TextStyle default_font() const;
    void add_style(const StyleDefinition& style_def);
    [[nodiscard]] bool has_style(std::string_view style_id) const;

    // Сноски (word/footnotes.xml) и концевые сноски (word/endnotes.xml)
    int add_footnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    int add_endnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    [[nodiscard]] std::vector<NoteInfo> footnotes() const;
    [[nodiscard]] std::vector<NoteInfo> endnotes() const;

    // Комментарии рецензирования (word/comments.xml) и санитизация документа (принятие ревизий и удаление комментариев)
    int add_comment(Paragraph target_paragraph,
                    std::string_view text,
                    std::string_view author = "DocxLite",
                    std::string_view initials = "DL",
                    std::string_view date_iso8601 = "2026-11-07T00:00:00Z");
    [[nodiscard]] std::vector<CommentInfo> comments() const;
    void accept_all_revisions_and_strip_comments();

    // Управление цветом фона страницы (Page Background)
    void set_page_color(std::string_view hex_color);
    [[nodiscard]] std::string page_color() const;
    void clear_page_color();

    // Управление границами всей страницы (Page Borders)
    void set_page_borders(const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void clear_page_borders();

    // Управление ориентацией страницы (Portrait = Книжная, Landscape = Альбомная)
    void set_page_orientation(PageOrientation orientation);
    void set_portrait() { set_page_orientation(PageOrientation::Portrait); }
    void set_landscape() { set_page_orientation(PageOrientation::Landscape); }
    [[nodiscard]] PageOrientation page_orientation() const;
    [[nodiscard]] bool is_landscape() const { return page_orientation() == PageOrientation::Landscape; }
    [[nodiscard]] bool is_portrait() const { return page_orientation() == PageOrientation::Portrait; }

    // Управление размером страницы (холста)
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Управление полями страницы (Margins)
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    // Управление многоколоночным макетом (колонки)
    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    // Водяной знак (подложка / Watermark)
    void set_watermark(const WatermarkOptions& options);
    void set_watermark(std::string_view text, std::string_view color_hex = "D9D9D9",
                       WatermarkLayout layout = WatermarkLayout::Diagonal);
    void clear_watermark();
    [[nodiscard]] bool has_watermark() const;

    // Работа с верхними и нижними колонтитулами
    Header header(HeaderFooterType type = HeaderFooterType::Default);
    Footer footer(HeaderFooterType type = HeaderFooterType::Default);
    [[nodiscard]] bool has_header(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    [[nodiscard]] bool has_footer(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    bool remove_header(HeaderFooterType type = HeaderFooterType::Default);
    bool remove_footer(HeaderFooterType type = HeaderFooterType::Default);

    // Особый колонтитул для первой страницы (титульного листа) и четных/нечетных страниц
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
    void set_different_odd_even_pages(bool different = true);
    [[nodiscard]] bool different_odd_even_pages() const noexcept;

    // Быстрое извлечение всего сырого текста документа (включая таблицы)
    [[nodiscard]] std::string get_text() const;

    // Шаблонизатор (Mail Merge): глобальная замена плейсхолдеров во всех контейнерах документа
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);
    std::size_t replace_all(const std::unordered_map<std::string, std::string>& replacements);

    // Табличный Mail Merge: клонирование строк <w:tr>, содержащих блочные теги {{#block_name}} ... {{/block_name}}
    std::size_t merge_table_rows(std::string_view block_name, std::span<const TemplateRowData> rows_data);

    // Комбинированный проход шаблонизатора: сначала клонирует блочные строки таблиц, затем выполняет глобальную замену
    std::size_t render_template(
        const std::unordered_map<std::string, std::string>& global_replacements,
        const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks = {});

    // Работа с абзацами (навигация, позиционная вставка до/после и удаление)
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
    Paragraph insert_paragraph_before(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    Paragraph insert_paragraph_after(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    bool remove_paragraph(const Paragraph& target);

    // Работа с внешними и внутренними гиперссылками и закладками (Bookmarks)
    TextRun add_hyperlink(Paragraph target_paragraph,
                          std::string_view text,
                          std::string_view url,
                          const TextStyle& style = {},
                          std::string_view tooltip = "");
    Paragraph add_hyperlink(std::string_view text,
                            std::string_view url,
                            const TextStyle& style = {},
                            Alignment align = Alignment::Left,
                            std::string_view tooltip = "");

    TextRun add_internal_hyperlink(Paragraph target_paragraph,
                                   std::string_view text,
                                   std::string_view anchor,
                                   const TextStyle& style = {},
                                   std::string_view tooltip = "");
    Paragraph add_internal_hyperlink(std::string_view text,
                                     std::string_view anchor,
                                     const TextStyle& style = {},
                                     Alignment align = Alignment::Left,
                                     std::string_view tooltip = "");

    int add_bookmark(Paragraph target_paragraph, std::string_view bookmark_name);
    [[nodiscard]] std::vector<BookmarkInfo> bookmarks() const;
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Работа с таблицами
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
    bool remove_table(const Table& target);

    // Работа с изображениями (поддерживаются PNG, JPEG, BMP, GIF)
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px);
    Paragraph add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align = Alignment::Center);

    // Вставка картинки из памяти
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, double width_px, double height_px);

    // Извлечение бинарных данных картинки из документа
    [[nodiscard]] std::vector<std::uint8_t> extract_image_data(std::string_view rel_id_or_archive_path) const;

    // Добавление отдельного абзаца с векторной фигурой
    Paragraph add_shape(const ShapeInfo& shape, Alignment align = Alignment::Center);

    // Добавление текстового поля отдельным блоком
    TextBox add_text_box(const TextBoxOptions& options = {}, Alignment align = Alignment::Center);

    // Добавление математического уравнения в отдельный абзац
    Equation add_equation(Alignment align = Alignment::Center);

    // Быстрое добавление символа в новый абзац
    Paragraph add_symbol(Symbol sym, const TextStyle& style = {}, Alignment align = Alignment::Left);

    // Работа с диаграммами и графиками
    bool add_chart(Paragraph target_paragraph, const ChartData& chart);
    Paragraph add_chart(const ChartData& chart, Alignment align = Alignment::Center);
    [[nodiscard]] std::vector<ChartInfo> charts() const;
    [[nodiscard]] ChartData extract_chart_data(std::string_view rel_id_or_archive_path) const;
};

} // namespace docxlite