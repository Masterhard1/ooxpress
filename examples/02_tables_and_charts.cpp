#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <format>
#include <string>

int main() {
    docxlite::Document doc;
    doc.create_empty();

    auto title = doc.add_paragraph("Analytical report: Tables Pro, OMML, and Charts");
    title.set_heading_level(1);

    // 1. Tables Pro with complex cell merging
    auto tbl = doc.add_table(4, 4);
    tbl.set_alignment(docxlite::Alignment::Center);
    tbl.set_column_widths({140.0, 110.0, 110.0, 120.0});
    tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);

    auto hdr_row = tbl.rows()[0];
    hdr_row.set_header(true);
    hdr_row.set_cant_split(true);
    hdr_row.set_height(26.0, docxlite::RowHeightRule::AtLeast);

    for (auto& cell : hdr_row.cells()) {
        cell.set_background_color("1F4E79");
        cell.set_vertical_alignment(docxlite::CellVerticalAlign::Center);
    }

    tbl.cell(0, 0).set_text("Department", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 1).set_text("Half-year I and II", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 3).set_text("Year total", {.bold = true, .color_hex = "FFFFFF"});
    tbl.merge_cells_horizontal(0, 1, 2);

    tbl.cell(1, 0).set_text("Infrastructure");
    tbl.cell(1, 1).set_text("Single cluster\nhigh availability", {.italic = true});
    tbl.cell(1, 1).set_background_color("FFF8E1");
    tbl.cell(1, 1).set_vertical_alignment(docxlite::CellVerticalAlign::Center);
    tbl.cell(1, 3).set_text("99.98%", {.bold = true, .color_hex = "2E7D32"});

    tbl.cell(2, 0).set_text("Compute core");
    tbl.cell(2, 3).set_text("99.95%", {.bold = true, .color_hex = "2E7D32"});
    tbl.merge_range(1, 1, 2, 2);

    tbl.cell(3, 0).set_text("Summary SLA", {.bold = true});
    tbl.cell(3, 1).set_text("Q1-Q2: Normal");
    tbl.cell(3, 2).set_text("Q3-Q4: Normal");
    tbl.cell(3, 3).set_text("Completed", {.bold = true, .color_hex = "1F4E79"});

    // 2. Office Math ML (OMML) formula without empty base nodes
    doc.add_paragraph("Throughput estimate formula:", {.bold = true}).set_spacing(14.0, 4.0);
    auto eq = doc.add_equation(docxlite::Alignment::Center);
    eq.add_text("R(N) = ")
      .add_fraction("N", "1 + α(N - 1) + βN(N - 1)")
      .add_text(" + ")
      .add_integral("0", "∞", "P(t) dt")
      .add_text(" · ")
      .add_superscript("e", "-λt");

    // 3. Native DrawingML chart
    docxlite::ChartData chart;
    chart.title = "Throughput by quarter (thousand ops/sec)";
    chart.type = docxlite::ChartType::Bar;
    chart.categories = {"Q1", "Q2", "Q3", "Q4"};
    chart.series.push_back({.name = "Plan", .values = {120.0, 140.0, 165.0, 190.0}});
    chart.series.push_back({.name = "Actual", .values = {128.0, 152.0, 178.0, 210.0}});
    doc.add_chart(chart, docxlite::Alignment::Center);

    if (!doc.save("02_tables_and_charts.docx")) {
        std::string err = std::format("Save error: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "File 02_tables_and_charts.docx created successfully.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}