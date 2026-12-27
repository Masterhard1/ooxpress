#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view expr, int line) noexcept {
    if (!condition) {
        std::string msg = std::format("[FAIL] Line {}: {}\n", line, expr);
        std::fwrite(msg.data(), 1, msg.size(), stderr);
        ++g_failures;
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)

} // namespace

int main() {
    ooxpress::Document doc;
    doc.create_empty();

    auto tbl = doc.add_table(4, 4);
    tbl.set_alignment(ooxpress::Alignment::Center);
    tbl.set_column_widths({120.0, 100.0, 100.0, 140.0});
    tbl.set_default_cell_margins(4.0, 4.0, 6.0, 6.0);

    TEST_CHECK(tbl.row_count() == 4);
    TEST_CHECK(tbl.column_count() == 4);
    TEST_CHECK(tbl.alignment() == ooxpress::Alignment::Center);

    auto widths = tbl.column_widths();
    TEST_CHECK(widths.size() == 4);
    TEST_CHECK(std::abs(widths[0] - 120.0) < 0.1);
    TEST_CHECK(std::abs(widths[3] - 140.0) < 0.1);

    // Header row setup
    auto row0 = tbl.rows()[0];
    row0.set_header(true);
    row0.set_cant_split(true);
    row0.set_height(24.0, ooxpress::RowHeightRule::Exact);
    TEST_CHECK(row0.is_header());
    TEST_CHECK(row0.cant_split());
    TEST_CHECK(std::abs(row0.height() - 24.0) < 0.1);
    TEST_CHECK(row0.height_rule() == ooxpress::RowHeightRule::Exact);

    // Horizontal merge of columns 1 and 2 in row 0
    tbl.cell(0, 0).set_text("Category");
    tbl.cell(0, 1).set_text("Half-year I and II");
    tbl.cell(0, 3).set_text("Total");
    TEST_CHECK(tbl.merge_cells_horizontal(0, 1, 2));

    TEST_CHECK(tbl.cell(0, 1).grid_span() == 2);
    TEST_CHECK(std::abs(tbl.cell(0, 1).width() - 200.0) < 0.1);
    TEST_CHECK(tbl.cell(0, 3).text() == "Total\n");

    // Rectangular 2x2 merge (rows 1..2, columns 1..2)
    tbl.cell(1, 1).set_text("2x2 block");
    tbl.cell(1, 1).set_background_color("#D9E1F2", ooxpress::ThemeColor::Accent1);
    tbl.cell(1, 1).set_vertical_alignment(ooxpress::CellVerticalAlign::Center);
    tbl.cell(1, 1).set_no_wrap(true);
    TEST_CHECK(tbl.merge_range(1, 1, 2, 2));

    TEST_CHECK(tbl.cell(1, 1).grid_span() == 2);
    TEST_CHECK(tbl.cell(1, 1).vertical_merge() == ooxpress::VerticalMergeType::Restart);
    TEST_CHECK(tbl.cell(2, 1).vertical_merge() == ooxpress::VerticalMergeType::Continue);
    TEST_CHECK(tbl.cell(1, 1).background_color() == "D9E1F2");
    TEST_CHECK(tbl.cell(1, 1).vertical_alignment() == ooxpress::CellVerticalAlign::Center);
    TEST_CHECK(tbl.cell(1, 1).no_wrap());

    // Inserting a row into the middle of a rectangular block (rows 1..2, columns 1..2) must inherit both vMerge and gridSpan
    tbl.insert_row(2);
    TEST_CHECK(tbl.row_count() == 5);
    TEST_CHECK(tbl.cell(2, 1).vertical_merge() == ooxpress::VerticalMergeType::Continue);
    TEST_CHECK(tbl.cell(2, 1).grid_span() == 2);
    TEST_CHECK(std::abs(tbl.cell(2, 1).width() - 200.0) < 0.1);

    // merge_range transactionality: a row out-of-range must not partially corrupt existing rows
    auto tbl_tx = doc.add_table(2, 3);
    TEST_CHECK(!tbl_tx.merge_range(0, 0, 5, 2));
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidTableCoordinates);
    TEST_CHECK(tbl_tx.rows()[0].cells().size() == 3);
    TEST_CHECK(tbl_tx.cell(0, 0).grid_span() == 1);

    // Guard against an orphaned vMerge=Continue when a horizontal merge covers the start of a vertical merge
    auto tbl_vm = doc.add_table(2, 3);
    TEST_CHECK(tbl_vm.merge_cells_vertical(1, 0, 2));
    TEST_CHECK(tbl_vm.cell(1, 1).vertical_merge() == ooxpress::VerticalMergeType::Continue);
    TEST_CHECK(tbl_vm.merge_cells_horizontal(0, 0, 2));
    // After absorbing (0,1), cell (1,1) must become Restart rather than remain an orphaned Continue
    TEST_CHECK(tbl_vm.cell(1, 1).vertical_merge() == ooxpress::VerticalMergeType::Restart);

    // Check a nested table inside a cell (TableCell::add_table / TableCell::tables)
    auto nested_tbl = tbl.cell(4, 0).add_table(2, 2);
    TEST_CHECK(nested_tbl.is_valid());
    nested_tbl.cell(0, 0).set_text("Nested A1");
    nested_tbl.cell(1, 1).set_text("Nested B2");
    TEST_CHECK(tbl.cell(4, 0).tables().size() == 1);
    TEST_CHECK(tbl.cell(4, 0).text().find("Nested A1") != std::string::npos);

    // Check <w:tblGrid> synchronization on TableRow::add_cell()
    tbl.rows()[4].add_cell("Additional 5th column");
    TEST_CHECK(tbl.column_count() == 5);
    TEST_CHECK(tbl.column_widths().size() == 5);

    // Check ECMA-376 invariants: presence of <w:tblGrid> and a trailing <w:p> in every <w:tc>
    pugi::xml_node raw_tbl = tbl.raw_node();
    TEST_CHECK(static_cast<bool>(raw_tbl.child("w:tblGrid")));
    for (pugi::xml_node tr : raw_tbl.children("w:tr")) {
        for (pugi::xml_node tc : tr.children("w:tc")) {
            TEST_CHECK(static_cast<bool>(tc.last_child()));
            TEST_CHECK(std::strcmp(tc.last_child().name(), "w:p") == 0);
        }
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_table_pro passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}