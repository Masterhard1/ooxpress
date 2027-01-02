#include "ooxpress/table.hpp"
#include "ooxpress/document.hpp"
#include "detail/xml_utils.hpp"
#include "detail/table_cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <limits>
#include <mutex>
#include "detail/shared_mutex.hpp"
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

struct LogicalCellInfo {
    TableCell cell;
    size_t start_col = 0;
    size_t span = 0;
};

// <w:vMerge/> of a cell from the raw node: true if the cell is part of a vertical merge
[[nodiscard]] bool has_vmerge(pugi::xml_node tc) noexcept {
    return static_cast<bool>(tc.child("w:tcPr").child("w:vMerge"));
}

[[nodiscard]] bool is_vmerge_restart(pugi::xml_node tc) noexcept {
    return has_vmerge(tc) &&
           tc.child("w:tcPr").child("w:vMerge").attribute("w:val").as_string() == std::string_view("restart");
}

// Finds the cell in row tr covering logical column target_col (taking w:gridSpan into account),
// and returns its start column and width in columns. One pass over the row by raw nodes:
// a TableCell wrapper is created only for the found cell
[[nodiscard]] LogicalCellInfo find_logical_cell_info(pugi::xml_node tr,
                                                     size_t target_col,
                                                     const detail::DocumentAnchor& anchor) noexcept {
    size_t logical_col = 0;
    for (pugi::xml_node tc : tr.children("w:tc")) {
        const size_t span = grid_span_of(tc);
        if (target_col >= logical_col && target_col < logical_col + span) {
            return LogicalCellInfo{TableCell(to_handle(tc), anchor), logical_col, span};
        }
        logical_col += span;
    }
    return LogicalCellInfo{};
}

// Finds the cell in row tr covering logical column target_col (taking w:gridSpan into account)
[[nodiscard]] TableCell find_cell_at_logical_col(pugi::xml_node tr,
                                                 size_t target_col,
                                                 const detail::DocumentAnchor& anchor) noexcept {
    return find_logical_cell_info(tr, target_col, anchor).cell;
}

// Counts the total number of logical columns in the row taking w:gridSpan into account
[[nodiscard]] size_t count_row_logical_cols(pugi::xml_node tr) noexcept {
    size_t logical_col = 0;
    for (pugi::xml_node tc : tr.children("w:tc")) {
        logical_col += grid_span_of(tc);
    }
    return logical_col;
}

// Appends an empty padding cell (tcPr/tcW + trailing <w:p>) to the row and returns it
[[nodiscard]] pugi::xml_node append_empty_cell_node(pugi::xml_node tr) {
    pugi::xml_node tc = tr.append_child("w:tc");
    pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
    pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
    ensure_attr(tcW, "w:w") = "1440";
    ensure_attr(tcW, "w:type") = "dxa";
    tc.append_child("w:p");
    return tc;
}

// Keeps the table grid consistent: extends <w:tblGrid> and pads every row of the table with
// empty cells up to the widest logical row width (shared by TableRow::add_cell and the grid
// synchronization of TableCell::set_grid_span, M-4)
void pad_table_rows_to_grid_width(pugi::xml_node tbl) {
    if (!tbl || std::strcmp(tbl.name(), "w:tbl") != 0) return;
    pugi::xml_node grid = ensure_tblGrid(tbl);
    auto grid_range = grid.children("w:gridCol");
    size_t target_cols = static_cast<size_t>(std::distance(grid_range.begin(), grid_range.end()));
    for (pugi::xml_node tr : tbl.children("w:tr")) {
        target_cols = std::max(target_cols, count_row_logical_cols(tr));
    }
    for (pugi::xml_node tr : tbl.children("w:tr")) {
        size_t row_cols = count_row_logical_cols(tr);
        while (row_cols < target_cols) {
            (void)append_empty_cell_node(tr);
            ++row_cols;
        }
    }
    auto remaining_grid = grid.children("w:gridCol");
    size_t grid_cols = static_cast<size_t>(std::distance(remaining_grid.begin(), remaining_grid.end()));
    while (grid_cols < target_cols) {
        ensure_attr(grid.append_child("w:gridCol"), "w:w").set_value(1440);
        ++grid_cols;
    }
}

// Low-level gridSpan writer WITHOUT table-grid synchronization. Used by the internal horizontal
// merge helpers, which keep the row logical width themselves (the absorbed cells are removed right
// after the span is written). The public TableCell::set_grid_span() wraps it with grid
// synchronization (M-4)
void apply_grid_span_raw(pugi::xml_node tc, int span) {
    pugi::xml_node tcPr = ensure_tcPr(tc);
    if (span <= 1) {
        tcPr.remove_child("w:gridSpan");
    } else {
        ensure_attr(ensure_child(tcPr, "w:gridSpan"), "w:val").set_value(std::clamp(span, 1, 1024));
    }
    sort_tcPr(tcPr);
}

// Table structure cache of the anchor owner (nullptr — wrapper without a Document, moved-from or
// reopened document: Table methods work directly on the DOM)
[[nodiscard]] TableStructureCache* table_cache_of(const DocumentAnchor& anchor) noexcept {
    return table_structure_cache(anchor.owner());
}

// Whether the table structure cache is needed for row index: the cache pays off only on large tables, so
// for an index below the threshold an uncached table is traversed via the DOM without locks; a cached table
// (the may_contain hint) is served via the cache for any index — otherwise the cache would diverge from the DOM
[[nodiscard]] bool table_cache_needed(const TableStructureCache* cache,
                                      pugi::xml_node table,
                                      size_t index) noexcept {
    return cache && (index >= kUncachedRowIndexLimit || cache->may_contain(table));
}

// <w:tr> node at index via the DOM without the cache; empty node if index >= table row count
[[nodiscard]] pugi::xml_node row_node_at(pugi::xml_node tbl, size_t index) noexcept {
    size_t cur = 0;
    for (pugi::xml_node tr : tbl.children("w:tr")) {
        if (cur == index) return tr;
        ++cur;
    }
    return pugi::xml_node{};
}

// Same as find_logical_cell_info, but by the row's cell index in the cache (binary search instead of
// a linear scan of the row; the index is built once per series of accesses). The caller holds
// the cache's unique lock
[[nodiscard]] LogicalCellInfo find_cached_logical_cell_info(TableStructureCache& cache,
                                                            CachedTable& table,
                                                            size_t row_idx,
                                                            size_t target_col,
                                                            const DocumentAnchor& anchor) {
    const std::vector<CachedCell>* cells = cache.ensure_row_index(table, row_idx);
    if (!cells) return LogicalCellInfo{};
    const CachedRow& row = table.rows[row_idx];
    const CachedCell* idx = TableStructureCache::find_cell(row, target_col);
    if (!idx) return LogicalCellInfo{};
    return LogicalCellInfo{TableCell(to_handle(idx->tc), anchor), idx->start_col,
                           TableStructureCache::cell_span(*cells, *idx, row.total_cols)};
}

// Records an out-of-table-bounds coordinate error (texts — as in the uncached traversal)
void report_table_coordinates_error(const DocumentAnchor& anchor, bool row_out_of_range) {
    if (Document* doc = anchor.owner()) {
        doc->report_error(ErrorCode::InvalidTableCoordinates,
                          row_out_of_range ? "row index out of table range"
                                           : "column index out of row range (or corrupted w:tblGrid)");
    }
}

// After removing a row, below_tr becomes adjacent to above_tr (the row above the removed one).
// A vertical-merge continuation cell in below_tr loses its bridge if the covering cell of
// above_tr in its start column is not part of a vertical merge (the chain was closed
// through the removed row, whether Restart or Continue), and is switched to Restart — the start
// of a new merge. Cells with an active bridge keep Continue: the chain through the new
// adjacent row remains valid. One pass over both rows with two cursors —
// instead of find_cell_at_logical_col in a double loop over columns (O(cols^2))
void repair_vmerge_below(pugi::xml_node above_tr,
                         pugi::xml_node below_tr,
                         const detail::DocumentAnchor& anchor) {
    if (!above_tr) {
        // The first row was removed: nobody has a bridge above — each continuation in the new
        // first row becomes the start of its own merge
        for (pugi::xml_node tc : below_tr.children("w:tc")) {
            if (has_vmerge(tc) && !is_vmerge_restart(tc)) {
                TableCell(to_handle(tc), anchor).set_vertical_merge(VerticalMergeType::Restart);
            }
        }
        return;
    }

    pugi::xml_node above_tc = above_tr.child("w:tc");
    size_t above_col = 0;
    size_t below_col = 0;

    for (pugi::xml_node tc : below_tr.children("w:tc")) {
        const size_t span = grid_span_of(tc);
        // Top row cursor: up to the cell intersecting the bottom row's start column
        while (above_tc && above_col + grid_span_of(above_tc) <= below_col) {
            above_col += grid_span_of(above_tc);
            above_tc = above_tc.next_sibling("w:tc");
        }
        if (has_vmerge(tc) && !is_vmerge_restart(tc)) {
            const bool bridged = above_tc && has_vmerge(above_tc);
            if (!bridged) {
                TableCell(to_handle(tc), anchor).set_vertical_merge(VerticalMergeType::Restart);
            }
        }
        below_col += span;
    }
}

} // namespace

TableCell::TableCell(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

TableRow::TableRow(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

Table::Table(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

// ============================================================================
// TableCell Implementation (Tables Pro)
// ============================================================================

std::string TableCell::text() const {
    std::string res;
    if (is_valid()) {
        collect_block_container_text(to_node(m_handle), m_doc_anchor, res);
    }
    return res;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return;
    // Check BEFORE clearing the content: text with NUL is rejected, the cell is not emptied
    if (report_embedded_nul(text, m_doc_anchor)) return;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node c = node.first_child(); c;) {
        pugi::xml_node next = c.next_sibling();
        if (std::strcmp(c.name(), "w:tcPr") != 0) {
            if (subtree_contains_table(c)) {
                // The table structure cache still holds pointers to freed nodes
                invalidate_table_structure_cache(document());
            }
            // Tombstone BEFORE remove_child: pugixml frees the subtree immediately on removal.
            // Wrappers on removed paragraphs/runs/nested tables become invalid
            anchor_retire_subtree(m_doc_anchor.raw_block(), c);
            node.remove_child(c);
        }
        c = next;
    }
    detail::invalidate_comment_cache(document());
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    const auto range = node.children("w:p");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node p : range) {
        res.emplace_back(to_handle(p), m_doc_anchor);
    }
    return res;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return Paragraph{};
    // Text with an embedded NUL is rejected entirely: no paragraph is created (ErrorCode::InvalidArgument)
    if (report_embedded_nul(text, m_doc_anchor)) return Paragraph{};
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node first_p = node.child("w:p");
    if (first_p && !first_p.next_sibling() && !node.child("w:tbl") &&
        !first_p.first_child() && !first_p.first_attribute()) {
        Paragraph para(to_handle(first_p), m_doc_anchor);
        if (!text.empty()) {
            para.add_run(text, style);
        } else {
            ensure_pPr(first_p);
        }
        return para;
    }

    pugi::xml_node p = node.append_child("w:p");
    Paragraph para(to_handle(p), m_doc_anchor);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> TableCell::tables() const {
    std::vector<Table> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node tbl : node.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), m_doc_anchor);
    }
    return res;
}

Table TableCell::add_table(size_t rows, size_t cols) {
    if (!is_valid()) return Table{};
    const SecurityLimits* limits = nullptr;
    if (Document* doc = document()) {
        limits = &doc->security_limits();
    }
    if (!validate_table_dimensions(rows, cols, m_doc_anchor, limits, "nested table")) {
        return Table{};
    }

    pugi::xml_node node = to_node(m_handle);

    // Per the ECMA-376 specification (CT_Tc), a <w:tc> cell must end with a <w:p> element.
    // If the last child node is an empty <w:p>, insert the table before it; otherwise append a trailing <w:p>.
    pugi::xml_node last = node.last_child();
    pugi::xml_node tbl;
    if (last && std::strcmp(last.name(), "w:p") == 0 && !last.first_child() && !last.first_attribute()) {
        tbl = node.insert_child_before("w:tbl", last);
    } else {
        tbl = node.append_child("w:tbl");
        node.append_child("w:p");
    }

    init_table_structure(tbl, rows, cols);
    return Table(to_handle(tbl), m_doc_anchor);
}

void TableCell::set_grid_span(int span) {
    if (!is_valid()) return;
    // Low-level setter WITHOUT table-grid synchronization (documented behaviour, M-4): it writes
    // only <w:gridSpan> of this cell. The internal horizontal merge relies on the raw semantics —
    // absorbed cells are removed right after the span is written, so a synchronous grid padding
    // here would corrupt the table. Callers that widen a table must keep the grid consistent
    // themselves (TableRow::add_cell() does that automatically)
    apply_grid_span_raw(to_node(m_handle), span);
    // Cell width in columns changed: cache cell indices are rebuilt lazily
    note_table_cells_changed(m_doc_anchor);
}

int TableCell::grid_span() const noexcept {
    if (!is_valid()) return 1;
    pugi::xml_node gs = to_node(m_handle).child("w:tcPr").child("w:gridSpan");
    return gs ? std::clamp(gs.attribute("w:val").as_int(1), 1, 1024) : 1;
}

void TableCell::set_vertical_merge(VerticalMergeType type) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    if (type == VerticalMergeType::None) {
        tcPr.remove_child("w:vMerge");
    } else {
        pugi::xml_node vm = ensure_child(tcPr, "w:vMerge");
        if (type == VerticalMergeType::Restart) {
            ensure_attr(vm, "w:val") = "restart";
        } else {
            vm.remove_attribute("w:val");
        }
    }
    sort_tcPr(tcPr);
}

VerticalMergeType TableCell::vertical_merge() const noexcept {
    if (!is_valid()) return VerticalMergeType::None;
    pugi::xml_node vm = to_node(m_handle).child("w:tcPr").child("w:vMerge");
    if (!vm) return VerticalMergeType::None;
    std::string_view val = vm.attribute("w:val").as_string();
    if (val == "restart") return VerticalMergeType::Restart;
    return VerticalMergeType::Continue;
}

void TableCell::set_background_color(std::string_view hex_color, ThemeColor theme) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    if (hex_color.empty() && theme == ThemeColor::None) {
        tcPr.remove_child("w:shd");
    } else {
        pugi::xml_node shd = ensure_child(tcPr, "w:shd");
        ensure_attr(shd, "w:val") = "clear";
        ensure_attr(shd, "w:color") = "auto";
        const std::string clean = sanitize_hex_color(hex_color, "auto");
        ensure_attr(shd, "w:fill").set_value(clean.c_str());
        if (theme != ThemeColor::None) {
            ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme);
        } else {
            shd.remove_attribute("w:themeFill");
        }
    }
    sort_tcPr(tcPr);
}

std::string TableCell::background_color() const {
    if (!is_valid()) return {};
    pugi::xml_node shd = to_node(m_handle).child("w:tcPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TableCell::set_vertical_alignment(CellVerticalAlign align) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    const char* val = "top";
    switch (align) {
        case CellVerticalAlign::Top:    val = "top"; break;
        case CellVerticalAlign::Center: val = "center"; break;
        case CellVerticalAlign::Bottom: val = "bottom"; break;
    }
    ensure_attr(ensure_child(tcPr, "w:vAlign"), "w:val") = val;
    sort_tcPr(tcPr);
}

CellVerticalAlign TableCell::vertical_alignment() const noexcept {
    if (!is_valid()) return CellVerticalAlign::Top;
    pugi::xml_node va = to_node(m_handle).child("w:tcPr").child("w:vAlign");
    if (!va) return CellVerticalAlign::Top;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "center") return CellVerticalAlign::Center;
    if (val == "bottom") return CellVerticalAlign::Bottom;
    return CellVerticalAlign::Top;
}

void TableCell::set_border(BorderPosition pos, const Border& border) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    pugi::xml_node tcBorders = ensure_child(tcPr, "w:tcBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tcBorders, tag);
        write_border_node(b, border, /*include_space=*/false);
    };

    switch (pos) {
        case BorderPosition::Top:     apply_tag("w:top"); break;
        case BorderPosition::Bottom:  apply_tag("w:bottom"); break;
        case BorderPosition::Left:    apply_tag("w:left"); break;
        case BorderPosition::Right:   apply_tag("w:right"); break;
        case BorderPosition::Between:
            apply_tag("w:insideH");
            apply_tag("w:insideV");
            break;
    }
    sort_borders_node(tcBorders);
    sort_tcPr(tcPr);
}

void TableCell::clear_borders() {
    if (!is_valid()) return;
    if (pugi::xml_node tcPr = to_node(m_handle).child("w:tcPr")) {
        tcPr.remove_child("w:tcBorders");
    }
}

void TableCell::set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    pugi::xml_node mar = ensure_child(tcPr, "w:tcMar");

    auto set_side = [&](const char* tag, double pt) {
        pugi::xml_node side = ensure_child(mar, tag);
        ensure_attr(side, "w:w").set_value(pt_to_twip(pt));
        ensure_attr(side, "w:type") = "dxa";
    };
    set_side("w:top", top_pt);
    set_side("w:left", left_pt);
    set_side("w:bottom", bottom_pt);
    set_side("w:right", right_pt);

    sort_cell_margins_node(mar);
    sort_tcPr(tcPr);
}

void TableCell::set_margins(const CellMargins& m) {
    set_margins(m.top_pt, m.bottom_pt, m.left_pt, m.right_pt);
}

CellMargins TableCell::margins() const noexcept {
    CellMargins res;
    if (!is_valid()) return res;
    pugi::xml_node mar = to_node(m_handle).child("w:tcPr").child("w:tcMar");
    if (!mar) return res;
    if (pugi::xml_node n = mar.child("w:top"))    res.top_pt    = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:bottom")) res.bottom_pt = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:left"))   res.left_pt   = twip_to_pt(n.attribute("w:w").as_llong(108));
    if (pugi::xml_node n = mar.child("w:right"))  res.right_pt  = twip_to_pt(n.attribute("w:w").as_llong(108));
    return res;
}

void TableCell::set_no_wrap(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    set_toggle_child(tcPr, "w:noWrap", enable);
    sort_tcPr(tcPr);
}

bool TableCell::no_wrap() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:tcPr").child("w:noWrap"));
}

void TableCell::set_width(double width_pt, TableWidthType type) {
    if (!is_valid()) return;
    pugi::xml_node tcPr = ensure_tcPr(to_node(m_handle));
    pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
    switch (type) {
        case TableWidthType::Auto:
            ensure_attr(tcW, "w:w") = "0";
            ensure_attr(tcW, "w:type") = "auto";
            break;
        case TableWidthType::Exact:
            ensure_attr(tcW, "w:w").set_value(pt_to_twip(width_pt));
            ensure_attr(tcW, "w:type") = "dxa";
            break;
        case TableWidthType::Percent:
            ensure_attr(tcW, "w:w").set_value(pct_to_fiftieths(width_pt));
            ensure_attr(tcW, "w:type") = "pct";
            break;
    }
    sort_tcPr(tcPr);
}

double TableCell::width() const noexcept {
    if (!is_valid()) return 0.0;
    pugi::xml_node tcW = to_node(m_handle).child("w:tcPr").child("w:tcW");
    if (!tcW) return 0.0;
    std::string_view t = tcW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tcW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tcW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType TableCell::width_type() const noexcept {
    if (!is_valid()) return TableWidthType::Auto;
    pugi::xml_node tcW = to_node(m_handle).child("w:tcPr").child("w:tcW");
    if (!tcW) return TableWidthType::Auto;
    std::string_view t = tcW.attribute("w:type").as_string();
    if (t == "dxa") return TableWidthType::Exact;
    if (t == "pct") return TableWidthType::Percent;
    return TableWidthType::Auto;
}

// ============================================================================
// TableRow Implementation (Tables Pro)
// ============================================================================

std::vector<TableCell> TableRow::cells() const {
    std::vector<TableCell> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    const auto range = node.children("w:tc");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node tc : range) {
        res.emplace_back(to_handle(tc), m_doc_anchor);
    }
    return res;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return TableCell{};
    // Check BEFORE creating <w:tc> and extending <w:tblGrid>: otherwise the method would return
    // a valid empty cell when the text is rejected
    if (report_embedded_nul(text, m_doc_anchor)) return TableCell{};

    pugi::xml_node node = to_node(m_handle);
    // Enforce the hard Word limit of 63 columns like add_table() does (M-4). The prospective
    // logical table width after the append is the max of: this row width + 1 (the new cell,
    // gridSpan == 1), the other row widths (they do not change) and the grid columns. Check
    // BEFORE any DOM mutation — the rejected call must not change the table
    const bool has_parent_table = node.parent() && std::strcmp(node.parent().name(), "w:tbl") == 0;
    size_t prospective_cols = count_row_logical_cols(node) + 1;
    if (has_parent_table) {
        pugi::xml_node tbl = node.parent();
        if (pugi::xml_node grid = tbl.child("w:tblGrid")) {
            auto grid_range = grid.children("w:gridCol");
            const size_t grid_cols = static_cast<size_t>(std::distance(grid_range.begin(), grid_range.end()));
            prospective_cols = std::max(prospective_cols, grid_cols);
        }
        for (pugi::xml_node tr : tbl.children("w:tr")) {
            if (tr == node) continue;
            prospective_cols = std::max(prospective_cols, count_row_logical_cols(tr));
        }
    }
    if (prospective_cols > kMaxTableColumns) {
        if (Document* doc = m_doc_anchor.owner()) {
            doc->report_error(ErrorCode::InvalidArgument,
                              std::format("table column count ({}) exceeds maximum allowed ({})",
                                          prospective_cols, kMaxTableColumns));
        }
        return TableCell{};
    }

    pugi::xml_node tc = append_empty_cell_node(node);
    Paragraph para(to_handle(tc.child("w:p")), m_doc_anchor);
    if (!text.empty()) para.add_run(text, style);

    // Keep the table grid consistent: extend <w:tblGrid> and pad the other rows of the parent
    // table with empty cells up to the new logical column count (taking w:gridSpan into
    // account). Without padding the rows had different widths and strict OOXML grid checks failed
    if (has_parent_table) {
        pad_table_rows_to_grid_width(node.parent());
    }
    // A cell appeared in the row (and possibly padding cells in the others): cache cell indices
    // are rebuilt lazily
    note_table_cells_changed(m_doc_anchor);

    return TableCell(to_handle(tc), m_doc_anchor);
}

void TableRow::set_header(bool is_header) {
    if (!is_valid()) return;
    pugi::xml_node trPr = ensure_trPr(to_node(m_handle));
    set_toggle_child(trPr, "w:tblHeader", is_header);
    sort_trPr(trPr);
}

bool TableRow::is_header() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:trPr").child("w:tblHeader"));
}

void TableRow::set_cant_split(bool cant_split) {
    if (!is_valid()) return;
    pugi::xml_node trPr = ensure_trPr(to_node(m_handle));
    set_toggle_child(trPr, "w:cantSplit", cant_split);
    sort_trPr(trPr);
}

bool TableRow::cant_split() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:trPr").child("w:cantSplit"));
}

void TableRow::set_height(double height_pt, RowHeightRule rule) {
    if (!is_valid()) return;
    pugi::xml_node trPr = ensure_trPr(to_node(m_handle));
    if (rule == RowHeightRule::Auto || height_pt <= 0.0) {
        trPr.remove_child("w:trHeight");
    } else {
        pugi::xml_node trH = ensure_child(trPr, "w:trHeight");
        ensure_attr(trH, "w:val").set_value(pt_to_twip(height_pt));
        ensure_attr(trH, "w:hRule") = (rule == RowHeightRule::Exact) ? "exact" : "atLeast";
    }
    sort_trPr(trPr);
}

double TableRow::height() const noexcept {
    if (!is_valid()) return 0.0;
    pugi::xml_node trH = to_node(m_handle).child("w:trPr").child("w:trHeight");
    return trH ? twip_to_pt(trH.attribute("w:val").as_llong(0)) : 0.0;
}

RowHeightRule TableRow::height_rule() const noexcept {
    if (!is_valid()) return RowHeightRule::Auto;
    pugi::xml_node trH = to_node(m_handle).child("w:trPr").child("w:trHeight");
    if (!trH) return RowHeightRule::Auto;
    std::string_view r = trH.attribute("w:hRule").as_string();
    if (r == "exact") return RowHeightRule::Exact;
    if (r == "atLeast") return RowHeightRule::AtLeast;
    return RowHeightRule::Auto;
}

// ============================================================================
// Table Implementation (Tables Pro)
// ============================================================================

std::vector<TableRow> Table::rows() const {
    std::vector<TableRow> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    const auto range = node.children("w:tr");
    res.reserve(static_cast<std::size_t>(std::distance(range.begin(), range.end())));
    for (pugi::xml_node tr : range) {
        res.emplace_back(to_handle(tr), m_doc_anchor);
    }
    return res;
}

TableRow Table::add_row() {
    if (!is_valid()) return TableRow{};
    return insert_row(row_count());
}

TableRow Table::insert_row(size_t index) {
    if (!is_valid()) return TableRow{};
    pugi::xml_node node = to_node(m_handle);

    // The row list is taken from the table structure cache (O(1)) instead of re-collecting all <w:tr>
    // via the DOM (O(n) per call). The cache lock is held until the end of the DOM mutation and cache update:
    // a reader (Table::cell) must not see a cache that diverges from the DOM
    TableStructureCache* cache = table_cache_of(m_doc_anchor);
    std::unique_lock<SharedMutex> cache_lock;
    CachedTable* cached = nullptr;
    pugi::xml_node new_tr;

    if (table_cache_needed(cache, node, index)) {
        cache_lock = std::unique_lock<SharedMutex>(cache->mutex);
        cached = cache->ensure(node);
    }
    if (cached) {
        if (index >= cached->rows.size()) {
            index = cached->rows.size();
            new_tr = node.append_child("w:tr");
        } else {
            new_tr = node.insert_child_before("w:tr", cached->rows[index].tr);
        }
        if (new_tr) {
            try {
                cached->rows.insert(cached->rows.begin() + static_cast<std::ptrdiff_t>(index),
                                    CachedRow{.tr = new_tr});
            } catch (...) {
                // The DOM has already changed, and the cache could not be brought into line — discard the cache
                cache->clear();
                cached = nullptr;
            }
        }
    } else {
        // Without the cache: the wrapper has no owner (Table(handle) without a Document) or the table is below the threshold.
        // In the first case the document cache will not learn about the change — announce it globally
        if (!cache) note_untracked_table_mutation();
        const pugi::xml_node before = row_node_at(node, index);
        new_tr = before ? node.insert_child_before("w:tr", before) : node.append_child("w:tr");
    }
    if (!new_tr) return TableRow{};

    std::vector<long long> col_twips;
    if (pugi::xml_node grid = node.child("w:tblGrid")) {
        for (pugi::xml_node gc : grid.children("w:gridCol")) {
            col_twips.push_back(gc.attribute("w:w").as_llong(1440));
        }
    }
    if (col_twips.empty()) {
        // A table from another file may lack <w:tblGrid>: like add_cell(), create the grid
        // from the number of logical table columns, otherwise it would stay without w:gridCol
        const size_t fallback_cols = std::max<size_t>(1, column_count());
        pugi::xml_node grid = ensure_tblGrid(node);
        col_twips.assign(fallback_cols, 1440);
        for (const long long tw : col_twips) {
            ensure_attr(grid.append_child("w:gridCol"), "w:w").set_value(tw);
        }
    }

    // The row below the inserted one: the new <w:tr> stands right before the former row at index
    // (when inserting at the end there is no next row). At index == 0 there is no bridge above — as before
    pugi::xml_node below_tr = (index > 0) ? new_tr.next_sibling("w:tr") : pugi::xml_node{};

    for (size_t c = 0; c < col_twips.size();) {
        size_t span = 1;
        bool is_vmerge_continue = false;

        // If the row is inserted inside an active vertical or rectangular merge
        // (<w:vMerge/> + <w:gridSpan>), inherit both vMerge and gridSpan to preserve the grid geometry.
        if (below_tr) {
            // below the inserted row at index + 1: the row at index is now the new one
            LogicalCellInfo below_info = cached
                ? find_cached_logical_cell_info(*cache, *cached, index + 1, c, m_doc_anchor)
                : find_logical_cell_info(below_tr, c, m_doc_anchor);
            if (below_info.cell && below_info.cell.vertical_merge() == VerticalMergeType::Continue) {
                is_vmerge_continue = true;
                if (below_info.start_col == c && below_info.span > 1) {
                    span = std::min(below_info.span, col_twips.size() - c);
                }
            }
        }

        long long cell_twips = 0;
        for (size_t k = 0; k < span; ++k) {
            cell_twips += col_twips[c + k];
        }

        pugi::xml_node tc = new_tr.append_child("w:tc");
        pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
        pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
        ensure_attr(tcW, "w:w").set_value(cell_twips);
        ensure_attr(tcW, "w:type") = "dxa";

        if (span > 1) {
            ensure_attr(ensure_child(tcPr, "w:gridSpan"), "w:val").set_value(static_cast<int>(span));
        }
        if (is_vmerge_continue) {
            ensure_child(tcPr, "w:vMerge");
        }
        sort_tcPr(tcPr);
        tc.append_child("w:p");

        c += span;
    }

    return TableRow(to_handle(new_tr), m_doc_anchor);
}

bool Table::remove_row(size_t index) {
    if (!is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);

    pugi::xml_node victim;
    pugi::xml_node above_tr;
    pugi::xml_node below_tr;

    TableStructureCache* cache = table_cache_of(m_doc_anchor);
    if (table_cache_needed(cache, node, index)) {
        // DOM and cache change under one unique lock (see insert_row)
        std::unique_lock<SharedMutex> cache_lock(cache->mutex);
        if (CachedTable* cached = cache->ensure(node)) {
            if (index >= cached->rows.size()) {
                if (Document* doc = document()) {
                    doc->report_error(ErrorCode::InvalidTableCoordinates,
                                      "row index to remove is out of table range");
                }
                return false;
            }
            victim = cached->rows[index].tr;
            above_tr = index > 0 ? cached->rows[index - 1].tr : pugi::xml_node{};
            below_tr = index + 1 < cached->rows.size() ? cached->rows[index + 1].tr : pugi::xml_node{};
            if (below_tr) {
                repair_vmerge_below(above_tr, below_tr, m_doc_anchor);
            }
            // Tombstone BEFORE remove_child: pugixml frees the subtree immediately on removal.
            // Wrappers on the removed row and its nodes become invalid
            anchor_retire_subtree(m_doc_anchor.raw_block(), victim);
            node.remove_child(victim);
            cached->rows.erase(cached->rows.begin() + static_cast<std::ptrdiff_t>(index));
        }
    }
    if (!victim) {
        // Without the cache (wrapper without a Document or table below the threshold) — neighbors of the removed row via the DOM
        victim = row_node_at(node, index);
        if (!victim) {
            if (Document* doc = document()) {
                doc->report_error(ErrorCode::InvalidTableCoordinates,
                                  "row index to remove is out of table range");
            }
            return false;
        }
        // Wrapper without an owner: the document cache will not learn about the removal — announce it globally
        if (!cache) note_untracked_table_mutation();
        above_tr = victim.previous_sibling("w:tr");
        below_tr = victim.next_sibling("w:tr");
        if (below_tr) {
            repair_vmerge_below(above_tr, below_tr, m_doc_anchor);
        }
        // Tombstone BEFORE remove_child — see the cached branch
        anchor_retire_subtree(m_doc_anchor.raw_block(), victim);
        node.remove_child(victim);
    }

    // Removing the only row replaces it with an empty one: per CT_Tbl the table must contain
    // at least one <w:tr>. insert_row takes the cache lock itself — called without it
    if (!node.child("w:tr")) {
        insert_row(0);
    }
    // Paragraphs of the removed row may have been comment anchors
    detail::invalidate_comment_cache(document());
    return true;
}

std::string Table::style_id() const {
    if (!is_valid()) return {};
    pugi::xml_node st = to_node(m_handle).child("w:tblPr").child("w:tblStyle");
    return st ? st.attribute("w:val").as_string() : "";
}

void Table::set_style_id(std::string_view id) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    if (id.empty()) {
        tblPr.remove_child("w:tblStyle");
    } else {
        // set_attr_utf8 instead of raw set_value: guarantees valid UTF-8 and removes
        // C0 characters (including an embedded '\0'), otherwise the attribute breaks the XML
        set_attr_utf8(ensure_child(tblPr, "w:tblStyle"), "w:val", id);
    }
    sort_tblPr(tblPr);
}

void Table::set_header_row(std::size_t header_rows) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    std::size_t row_index = 0;
    for (pugi::xml_node tr : node.children("w:tr")) {
        pugi::xml_node trPr = ensure_trPr(tr);
        set_toggle_child(trPr, "w:tblHeader", row_index < header_rows);
        if (!trPr.first_child()) {
            tr.remove_child(trPr);
        } else {
            sort_trPr(trPr);
        }
        ++row_index;
    }
    pugi::xml_node tblPr = ensure_tblPr(node);
    pugi::xml_node tblLook = ensure_child(tblPr, "w:tblLook");
    ensure_attr(tblLook, "w:firstRow") = (header_rows > 0) ? "1" : "0";
    sort_tblPr(tblPr);
}

std::size_t Table::header_row_count() const noexcept {
    if (!is_valid()) return 0;
    std::size_t count = 0;
    for (pugi::xml_node tr : to_node(m_handle).children("w:tr")) {
        if (!check_openxml_toggle(tr.child("w:trPr").child("w:tblHeader"))) break;
        ++count;
    }
    return count;
}

void Table::set_alt_text(std::string_view caption_text, std::string_view description_text) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    const std::string_view caption_trimmed = trim_ascii_whitespace(caption_text);
    if (caption_trimmed.empty()) {
        tblPr.remove_child("w:tblCaption");
    } else {
        set_attr_utf8(ensure_child(tblPr, "w:tblCaption"), "w:val", caption_trimmed);
    }
    const std::string_view description_trimmed = trim_ascii_whitespace(description_text);
    if (description_trimmed.empty()) {
        tblPr.remove_child("w:tblDescription");
    } else {
        set_attr_utf8(ensure_child(tblPr, "w:tblDescription"), "w:val", description_trimmed);
    }
    sort_tblPr(tblPr);
}

std::string Table::caption() const {
    if (!is_valid()) return {};
    pugi::xml_node cap = to_node(m_handle).child("w:tblPr").child("w:tblCaption");
    return cap ? cap.attribute("w:val").as_string() : "";
}

std::string Table::description() const {
    if (!is_valid()) return {};
    pugi::xml_node desc = to_node(m_handle).child("w:tblPr").child("w:tblDescription");
    return desc ? desc.attribute("w:val").as_string() : "";
}

size_t Table::row_count() const noexcept {
    if (!is_valid()) return 0;
    pugi::xml_node node = to_node(m_handle);
    // A ready table structure cache gives the row count in O(1); otherwise (table not cached or
    // lock busy with a writer) — DOM traversal
    if (TableStructureCache* cache = table_cache_of(m_doc_anchor);
        cache && cache->may_contain(node)) {
        if (size_t cached_count = 0; cache->try_row_count(node, cached_count)) {
            return cached_count;
        }
    }
    const auto rows = node.children("w:tr");
    return static_cast<size_t>(std::distance(rows.begin(), rows.end()));
}

size_t Table::column_count() const noexcept {
    if (!is_valid()) return 0;
    pugi::xml_node node = to_node(m_handle);
    size_t max_cols = 0;
    if (pugi::xml_node grid = node.child("w:tblGrid")) {
        auto children = grid.children("w:gridCol");
        max_cols = static_cast<size_t>(std::distance(children.begin(), children.end()));
    }
    for (pugi::xml_node tr : node.children("w:tr")) {
        const size_t row_cols = count_row_logical_cols(tr);
        if (row_cols > max_cols) max_cols = row_cols;
    }
    return max_cols;
}

TableCell Table::cell(size_t r, size_t c) const {
    if (!is_valid()) return TableCell{};
    pugi::xml_node node = to_node(m_handle);

    // Table structure cache: row — by index, cell — by binary search over prefix sums of
    // the row's w:gridSpan (the cell index is built once per series of accesses). Without the cache (wrapper without a
    // Document, small table, not enough memory) — linear DOM traversal, as before
    if (TableStructureCache* cache = table_cache_of(m_doc_anchor);
        table_cache_needed(cache, node, r)) {
        pugi::xml_node tc;
        switch (cache->lookup_cell(node, r, c, tc)) {
            case CacheCellLookup::Found:
                return TableCell(to_handle(tc), m_doc_anchor);
            case CacheCellLookup::RowOutOfRange:
                report_table_coordinates_error(m_doc_anchor, /*row_out_of_range=*/true);
                return TableCell{};
            case CacheCellLookup::ColOutOfRange:
                report_table_coordinates_error(m_doc_anchor, /*row_out_of_range=*/false);
                return TableCell{};
            case CacheCellLookup::Unavailable:
                break;
        }
    }

    size_t cur_r = 0;
    for (pugi::xml_node tr : node.children("w:tr")) {
        if (cur_r == r) {
            TableCell found = find_cell_at_logical_col(tr, c, m_doc_anchor);
            if (found) return found;
            report_table_coordinates_error(m_doc_anchor, /*row_out_of_range=*/false);
            return TableCell{};
        }
        ++cur_r;
    }
    report_table_coordinates_error(m_doc_anchor, /*row_out_of_range=*/true);
    return TableCell{};
}

void Table::set_column_widths(const std::vector<double>& widths_pt) {
    if (!is_valid() || widths_pt.empty()) return;
    pugi::xml_node node = to_node(m_handle);

    // Current widths of <w:tblGrid>: when the vector is shorter than the number of logical columns, the trailing
    // columns keep their previous width instead of being removed — <w:tblGrid> must match
    // the number of logical table columns, otherwise the cell grid breaks.
    std::vector<long long> existing_twips;
    if (pugi::xml_node grid = node.child("w:tblGrid")) {
        for (pugi::xml_node gc : grid.children("w:gridCol")) {
            existing_twips.push_back(gc.attribute("w:w").as_llong(1440));
        }
    }

    std::vector<long long> twips;
    twips.reserve(std::max(widths_pt.size(), existing_twips.size()));
    long long total_twips = 0;
    for (double w : widths_pt) {
        const long long tw = pt_to_twip(std::max(1.0, w));
        twips.push_back(tw);
        total_twips += tw;
    }
    const size_t logical_cols = column_count();
    for (size_t i = twips.size(); i < logical_cols; ++i) {
        const long long tw = (i < existing_twips.size() && existing_twips[i] > 0) ? existing_twips[i] : 1440;
        twips.push_back(tw);
        total_twips += tw;
    }

    pugi::xml_node grid = ensure_tblGrid(node);
    while (pugi::xml_node gc = grid.first_child()) {
        grid.remove_child(gc);
    }
    for (const long long tw : twips) {
        ensure_attr(grid.append_child("w:gridCol"), "w:w").set_value(tw);
    }

    pugi::xml_node tblPr = ensure_tblPr(node);
    pugi::xml_node tblW = ensure_child(tblPr, "w:tblW");
    ensure_attr(tblW, "w:w").set_value(total_twips);
    ensure_attr(tblW, "w:type") = "dxa";
    sort_tblPr(tblPr);

    for (pugi::xml_node tr : node.children("w:tr")) {
        size_t col_idx = 0;
        for (pugi::xml_node tc : tr.children("w:tc")) {
            TableCell cell_wrap(to_handle(tc), m_doc_anchor);
            size_t span = static_cast<size_t>(cell_wrap.grid_span());
            long long cell_twips = 0;
            for (size_t k = 0; k < span && (col_idx + k) < twips.size(); ++k) {
                cell_twips += twips[col_idx + k];
            }
            if (cell_twips > 0) {
                pugi::xml_node tcPr = ensure_tcPr(tc);
                pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
                ensure_attr(tcW, "w:w").set_value(cell_twips);
                ensure_attr(tcW, "w:type") = "dxa";
                sort_tcPr(tcPr);
            }
            col_idx += span;
        }
    }
}

std::vector<double> Table::column_widths() const {
    std::vector<double> res;
    if (!is_valid()) return res;
    pugi::xml_node grid = to_node(m_handle).child("w:tblGrid");
    if (!grid) return res;
    for (pugi::xml_node gc : grid.children("w:gridCol")) {
        res.push_back(twip_to_pt(gc.attribute("w:w").as_llong(0)));
    }
    return res;
}

void Table::set_width(double width_pt, TableWidthType type) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    pugi::xml_node tblW = ensure_child(tblPr, "w:tblW");
    switch (type) {
        case TableWidthType::Auto:
            ensure_attr(tblW, "w:w") = "0";
            ensure_attr(tblW, "w:type") = "auto";
            break;
        case TableWidthType::Exact:
            ensure_attr(tblW, "w:w").set_value(pt_to_twip(width_pt));
            ensure_attr(tblW, "w:type") = "dxa";
            break;
        case TableWidthType::Percent:
            ensure_attr(tblW, "w:w").set_value(pct_to_fiftieths(width_pt));
            ensure_attr(tblW, "w:type") = "pct";
            break;
    }
    sort_tblPr(tblPr);
}

double Table::width() const noexcept {
    if (!is_valid()) return 0.0;
    pugi::xml_node tblW = to_node(m_handle).child("w:tblPr").child("w:tblW");
    if (!tblW) return 0.0;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tblW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tblW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType Table::width_type() const noexcept {
    if (!is_valid()) return TableWidthType::Auto;
    pugi::xml_node tblW = to_node(m_handle).child("w:tblPr").child("w:tblW");
    if (!tblW) return TableWidthType::Auto;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "dxa") return TableWidthType::Exact;
    if (t == "pct") return TableWidthType::Percent;
    return TableWidthType::Auto;
}

void Table::set_alignment(Alignment align) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    const char* val = "left";
    switch (align) {
        case Alignment::Left:
        case Alignment::Justify: val = "left"; break;
        case Alignment::Center:  val = "center"; break;
        case Alignment::Right:   val = "right"; break;
    }
    ensure_attr(ensure_child(tblPr, "w:jc"), "w:val") = val;
    sort_tblPr(tblPr);
}

Alignment Table::alignment() const noexcept {
    if (!is_valid()) return Alignment::Left;
    pugi::xml_node jc = to_node(m_handle).child("w:tblPr").child("w:jc");
    if (!jc) return Alignment::Left;
    std::string_view val = jc.attribute("w:val").as_string();
    if (val == "center") return Alignment::Center;
    if (val == "right") return Alignment::Right;
    return Alignment::Left;
}

void Table::set_indent(double indent_pt) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    pugi::xml_node ind = ensure_child(tblPr, "w:tblInd");
    ensure_attr(ind, "w:w").set_value(pt_to_twip(indent_pt));
    ensure_attr(ind, "w:type") = "dxa";
    sort_tblPr(tblPr);
}

double Table::indent() const noexcept {
    if (!is_valid()) return 0.0;
    pugi::xml_node ind = to_node(m_handle).child("w:tblPr").child("w:tblInd");
    return ind ? twip_to_pt(ind.attribute("w:w").as_llong(0)) : 0.0;
}

void Table::set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    pugi::xml_node mar = ensure_child(tblPr, "w:tblCellMar");

    auto set_side = [&](const char* tag, double pt) {
        pugi::xml_node side = ensure_child(mar, tag);
        ensure_attr(side, "w:w").set_value(pt_to_twip(pt));
        ensure_attr(side, "w:type") = "dxa";
    };
    set_side("w:top", top_pt);
    set_side("w:left", left_pt);
    set_side("w:bottom", bottom_pt);
    set_side("w:right", right_pt);

    sort_cell_margins_node(mar);
    sort_tblPr(tblPr);
}

void Table::set_default_cell_margins(const CellMargins& m) {
    set_default_cell_margins(m.top_pt, m.bottom_pt, m.left_pt, m.right_pt);
}

CellMargins Table::default_cell_margins() const noexcept {
    CellMargins res;
    if (!is_valid()) return res;
    pugi::xml_node mar = to_node(m_handle).child("w:tblPr").child("w:tblCellMar");
    if (!mar) return res;
    if (pugi::xml_node n = mar.child("w:top"))    res.top_pt    = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:bottom")) res.bottom_pt = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:left"))   res.left_pt   = twip_to_pt(n.attribute("w:w").as_llong(108));
    if (pugi::xml_node n = mar.child("w:right"))  res.right_pt  = twip_to_pt(n.attribute("w:w").as_llong(108));
    return res;
}

void Table::set_borders(const Border& border) {
    set_border(BorderPosition::Top, border);
    set_border(BorderPosition::Bottom, border);
    set_border(BorderPosition::Left, border);
    set_border(BorderPosition::Right, border);
    set_border(BorderPosition::Between, border);
}

void Table::set_border(BorderPosition pos, const Border& border) {
    if (!is_valid()) return;
    pugi::xml_node tblPr = ensure_tblPr(to_node(m_handle));
    pugi::xml_node tblBorders = ensure_child(tblPr, "w:tblBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tblBorders, tag);
        write_border_node(b, border, /*include_space=*/false);
    };

    switch (pos) {
        case BorderPosition::Top:     apply_tag("w:top"); break;
        case BorderPosition::Bottom:  apply_tag("w:bottom"); break;
        case BorderPosition::Left:    apply_tag("w:left"); break;
        case BorderPosition::Right:   apply_tag("w:right"); break;
        case BorderPosition::Between:
            apply_tag("w:insideH");
            apply_tag("w:insideV");
            break;
    }
    sort_borders_node(tblBorders);
    sort_tblPr(tblPr);
}

void Table::clear_borders() {
    if (!is_valid()) return;
    if (pugi::xml_node tblPr = to_node(m_handle).child("w:tblPr")) {
        tblPr.remove_child("w:tblBorders");
    }
}

namespace {

// Merges cells of a single row tr covering columns [start_col, start_col + span).
// Works directly on the row node so merge_range() does not rescan the table from the start
// for every row (O(R^2) on large ranges). Returns false and reports InvalidTableCoordinates
// when the column range is invalid for the row
bool merge_cells_horizontal_in_row(pugi::xml_node tr, size_t start_col, size_t span,
                                   const DocumentAnchor& anchor) {
    const size_t target_end_col = start_col + span;
    size_t logical_col = 0;
    pugi::xml_node target_tc;
    size_t initial_offset = 0;
    size_t covered_end_col = start_col;
    double accumulated_width_pt = 0.0;

    struct RemovedCellInfo {
        pugi::xml_node tc;
        size_t col_start = 0;
        size_t col_span = 1;
        bool in_vmerge = false; // the cell was part of a vertical merge (Restart or Continue)
    };
    std::vector<RemovedCellInfo> to_remove;

    for (pugi::xml_node tc : tr.children("w:tc")) {
        TableCell cell_wrap(to_handle(tc), anchor);
        const size_t cell_span = static_cast<size_t>(cell_wrap.grid_span());
        const size_t cell_end_col = logical_col + cell_span;

        if (!target_tc && start_col >= logical_col && start_col < cell_end_col) {
            target_tc = tc;
            initial_offset = start_col - logical_col;
            covered_end_col = cell_end_col;
            if (cell_wrap.width_type() == TableWidthType::Exact) {
                accumulated_width_pt += cell_wrap.width();
            }
        } else if (target_tc && logical_col < target_end_col) {
            covered_end_col = cell_end_col;
            if (cell_wrap.width_type() == TableWidthType::Exact) {
                accumulated_width_pt += cell_wrap.width();
            }
            to_remove.push_back(RemovedCellInfo{
                .tc = tc,
                .col_start = logical_col,
                .col_span = cell_span,
                .in_vmerge = (cell_wrap.vertical_merge() != VerticalMergeType::None)
            });
        }
        logical_col = cell_end_col;
    }

    if (target_tc && covered_end_col >= target_end_col) {
        const size_t final_grid_span = initial_offset + (covered_end_col - start_col);
        if (!to_remove.empty() || final_grid_span >= span) {
            TableCell target_cell(to_handle(target_tc), anchor);
            const bool target_has_vmerge = (target_cell.vertical_merge() != VerticalMergeType::None);

            // If the cell being removed was part of a vertical merge, the <w:vMerge/> chain below it
            // is left without a start: an orphaned Continue is ignored by Word or requires restoration.
            // The first cell of the rows below in the same columns is switched from Continue to Restart.
            // This is needed both when a Restart is removed and when a Continue is removed (the start of such a merge
            // is higher up, and after a horizontal merge it ends one row above).
            if (pugi::xml_node next_tr = tr.next_sibling("w:tr")) {
                for (const auto& rem : to_remove) {
                    if (rem.in_vmerge && !target_has_vmerge) {
                        for (size_t c = rem.col_start; c < rem.col_start + rem.col_span; ++c) {
                            TableCell below_cell = find_cell_at_logical_col(next_tr, c, anchor);
                            if (below_cell && below_cell.vertical_merge() == VerticalMergeType::Continue) {
                                below_cell.set_vertical_merge(VerticalMergeType::Restart);
                            }
                        }
                    }
                }
            }

            // Raw gridSpan write: the absorbed cells are still in the row at this point and are
            // removed right below, so the row logical width is temporarily enlarged — grid
            // synchronization here would pad the other rows incorrectly (M-4)
            apply_grid_span_raw(target_tc, static_cast<int>(final_grid_span));
            if (!to_remove.empty() && accumulated_width_pt > 0.0) {
                target_cell.set_width(accumulated_width_pt, TableWidthType::Exact);
            }
            for (const auto& rem : to_remove) {
                // Tombstone BEFORE remove_child: absorbed cells and their paragraphs/runs
                // become invalid
                anchor_retire_subtree(anchor.raw_block(), rem.tc);
                tr.remove_child(rem.tc);
            }
            // The row cell composition changed: the cache cell index is rebuilt lazily
            note_table_cells_changed(anchor);
            detail::invalidate_comment_cache(anchor.owner());
            return true;
        }
    }
    if (Document* doc = anchor.owner()) {
        doc->report_error(ErrorCode::InvalidTableCoordinates,
                          "horizontal merge failed: invalid column range");
    }
    return false;
}

} // namespace

bool Table::merge_cells_horizontal(size_t row, size_t start_col, size_t span) {
    if (!is_valid() || span <= 1 || span > std::numeric_limits<size_t>::max() - start_col) {
        return false;
    }
    pugi::xml_node node = to_node(m_handle);
    size_t cur_r = 0;
    for (pugi::xml_node tr : node.children("w:tr")) {
        if (cur_r == row) {
            return merge_cells_horizontal_in_row(tr, start_col, span, m_doc_anchor);
        }
        ++cur_r;
    }
    if (Document* doc = document()) {
        doc->report_error(ErrorCode::InvalidTableCoordinates,
                          "horizontal merge failed: row not found");
    }
    return false;
}

bool Table::merge_cells_vertical(size_t col, size_t start_row, size_t count) {
    if (!is_valid() || count <= 1) return false;

    pugi::xml_node node = to_node(m_handle);
    size_t current_row = 0;
    pugi::xml_node tr = node.child("w:tr");

    while (tr && current_row < start_row) {
        tr = tr.next_sibling("w:tr");
        ++current_row;
    }

    if (!tr) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidTableCoordinates,
                              "vertical merge failed: start row is out of table range");
        }
        return false;
    }

    // Range bounds are checked BEFORE reserve(count): otherwise count = SIZE_MAX throws
    // std::length_error instead of the contractually promised false + ErrorCode
    if (count > row_count()) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidTableCoordinates,
                              "vertical merge row range exceeds number of table rows");
        }
        return false;
    }

    std::vector<TableCell> target_cells;
    target_cells.reserve(count);
    size_t first_span = 0;

    while (tr && target_cells.size() < count) {
        const LogicalCellInfo info = find_logical_cell_info(tr, col, m_doc_anchor);
        if (!info.cell) {
            if (Document* doc = document()) {
                doc->report_error(ErrorCode::InvalidTableCoordinates,
                                  "cell not found in the given column during vertical merge");
            }
            return false;
        }
        // Grid geometry consistency: under one vMerge only cells
        // starting exactly at column col and having the same gridSpan in all rows can be merged,
        // otherwise the merge would cover rows with columns of different widths.
        if (info.start_col != col) {
            if (Document* doc = document()) {
                doc->report_error(ErrorCode::InvalidTableCoordinates,
                                  "vertically merged cells have different start columns across rows");
            }
            return false;
        }
        if (first_span == 0) {
            first_span = info.span;
        } else if (info.span != first_span) {
            if (Document* doc = document()) {
                doc->report_error(ErrorCode::InvalidTableCoordinates,
                                  "vertically merged cells have different gridSpan across rows");
            }
            return false;
        }
        target_cells.push_back(info.cell);
        tr = tr.next_sibling("w:tr");
    }

    if (target_cells.size() < count) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidTableCoordinates,
                              "vertical merge row range exceeds number of table rows");
        }
        return false;
    }

    for (size_t i = 0; i < target_cells.size(); ++i) {
        target_cells[i].set_vertical_merge(i == 0 ? VerticalMergeType::Restart : VerticalMergeType::Continue);
    }
    return true;
}

bool Table::merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col) {
    if (!is_valid() || bottom_row < top_row || right_col < left_col) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidTableCoordinates,
                              "invalid rectangular range coordinates for merge_range");
        }
        return false;
    }

    // Transactional pre-check: make sure that all rows and columns of the rectangle
    // are valid BEFORE making any changes to the DOM, to rule out partial table corruption.
    pugi::xml_node node = to_node(m_handle);
    std::vector<pugi::xml_node> tr_nodes;
    for (pugi::xml_node tr : node.children("w:tr")) {
        tr_nodes.push_back(tr);
    }

    if (bottom_row >= tr_nodes.size()) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidTableCoordinates,
                              "merge_range row range is out of table range");
        }
        return false;
    }

    for (size_t r = top_row; r <= bottom_row; ++r) {
        const size_t row_cols = count_row_logical_cols(tr_nodes[r]);
        const LogicalCellInfo left_info = find_logical_cell_info(tr_nodes[r], left_col, m_doc_anchor);
        const LogicalCellInfo right_info = find_logical_cell_info(tr_nodes[r], right_col, m_doc_anchor);
        // The rectangle must be aligned to the grid in EVERY row: a cell
        // covering left_col starts exactly at left_col, and a cell covering
        // right_col ends exactly at right_col (without going beyond the range bounds).
        // Otherwise a horizontal merge yields rows with different gridSpan, and a vertical
        // merge would merge columns of different widths (or break in the middle of the transaction).
        if (right_col >= row_cols || !left_info.cell || !right_info.cell ||
            left_info.start_col != left_col ||
            right_info.start_col + right_info.span - 1 != right_col) {
            if (Document* doc = document()) {
                doc->report_error(ErrorCode::InvalidTableCoordinates,
                                  "merge_range column range exceeds one of the table rows "
                                  "(or is not aligned with the w:tblGrid)");
            }
            return false;
        }
    }

    const size_t h_span = right_col - left_col + 1;
    const size_t v_count = bottom_row - top_row + 1;

    if (h_span > 1) {
        // tr_nodes was collected once above: merge each row directly without rescanning the table
        // from the first row on every step
        for (size_t r = top_row; r <= bottom_row; ++r) {
            if (!merge_cells_horizontal_in_row(tr_nodes[r], left_col, h_span, m_doc_anchor)) {
                return false;
            }
        }
    }

    if (v_count > 1) {
        if (!merge_cells_vertical(left_col, top_row, v_count)) {
            return false;
        }
    }

    return true;
}

} // namespace ooxpress