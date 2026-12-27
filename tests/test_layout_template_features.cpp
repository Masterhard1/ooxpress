// Regression tests for template engine blocks ({{#if}}, paragraph loops, image placeholders,
// w:sdt), layout features (wp:anchor, PNG/JPEG auto-sizing, numbering restart/multilevel 1.1.1.,
// charts with embedded .xlsx) and nested OMML formulas.
#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
#include "docxlite_miniz_prefix.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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

constexpr std::uint8_t kTinyPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
    0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
    0x42, 0x60, 0x82
};

std::vector<std::string> list_entries(const std::vector<std::uint8_t>& archive) {
    std::vector<std::string> names;
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) return names;
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        char name[512] = {};
        if (mz_zip_reader_get_filename(&zip, i, name, sizeof(name)) > 0) {
            names.emplace_back(name);
        }
    }
    mz_zip_reader_end(&zip);
    return names;
}

std::string extract_part(const std::vector<std::uint8_t>& archive, const char* entry_name) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) return {};
    const int idx = mz_zip_reader_locate_file(&zip, entry_name, nullptr, 0);
    if (idx < 0) {
        mz_zip_reader_end(&zip);
        return {};
    }
    std::size_t size = 0;
    void* data = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(idx), &size, 0);
    std::string out;
    if (data) {
        out.assign(static_cast<const char*>(data), size);
        std::free(data);
    }
    mz_zip_reader_end(&zip);
    return out;
}

pugi::xml_node append_raw_paragraph(pugi::xml_node container, std::string_view text) {
    pugi::xml_node p = container.append_child("w:p");
    pugi::xml_node r = p.append_child("w:r");
    pugi::xml_node t = r.append_child("w:t");
    t.text().set(text.data(), text.size());
    return p;
}

std::size_t count_paragraph_text(const docxlite::Document& doc, std::string_view expected) {
    std::size_t count = 0;
    for (const auto& p : doc.paragraphs()) {
        if (p.text() == expected) ++count;
    }
    return count;
}

// ---- Template engine: {{#if}}, paragraph loops, image placeholders, w:sdt ----

void test_template_blocks_and_sdt() {
    docxlite::Document doc;
    doc.create_empty();

    doc.add_paragraph("{{#if show}}");
    doc.add_paragraph("Visible {{name}}");
    doc.add_paragraph("{{else}}");
    doc.add_paragraph("Hidden");
    doc.add_paragraph("{{/if}}");

    doc.add_paragraph("{{#if !flag}}");
    doc.add_paragraph("Negated OK");
    doc.add_paragraph("{{/if}}");

    doc.add_paragraph("{{#rows}}");
    doc.add_paragraph("Row {{title}}");
    doc.add_paragraph("{{#rows2}}");
    doc.add_paragraph("Sub {{sub}}");
    doc.add_paragraph("{{/rows2}}");
    doc.add_paragraph("{{/rows}}");

    doc.add_paragraph("{{#cards}}");
    auto anchor = doc.add_paragraph();

    pugi::xml_node anchor_node = anchor.raw_node();
    pugi::xml_node body = anchor_node.parent();
    pugi::xml_node sect_pr = body.child("w:sectPr");

    auto insert_before_sect = [&](const char* name) {
        return sect_pr ? body.insert_child_before(name, sect_pr) : body.append_child(name);
    };

    // SDT wrapped by a paragraph loop: the whole content control must be cloned
    pugi::xml_node card_sdt = insert_before_sect("w:sdt");
    pugi::xml_node card_sdt_pr = card_sdt.append_child("w:sdtPr");
    card_sdt_pr.append_child("w:id").append_attribute("w:val") = "77";
    append_raw_paragraph(card_sdt.append_child("w:sdtContent"), "Card {{title}}");

    doc.add_paragraph("{{/cards}}");

    // SDT with conditionals and global placeholders inside w:sdtContent
    pugi::xml_node inner_sdt = insert_before_sect("w:sdt");
    pugi::xml_node inner_sdt_pr = inner_sdt.append_child("w:sdtPr");
    inner_sdt_pr.append_child("w:id").append_attribute("w:val") = "42";
    pugi::xml_node inner_content = inner_sdt.append_child("w:sdtContent");
    append_raw_paragraph(inner_content, "{{#if show}}");
    append_raw_paragraph(inner_content, "Inside SDT {{name}}");
    append_raw_paragraph(inner_content, "{{/if}}");

    auto p_image = doc.add_paragraph("{{image:logo}}");
    auto p_mixed = doc.add_paragraph("Pic {{image:logo}}");

    docxlite::TemplateContext context;
    context.replacements = {{"{{name}}", "Alice"}};
    context.conditions = {{"show", true}, {"flag", false}};
    context.paragraph_blocks = {
        {"rows", {{{"title", "R1"}}, {{"title", "R2"}}}},
        {"rows2", {{{"sub", "A"}}, {{"sub", "B"}}}},
        {"cards", {{{"title", "C1"}}, {{"title", "C2"}}}}
    };
    docxlite::TemplateImage logo;
    logo.data.assign(kTinyPng, kTinyPng + sizeof(kTinyPng));
    logo.extension = "png";
    logo.options.width_px = 0.0;
    logo.options.height_px = 0.0;
    context.images["logo"] = logo;

    const std::size_t ops = doc.render_document(context);
    TEST_CHECK(ops > 0);

    const std::string all = doc.get_text();
    TEST_CHECK(all.find("Visible Alice") != std::string::npos);
    TEST_CHECK(all.find("Hidden") == std::string::npos);
    TEST_CHECK(all.find("Negated OK") != std::string::npos);
    TEST_CHECK(count_paragraph_text(doc, "Row R1") == 1);
    TEST_CHECK(count_paragraph_text(doc, "Row R2") == 1);
    TEST_CHECK(count_paragraph_text(doc, "Sub A") == 2);
    TEST_CHECK(count_paragraph_text(doc, "Sub B") == 2);
    TEST_CHECK(all.find("Card C1") != std::string::npos);
    TEST_CHECK(all.find("Card C2") != std::string::npos);
    TEST_CHECK(all.find("Inside SDT Alice") != std::string::npos);
    TEST_CHECK(all.find("{{") == std::string::npos);

    TEST_CHECK(p_image.images().size() == 1);
    TEST_CHECK(p_image.text().empty());
    TEST_CHECK(p_image.images()[0].width_px == 1.0);
    TEST_CHECK(p_image.images()[0].height_px == 1.0);
    TEST_CHECK(p_mixed.images().size() == 1);
    TEST_CHECK(p_mixed.text() == "Pic ");

    std::vector<std::uint8_t> bytes;
    TEST_CHECK(doc.save_to_memory(bytes));
    const std::string doc_xml = extract_part(bytes, "word/document.xml");
    TEST_CHECK(!doc_xml.empty());
    TEST_CHECK(doc_xml.find("{{#") == std::string::npos);
    TEST_CHECK(doc_xml.find("{{/") == std::string::npos);
    TEST_CHECK(doc_xml.find("{{image:") == std::string::npos);

    pugi::xml_document parsed;
    TEST_CHECK(parsed.load_string(doc_xml.c_str()));
    std::set<std::string> sdt_ids;
    // Collect all w:sdtPr/w:id values directly without XPath
    for (pugi::xml_node cur = parsed.child("w:document").child("w:body").first_child(); cur; cur = cur.next_sibling()) {
        if (std::strcmp(cur.name(), "w:sdt") != 0) continue;
        pugi::xml_node id_node = cur.child("w:sdtPr").child("w:id");
        if (id_node) sdt_ids.insert(id_node.attribute("w:val").as_string());
    }
    TEST_CHECK(sdt_ids.size() == 3);
    TEST_CHECK(sdt_ids.contains("42"));
}

// ---- Images: auto dimensions and wp:anchor ----

void test_images_anchor_and_autosize() {
    // Crafted PNG header with 120x80 dimensions
    const std::uint8_t png120x80[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x50,
        0x08, 0x06, 0x00, 0x00, 0x00
    };
    const docxlite::ImageDimensions png_dims = docxlite::detect_image_dimensions(png120x80);
    TEST_CHECK(png_dims.valid());
    TEST_CHECK(png_dims.width_px == 120.0);
    TEST_CHECK(png_dims.height_px == 80.0);

    // Crafted JPEG with SOF0: height 64, width 96
    const std::uint8_t jpeg96x64[] = {
        0xFF, 0xD8,
        0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
        0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x40, 0x00, 0x60, 0x03,
        0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01,
        0xFF, 0xD9
    };
    const docxlite::ImageDimensions jpeg_dims = docxlite::detect_image_dimensions(jpeg96x64);
    TEST_CHECK(jpeg_dims.valid());
    TEST_CHECK(jpeg_dims.width_px == 96.0);
    TEST_CHECK(jpeg_dims.height_px == 64.0);

    const std::uint8_t garbage[] = {1, 2, 3, 4, 5, 6, 7, 8};
    TEST_CHECK(!docxlite::detect_image_dimensions(garbage).valid());

    docxlite::Document doc;
    doc.create_empty();

    auto p_auto = doc.add_paragraph();
    TEST_CHECK(doc.add_image_from_memory(p_auto, kTinyPng, sizeof(kTinyPng), "png", 0.0, 0.0));
    TEST_CHECK(p_auto.images().size() == 1);
    TEST_CHECK(p_auto.images()[0].width_px == 1.0);
    TEST_CHECK(p_auto.images()[0].height_px == 1.0);
    TEST_CHECK(!p_auto.images()[0].floating);

    auto p_scaled = doc.add_paragraph();
    TEST_CHECK(doc.add_image_from_memory(p_scaled, png120x80, sizeof(png120x80), "png", 60.0, 0.0));
    TEST_CHECK(p_scaled.images()[0].width_px == 60.0);
    TEST_CHECK(p_scaled.images()[0].height_px == 40.0);

    auto p_invalid = doc.add_paragraph();
    TEST_CHECK(!doc.add_image_from_memory(p_invalid, garbage, sizeof(garbage), "bin", 0.0, 0.0));
    TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

    auto p_float = doc.add_paragraph();
    docxlite::ImageOptions float_opts;
    float_opts.width_px = 100.0;
    float_opts.height_px = 50.0;
    float_opts.floating = true;
    float_opts.floating_options.wrap = docxlite::ImageWrapMode::Square;
    float_opts.floating_options.horizontal_anchor = docxlite::ImageHorizontalAnchor::Page;
    float_opts.floating_options.vertical_anchor = docxlite::ImageVerticalAnchor::Paragraph;
    float_opts.floating_options.offset_x_pt = 12.0;
    float_opts.floating_options.offset_y_pt = -6.0;
    float_opts.floating_options.z_order = 5;
    TEST_CHECK(doc.add_image_from_memory(p_float, kTinyPng, sizeof(kTinyPng), "png", float_opts));
    TEST_CHECK(p_float.images().size() == 1);
    TEST_CHECK(p_float.images()[0].floating);
    TEST_CHECK(p_float.images()[0].wrap == docxlite::ImageWrapMode::Square);
    TEST_CHECK(p_float.images()[0].width_px == 100.0);
    TEST_CHECK(p_float.images()[0].height_px == 50.0);

    auto p_behind = doc.add_paragraph();
    docxlite::ImageOptions behind_opts = float_opts;
    behind_opts.floating_options.wrap = docxlite::ImageWrapMode::BehindText;
    behind_opts.floating_options.offset_x_pt = 0.0;
    behind_opts.floating_options.offset_y_pt = 0.0;
    TEST_CHECK(doc.add_image_from_memory(p_behind, kTinyPng, sizeof(kTinyPng), "png", behind_opts));
    TEST_CHECK(p_behind.images()[0].floating);
    TEST_CHECK(p_behind.images()[0].wrap == docxlite::ImageWrapMode::BehindText);

    std::vector<std::uint8_t> bytes;
    TEST_CHECK(doc.save_to_memory(bytes));
    const std::string doc_xml = extract_part(bytes, "word/document.xml");
    TEST_CHECK(doc_xml.find("wp:anchor") != std::string::npos);
    TEST_CHECK(doc_xml.find("wp:positionH") != std::string::npos);
    TEST_CHECK(doc_xml.find("wp:positionV") != std::string::npos);
    TEST_CHECK(doc_xml.find("wp:wrapSquare") != std::string::npos);
    TEST_CHECK(doc_xml.find("behindDoc=\"1\"") != std::string::npos);
    TEST_CHECK(doc_xml.find("relativeFrom=\"page\"") != std::string::npos);
    TEST_CHECK(doc_xml.find(">152400<") != std::string::npos); // 12 pt horizontal offset in EMU

    docxlite::Document reopened;
    TEST_CHECK(reopened.open_from_memory(bytes));
    bool found_float = false;
    bool found_behind = false;
    for (const auto& p : reopened.paragraphs()) {
        for (const auto& img : p.images()) {
            if (img.floating && img.wrap == docxlite::ImageWrapMode::BehindText) found_behind = true;
            if (img.floating && img.wrap == docxlite::ImageWrapMode::Square &&
                img.width_px == 100.0 && img.height_px == 50.0) {
                found_float = true;
            }
        }
    }
    TEST_CHECK(found_float);
    TEST_CHECK(found_behind);
}

// ---- Numbering: multilevel 1.1.1. and restart via lvlOverride/startOverride ----

void test_numbering_multilevel_and_restart() {
    docxlite::Document doc;
    doc.create_empty();

    auto h1 = doc.add_paragraph("1 Heading");
    auto h2 = doc.add_paragraph("1.1 Heading");
    auto h3 = doc.add_paragraph("1.1.1 Heading");
    h1.set_multilevel_list(0);
    h2.set_multilevel_list(1);
    h3.set_multilevel_list(2);

    TEST_CHECK(h1.list_type() == docxlite::ListType::Numbered);
    TEST_CHECK(h2.list_type() == docxlite::ListType::Numbered);
    TEST_CHECK(h3.list_type() == docxlite::ListType::Numbered);
    TEST_CHECK(h1.list_num_id() > 0);
    TEST_CHECK(h1.list_num_id() == h2.list_num_id());
    TEST_CHECK(h2.list_num_id() == h3.list_num_id());
    TEST_CHECK(h1.list_level() == 0);
    TEST_CHECK(h2.list_level() == 1);
    TEST_CHECK(h3.list_level() == 2);

    auto l1 = doc.add_paragraph("One");
    auto l2 = doc.add_paragraph("Two");
    auto l3 = doc.add_paragraph("Three");
    l1.set_list(docxlite::ListType::Numbered, 0);
    l2.set_list(docxlite::ListType::Numbered, 0);
    l3.set_list(docxlite::ListType::Numbered, 0);
    const int first_num = l1.list_num_id();
    TEST_CHECK(first_num > 0 && l2.list_num_id() == first_num && l3.list_num_id() == first_num);

    TEST_CHECK(doc.restart_list_numbering(l2));
    TEST_CHECK(l1.list_num_id() == first_num);
    TEST_CHECK(l2.list_num_id() != first_num);
    TEST_CHECK(l3.list_num_id() == l2.list_num_id());

    auto not_list = doc.add_paragraph("Plain");
    TEST_CHECK(!doc.restart_list_numbering(not_list));
    TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

    auto h4 = doc.add_paragraph("1.2 Heading");
    h4.set_multilevel_list(1);
    TEST_CHECK(doc.restart_list_numbering(h4));
    TEST_CHECK(h4.list_num_id() != h1.list_num_id());

    std::vector<std::uint8_t> bytes;
    TEST_CHECK(doc.save_to_memory(bytes));
    const std::string numbering_xml = extract_part(bytes, "word/numbering.xml");
    TEST_CHECK(!numbering_xml.empty());
    TEST_CHECK(numbering_xml.find("w:val=\"%1.\"") != std::string::npos);
    TEST_CHECK(numbering_xml.find("w:val=\"%1.%2.\"") != std::string::npos);
    TEST_CHECK(numbering_xml.find("w:val=\"%1.%2.%3.\"") != std::string::npos);
    TEST_CHECK(numbering_xml.find("<w:lvlOverride") != std::string::npos);
    TEST_CHECK(numbering_xml.find("<w:startOverride w:val=\"1\"/>") != std::string::npos);
    TEST_CHECK(numbering_xml.find("w:ilvl=\"1\"") != std::string::npos);

    docxlite::Document reopened;
    TEST_CHECK(reopened.open_from_memory(bytes));
    TEST_CHECK(reopened.paragraphs().size() == 8);
    TEST_CHECK(reopened.paragraphs()[0].list_type() == docxlite::ListType::Numbered);
    TEST_CHECK(reopened.paragraphs()[2].list_level() == 2);
}

// ---- Charts with embedded .xlsx ----

void test_chart_embedded_xlsx() {
    docxlite::Document doc;
    doc.create_empty();

    docxlite::ChartData chart;
    chart.title = "Traffic";
    chart.type = docxlite::ChartType::Bar;
    chart.categories = {"Q1", "Q2"};
    chart.series.push_back({.name = "Plan", .values = {120.0, 140.0}});
    auto p_chart = doc.add_chart(chart);
    TEST_CHECK(p_chart.charts().size() == 1);

    std::vector<std::uint8_t> bytes;
    TEST_CHECK(doc.save_to_memory(bytes));
    const auto entries = list_entries(bytes);

    std::string chart_xml_path;
    std::string chart_rels_path;
    std::string workbook_path;
    for (const auto& name : entries) {
        if (name.starts_with("word/charts/chart") && name.ends_with(".xml")) chart_xml_path = name;
        if (name.starts_with("word/charts/_rels/") && name.ends_with(".rels")) chart_rels_path = name;
        if (name.starts_with("word/embeddings/") && name.ends_with(".xlsx")) workbook_path = name;
    }
    TEST_CHECK(!chart_xml_path.empty());
    TEST_CHECK(!chart_rels_path.empty());
    TEST_CHECK(!workbook_path.empty());

    const std::string chart_xml = extract_part(bytes, chart_xml_path.c_str());
    TEST_CHECK(chart_xml.find("<c:externalData r:id=\"rId1\">") != std::string::npos);
    TEST_CHECK(chart_xml.find("<c:strRef>") != std::string::npos);
    TEST_CHECK(chart_xml.find("<c:numRef>") != std::string::npos);
    TEST_CHECK(chart_xml.find("Sheet1!$A$2:$A$3") != std::string::npos);
    TEST_CHECK(chart_xml.find("Sheet1!$B$1") != std::string::npos);
    TEST_CHECK(chart_xml.find("Sheet1!$B$2:$B$3") != std::string::npos);
    TEST_CHECK(chart_xml.find("<c:strCache>") != std::string::npos);
    TEST_CHECK(chart_xml.find("<c:numCache>") != std::string::npos);

    const std::string chart_rels = extract_part(bytes, chart_rels_path.c_str());
    TEST_CHECK(chart_rels.find("relationships/package") != std::string::npos);
    TEST_CHECK(chart_rels.find("Target=\"../embeddings/") != std::string::npos);

    const std::string xlsx_str = extract_part(bytes, workbook_path.c_str());
    TEST_CHECK(!xlsx_str.empty());
    std::vector<std::uint8_t> xlsx(xlsx_str.begin(), xlsx_str.end());
    const auto xlsx_entries = list_entries(xlsx);
    TEST_CHECK(std::find(xlsx_entries.begin(), xlsx_entries.end(), "xl/workbook.xml") != xlsx_entries.end());
    TEST_CHECK(std::find(xlsx_entries.begin(), xlsx_entries.end(), "xl/worksheets/sheet1.xml") != xlsx_entries.end());
    const std::string sheet = extract_part(xlsx, "xl/worksheets/sheet1.xml");
    TEST_CHECK(sheet.find("Q1") != std::string::npos);
    TEST_CHECK(sheet.find("Q2") != std::string::npos);
    TEST_CHECK(sheet.find(">120<") != std::string::npos);
    TEST_CHECK(sheet.find(">140<") != std::string::npos);

    const std::string content_types = extract_part(bytes, "[Content_Types].xml");
    TEST_CHECK(content_types.find("Extension=\"xlsx\"") != std::string::npos);
    TEST_CHECK(content_types.find("spreadsheetml.sheet") != std::string::npos);

    // Round-trip: the workbook and chart relationships survive save/open/save and data is parsed
    docxlite::Document reopened;
    TEST_CHECK(reopened.open_from_memory(bytes));
    const auto charts = reopened.charts();
    TEST_CHECK(charts.size() == 1);
    const docxlite::ChartData extracted = reopened.extract_chart_data(charts[0].relationship_id);
    TEST_CHECK(extracted.categories.size() == 2 && extracted.categories[0] == "Q1");
    TEST_CHECK(extracted.series.size() == 1);
    TEST_CHECK(extracted.series[0].name == "Plan");
    TEST_CHECK(extracted.series[0].values.size() == 2 && extracted.series[0].values[1] == 140.0);

    std::vector<std::uint8_t> bytes2;
    TEST_CHECK(reopened.save_to_memory(bytes2));
    const auto entries2 = list_entries(bytes2);
    bool workbook_found = false;
    bool rels_found = false;
    for (const auto& name : entries2) {
        if (name == workbook_path) workbook_found = true;
        if (name == chart_rels_path) rels_found = true;
    }
    TEST_CHECK(workbook_found);
    TEST_CHECK(rels_found);
}

// ---- Nested OMML formulas ----

void test_nested_omml() {
    docxlite::Document doc;
    doc.create_empty();

    auto eq = doc.add_equation();
    eq.add_text("F = ");
    auto frac = eq.add_fraction();
    TEST_CHECK(frac.numerator.is_valid());
    TEST_CHECK(frac.denominator.is_valid());
    auto sup = frac.numerator.add_superscript();
    sup.base.add_text("a");
    sup.script.add_text("2");
    auto rad = frac.denominator.add_radical();
    rad.degree.add_text("3");
    rad.base.add_fraction("b", "c");
    auto integral = eq.add_integral();
    integral.lower.add_text("0");
    integral.upper.add_text("1");
    integral.body.add_fraction("1", "x");

    auto paren = eq.add_parentheses();
    paren.content.add_superscript("x", "n");

    const std::string xml = eq.raw_xml();
    TEST_CHECK(xml.find("<m:rad>") != std::string::npos);
    TEST_CHECK(xml.find("<m:nary>") != std::string::npos);
    pugi::xml_document omml_doc;
    TEST_CHECK(omml_doc.load_string(xml.c_str()));
    pugi::xml_node omml_root = omml_doc.first_child();
    pugi::xml_node first_fraction = omml_root.child("m:f");
    TEST_CHECK(static_cast<bool>(first_fraction.child("m:num").child("m:sSup")));
    TEST_CHECK(static_cast<bool>(first_fraction.child("m:den").child("m:rad").child("m:deg").child("m:r")));
    TEST_CHECK(static_cast<bool>(first_fraction.child("m:den").child("m:rad").child("m:e").child("m:f")));
    pugi::xml_node first_nary = omml_root.child("m:nary");
    TEST_CHECK(static_cast<bool>(first_nary.child("m:e").child("m:f")));
    TEST_CHECK(static_cast<bool>(omml_root.child("m:d").child("m:e").child("m:sSup")));

    std::size_t fraction_count = 0;
    std::size_t pos = 0;
    while ((pos = xml.find("<m:f>", pos)) != std::string::npos) {
        ++fraction_count;
        pos += 5;
    }
    TEST_CHECK(fraction_count == 3);

    // Hidden-slot flags are cleared once content is added to the degree/limits
    TEST_CHECK(xml.find("m:degHide") == std::string::npos);
    TEST_CHECK(xml.find("m:subHide") == std::string::npos);
    TEST_CHECK(xml.find("m:supHide") == std::string::npos);

    const std::string text = eq.to_text();
    TEST_CHECK(text.find("F = ") != std::string::npos);
    TEST_CHECK(text.find('a') != std::string::npos);
    TEST_CHECK(text.find('2') != std::string::npos);
    TEST_CHECK(text.find('3') != std::string::npos);
    TEST_CHECK(text.find('x') != std::string::npos);

    std::vector<std::uint8_t> bytes;
    TEST_CHECK(doc.save_to_memory(bytes));
    docxlite::Document reopened;
    TEST_CHECK(reopened.open_from_memory(bytes));
    TEST_CHECK(reopened.paragraphs().size() == 1);
    TEST_CHECK(reopened.paragraphs()[0].equations().size() == 1);
    TEST_CHECK(reopened.paragraphs()[0].equations()[0].to_text() == text);
}

} // namespace

int main() {
    test_template_blocks_and_sdt();
    test_images_anchor_and_autosize();
    test_numbering_multilevel_and_restart();
    test_chart_embedded_xlsx();
    test_nested_omml();

    if (g_failures == 0) {
        const char* ok = "[PASS] test_layout_template_features passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
