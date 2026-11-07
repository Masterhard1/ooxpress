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

using TemplateRowData = std::unordered_map<std::string, std::string>;

// C++20 Concept для проверки строковых типов в шаблонизаторе
template <typename T>
concept StringLike = std::convertible_to<T, std::string_view>;

class Document {
    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    std::filesystem::path m_source_path;
    mutable ErrorInfo m_last_error_info;

    // Сохраненные DOM-деревья служебных пакетов OPC для предотвращения потери связей при редактировании
    pugi::xml_document m_rels_doc;
    bool m_has_rels_doc = false;

    pugi::xml_document m_content_types_doc;
    bool m_has_content_types_doc = false;

    pugi::xml_document m_settings_doc;
    bool m_has_settings_doc = false;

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
    bool m_different_odd_even = false;

    void ensure_namespaces();
    void set_error(ErrorCode code, std::string_view msg, std::string_view target = "", int sys_code = 0) const;

public:
    Document() = default;

    // Генератор уникальных идентификаторов для графических объектов и закладок
    [[nodiscard]] std::size_t next_docpr_id() noexcept { return ++m_next_docpr_id; }
    [[nodiscard]] int next_bookmark_id() noexcept { return ++m_next_bookmark_id; }

    // Получение описания последней ошибки при открытии или сохранении
    [[nodiscard]] std::string last_error() const noexcept { return m_last_error_info.message; }
    [[nodiscard]] ErrorCode last_error_code() const noexcept { return m_last_error_info.code; }
    [[nodiscard]] const ErrorInfo& last_error_info() const noexcept { return m_last_error_info; }

    // Открывает существующий .docx или создает базовую структуру нового документа в памяти
    bool open(const std::filesystem::path& file_path);
    void create_empty();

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

    // Сохраняет документ в файл (перепаковывает архив)
    bool save(const std::filesystem::path& file_path = {}) const;

    // Быстрое извлечение всего сырого текста документа (включая таблицы)
    [[nodiscard]] std::string get_text() const;

    // Шаблонизатор (Mail Merge): глобальная замена плейсхолдеров во всех контейнерах документа
    // (тело документа, таблицы, вложенные таблицы, колонтитулы, TextBox <wps:txbx>, VML-фигуры и подписи)
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);
    std::size_t replace_all(const std::unordered_map<std::string, std::string>& replacements);

    // Табличный Mail Merge: клонирование строк <w:tr>, содержащих блочные теги {{#block_name}} ... {{/block_name}},
    // по числу элементов в rows_data с сохранением геометрии <w:tcPr>, <w:trPr> и границ ячеек
    std::size_t merge_table_rows(std::string_view block_name, std::span<const TemplateRowData> rows_data);

    // Комбинированный проход шаблонизатора: сначала клонирует блочные строки таблиц, затем выполняет глобальную замену
    std::size_t render_template(
        const std::unordered_map<std::string, std::string>& global_replacements,
        const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks = {});

    // Работа с абзацами
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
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