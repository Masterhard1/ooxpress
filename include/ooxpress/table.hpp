#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"
#include "ooxpress/paragraph.hpp"

namespace ooxpress {

class Document;
class Table;

OOXPRESS_SUPPRESS_C4251_PUSH

// Table cell <w:tc> (with Tables Pro features and nested tables support)
class OOXPRESS_API TableCell {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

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

    // Concatenated text of all paragraphs of the cell. A '\n' is appended after every paragraph
    // (including the last one), so an empty cell returns "\n" and a one-paragraph cell "A" returns "A\n"
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }
    // Replaces the cell contents with a new paragraph containing the text (write rules — see TextRun::set_text).
    // Text with an embedded '\0' is rejected: the cell is not modified, and document()->last_error_code()
    // receives ErrorCode::InvalidArgument
    void set_text(std::string_view text, const TextStyle& style = {});

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Appends a paragraph to the cell. Text with an embedded '\0' is an invalid argument: no paragraph
    // is created, an invalid Paragraph is returned and ErrorCode::InvalidArgument is set
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    // Nested tables inside the cell (<w:tbl> preserving the mandatory trailing <w:p>)
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);

    // Low-level horizontal cell merge: writes only <w:gridSpan w:val="..."/> of this cell
    // (clamped to 1..1024; span <= 1 removes the attribute). It does NOT extend <w:tblGrid> and
    // does NOT pad the other rows — keep the grid consistent yourself (to widen a table use
    // TableRow::add_cell(), which synchronizes the grid automatically). A span exceeding the
    // table width is accepted by Word but leaves the grid sums inconsistent for strict validators
    void set_grid_span(int span);
    [[nodiscard]] int grid_span() const noexcept;
    [[nodiscard]] int get_grid_span() const noexcept { return grid_span(); }

    // Vertical cell merge (<w:vMerge/>)
    void set_vertical_merge(VerticalMergeType type);
    [[nodiscard]] VerticalMergeType vertical_merge() const noexcept;
    [[nodiscard]] VerticalMergeType get_vertical_merge() const noexcept { return vertical_merge(); }

    // Cell background fill (<w:shd w:val="clear" w:color="auto" w:fill="..."/>)
    void set_background_color(std::string_view hex_color, ThemeColor theme = ThemeColor::None);
    [[nodiscard]] std::string background_color() const;
    [[nodiscard]] std::string get_background_color() const { return background_color(); }

    // Vertical text alignment inside the cell (<w:vAlign w:val="..."/>)
    void set_vertical_alignment(CellVerticalAlign align);
    [[nodiscard]] CellVerticalAlign vertical_alignment() const noexcept;
    [[nodiscard]] CellVerticalAlign get_vertical_alignment() const noexcept { return vertical_alignment(); }

    // Individual cell borders (<w:tcBorders>)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Cell margins (padding) (<w:tcMar>)
    void set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins margins() const noexcept;
    [[nodiscard]] CellMargins get_margins() const noexcept { return margins(); }

    // Disable word wrapping inside the cell (<w:noWrap/>)
    void set_no_wrap(bool no_wrap = true);
    [[nodiscard]] bool no_wrap() const noexcept;

    // Cell width (<w:tcW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] double get_width() const noexcept { return width(); }
    [[nodiscard]] TableWidthType width_type() const noexcept;
    [[nodiscard]] TableWidthType get_width_type() const noexcept { return width_type(); }
};

// Table row <w:tr> (with Tables Pro features support)
class OOXPRESS_API TableRow {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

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
    // Appends a cell to this row and keeps the table grid consistent: the parent table's
    // <w:tblGrid> is extended and all other rows are padded with empty cells up to the new logical
    // column count (taking w:gridSpan into account), so every row has the same logical width
    TableCell add_cell(std::string_view text = "", const TextStyle& style = {});

    // Repeat the row as a table header on every new page (<w:tblHeader/>)
    void set_header(bool is_header = true);
    [[nodiscard]] bool is_header() const noexcept;

    // Prevent the table row from breaking across pages (<w:cantSplit/>)
    void set_cant_split(bool cant_split = true);
    [[nodiscard]] bool cant_split() const noexcept;

    // Table row height (<w:trHeight w:val="..." w:hRule="..."/>)
    void set_height(double height_pt, RowHeightRule rule = RowHeightRule::AtLeast);
    [[nodiscard]] double height() const noexcept;
    [[nodiscard]] double get_height() const noexcept { return height(); }
    [[nodiscard]] RowHeightRule height_rule() const noexcept;
};

// Document table <w:tbl> (with <w:tblGrid> and Tables Pro features support)
class OOXPRESS_API Table {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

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

    // Dynamic insertion and removal of rows with automatic recalculation of vertical merges <w:vMerge> and <w:gridSpan>.
    // insert_row() creates <w:tblGrid> if it is missing, based on the number of logical table columns (like add_cell());
    // index >= row_count() (including SIZE_MAX) appends the row to the end of the table.
    // remove_row() replaces the only row of the table with an empty one: per CT_Tbl the table must
    // contain at least one <w:tr>, so row_count() never becomes zero; when
    // index >= row_count() the row is not removed, false is returned and ErrorCode::InvalidTableCoordinates is set
    TableRow insert_row(size_t index);
    bool remove_row(size_t index);

    // Named table style from word/styles.xml (<w:tblStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Table semantics for accessibility: marks the first header_rows rows as header rows
    // (<w:trPr><w:tblHeader/>) and sets <w:tblLook w:firstRow="1"/> (firstRow="0" and no header rows
    // when header_rows == 0). header_rows is clamped to row_count(). header_row_count() returns
    // the number of leading rows carrying w:tblHeader
    void set_header_row(std::size_t header_rows = 1);
    [[nodiscard]] std::size_t header_row_count() const noexcept;

    // Accessible table name and description: <w:tblPr><w:tblCaption w:val="..."/> and
    // <w:tblPr><w:tblDescription w:val="..."/>. Empty strings remove the corresponding attribute
    void set_alt_text(std::string_view caption, std::string_view description = {});
    [[nodiscard]] std::string caption() const;
    [[nodiscard]] std::string description() const;

    // Number of rows and logical columns (taking w:gridSpan into account) of the table
    [[nodiscard]] size_t row_count() const noexcept;
    [[nodiscard]] size_t column_count() const noexcept;
    // Cell covering logical column col_idx (taking w:gridSpan into account) of row row_idx. When
    // row_idx or col_idx is out of table bounds, an invalid cell is returned and
    // ErrorCode::InvalidTableCoordinates is set. The row list and cell index are cached in Document:
    // sequential filling and serial insert_row()/remove_row() run in amortized O(1)
    // per call
    [[nodiscard]] TableCell cell(size_t row_idx, size_t col_idx) const;

    // Controls the column grid <w:tblGrid><w:gridCol w:w="..."/></w:tblGrid> and cell widths.
    // If widths_pt is shorter than the number of logical table columns, the remaining <w:gridCol> keep
    // their previous width (the grid column count is not reduced)
    void set_column_widths(const std::vector<double>& widths_pt);
    [[nodiscard]] std::vector<double> column_widths() const;
    [[nodiscard]] std::vector<double> get_column_widths() const { return column_widths(); }

    // Total table width (<w:tblW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] double get_width() const noexcept { return width(); }
    [[nodiscard]] TableWidthType width_type() const noexcept;

    // Horizontal table alignment on the page (<w:jc>)
    void set_alignment(Alignment align);
    [[nodiscard]] Alignment alignment() const noexcept;
    [[nodiscard]] Alignment get_alignment() const noexcept { return alignment(); }

    // Table indent from the left page margin (<w:tblInd>)
    void set_indent(double indent_pt);
    [[nodiscard]] double indent() const noexcept;

    // Default margins (padding) for all table cells (<w:tblCellMar>)
    void set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_default_cell_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins default_cell_margins() const noexcept;

    // Table borders control (<w:tblBorders>)
    void set_borders(const Border& border);
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // High-level cell merging horizontally, vertically, and over a rectangular range.
    // merge_cells_vertical() merges only cells that start at the same logical column
    // in every row and have the same gridSpan; merge_range() additionally requires that
    // both range boundaries coincide with cell boundaries in every row. On violation it returns
    // false and sets ErrorCode::InvalidTableCoordinates, the table is not modified; no exceptions
    // are thrown even when the range is out of table bounds (e.g. count = SIZE_MAX).
    // On a horizontal merge, if a cell was part of a vertical merge, the first cell of the rows
    // below in the same columns is switched from Continue to Restart — no orphaned <w:vMerge/> remain
    bool merge_cells_horizontal(size_t row, size_t start_col, size_t span);
    bool merge_cells_vertical(size_t col, size_t start_row, size_t count);
    bool merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col);
};

OOXPRESS_SUPPRESS_C4251_POP

} // namespace ooxpress