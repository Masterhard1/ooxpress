#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <format>
#include <string>

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Package metadata (docProps/core.xml and docProps/app.xml)
    doc.set_properties({
        .title = "Technical Architecture Regulation",
        .subject = "ECMA-376 Office Open XML Standard",
        .author = "Engineering Department",
        .keywords = "C++20, DocxLite, OpenXML, Report",
        .description = "Example of generating a document with a table of contents, bookmarks, and headers/footers",
        .revision = 1,
        .company = "DocxLite Engineering"
    });

    // 2. Cover page and watermark
    doc.add_cover_page({
        .title = "Technical Regulation",
        .subtitle = "High-speed document generation in C++20",
        .author = "Engineering Department",
        .organization = "DocxLite Engineering",
        .date = "07.11.2026",
        .abstract_text = "The document was generated automatically without external dependencies.",
        .style = docxlite::CoverPageStyle::Modern
    });

    doc.set_watermark("APPROVED", "E0E6ED", docxlite::WatermarkLayout::Diagonal);

    // 3. Header and footer with page numbering
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    auto hp = hdr.add_paragraph("Technical Regulation — DocxLite", {.italic = true, .color_hex = "595959"});
    hp.set_alignment(docxlite::Alignment::Right);

    auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
    ftr.add_page_number(docxlite::Alignment::Center, "Page ", " of ", "");

    // 4. Automatic table of contents (TOC \o "1-3" \h \z \u + w:updateFields)
    doc.add_table_of_contents("Table of Contents", 3);
    doc.add_page_break();

    // 5. Sections with internal bookmarks and links
    auto h1 = doc.add_paragraph("1. General Provisions");
    h1.set_heading_level(1);
    h1.set_keep_with_next(true);
    doc.add_bookmark(h1, "sec_general");

    auto p1 = doc.add_paragraph(
        "The DocxLite library ensures deterministic generation of XML nodes in strict accordance with the ECMA-376 schema."
    );
    p1.set_alignment(docxlite::Alignment::Justify);
    p1.set_indent(0.0, 0.0, 24.0);

    auto h2 = doc.add_paragraph("1.1. Supported Primitives");
    h2.set_heading_level(2);

    auto li1 = doc.add_paragraph("Merging split text fragments (Split-Run Coalescing)");
    li1.set_list(docxlite::ListType::Bulleted, 0);
    auto li2 = doc.add_paragraph("Table Mail Merge and multi-line substitutions");
    li2.set_list(docxlite::ListType::Bulleted, 0);

    auto p_nav = doc.add_paragraph("Navigation: ");
    doc.add_internal_hyperlink(p_nav, "Back to section 1", "sec_general");
    p_nav.add_run(" | ");
    doc.add_hyperlink(p_nav, "ECMA-376 Specification", "https://www.ecma-international.org/publications-and-standards/standards/ecma-376/");

    if (!doc.save("01_basic_report.docx")) {
        std::string err = std::format("Save error: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "File 01_basic_report.docx created successfully.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}