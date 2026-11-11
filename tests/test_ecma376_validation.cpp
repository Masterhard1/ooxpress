#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
#include "miniz.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line, std::string_view detail = "") {
    if (!cond) {
        std::cerr << "[FAIL] Line " << line << ": " << expr;
        if (!detail.empty()) std::cerr << " (" << detail << ")";
        std::cerr << "\n";
        ++g_failures;
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)
#define TEST_CHECK_MSG(cond, msg) check((cond), #cond, __LINE__, (msg))

// Ранжирование тегов внутри <w:rPr> согласно ECMA-376 Part 1 (CT_RPr)
int rank_rPr(std::string_view name) noexcept {
    if (name == "w:rStyle")          return 10;
    if (name == "w:rFonts")          return 20;
    if (name == "w:b")               return 30;
    if (name == "w:bCs")             return 35;
    if (name == "w:i")               return 40;
    if (name == "w:iCs")             return 45;
    if (name == "w:caps")            return 50;
    if (name == "w:smallCaps")       return 55;
    if (name == "w:strike")          return 60;
    if (name == "w:dstrike")         return 65;
    if (name == "w:outline")         return 70;
    if (name == "w:shadow")          return 75;
    if (name == "w:emboss")          return 80;
    if (name == "w:imprint")         return 85;
    if (name == "w:noProof")         return 90;
    if (name == "w:snapToGrid")      return 95;
    if (name == "w:vanish")          return 100;
    if (name == "w:webHidden")       return 105;
    if (name == "w:color")           return 110;
    if (name == "w:spacing")         return 115;
    if (name == "w:w")               return 120;
    if (name == "w:kern")            return 125;
    if (name == "w:position")        return 130;
    if (name == "w:sz")              return 140;
    if (name == "w:szCs")            return 145;
    if (name == "w:highlight")       return 150;
    if (name == "w:u")               return 160;
    if (name == "w:effect")          return 165;
    if (name == "w:bdr")             return 170;
    if (name == "w:shd")             return 180;
    if (name == "w:fitText")         return 185;
    if (name == "w:vertAlign")       return 190;
    if (name == "w:rtl")             return 195;
    if (name == "w:cs")              return 200;
    if (name == "w:em")              return 205;
    if (name == "w:lang")            return 210;
    if (name == "w:eastAsianLayout") return 215;
    if (name == "w:specVanish")      return 220;
    if (name == "w:oMath")           return 225;
    if (name == "w:rPrChange")       return 230;
    return 999;
}

// Ранжирование тегов внутри <w:pPr> согласно ECMA-376 Part 1 (CT_PPr)
int rank_pPr(std::string_view name) noexcept {
    if (name == "w:pStyle")              return 10;
    if (name == "w:keepNext")            return 20;
    if (name == "w:keepLines")           return 30;
    if (name == "w:pageBreakBefore")     return 40;
    if (name == "w:framePr")             return 50;
    if (name == "w:widowControl")        return 60;
    if (name == "w:numPr")               return 70;
    if (name == "w:suppressLineNumbers") return 80;
    if (name == "w:pBdr")                return 90;
    if (name == "w:shd")                 return 100;
    if (name == "w:tabs")                return 110;
    if (name == "w:suppressAutoHyphens") return 120;
    if (name == "w:kinsoku")             return 130;
    if (name == "w:wordWrap")            return 140;
    if (name == "w:overflowPunct")       return 150;
    if (name == "w:topLinePunct")        return 160;
    if (name == "w:autoSpaceDE")         return 170;
    if (name == "w:autoSpaceDN")         return 180;
    if (name == "w:bidi")                return 190;
    if (name == "w:adjustRightInd")      return 200;
    if (name == "w:snapToGrid")          return 210;
    if (name == "w:spacing")             return 220;
    if (name == "w:ind")                 return 230;
    if (name == "w:contextualSpacing")   return 240;
    if (name == "w:mirrorIndents")       return 250;
    if (name == "w:suppressOverlap")     return 260;
    if (name == "w:jc")                  return 270;
    if (name == "w:textDirection")       return 280;
    if (name == "w:textAlignment")       return 290;
    if (name == "w:textboxTightWrap")    return 300;
    if (name == "w:outlineLvl")          return 310;
    if (name == "w:divId")               return 320;
    if (name == "w:cnfStyle")            return 330;
    if (name == "w:rPr")                 return 340;
    if (name == "w:sectPr")              return 350;
    if (name == "w:pPrChange")           return 360;
    return 999;
}

// Ранжирование тегов внутри <w:tcPr> согласно ECMA-376 Part 1 (CT_TcPr)
int rank_tcPr(std::string_view name) noexcept {
    if (name == "w:cnfStyle")      return 10;
    if (name == "w:tcW")           return 20;
    if (name == "w:gridSpan")      return 30;
    if (name == "w:hMerge")        return 40;
    if (name == "w:vMerge")        return 50;
    if (name == "w:tcBorders")     return 60;
    if (name == "w:shd")           return 70;
    if (name == "w:noWrap")        return 80;
    if (name == "w:tcMar")         return 90;
    if (name == "w:textDirection") return 100;
    if (name == "w:tcFitText")     return 110;
    if (name == "w:vAlign")        return 120;
    if (name == "w:hideMark")      return 130;
    if (name == "w:headers")       return 140;
    if (name == "w:cellIns")       return 150;
    if (name == "w:cellDel")       return 160;
    if (name == "w:cellMerge")     return 170;
    if (name == "w:tcPrChange")    return 180;
    return 999;
}

// Ранжирование тегов внутри <w:tblPr> согласно ECMA-376 Part 1 (CT_TblPr)
int rank_tblPr(std::string_view name) noexcept {
    if (name == "w:tblStyle")            return 10;
    if (name == "w:tblpPr")              return 20;
    if (name == "w:tblOverlap")          return 30;
    if (name == "w:bidiVisual")          return 40;
    if (name == "w:tblStyleRowBandSize") return 50;
    if (name == "w:tblStyleColBandSize") return 60;
    if (name == "w:tblW")                return 70;
    if (name == "w:jc")                  return 80;
    if (name == "w:tblCellSpacing")      return 90;
    if (name == "w:tblInd")              return 100;
    if (name == "w:tblBorders")          return 110;
    if (name == "w:shd")                 return 120;
    if (name == "w:tblLayout")           return 130;
    if (name == "w:tblCellMar")          return 140;
    if (name == "w:tblLook")             return 150;
    if (name == "w:tblCaption")          return 160;
    if (name == "w:tblDescription")      return 170;
    if (name == "w:tblPrChange")         return 180;
    return 999;
}

// Ранжирование тегов внутри <w:sectPr> согласно ECMA-376 Part 1 (CT_SectPr)
int rank_sectPr(std::string_view name) noexcept {
    if (name == "w:headerReference") return 10;
    if (name == "w:footerReference") return 20;
    if (name == "w:footnotePr")      return 30;
    if (name == "w:endnotePr")       return 40;
    if (name == "w:type")            return 50;
    if (name == "w:pgSz")            return 60;
    if (name == "w:pgMar")           return 70;
    if (name == "w:paperSrc")        return 80;
    if (name == "w:pgBorders")       return 90;
    if (name == "w:lnNumType")       return 100;
    if (name == "w:pgNumType")       return 110;
    if (name == "w:cols")            return 120;
    if (name == "w:formProt")        return 130;
    if (name == "w:vAlign")          return 140;
    if (name == "w:noEndnote")       return 150;
    if (name == "w:titlePg")         return 160;
    if (name == "w:textDirection")   return 170;
    if (name == "w:bidi")            return 180;
    if (name == "w:rtlGutter")       return 190;
    if (name == "w:docGrid")         return 200;
    if (name == "w:printerSettings") return 210;
    if (name == "w:sectPrChange")    return 220;
    return 999;
}

template <typename RankFn>
void verify_sequence_order(pugi::xml_node parent, RankFn rank_fn, std::string_view context_label) {
    int prev_rank = -1;
    std::string_view prev_name;
    for (pugi::xml_node child : parent.children()) {
        std::string_view cur_name = child.name();
        const int cur_rank = rank_fn(cur_name);
        if (cur_rank < prev_rank) {
            std::string msg = std::string(context_label) + ": tag <" + std::string(cur_name) +
                              "> appeared after <" + std::string(prev_name) + ">";
            TEST_CHECK_MSG(false, msg);
        }
        prev_rank = cur_rank;
        prev_name = cur_name;
    }
}

void validate_xml_tree_ecma376(const pugi::xml_document& doc, std::string_view part_name) {
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:rPr")) {
        verify_sequence_order(xp.node(), rank_rPr, std::string(part_name) + " -> w:rPr");
    }
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:pPr")) {
        verify_sequence_order(xp.node(), rank_pPr, std::string(part_name) + " -> w:pPr");
    }
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:tcPr")) {
        verify_sequence_order(xp.node(), rank_tcPr, std::string(part_name) + " -> w:tcPr");
    }
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:tblPr")) {
        verify_sequence_order(xp.node(), rank_tblPr, std::string(part_name) + " -> w:tblPr");
    }
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:sectPr")) {
        verify_sequence_order(xp.node(), rank_sectPr, std::string(part_name) + " -> w:sectPr");
    }
    // Каждая ячейка таблицы <w:tc> по схеме CT_Tc обязана заканчиваться блочным элементом (обычно <w:p>)
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:tc")) {
        pugi::xml_node tc = xp.node();
        TEST_CHECK_MSG(static_cast<bool>(tc.child("w:p")), std::string(part_name) + ": w:tc must contain w:p");
    }
    // Каждая таблица <w:tbl> обязана иметь <w:tblPr>, <w:tblGrid> и хотя бы один <w:tr>
    for (const pugi::xpath_node& xp : doc.select_nodes(".//w:tbl")) {
        pugi::xml_node tbl = xp.node();
        TEST_CHECK_MSG(static_cast<bool>(tbl.child("w:tblPr")), std::string(part_name) + ": w:tbl missing w:tblPr");
        TEST_CHECK_MSG(static_cast<bool>(tbl.child("w:tblGrid")), std::string(part_name) + ": w:tbl missing w:tblGrid");
        TEST_CHECK_MSG(static_cast<bool>(tbl.child("w:tr")), std::string(part_name) + ": w:tbl missing w:tr");
    }
}

bool command_available(const char* cmd) {
    return std::system(cmd) == 0;
}

} // namespace

int main() {
    using namespace docxlite;

    // 1. Создаем документ со всеми конструкциями стандарта ECMA-376
    Document doc;
    doc.create_empty();
    doc.set_properties({
        .title = "ECMA-376 Validation Suite",
        .subject = "XSD & Headless Rendering Check",
        .author = "DocxLite CI",
        .keywords = "ECMA-376, OpenXML, XSD, LibreOffice",
        .description = "Automated conformance verification document",
        .revision = 2,
        .company = "DocxLite Project"
    });

    doc.set_default_font("Calibri", 11.0, "1A1A1A");
    doc.add_style({
        .style_id = "CalloutBox",
        .name = "Callout Box",
        .based_on = "Normal",
        .alignment = Alignment::Justify,
        .space_before_pt = 6.0,
        .space_after_pt = 6.0,
        .text_style = {.italic = true, .font_size_pt = 10.5, .color_hex = "1F4E79"}
    });

    doc.set_page_size(PageSizePreset::A4, PageOrientation::Portrait);
    doc.set_page_margins(PageMarginPreset::Normal);
    doc.set_page_borders({.style = BorderStyle::Single, .size_pt = 1.0, .color_hex = "2F5597", .space_pt = 12.0});
    doc.set_watermark("ECMA-376 VERIFIED", "D9D9D9", WatermarkLayout::Diagonal);

    Header hdr = doc.header(HeaderFooterType::Default);
    hdr.add_paragraph("ECMA-376 Conformance Test", {.italic = true, .font_size_pt = 9.0, .color_hex = "595959"});

    Footer ftr = doc.footer(HeaderFooterType::Default);
    ftr.add_page_number(Alignment::Right, "Page ", " of ", "", {.font_size_pt = 9.0});

    doc.add_table_of_contents("Table of Contents", 3);

    Paragraph h1 = doc.add_paragraph("1. Typography, Lists, Bookmarks & Notes");
    h1.set_heading_level(1);
    doc.add_bookmark(h1, "sec_typography");

    Paragraph p_body = doc.add_paragraph("Standard run with ");
    p_body.add_run("bold, italic, underline, strike, highlight, shading", {
        .bold = true,
        .italic = true,
        .underline = true,
        .strikethrough = true,
        .font_size_pt = 12.0,
        .color_hex = "C00000",
        .font_family = "Arial",
        .highlight_color = "yellow",
        .background_hex = "EDEDED"
    });
    p_body.set_spacing(6.0, 6.0, 1.25);
    p_body.set_indent(12.0, 6.0, 18.0);
    p_body.set_border(BorderPosition::Bottom, {.style = BorderStyle::Double, .size_pt = 1.5, .color_hex = "1F4E79"});
    p_body.set_shading("F9FAFB");

    doc.add_footnote(p_body, "Conformance footnote text.");
    doc.add_endnote(p_body, "Conformance endnote text.");
    doc.add_comment(p_body, "Reviewed by ECMA-376 validator.", "CI Bot", "CI");

    Paragraph p_link = doc.add_paragraph("Links: ");
    doc.add_hyperlink(p_link, "Official ECMA-376 Standard", "https://ecma-international.org/publications-and-standards/standards/ecma-376/");
    p_link.add_run(" | ");
    doc.add_internal_hyperlink(p_link, "Jump to Section 1", "sec_typography");

    Paragraph li1 = doc.add_paragraph("First bullet item");
    li1.set_list(ListType::Bulleted, 0);
    Paragraph li2 = doc.add_paragraph("Nested numbered item");
    li2.set_list(ListType::Numbered, 1);

    // 2. Таблицы Pro и OMML
    Paragraph h2 = doc.add_paragraph("2. Tables Pro & Office Math ML");
    h2.set_heading_level(2);

    Table tbl = doc.add_table(3, 3);
    tbl.set_column_widths({140.0, 140.0, 140.0});
    tbl.set_alignment(Alignment::Center);
    tbl.set_default_cell_margins(4.0, 4.0, 6.0, 6.0);
    tbl.rows()[0].set_header(true);
    tbl.rows()[0].set_cant_split(true);
    tbl.rows()[0].set_height(22.0, RowHeightRule::AtLeast);
    tbl.cell(0, 0).set_text("Merged Header (A1:B1)", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 0).set_background_color("1F4E79");
    tbl.cell(0, 2).set_text("Metric", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 2).set_background_color("1F4E79");
    TEST_CHECK(tbl.merge_cells_horizontal(0, 0, 2));

    tbl.cell(1, 0).set_text("Vertical Span");
    tbl.cell(1, 1).set_text("Row 1");
    tbl.cell(1, 2).set_text("100%");
    tbl.cell(2, 1).set_text("Row 2");
    tbl.cell(2, 2).set_text("99.9%");
    TEST_CHECK(tbl.merge_cells_vertical(0, 1, 2));

    Equation eq = doc.add_equation(Alignment::Center);
    eq.add_text("f(x)=")
      .add_fraction("1", "2")
      .add_integral("0", "∞", "e^{-x^2}dx");

    doc.add_shape({
        .type = ShapeType::RoundedRectangle,
        .width_pt = 160.0,
        .height_pt = 45.0,
        .fill_color_hex = "E8EEF5",
        .stroke_color_hex = "1F4E79",
        .stroke_weight_pt = 1.0,
        .text = "Vector Shape ECMA-376"
    });

    ChartData chart;
    chart.title = "CI Performance Metrics";
    chart.type = ChartType::Bar;
    chart.categories = {"Q1", "Q2", "Q3"};
    chart.series.push_back({"Throughput", {120.0, 185.0, 240.0}});
    doc.add_chart(chart);

    const std::filesystem::path out_docx = std::filesystem::temp_directory_path() / "docxlite_ecma376_validation.docx";
    TEST_CHECK(doc.save(out_docx));
    TEST_CHECK(std::filesystem::exists(out_docx));
    TEST_CHECK(std::filesystem::file_size(out_docx) > 1024);

    // 3. Распаковка всех частей архива и проверка структуры XML + порядка тегов ECMA-376
    mz_zip_archive zip{};
    TEST_CHECK(mz_zip_reader_init_file(&zip, out_docx.string().c_str(), 0) != 0);

    const char* required_parts[] = {
        "[Content_Types].xml",
        "_rels/.rels",
        "word/document.xml",
        "word/_rels/document.xml.rels",
        "word/styles.xml",
        "word/settings.xml",
        "word/numbering.xml",
        "word/footnotes.xml",
        "word/endnotes.xml",
        "word/comments.xml",
        "docProps/core.xml",
        "docProps/app.xml"
    };

    for (const char* part : required_parts) {
        int idx = mz_zip_reader_locate_file(&zip, part, nullptr, 0);
        TEST_CHECK_MSG(idx >= 0, std::string("Missing mandatory OPC part: ") + part);
        if (idx >= 0) {
            size_t sz = 0;
            void* buf = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(idx), &sz, 0);
            TEST_CHECK(buf != nullptr && sz > 0);
            if (buf) {
                pugi::xml_document part_doc;
                pugi::xml_parse_result res = part_doc.load_buffer(buf, sz);
                TEST_CHECK_MSG(static_cast<bool>(res), std::string("XML parse error in ") + part + ": " + res.description());
                validate_xml_tree_ecma376(part_doc, part);
                mz_free(buf);
            }
        }
    }
    mz_zip_reader_end(&zip);

    // 4. Если в системе установлен LibreOffice, выполняем Headless-конвертацию в PDF
#ifndef _WIN32
    if (command_available("command -v libreoffice >/dev/null 2>&1")) {
        const std::filesystem::path out_dir = std::filesystem::temp_directory_path();
        const std::filesystem::path expected_pdf = out_dir / "docxlite_ecma376_validation.pdf";
        std::error_code ec;
        std::filesystem::remove(expected_pdf, ec);

        const std::string cmd = "libreoffice --headless --convert-to pdf --outdir \"" +
                                out_dir.string() + "\" \"" + out_docx.string() + "\" >/dev/null 2>&1";
        const int ret = std::system(cmd.c_str());
        TEST_CHECK_MSG(ret == 0, "libreoffice --headless --convert-to pdf returned non-zero");
        TEST_CHECK_MSG(std::filesystem::exists(expected_pdf), "PDF file was not created by LibreOffice");
        if (std::filesystem::exists(expected_pdf)) {
            TEST_CHECK_MSG(std::filesystem::file_size(expected_pdf) > 512, "Generated PDF is empty");
            std::ifstream pdf_in(expected_pdf, std::ios::binary);
            char magic[5] = {};
            pdf_in.read(magic, 5);
            TEST_CHECK_MSG(std::strncmp(magic, "%PDF-", 5) == 0, "Generated file does not have %PDF- header");
            std::filesystem::remove(expected_pdf, ec);
        }
    }
#endif

    std::error_code ec;
    std::filesystem::remove(out_docx, ec);

    if (g_failures == 0) {
        std::cout << "[PASS] test_ecma376_validation: All ECMA-376 XSD sequences and OPC parts are valid.\n";
        return 0;
    }
    return 1;
}