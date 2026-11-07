#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include "pugixml.hpp"
#include "docxlite/types.hpp"
#include "docxlite/paragraph.hpp"

namespace docxlite {

// Ячейка таблицы <w:tc> (с поддержкой функций Таблиц Pro)
class TableCell {
    pugi::xml_node m_node;

public:
    TableCell() noexcept = default;
    explicit TableCell(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;
    void set_text(std::string_view text, const TextStyle& style = {});

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    // Горизонтальное объединение ячеек (<w:gridSpan w:val="..."/>)
    void set_grid_span(int span);
    [[nodiscard]] int grid_span() const noexcept;

    // Вертикальное объединение ячеек (<w:vMerge/>)
    void set_vertical_merge(VerticalMergeType type);
    [[nodiscard]] VerticalMergeType vertical_merge() const noexcept;

    // Фоновая заливка ячейки (<w:shd w:val="clear" w:color="auto" w:fill="..."/>)
    void set_background_color(std::string_view hex_color, ThemeColor theme = ThemeColor::None);
    [[nodiscard]] std::string background_color() const;

    // Вертикальное выравнивание текста внутри ячейки (<w:vAlign w:val="..."/>)
    void set_vertical_alignment(CellVerticalAlign align);
    [[nodiscard]] CellVerticalAlign vertical_alignment() const noexcept;

    // Индивидуальные границы ячейки (<w:tcBorders>)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Внутренние отступы ячейки (<w:tcMar>)
    void set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins margins() const noexcept;

    // Запрет переноса слов внутри ячейки (<w:noWrap/>)
    void set_no_wrap(bool no_wrap = true);
    [[nodiscard]] bool no_wrap() const noexcept;

    // Ширина ячейки (<w:tcW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] TableWidthType width_type() const noexcept;
};

// Строка таблицы <w:tr> (с поддержкой функций Таблиц Pro)
class TableRow {
    pugi::xml_node m_node;

public:
    TableRow() noexcept = default;
    explicit TableRow(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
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
    [[nodiscard]] RowHeightRule height_rule() const noexcept;
};

// Таблица документа <w:tbl> (с поддержкой <w:tblGrid> и функций Таблиц Pro)
class Table {
    pugi::xml_node m_node;

public:
    Table() noexcept = default;
    explicit Table(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::vector<TableRow> rows() const;
    TableRow add_row();

    [[nodiscard]] size_t row_count() const noexcept;
    [[nodiscard]] size_t column_count() const noexcept;
    [[nodiscard]] TableCell cell(size_t row_idx, size_t col_idx) const;

    // Управление сеткой колонок <w:tblGrid><w:gridCol w:w="..."/></w:tblGrid> и шириной ячеек
    void set_column_widths(const std::vector<double>& widths_pt);
    [[nodiscard]] std::vector<double> column_widths() const;

    // Общая ширина таблицы (<w:tblW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] TableWidthType width_type() const noexcept;

    // Горизонтальное выравнивание таблицы на странице (<w:jc>)
    void set_alignment(Alignment align);
    [[nodiscard]] Alignment alignment() const noexcept;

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

    // Высокоуровневое объединение ячеек по горизонтали, вертикали и прямоугольному диапазону
    void merge_cells_horizontal(size_t row, size_t start_col, size_t span);
    void merge_cells_vertical(size_t col, size_t start_row, size_t count);
    void merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col);
};

} // namespace docxlite