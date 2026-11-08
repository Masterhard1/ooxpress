#include "docxlite/table.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>

namespace docxlite {

using namespace detail;

// ============================================================================
// TableCell Implementation (Tables Pro)
// ============================================================================

std::string TableCell::text() const {
    std::string res;
    for (const auto& p : paragraphs()) {
        res += p.text();
        res += '\n';
    }
    return res;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    while (pugi::xml_node p = node.child("w:p")) {
        node.remove_child(p);
    }
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> res;
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node p : node.children("w:p")) {
        res.emplace_back(to_handle(p), m_document);
    }
    return res;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return Paragraph{};
    // По ECMA-376 пустая ячейка создается с одним пустым <w:p/>.
    // Если в ячейке ровно один полностью пустой <w:p>, переиспользуем его.
    pugi::xml_node first_p = node.child("w:p");
    if (first_p && !first_p.next_sibling("w:p") && !first_p.first_child()) {
        Paragraph para(to_handle(first_p), m_document);
        if (!text.empty()) para.add_run(text, style);
        return para;
    }

    pugi::xml_node p = node.append_child("w:p");
    Paragraph para(to_handle(p), m_document);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

void TableCell::set_grid_span(int span) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
    if (span <= 1) {
        tcPr.remove_child("w:gridSpan");
    } else {
        ensure_attr(ensure_child(tcPr, "w:gridSpan"), "w:val").set_value(std::clamp(span, 1, 1024));
    }
    sort_tcPr(tcPr);
}

int TableCell::grid_span() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 1;
    pugi::xml_node gs = node.child("w:tcPr").child("w:gridSpan");
    return gs ? std::clamp(gs.attribute("w:val").as_int(1), 1, 1024) : 1;
}

void TableCell::set_vertical_merge(VerticalMergeType type) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return VerticalMergeType::None;
    pugi::xml_node vm = node.child("w:tcPr").child("w:vMerge");
    if (!vm) return VerticalMergeType::None;
    std::string_view val = vm.attribute("w:val").as_string();
    if (val == "restart") return VerticalMergeType::Restart;
    return VerticalMergeType::Continue;
}

void TableCell::set_background_color(std::string_view hex_color, ThemeColor theme) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
    if (hex_color.empty() && theme == ThemeColor::None) {
        tcPr.remove_child("w:shd");
    } else {
        pugi::xml_node shd = ensure_child(tcPr, "w:shd");
        ensure_attr(shd, "w:val") = "clear";
        ensure_attr(shd, "w:color") = "auto";
        auto clean = clean_hex(hex_color);
        if (!clean.empty()) {
            ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
        } else {
            ensure_attr(shd, "w:fill") = "auto";
        }
        if (theme != ThemeColor::None) {
            ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme);
        } else {
            shd.remove_attribute("w:themeFill");
        }
    }
    sort_tcPr(tcPr);
}

std::string TableCell::background_color() const {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return {};
    pugi::xml_node shd = node.child("w:tcPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TableCell::set_vertical_alignment(CellVerticalAlign align) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return CellVerticalAlign::Top;
    pugi::xml_node va = node.child("w:tcPr").child("w:vAlign");
    if (!va) return CellVerticalAlign::Top;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "center") return CellVerticalAlign::Center;
    if (val == "bottom") return CellVerticalAlign::Bottom;
    return CellVerticalAlign::Top;
}

void TableCell::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
    pugi::xml_node tcBorders = ensure_child(tcPr, "w:tcBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tcBorders, tag);
        write_border_node(b, border, /*include_space=*/true);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    if (pugi::xml_node tcPr = node.child("w:tcPr")) {
        tcPr.remove_child("w:tcBorders");
    }
}

void TableCell::set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    pugi::xml_node mar = node.child("w:tcPr").child("w:tcMar");
    if (!mar) return res;
    if (pugi::xml_node n = mar.child("w:top"))    res.top_pt    = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:bottom")) res.bottom_pt = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:left"))   res.left_pt   = twip_to_pt(n.attribute("w:w").as_llong(108));
    if (pugi::xml_node n = mar.child("w:right"))  res.right_pt  = twip_to_pt(n.attribute("w:w").as_llong(108));
    return res;
}

void TableCell::set_no_wrap(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
    if (enable) ensure_child(tcPr, "w:noWrap");
    else tcPr.remove_child("w:noWrap");
    sort_tcPr(tcPr);
}

bool TableCell::no_wrap() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return false;
    return check_openxml_toggle(node.child("w:tcPr").child("w:noWrap"));
}

void TableCell::set_width(double width_pt, TableWidthType type) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tcPr = ensure_tcPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0.0;
    pugi::xml_node tcW = node.child("w:tcPr").child("w:tcW");
    if (!tcW) return 0.0;
    std::string_view t = tcW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tcW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tcW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType TableCell::width_type() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TableWidthType::Auto;
    pugi::xml_node tcW = node.child("w:tcPr").child("w:tcW");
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node tc : node.children("w:tc")) {
        res.emplace_back(to_handle(tc), m_document);
    }
    return res;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TableCell{};
    pugi::xml_node tc = node.append_child("w:tc");
    pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
    pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
    ensure_attr(tcW, "w:w") = "0";
    ensure_attr(tcW, "w:type") = "auto";
    pugi::xml_node p = tc.append_child("w:p");
    Paragraph para(to_handle(p), m_document);
    if (!text.empty()) para.add_run(text, style);
    return TableCell(to_handle(tc), m_document);
}

void TableRow::set_header(bool is_header) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node trPr = ensure_trPr(node);
    if (is_header) ensure_child(trPr, "w:tblHeader");
    else trPr.remove_child("w:tblHeader");
    sort_trPr(trPr);
}

bool TableRow::is_header() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return false;
    return check_openxml_toggle(node.child("w:trPr").child("w:tblHeader"));
}

void TableRow::set_cant_split(bool cant_split) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node trPr = ensure_trPr(node);
    if (cant_split) ensure_child(trPr, "w:cantSplit");
    else trPr.remove_child("w:cantSplit");
    sort_trPr(trPr);
}

bool TableRow::cant_split() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return false;
    return check_openxml_toggle(node.child("w:trPr").child("w:cantSplit"));
}

void TableRow::set_height(double height_pt, RowHeightRule rule) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node trPr = ensure_trPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0.0;
    pugi::xml_node trH = node.child("w:trPr").child("w:trHeight");
    return trH ? twip_to_pt(trH.attribute("w:val").as_llong(0)) : 0.0;
}

RowHeightRule TableRow::height_rule() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return RowHeightRule::Auto;
    pugi::xml_node trH = node.child("w:trPr").child("w:trHeight");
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node tr : node.children("w:tr")) {
        res.emplace_back(to_handle(tr), m_document);
    }
    return res;
}

TableRow Table::add_row() {
    if (!m_handle) return TableRow{};
    return insert_row(row_count());
}

TableRow Table::insert_row(size_t index) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TableRow{};

    std::vector<pugi::xml_node> tr_nodes;
    for (pugi::xml_node tr : node.children("w:tr")) {
        tr_nodes.push_back(tr);
    }

    pugi::xml_node new_tr;
    if (index >= tr_nodes.size()) {
        new_tr = node.append_child("w:tr");
        index = tr_nodes.size();
    } else {
        new_tr = node.insert_child_before("w:tr", tr_nodes[index]);
    }

    // Определяем число колонок и ширины по <w:tblGrid>
    std::vector<long long> col_twips;
    if (pugi::xml_node grid = node.child("w:tblGrid")) {
        for (pugi::xml_node gc : grid.children("w:gridCol")) {
            col_twips.push_back(gc.attribute("w:w").as_llong(1440));
        }
    }
    if (col_twips.empty()) {
        const size_t fallback_cols = std::max<size_t>(1, column_count());
        col_twips.assign(fallback_cols, 1440);
    }

    for (size_t c = 0; c < col_twips.size(); ++c) {
        pugi::xml_node tc = new_tr.append_child("w:tc");
        pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
        pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
        ensure_attr(tcW, "w:w").set_value(col_twips[c]);
        ensure_attr(tcW, "w:type") = "dxa";

        // Если строка вставляется внутрь активного вертикального объединения (<w:vMerge/>),
        // наследуем статус Continue, чтобы не разорвать вертикальный диапазон
        if (index > 0 && index < tr_nodes.size()) {
            TableCell below_cell = cell(index + 1, c);
            if (below_cell && below_cell.vertical_merge() == VerticalMergeType::Continue) {
                ensure_child(tcPr, "w:vMerge");
            }
        }
        sort_tcPr(tcPr);
        tc.append_child("w:p");
    }

    return TableRow(to_handle(new_tr), m_document);
}

bool Table::remove_row(size_t index) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return false;

    std::vector<pugi::xml_node> tr_nodes;
    for (pugi::xml_node tr : node.children("w:tr")) {
        tr_nodes.push_back(tr);
    }
    if (index >= tr_nodes.size()) {
        if (m_document) {
            m_document->report_error(ErrorCode::InvalidTableCoordinates, "Индекс удаляемой строки выходит за пределы таблицы");
        }
        return false;
    }

    // Если удаляемая строка содержала начало вертикального объединения (<w:vMerge w:val="restart"/>),
    // а следующая строка имеет статус Continue, повышаем следующую строку до Restart
    if (index + 1 < tr_nodes.size()) {
        const size_t cols = column_count();
        for (size_t c = 0; c < cols; ++c) {
            TableCell curr_c = cell(index, c);
            TableCell next_c = cell(index + 1, c);
            if (curr_c && next_c &&
                curr_c.vertical_merge() == VerticalMergeType::Restart &&
                next_c.vertical_merge() == VerticalMergeType::Continue) {
                next_c.set_vertical_merge(VerticalMergeType::Restart);
            }
        }
    }

    node.remove_child(tr_nodes[index]);

    // По ECMA-376 таблица обязана содержать хотя бы одну строку <w:tr>
    if (!node.child("w:tr")) {
        insert_row(0);
    }
    return true;
}

std::string Table::style_id() const {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return {};
    pugi::xml_node st = node.child("w:tblPr").child("w:tblStyle");
    return st ? st.attribute("w:val").as_string() : "";
}

void Table::set_style_id(std::string_view id) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
    if (id.empty()) {
        tblPr.remove_child("w:tblStyle");
    } else {
        ensure_attr(ensure_child(tblPr, "w:tblStyle"), "w:val").set_value(id.data(), id.size());
    }
    sort_tblPr(tblPr);
}

size_t Table::row_count() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0;
    return static_cast<size_t>(std::distance(node.children("w:tr").begin(), node.children("w:tr").end()));
}

size_t Table::column_count() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0;
    size_t max_cols = 0;
    if (pugi::xml_node grid = node.child("w:tblGrid")) {
        auto children = grid.children("w:gridCol");
        max_cols = static_cast<size_t>(std::distance(children.begin(), children.end()));
    }
    for (pugi::xml_node tr : node.children("w:tr")) {
        size_t row_cols = 0;
        for (pugi::xml_node tc : tr.children("w:tc")) {
            row_cols += static_cast<size_t>(TableCell(to_handle(tc)).grid_span());
        }
        if (row_cols > max_cols) max_cols = row_cols;
    }
    return max_cols;
}

TableCell Table::cell(size_t r, size_t c) const {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TableCell{};
    size_t cur_r = 0;
    for (pugi::xml_node tr : node.children("w:tr")) {
        if (cur_r == r) {
            size_t logical_col = 0;
            for (pugi::xml_node tc : tr.children("w:tc")) {
                size_t span = static_cast<size_t>(TableCell(to_handle(tc), m_document).grid_span());
                if (c >= logical_col && c < logical_col + span) {
                    return TableCell(to_handle(tc), m_document);
                }
                logical_col += span;
            }
            if (m_document) {
                m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                         "Индекс колонки выходит за пределы строки (или повреждена сетка w:tblGrid)");
            }
            return TableCell{};
        }
        ++cur_r;
    }
    if (m_document) {
        m_document->report_error(ErrorCode::InvalidTableCoordinates, "Индекс строки выходит за пределы таблицы");
    }
    return TableCell{};
}

void Table::set_column_widths(const std::vector<double>& widths_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node || widths_pt.empty()) return;
    pugi::xml_node grid = ensure_tblGrid(node);
    while (pugi::xml_node gc = grid.first_child()) {
        grid.remove_child(gc);
    }

    std::vector<long long> twips;
    twips.reserve(widths_pt.size());
    long long total_twips = 0;
    for (double w : widths_pt) {
        long long tw = pt_to_twip(std::max(1.0, w));
        twips.push_back(tw);
        total_twips += tw;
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
            TableCell cell_wrap(to_handle(tc), m_document);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    pugi::xml_node grid = node.child("w:tblGrid");
    if (!grid) return res;
    for (pugi::xml_node gc : grid.children("w:gridCol")) {
        res.push_back(twip_to_pt(gc.attribute("w:w").as_llong(0)));
    }
    return res;
}

void Table::set_width(double width_pt, TableWidthType type) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0.0;
    pugi::xml_node tblW = node.child("w:tblPr").child("w:tblW");
    if (!tblW) return 0.0;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tblW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tblW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType Table::width_type() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TableWidthType::Auto;
    pugi::xml_node tblW = node.child("w:tblPr").child("w:tblW");
    if (!tblW) return TableWidthType::Auto;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "dxa") return TableWidthType::Exact;
    if (t == "pct") return TableWidthType::Percent;
    return TableWidthType::Auto;
}

void Table::set_alignment(Alignment align) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return Alignment::Left;
    pugi::xml_node jc = node.child("w:tblPr").child("w:jc");
    if (!jc) return Alignment::Left;
    std::string_view val = jc.attribute("w:val").as_string();
    if (val == "center") return Alignment::Center;
    if (val == "right") return Alignment::Right;
    return Alignment::Left;
}

void Table::set_indent(double indent_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
    pugi::xml_node ind = ensure_child(tblPr, "w:tblInd");
    ensure_attr(ind, "w:w").set_value(pt_to_twip(indent_pt));
    ensure_attr(ind, "w:type") = "dxa";
    sort_tblPr(tblPr);
}

double Table::indent() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return 0.0;
    pugi::xml_node ind = node.child("w:tblPr").child("w:tblInd");
    return ind ? twip_to_pt(ind.attribute("w:w").as_llong(0)) : 0.0;
}

void Table::set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    pugi::xml_node mar = node.child("w:tblPr").child("w:tblCellMar");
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node tblPr = ensure_tblPr(node);
    pugi::xml_node tblBorders = ensure_child(tblPr, "w:tblBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tblBorders, tag);
        write_border_node(b, border, /*include_space=*/true);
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
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    if (pugi::xml_node tblPr = node.child("w:tblPr")) {
        tblPr.remove_child("w:tblBorders");
    }
}

bool Table::merge_cells_horizontal(size_t row, size_t start_col, size_t span) {
    pugi::xml_node node = to_node(m_handle);
    if (!node || span <= 1) return false;
    size_t cur_r = 0;
    for (pugi::xml_node tr : node.children("w:tr")) {
        if (cur_r == row) {
            size_t logical_col = 0;
            pugi::xml_node target_tc;
            size_t accumulated_span = 0;
            double accumulated_width_pt = 0.0;
            std::vector<pugi::xml_node> to_remove;

            for (pugi::xml_node tc : tr.children("w:tc")) {
                TableCell cell_wrap(to_handle(tc), m_document);
                size_t cell_span = static_cast<size_t>(cell_wrap.grid_span());

                if (!target_tc && start_col >= logical_col && start_col < logical_col + cell_span) {
                    target_tc = tc;
                    accumulated_span = cell_span;
                    if (cell_wrap.width_type() == TableWidthType::Exact) {
                        accumulated_width_pt += cell_wrap.width();
                    }
                } else if (target_tc && accumulated_span < span) {
                    accumulated_span += cell_span;
                    if (cell_wrap.width_type() == TableWidthType::Exact) {
                        accumulated_width_pt += cell_wrap.width();
                    }
                    to_remove.push_back(tc);
                }
                logical_col += cell_span;
            }

            if (target_tc && accumulated_span > 1) {
                TableCell target_cell(to_handle(target_tc), m_document);
                target_cell.set_grid_span(static_cast<int>(accumulated_span));
                if (accumulated_width_pt > 0.0) {
                    target_cell.set_width(accumulated_width_pt, TableWidthType::Exact);
                }
                for (pugi::xml_node rem : to_remove) {
                    tr.remove_child(rem);
                }
                return true;
            }
            if (m_document) {
                m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                         "Не удалось выполнить горизонтальное слияние: некорректный диапазон колонок");
            }
            return false;
        }
        ++cur_r;
    }
    if (m_document) {
        m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                 "Не удалось выполнить горизонтальное слияние: строка не найдена");
    }
    return false;
}

bool Table::merge_cells_vertical(size_t col, size_t start_row, size_t count) {
    if (!m_handle || count <= 1) return false;
    const size_t total_rows = row_count();
    if (start_row >= total_rows || start_row + count > total_rows) {
        if (m_document) {
            m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                     "Не удалось выполнить вертикальное слияние: диапазон строк выходит за пределы таблицы");
        }
        return false;
    }
    for (size_t r = start_row; r < start_row + count; ++r) {
        TableCell tc = cell(r, col);
        if (!tc) return false;
    }
    for (size_t r = start_row; r < start_row + count; ++r) {
        TableCell tc = cell(r, col);
        tc.set_vertical_merge(r == start_row ? VerticalMergeType::Restart : VerticalMergeType::Continue);
    }
    return true;
}

bool Table::merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col) {
    if (!m_handle || bottom_row < top_row || right_col < left_col) {
        if (m_document) {
            m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                     "Некорректные координаты прямоугольного диапазона merge_range");
        }
        return false;
    }
    const size_t total_rows = row_count();
    if (bottom_row >= total_rows) {
        if (m_document) {
            m_document->report_error(ErrorCode::InvalidTableCoordinates,
                                     "Нижняя граница merge_range превышает число строк таблицы");
        }
        return false;
    }

    // Предварительная проверка доступности всех ячеек диапазона на случай битой сетки
    for (size_t r = top_row; r <= bottom_row; ++r) {
        if (!cell(r, left_col) || !cell(r, right_col)) {
            return false;
        }
    }

    const size_t h_span = right_col - left_col + 1;
    const size_t v_count = bottom_row - top_row + 1;

    for (size_t r = top_row; r <= bottom_row; ++r) {
        if (v_count > 1) {
            TableCell tc = cell(r, left_col);
            if (tc) {
                tc.set_vertical_merge(r == top_row ? VerticalMergeType::Restart : VerticalMergeType::Continue);
            }
        }
        if (h_span > 1) {
            if (!merge_cells_horizontal(r, left_col, h_span)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace docxlite