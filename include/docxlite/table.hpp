#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "docxlite/paragraph.hpp"

namespace docxlite {

class Document;
class Table;

DOCXLITE_SUPPRESS_C4251_PUSH

// Ячейка таблицы <w:tc> (с поддержкой функций Таблиц Pro и вложенных таблиц)
class DOCXLITE_API TableCell {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    TableCell() noexcept = default;
    explicit TableCell(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    TableCell(detail::XmlNodeHandle handle, Document* doc) noexcept;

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
    [[nodiscard]] std::string get_text() const { return text(); }
    // Заменяет содержимое ячейки новым абзацем с текстом (правила записи — см. TextRun::set_text).
    // Текст со встроенным '\0' отклоняется: ячейка не меняется, а document()->last_error_code()
    // получает ErrorCode::InvalidArgument
    void set_text(std::string_view text, const TextStyle& style = {});

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Добавляет абзац в ячейку. Текст со встроенным '\0' — некорректный аргумент: абзац не
    // создаётся, возвращается невалидный Paragraph и ErrorCode::InvalidArgument
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    // Вложенные таблицы внутри ячейки (<w:tbl> с сохранением обязательного замыкающего <w:p>)
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);

    // Горизонтальное объединение ячеек (<w:gridSpan w:val="..."/>)
    void set_grid_span(int span);
    [[nodiscard]] int grid_span() const noexcept;
    [[nodiscard]] int get_grid_span() const noexcept { return grid_span(); }

    // Вертикальное объединение ячеек (<w:vMerge/>)
    void set_vertical_merge(VerticalMergeType type);
    [[nodiscard]] VerticalMergeType vertical_merge() const noexcept;
    [[nodiscard]] VerticalMergeType get_vertical_merge() const noexcept { return vertical_merge(); }

    // Фоновая заливка ячейки (<w:shd w:val="clear" w:color="auto" w:fill="..."/>)
    void set_background_color(std::string_view hex_color, ThemeColor theme = ThemeColor::None);
    [[nodiscard]] std::string background_color() const;
    [[nodiscard]] std::string get_background_color() const { return background_color(); }

    // Вертикальное выравнивание текста внутри ячейки (<w:vAlign w:val="..."/>)
    void set_vertical_alignment(CellVerticalAlign align);
    [[nodiscard]] CellVerticalAlign vertical_alignment() const noexcept;
    [[nodiscard]] CellVerticalAlign get_vertical_alignment() const noexcept { return vertical_alignment(); }

    // Индивидуальные границы ячейки (<w:tcBorders>)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Внутренние отступы ячейки (<w:tcMar>)
    void set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins margins() const noexcept;
    [[nodiscard]] CellMargins get_margins() const noexcept { return margins(); }

    // Запрет переноса слов внутри ячейки (<w:noWrap/>)
    void set_no_wrap(bool no_wrap = true);
    [[nodiscard]] bool no_wrap() const noexcept;

    // Ширина ячейки (<w:tcW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] double get_width() const noexcept { return width(); }
    [[nodiscard]] TableWidthType width_type() const noexcept;
    [[nodiscard]] TableWidthType get_width_type() const noexcept { return width_type(); }
};

// Строка таблицы <w:tr> (с поддержкой функций Таблиц Pro)
class DOCXLITE_API TableRow {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    TableRow() noexcept = default;
    explicit TableRow(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    TableRow(detail::XmlNodeHandle handle, Document* doc) noexcept;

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

    [[nodiscard]] std::vector<TableCell> cells() const;
    TableCell add_cell(std::string_view text = "", const TextStyle& style = {});

    // Повторять строку как заголовок таблицы на каждой новой странице (<w:tblHeader/>)
    void set_header(bool is_header = true);
    [[nodiscard]] bool is_header() const noexcept;

    // Запретить разрыв строки таблицы при переходе на следующую страницу (<w:cantSplit/>)
    void set_cant_split(bool cant_split = true);
    [[nodiscard]] bool cant_split() const noexcept;

    // Высота строки таблицы (<w:trHeight w:val="..." w:hRule="..."/>)
    void set_height(double height_pt, RowHeightRule rule = RowHeightRule::AtLeast);
    [[nodiscard]] double height() const noexcept;
    [[nodiscard]] double get_height() const noexcept { return height(); }
    [[nodiscard]] RowHeightRule height_rule() const noexcept;
};

// Таблица документа <w:tbl> (с поддержкой <w:tblGrid> и функций Таблиц Pro)
class DOCXLITE_API Table {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // Эпоха DOM при создании (см. DocumentAnchor::dom_epoch)

public:
    Table() noexcept = default;
    explicit Table(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    Table(detail::XmlNodeHandle handle, Document* doc) noexcept;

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

    [[nodiscard]] std::vector<TableRow> rows() const;
    TableRow add_row();

    // Динамическая вставка и удаление строк с автоматическим пересчетом вертикальных слияний <w:vMerge> и <w:gridSpan>.
    // insert_row() при отсутствии <w:tblGrid> создаёт его по числу логических колонок таблицы (как add_cell());
    // index >= row_count() (включая SIZE_MAX) добавляет строку в конец таблицы.
    // remove_row() для единственной строки таблицы заменяет её пустой: по CT_Tbl таблица обязана
    // содержать хотя бы одну <w:tr>, поэтому row_count() никогда не становится нулём; при
    // index >= row_count() строка не удаляется, возвращается false и устанавливается ErrorCode::InvalidTableCoordinates
    TableRow insert_row(size_t index);
    bool remove_row(size_t index);

    // Именованный стиль таблицы из word/styles.xml (<w:tblStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Число строк и логических колонок (с учётом w:gridSpan) таблицы
    [[nodiscard]] size_t row_count() const noexcept;
    [[nodiscard]] size_t column_count() const noexcept;
    // Ячейка, покрывающая логическую колонку col_idx (с учётом w:gridSpan) строки row_idx. При выходе
    // row_idx или col_idx за пределы таблицы возвращается невалидная ячейка и устанавливается
    // ErrorCode::InvalidTableCoordinates. Список строк и индекс ячеек кэшируются в Document:
    // последовательное заполнение и серийные insert_row()/remove_row() выполняются за O(1)
    // амортизированно на вызов
    [[nodiscard]] TableCell cell(size_t row_idx, size_t col_idx) const;

    // Управление сеткой колонок <w:tblGrid><w:gridCol w:w="..."/></w:tblGrid> и шириной ячеек.
    // Если widths_pt короче числа логических колонок таблицы, остальные <w:gridCol> сохраняют
    // прежнюю ширину (число колонок сетки не уменьшается)
    void set_column_widths(const std::vector<double>& widths_pt);
    [[nodiscard]] std::vector<double> column_widths() const;
    [[nodiscard]] std::vector<double> get_column_widths() const { return column_widths(); }

    // Общая ширина таблицы (<w:tblW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] double get_width() const noexcept { return width(); }
    [[nodiscard]] TableWidthType width_type() const noexcept;

    // Горизонтальное выравнивание таблицы на странице (<w:jc>)
    void set_alignment(Alignment align);
    [[nodiscard]] Alignment alignment() const noexcept;
    [[nodiscard]] Alignment get_alignment() const noexcept { return alignment(); }

    // Отступ таблицы от левого поля страницы (<w:tblInd>)
    void set_indent(double indent_pt);
    [[nodiscard]] double indent() const noexcept;

    // Внутренние отступы всех ячеек таблицы по умолчанию (<w:tblCellMar>)
    void set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_default_cell_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins default_cell_margins() const noexcept;

    // Управление границами таблицы (<w:tblBorders>)
    void set_borders(const Border& border);
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Высокоуровневое объединение ячеек по горизонтали, вертикали и прямоугольному диапазону.
    // merge_cells_vertical() объединяет только ячейки, которые во всех строках начинаются с одной
    // логической колонки и имеют одинаковый gridSpan; merge_range() дополнительно требует, чтобы
    // обе границы диапазона совпадали с границами ячеек в каждой строке. При нарушении возвращается
    // false и устанавливается ErrorCode::InvalidTableCoordinates, таблица не изменяется; исключения
    // не бросаются и при выходе диапазона за пределы таблицы (например, count = SIZE_MAX).
    // При горизонтальном слиянии ячейки, входившей в вертикальное слияние, первая ячейка строкей
    // ниже в тех же колонках переводится из Continue в Restart — осиротевших <w:vMerge/> не остаётся
    bool merge_cells_horizontal(size_t row, size_t start_col, size_t span);
    bool merge_cells_vertical(size_t col, size_t start_row, size_t count);
    bool merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col);
};

DOCXLITE_SUPPRESS_C4251_POP

} // namespace docxlite