#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "docxlite/text_run.hpp"
#include "docxlite/objects.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"
#include "docxlite/header_footer.hpp"

namespace docxlite {

using TemplateRowData = std::unordered_map<std::string, std::string>;

// Стиль заголовка оглавления по умолчанию для add_table_of_contents:
// полужирный, 16 pt, фирменный синий Office. Отдельная функция вместо designated initializer
// в аргументе по умолчанию — clang-cl с -Werror требует явной инициализации всех полей
[[nodiscard]] inline TextStyle default_toc_title_style() {
    TextStyle style;
    style.bold = true;
    style.font_size_pt = 16.0;
    style.color_hex = "1F4E79";
    return style;
}

class Document;

namespace detail {
// Внутренний мост к кэшу структуры таблиц в Document::Impl (объявление для friend-доступа;
// не часть публичного API)
class TableStructureCache;
TableStructureCache* table_structure_cache(Document* doc) noexcept;
void invalidate_table_structure_cache(Document* doc) noexcept;
} // namespace detail

DOCXLITE_SUPPRESS_C4251_PUSH

// Полноценный раздел документа (ECMA-376 §17.6 / §17.10), инкапсулирующий <w:sectPr>
// с собственными колонтитулами, полями, ориентацией, размером страницы и колонками
class DOCXLITE_API Section {
    detail::XmlNodeHandle m_sect_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    Section() noexcept = default;
    explicit Section(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_sect_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    Section(detail::XmlNodeHandle handle, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_sect_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_sect_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_sect_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_sect_handle.internal_ptr, m_dom_epoch));
    }
    explicit operator bool() const noexcept { return is_valid(); }

    void set_page_orientation(PageOrientation orientation);
    [[nodiscard]] PageOrientation page_orientation() const;
    [[nodiscard]] bool is_landscape() const { return page_orientation() == PageOrientation::Landscape; }
    [[nodiscard]] bool is_portrait() const { return page_orientation() == PageOrientation::Portrait; }

    // Размер страницы (<w:pgSz>). Стороны клампятся в [1 .. 100000] pt: отрицательные, NaN и
    // запредельные значения не попадают в XML (Word считает такой файл повреждённым); page_size()
    // возвращает записанные значения. Для PageSizePreset::Custom размер не меняется
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Поля страницы (<w:pgMar>): верхнее, нижнее, левое, правое, отступы колонтитулов и переплёт
    // (gutter). Значения клампятся в [0 .. 100000] pt (нулевые поля допустимы); page_margins()
    // возвращает записанные значения. Для PageMarginPreset::Custom поля не меняются
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    void set_page_borders(const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void clear_page_borders();

    Header header(HeaderFooterType type = HeaderFooterType::Default);
    Footer footer(HeaderFooterType type = HeaderFooterType::Default);
    [[nodiscard]] bool has_header(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    [[nodiscard]] bool has_footer(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    bool remove_header(HeaderFooterType type = HeaderFooterType::Default);
    bool remove_footer(HeaderFooterType type = HeaderFooterType::Default);

    // Отдельный колонтитул первой страницы раздела (<w:titlePg/>). different_first_page() учитывает
    // явное отключение w:val="0"/"false"/"off"; set_different_first_page(true) снимает такой атрибут
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
};

// Главный класс документа .docx, реализующий идиому PIMPL для полной изоляции pugixml и miniz
class DOCXLITE_API Document {
    friend class Section;
    // Доступ к кэшу структуры таблиц (см. src/detail/table_cache.hpp): Table::cell/insert_row/remove_row
    // и сброс кэша при мутациях DOM вне этих методов
    friend detail::TableStructureCache* detail::table_structure_cache(Document*) noexcept;
    friend void detail::invalidate_table_structure_cache(Document*) noexcept;
    struct Impl;
    std::unique_ptr<Impl> m_impl;

public:
    Document();
    ~Document();

    Document(Document&&) noexcept;
    Document& operator=(Document&&) noexcept;
    // Перемещённый (moved-from) Document находится в безопасном пустом состоянии (m_impl == nullptr):
    // все публичные методы проверяют наличие реализации и не приводят к крашу/UB — геттеры возвращают
    // пустые значения или значения по умолчанию, модифицирующие операции и open*/save* возвращают
    // false / невалидный дескриптор / -1, а last_error_code() возвращает ErrorCode::InvalidArgument.
    // Перемещённый объект можно безопасно разрушать или переинициализировать через move-присваивание

    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    // Стабильный ref-counted якорь владельца Document (переживает std::move,
    // автоматически обнуляется при переоткрытии документа и при вызове ~Document())
    [[nodiscard]] detail::DocumentAnchor self_anchor() const noexcept;

    // Генераторы уникальных идентификаторов для графических объектов, закладок, сносок и комментариев
    [[nodiscard]] std::size_t next_docpr_id() noexcept;
    [[nodiscard]] int next_bookmark_id() noexcept;
    [[nodiscard]] int next_footnote_id() noexcept;
    [[nodiscard]] int next_endnote_id() noexcept;
    [[nodiscard]] int next_comment_id() noexcept;

    // Списки (word/numbering.xml): гарантирует существование определения списка нужного типа
    // и возвращает numId для w:numPr. Использует уже имеющееся определение подходящего типа
    // в открытом документе, а при его отсутствии добавляет новое в word/numbering.xml
    // (оно сохраняется вместе с документом). Paragraph::set_list() вызывает этот метод сам.
    [[nodiscard]] int ensure_list_definition(ListType type);
    // Определяет по word/numbering.xml, является ли numId нумерованным списком (false — маркированный
    // или неизвестный numId). В документе без numbering.xml действует соглашение DocxLite: 1 — bullet, 2 — decimal
    [[nodiscard]] bool list_numid_is_numbered(int num_id) const;

    // Управление лимитами безопасности парсера (защита от ZIP-бомб и переполнения памяти)
    void set_security_limits(const SecurityLimits& limits) noexcept;
    [[nodiscard]] const SecurityLimits& security_limits() const noexcept;

    // Управление форматированием сериализуемого XML (по умолчанию false — компактный формат без лишних отступов)
    void set_pretty_print_xml(bool enable) noexcept;
    [[nodiscard]] bool pretty_print_xml() const noexcept;

    // Запись ошибки из дочерних компонентов (например, Table при выходе за границы сетки)
    void report_error(ErrorCode code, std::string_view msg) const;

    // Получение описания последней ошибки при открытии или сохранении (потокобезопасно)
    [[nodiscard]] std::string last_error() const;
    [[nodiscard]] ErrorCode last_error_code() const noexcept;
    [[nodiscard]] ErrorInfo last_error_info() const;

    // Открывает существующий .docx с диска, из буфера в памяти или создает пустой документ
    bool open(const std::filesystem::path& file_path);
    bool open_from_memory(std::span<const std::byte> buffer);
    bool open_from_memory(std::span<const std::uint8_t> buffer);
    bool open_from_memory(std::vector<std::byte>&& buffer);
    void create_empty();

    // Сохраняет документ в файл на диске или напрямую в буфер оперативной памяти.
    // Не-const: перед записью обновляет оглавление и очищает неиспользуемые ресурсы без const_cast/Data Race.
    bool save(const std::filesystem::path& file_path = {});
    bool save_to_memory(std::vector<std::byte>& out_buffer);
    bool save_to_memory(std::vector<std::uint8_t>& out_buffer);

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

    // Работа с разделами документа (ECMA-376 Multi-Section)
    [[nodiscard]] std::vector<Section> sections();
    [[nodiscard]] std::vector<Section> sections() const;
    [[nodiscard]] std::size_t section_count() const noexcept;
    [[nodiscard]] Section section(std::size_t index);
    [[nodiscard]] Section last_section();
    [[nodiscard]] Section last_section() const;

    // Генерация встроенной титульной страницы с выбором стиля
    void add_cover_page(const CoverPageData& data);

    // Автоматическое оглавление (TOC \o "1-N" \h \z \u; автоматически включает <w:updateFields w:val="true"/>)
    void add_table_of_contents(std::string_view title = "Оглавление",
                               int max_level = 3,
                               const TextStyle& title_style = default_toc_title_style());

    // Явная пересборка кэшированных записей оглавления по текущим заголовкам документа
    // (вызывается автоматически при save() / save_to_memory()). Номера страниц учитывают разрывы
    // разделов по их типу (Continuous не начинает новую страницу); для гиперссылки используется
    // закладка _Toc* заголовка, а не служебная _GoBack. Если заголовков нет, устаревшие записи
    // заменяются заглушкой, а поле TOC остается доступным для пересчета в Word.
    // Ограничения: заголовки распознаются только среди ПРЯМЫХ детей <w:body> (заголовки внутри
    // таблиц, текстовых полей и SDT не участвуют); закладка _Toc* ищется среди прямых детей
    // абзаца-заголовка; номера страниц аппроксимируются разрывами страниц/разделов — реальную
    // разбивку знает только Word при пересчёте поля
    void refresh_table_of_contents();

    // Управление принудительным обновлением полей (TOC, PAGE, NUMPAGES) при открытии документа в Word.
    // add_table_of_contents() включает флаг автоматически; для документа без TOC флаг по умолчанию выключен
    void set_update_fields_on_open(bool enable = true) noexcept;
    [[nodiscard]] bool update_fields_on_open() const noexcept;

    // Метаданные пакета документа (docProps/core.xml и docProps/app.xml) с поддержкой Round-Trip:
    // после open() отсутствующие в файле поля (title, author, company и т.д.) пусты, а не заполнены
    // значениями по умолчанию; при сохранении связи на docProps добавляются в _rels/.rels, если их не было.
    // Структура называется DocProperties (прежнее имя DocumentProperties удалено из-за конфликта
    // с одноимённым макросом winspool.h / windows.h)
    void set_properties(const DocProperties& props);
    [[nodiscard]] const DocProperties& properties() const noexcept;

    // Управление таблицей стилей (word/styles.xml): глобальный шрифт по умолчанию (<w:docDefaults>) и пользовательские стили
    void set_default_font(std::string_view font_family, double font_size_pt = 11.0, std::string_view color_hex = "");
    [[nodiscard]] TextStyle default_font() const;
    void add_style(const StyleDefinition& style_def);
    [[nodiscard]] bool has_style(std::string_view style_id) const;

    // Сноски (word/footnotes.xml) и концевые сноски (word/endnotes.xml).
    // target_paragraph — любой абзац ЭТОГО документа, включая абзацы внутри ячеек таблиц,
    // текстовых полей и колонтитулов: ссылка добавляется в сам абзац, а текст сноски — в
    // word/footnotes.xml / word/endnotes.xml (части уровня документа). Возвращает id сноски,
    // который доступен затем через footnotes()/endnotes(). Для невалидного абзаца возвращает -1
    int add_footnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    int add_endnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    [[nodiscard]] std::vector<NoteInfo> footnotes() const;
    [[nodiscard]] std::vector<NoteInfo> endnotes() const;

    // Комментарии рецензирования (word/comments.xml). Контракт абзаца-якоря — как у add_footnote:
    // любой абзац этого документа, в том числе в таблицах, текстовых полях и колонтитулах.
    // Для невалидного абзаца возвращает -1
    int add_comment(Paragraph target_paragraph,
                    std::string_view text,
                    std::string_view author = "DocxLite",
                    std::string_view initials = "DL",
                    std::string_view date_iso8601 = "");
    [[nodiscard]] std::vector<CommentInfo> comments() const;
    // Принимает все правки (<w:ins> сохраняется, <w:del> удаляется) и полностью удаляет комментарии
    // (word/comments.xml, связи и ссылки на них). Обходятся тело документа, колонтитулы,
    // сноски и концевые сноски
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

    // Управление размером страницы (холста) последнего раздела. Стороны клампятся в [1 .. 100000] pt
    // (отрицательные, NaN и запредельные значения не попадают в XML) — см. Section::set_page_size
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Управление полями страницы (Margins) последнего раздела. Значения клампятся в [0 .. 100000] pt
    // (нулевые поля допустимы) — см. Section::set_page_margins
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    // Управление многоколоночным макетом (колонки). При equal_width = false атрибут
    // w:equalWidth снимается; columns() корректно читает ST_OnOff ("1"/"true"/"on", "0"/"false"/"off")
    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    // Водяной знак (подложка / Watermark). set_watermark() сначала снимает знак со всех разделов,
    // затем ставит его в колонтитулы КАЖДОГО раздела (Default, а при наличии — FirstPage и EvenPages)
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

    // Особый колонтитул для первой страницы (титульного листа) и четных/нечетных страниц.
    // different_first_page() учитывает явное отключение w:val="0"/"false"/"off"
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
    void set_different_odd_even_pages(bool different = true);
    [[nodiscard]] bool different_odd_even_pages() const noexcept;

    // Быстрое извлечение всего сырого текста документа (включая таблицы, вложенные таблицы, SDT и текстовые поля)
    [[nodiscard]] std::string get_text() const;

    // Шаблонизатор (Mail Merge): глобальная замена плейсхолдеров во всех контейнерах документа
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);
    std::size_t replace_all(const std::unordered_map<std::string, std::string>& replacements);

    // Табличный Mail Merge: клонирование строк <w:tr>, содержащих блочные теги {{#block_name}} ... {{/block_name}}
    std::size_t merge_table_rows(std::string_view block_name, std::span<const TemplateRowData> rows_data);

    // Комбинированный проход шаблонизатора: сначала клонирует блочные строки таблиц, затем выполняет глобальную замену.
    // В клонированных строках: перегенерируются wp:docPr/@id, pic:cNvPr/@id и пары w:bookmarkStart/End
    // (Word считает дубликаты ID повреждением); подставляются данные строки и в текст абзацев,
    // и в DrawingML/VML (a:t, v:textpath); ключи {{key}} и fallback-виды $key / %key / @key
    // обрабатываются независимо друг от друга. Глобальная замена клонированные строки не затрагивает
    // (защита от Second-Order Template Injection).
    std::size_t render_template(
        const std::unordered_map<std::string, std::string>& global_replacements,
        const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks = {});

    // Работа с абзацами (навигация, позиционная вставка до/после и удаление)
    [[nodiscard]] std::vector<Paragraph> paragraphs();
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Добавляет абзац в конец тела (перед завершающей <w:sectPr>). Текст со встроенным '\0' —
    // некорректный аргумент: абзац не создаётся, возвращается невалидный Paragraph и
    // ErrorCode::InvalidArgument. Правила записи текста — см. TextRun::set_text
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
    // target обязан быть прямым потомком <w:body> текущего документа. Для абзаца из таблицы,
    // колонтитула или TextBox возвращается невалидный Paragraph и устанавливается ErrorCode::InvalidArgument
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

    // Работа с таблицами (допустимы 1 <= cols <= 63, 1 <= rows <= 100 000, rows * cols <= 1 000 000
    // и совместимость минимального XML-скелета с SecurityLimits::max_single_part_bytes;
    // при нарушении возвращает невалидную таблицу и фиксирует InvalidArgument)
    [[nodiscard]] std::vector<Table> tables();
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
    bool remove_table(const Table& target);

    // Работа с изображениями (поддерживаются PNG, JPEG, BMP, GIF и др.)
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px);
    // Вставляет изображение в новый абзац. При ошибке чтения/пустом файле (ErrorCode::MediaReadFailed и др.)
    // созданный абзац удаляется из документа и возвращается невалидный Paragraph; код ошибки доступен через last_error_code()
    Paragraph add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align = Alignment::Center);

    // Вставка картинки из памяти
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, double width_px, double height_px);

    // Извлечение бинарных данных картинки из документа по archive_path ("word/media/image1.png"),
    // target_in_word ("media/image1.png") или rel_id ("rId5"). rel_id уникален только внутри своей
    // части OPC: при совпадении (например, "rId1" в document.xml.rels и в footnotes.xml.rels)
    // приоритет у связи word/document.xml. Не найдено — пустой вектор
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

DOCXLITE_SUPPRESS_C4251_POP

} // namespace docxlite