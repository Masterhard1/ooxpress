#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <format>
#include <string>

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Document's global font and a custom named style (word/styles.xml)
    doc.set_default_font("Georgia", 11.0, "1A1A1A");
    doc.add_style({
        .style_id = "EditorialNote",
        .name = "Editorial Note",
        .based_on = "Normal",
        .alignment = docxlite::Alignment::Justify,
        .space_before_pt = 6.0,
        .space_after_pt = 8.0,
        .line_spacing_multiplier = 1.25,
        .text_style = {.italic = true, .font_size_pt = 10.5, .color_hex = "1F4E79"}
    });

    // 2. Section 1 (Portrait): its own header/footer, footnotes, and review comments
    doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
    doc.set_page_margins(docxlite::PageMarginPreset::Normal);

    auto hdr1 = doc.header(docxlite::HeaderFooterType::Default);
    hdr1.add_paragraph("Section I — Explanatory note (Portrait)", {.italic = true, .font_size_pt = 9.0, .color_hex = "595959"})
        .set_alignment(docxlite::Alignment::Right);

    auto ftr1 = doc.footer(docxlite::HeaderFooterType::Default);
    ftr1.add_page_number(docxlite::Alignment::Center, "Page ", " of ", "", {.font_size_pt = 9.0});

    auto h1 = doc.add_paragraph("1. Architecture overview");
    h1.set_heading_level(1);

    auto p_intro = doc.add_paragraph(
        "This document demonstrates multi-section layout, named styles, "
        "footnotes and endnotes, and comment sanitization before publication."
    );
    p_intro.set_style_id("EditorialNote");
    p_intro.add_footnote("Footnote: each section's settings are stored in its own <w:sectPr>.");
    p_intro.add_endnote("Endnote: ECMA-376 standard Part 1, §17.6 (Sections).");
    p_intro.add_comment("Draft reviewer comment (will be removed before publication).", "Editor", "ED");

    // 3. Section 2 (Landscape): isolated header/footer and a wide summary table
    doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);
    auto hdr2 = doc.header(docxlite::HeaderFooterType::Default);
    hdr2.add_paragraph("Section II — Wide metrics matrix (Landscape)", {.bold = true, .font_size_pt = 9.0, .color_hex = "1F4E79"})
        .set_alignment(docxlite::Alignment::Right);

    auto h2 = doc.add_paragraph("2. Regional SLA summary matrix");
    h2.set_heading_level(1);

    auto tbl = doc.add_table(3, 6);
    tbl.set_column_widths({140.0, 110.0, 110.0, 110.0, 110.0, 110.0});
    tbl.rows()[0].set_header(true);
    const char* cols[] = {"Region", "Q1", "Q2", "Q3", "Q4", "Average SLA"};
    for (std::size_t c = 0; c < 6; ++c) {
        auto cell = tbl.cell(0, c);
        cell.set_background_color("1F4E79");
        cell.set_vertical_alignment(docxlite::CellVerticalAlign::Center);
        cell.set_text(cols[c], {.bold = true, .color_hex = "FFFFFF"});
    }
    tbl.cell(1, 0).set_text("West Europe");
    tbl.cell(1, 1).set_text("99.95%");
    tbl.cell(1, 2).set_text("99.97%");
    tbl.cell(1, 3).set_text("99.99%");
    tbl.cell(1, 4).set_text("99.98%");
    tbl.cell(1, 5).set_text("99.97%", {.bold = true, .color_hex = "2E7D32"});

    tbl.cell(2, 0).set_text("East Asia");
    tbl.cell(2, 1).set_text("99.91%");
    tbl.cell(2, 2).set_text("99.94%");
    tbl.cell(2, 3).set_text("99.96%");
    tbl.cell(2, 4).set_text("99.97%");
    tbl.cell(2, 5).set_text("99.95%", {.bold = true, .color_hex = "2E7D32"});

    // 4. Section 3 (Portrait, 2 columns with a vertical separator)
    doc.add_section_break(docxlite::PageOrientation::Portrait, docxlite::SectionBreakType::NextPage);
    doc.set_columns(2, 24.0, /*separator_line=*/true);

    auto h3 = doc.add_paragraph("3. Conclusions (two-column layout)");
    h3.set_heading_level(1);

    doc.add_paragraph("Left column: section breaks allow combining portrait and landscape pages in one document.");
    doc.add_break(docxlite::BreakType::Column);
    doc.add_paragraph("Right column: each section keeps independent margins, headers/footers, and column count.");

    // 5. Sanitization before release: accept all revisions and delete internal reviewer comments
    doc.accept_all_revisions_and_strip_comments();

    if (!doc.save("04_multisection_styles_and_review.docx")) {
        std::string err = std::format("Save error: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "File 04_multisection_styles_and_review.docx created successfully.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}