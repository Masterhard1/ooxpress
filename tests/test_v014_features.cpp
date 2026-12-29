// Tests for 0.1.4 features: Accessibility Pack (alt text, document/run language, table
// semantics, check_accessibility) and template engine enhancements (formatters,
// missing-key policy, render report).
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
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

std::vector<std::uint8_t> save_to_u8(ooxpress::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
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

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    doc.load_string(xml.c_str());
    return doc;
}

} // namespace

int main() {
    using namespace ooxpress;

    // =========================================================================
    // 1. Accessibility: image / chart / shape alt text and round-trip getters
    // =========================================================================
    {
        Document doc;
        doc.create_empty();

        ImageOptions opts;
        opts.width_px = 16.0;
        opts.height_px = 16.0;
        opts.alt_text = "Company logo";
        Paragraph p_img = doc.add_paragraph("before ");
        TEST_CHECK(doc.add_image_from_memory(p_img, kTinyPng, sizeof(kTinyPng), "png", opts));
        const std::string doc_xml = extract_part(save_to_u8(doc), "word/document.xml");
        TEST_CHECK(doc_xml.find("descr=\"Company logo\"") != std::string::npos);
        TEST_CHECK(doc_xml.find("title=\"Company logo\"") != std::string::npos);
        TEST_CHECK(doc_xml.find("<pic:cNvPr") != std::string::npos);
        const auto images = p_img.images();
        TEST_CHECK(images.size() == 1);
        TEST_CHECK(images[0].alt_text == "Company logo");
        TEST_CHECK(!images[0].decorative);

        // Decorative image: empty descr + adec:decorative extension; alt text is suppressed
        ImageOptions dec_opts;
        dec_opts.width_px = 16.0;
        dec_opts.height_px = 16.0;
        dec_opts.alt_text = "ignored";
        dec_opts.decorative = true;
        Paragraph p_dec = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(p_dec, kTinyPng, sizeof(kTinyPng), "png", dec_opts));
        const std::string doc_xml2 = extract_part(save_to_u8(doc), "word/document.xml");
        TEST_CHECK(doc_xml2.find("adec:decorative") != std::string::npos);
        TEST_CHECK(doc_xml2.find("ignored") == std::string::npos);
        const auto dec_images = p_dec.images();
        TEST_CHECK(dec_images.size() == 1);
        TEST_CHECK(dec_images[0].decorative);
        TEST_CHECK(dec_images[0].alt_text.empty());

        // Chart alt text
        ChartData chart;
        chart.title = "Sales";
        chart.categories = {"Q1", "Q2"};
        chart.series.push_back({"2026", {1.0, 2.0}});
        chart.alt_text = "Bar chart of quarterly sales";
        Paragraph p_chart = doc.add_chart(chart);
        TEST_CHECK(p_chart.charts().size() == 1);
        TEST_CHECK(p_chart.charts()[0].alt_text == "Bar chart of quarterly sales");
        const std::string doc_xml3 = extract_part(save_to_u8(doc), "word/document.xml");
        TEST_CHECK(doc_xml3.find("Bar chart of quarterly sales") != std::string::npos);

        // Shape alt text (VML alt / o:title)
        ShapeInfo shape;
        shape.type = ShapeType::Rectangle;
        shape.text = "Flow";
        shape.alt_text = "Process step box";
        Paragraph p_shape = doc.add_shape(shape);
        TEST_CHECK(p_shape.shapes().size() == 1);
        TEST_CHECK(p_shape.shapes()[0].alt_text == "Process step box");
        const std::string doc_xml4 = extract_part(save_to_u8(doc), "word/document.xml");
        TEST_CHECK(doc_xml4.find("alt=\"Process step box\"") != std::string::npos);

        // Chart loaded from another document keeps its alt text after round-trip
        std::vector<std::uint8_t> bytes = save_to_u8(doc);
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        std::size_t alt_images = 0;
        for (const auto& para : reopened.paragraphs()) {
            for (const auto& info : para.images()) {
                if (info.alt_text == "Company logo" && !info.decorative) ++alt_images;
            }
        }
        TEST_CHECK(alt_images == 1);
    }

    // =========================================================================
    // 2. Accessibility: document and run language
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        TEST_CHECK(doc.language().empty());
        doc.set_language("ru-RU");
        TEST_CHECK(doc.language() == "ru-RU");
        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        const std::string styles = extract_part(bytes, "word/styles.xml");
        TEST_CHECK(styles.find("w:lang w:val=\"ru-RU\"") != std::string::npos);
        TEST_CHECK(styles.find("w:eastAsia=\"ru-RU\"") != std::string::npos);
        const std::string settings = extract_part(bytes, "word/settings.xml");
        TEST_CHECK(settings.find("w:themeFontLang w:val=\"ru-RU\"") != std::string::npos);

        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.language() == "ru-RU");

        // Overwrite and remove
        doc.set_language("en-GB");
        TEST_CHECK(doc.language() == "en-GB");
        doc.set_language("");
        TEST_CHECK(doc.language().empty());
        const std::vector<std::uint8_t> cleared = save_to_u8(doc);
        TEST_CHECK(extract_part(cleared, "word/styles.xml").find("w:lang") == std::string::npos);
        TEST_CHECK(extract_part(cleared, "word/settings.xml").find("w:themeFontLang") == std::string::npos);

        // Invalid tag: rejected, previous state kept
        doc.set_language("de-DE");
        doc.set_language("bad tag!");
        TEST_CHECK(doc.language() == "de-DE");
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        doc.set_language("123");
        TEST_CHECK(doc.language() == "de-DE");
        doc.set_language("--");
        TEST_CHECK(doc.language() == "de-DE");

        // Run-level language
        Paragraph p = doc.add_paragraph();
        TextRun r = p.add_run("Hello");
        TEST_CHECK(r.language().empty());
        r.set_language("de-DE");
        TEST_CHECK(r.language() == "de-DE");
        TEST_CHECK(r.text() == "Hello");
        const std::string run_xml = extract_part(save_to_u8(doc), "word/document.xml");
        TEST_CHECK(run_xml.find("w:lang w:val=\"de-DE\"") != std::string::npos);
        r.set_language("not valid");
        TEST_CHECK(r.language() == "de-DE");
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        r.set_language("");
        TEST_CHECK(r.language().empty());
        // A run that only had w:lang loses the empty w:rPr
        TEST_CHECK(!p.raw_node().child("w:r").child("w:rPr"));
    }

    // =========================================================================
    // 3. Accessibility: table semantics
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Table tbl = doc.add_table(4, 2);
        TEST_CHECK(tbl.header_row_count() == 0);

        tbl.set_header_row(1);
        TEST_CHECK(tbl.header_row_count() == 1);
        TEST_CHECK(tbl.rows()[0].is_header());
        TEST_CHECK(!tbl.rows()[1].is_header());
        pugi::xml_node tblPr = tbl.raw_node().child("w:tblPr");
        TEST_CHECK(std::string_view(tblPr.child("w:tblLook").attribute("w:firstRow").as_string()) == "1");

        tbl.set_header_row(3);
        TEST_CHECK(tbl.header_row_count() == 3);
        TEST_CHECK(tbl.rows()[2].is_header());

        tbl.set_header_row(100); // clamped to row_count()
        TEST_CHECK(tbl.header_row_count() == 4);

        tbl.set_header_row(0);
        TEST_CHECK(tbl.header_row_count() == 0);
        TEST_CHECK(std::string_view(tbl.raw_node().child("w:tblPr").child("w:tblLook").attribute("w:firstRow").as_string()) == "0");

        // Word-created explicit w:val="0" on tblHeader is cleared by the toggle setter
        pugi::xml_node trPr = tbl.rows()[0].raw_node().append_child("w:trPr");
        trPr.append_child("w:tblHeader").append_attribute("w:val") = "0";
        TEST_CHECK(!tbl.rows()[0].is_header());
        tbl.set_header_row(1);
        TEST_CHECK(tbl.rows()[0].is_header());

        tbl.set_alt_text("Quarterly results", "Revenue by region and quarter");
        TEST_CHECK(tbl.caption() == "Quarterly results");
        TEST_CHECK(tbl.description() == "Revenue by region and quarter");
        // XSD order inside w:tblPr: tblLook (150) -> tblCaption (160) -> tblDescription (170)
        pugi::xml_node checkPr = tbl.raw_node().child("w:tblPr");
        TEST_CHECK(std::strcmp(checkPr.child("w:tblLook").name(), "w:tblLook") == 0);
        TEST_CHECK(std::strcmp(checkPr.child("w:tblLook").next_sibling().name(), "w:tblCaption") == 0);
        TEST_CHECK(std::strcmp(checkPr.child("w:tblCaption").next_sibling().name(), "w:tblDescription") == 0);

        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.tables().size() == 1);
        TEST_CHECK(reopened.tables()[0].header_row_count() == 1);
        TEST_CHECK(reopened.tables()[0].caption() == "Quarterly results");
        TEST_CHECK(reopened.tables()[0].description() == "Revenue by region and quarter");

        tbl.set_alt_text("", "");
        TEST_CHECK(tbl.caption().empty());
        TEST_CHECK(tbl.description().empty());
        TEST_CHECK(!tbl.raw_node().child("w:tblPr").child("w:tblCaption"));
        TEST_CHECK(!tbl.raw_node().child("w:tblPr").child("w:tblDescription"));
    }

    // =========================================================================
    // 4. Accessibility audit: Document::check_accessibility()
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        // A fresh document has the factory placeholder title and no language
        AccessibilityReport fresh = doc.check_accessibility();
        TEST_CHECK(!fresh.ok());
        TEST_CHECK(fresh.count(AccessibilityIssueKind::MissingTitle) == 1);
        TEST_CHECK(fresh.count(AccessibilityIssueKind::MissingLanguage) == 1);
        TEST_CHECK(fresh.issues[0].location == "docProps");

        DocProperties props;
        props.title = "Quarterly report";
        doc.set_properties(props);
        doc.set_language("en-US");

        Paragraph h1 = doc.add_paragraph("Overview");
        h1.set_heading_level(1);
        Paragraph h2 = doc.add_paragraph("Details");
        h2.set_heading_level(2);
        AccessibilityReport clean = doc.check_accessibility();
        TEST_CHECK(clean.ok());

        // Skipped heading level: H2 -> H4
        Paragraph h4 = doc.add_paragraph("Deep dive");
        h4.set_heading_level(4);
        AccessibilityReport skipped = doc.check_accessibility();
        TEST_CHECK(skipped.count(AccessibilityIssueKind::HeadingLevelSkipped) == 1);
        doc.remove_paragraph(h4);

        // Empty heading
        Paragraph empty_h = doc.add_paragraph("");
        empty_h.set_heading_level(2);
        TEST_CHECK(doc.check_accessibility().count(AccessibilityIssueKind::EmptyHeading) == 1);
        doc.remove_paragraph(empty_h);

        // Image without alt text -> issue; with alt text -> no issue; decorative -> no issue
        Paragraph with_img = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(with_img, kTinyPng, sizeof(kTinyPng), "png", 16.0, 16.0));
        AccessibilityReport img_rep = doc.check_accessibility();
        TEST_CHECK(img_rep.count(AccessibilityIssueKind::MissingAltText) == 1);
        TEST_CHECK(img_rep.issues.back().location == "body");
        doc.remove_paragraph(with_img);

        ImageOptions alt_opts;
        alt_opts.width_px = 16.0;
        alt_opts.height_px = 16.0;
        alt_opts.alt_text = "Chart legend marker";
        Paragraph img_ok = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(img_ok, kTinyPng, sizeof(kTinyPng), "png", alt_opts));
        TEST_CHECK(doc.check_accessibility().ok());
        doc.remove_paragraph(img_ok);

        ImageOptions dec_opts;
        dec_opts.width_px = 16.0;
        dec_opts.height_px = 16.0;
        dec_opts.decorative = true;
        Paragraph img_dec = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(img_dec, kTinyPng, sizeof(kTinyPng), "png", dec_opts));
        TEST_CHECK(doc.check_accessibility().ok());
        doc.remove_paragraph(img_dec);

        // Chart without alt text -> issue; with alt text -> ok
        ChartData chart;
        chart.title = "Sales";
        chart.categories = {"Q1"};
        chart.series.push_back({"2026", {10.0}});
        Paragraph chart_p = doc.add_chart(chart);
        TEST_CHECK(doc.check_accessibility().count(AccessibilityIssueKind::MissingAltText) == 1);
        doc.remove_paragraph(chart_p);
        chart.alt_text = "Sales by quarter";
        Paragraph chart_ok = doc.add_chart(chart);
        TEST_CHECK(doc.check_accessibility().ok());
        doc.remove_paragraph(chart_ok);

        // Shape without alt text -> issue; with alt text -> ok
        ShapeInfo shape;
        shape.type = ShapeType::Ellipse;
        Paragraph shape_p = doc.add_shape(shape);
        TEST_CHECK(doc.check_accessibility().count(AccessibilityIssueKind::MissingAltText) == 1);
        doc.remove_paragraph(shape_p);
        shape.alt_text = "Status indicator";
        Paragraph shape_ok = doc.add_shape(shape);
        TEST_CHECK(doc.check_accessibility().ok());
        doc.remove_paragraph(shape_ok);

        // Text box and watermark are not flagged as unlabeled shapes
        doc.add_text_box();
        doc.set_watermark("DRAFT");
        TEST_CHECK(doc.check_accessibility().ok());
        doc.clear_watermark();

        // Table without a header row -> issue; set_header_row(1) fixes it
        Table table = doc.add_table(2, 2);
        AccessibilityReport table_rep = doc.check_accessibility();
        TEST_CHECK(table_rep.count(AccessibilityIssueKind::TableWithoutHeaderRow) == 1);
        table.set_header_row(1);
        TEST_CHECK(doc.check_accessibility().ok());
        // table inside a header is audited too
        Header hdr = doc.header();
        hdr.add_paragraph("Header");
        Table header_table = hdr.add_table(1, 1);
        AccessibilityReport hdr_rep = doc.check_accessibility();
        TEST_CHECK(hdr_rep.count(AccessibilityIssueKind::TableWithoutHeaderRow) == 1);
        TEST_CHECK(hdr_rep.issues.back().location == "header");
        header_table.set_header_row(1);
        TEST_CHECK(doc.check_accessibility().ok());
    }

    // =========================================================================
    // 5. Template engine: formatters, missing-key policy, render report
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{upper name}} / {{lower name}} / {{date when \"dd.MM.yyyy\"}} / "
                          "{{money amount \"RUB\"}} / {{default absent \"n/a\"}}");
        doc.add_paragraph("{{upper unknown_key}}");
        doc.add_paragraph("Header {{upper name}}");
        doc.header().add_paragraph("Page header: {{lower name}}");

        TemplateContext ctx;
        ctx.replacements["name"] = "Ivan Petrov";
        ctx.replacements["when"] = "2026-12-29";
        ctx.replacements["amount"] = "1234567.8";
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(report.ok() == false);
        TEST_CHECK(report.missing_keys == 1);
        TEST_CHECK(report.missing_key_names.size() == 1 && report.missing_key_names[0] == "unknown_key");
        TEST_CHECK(report.replacements == 7);
        TEST_CHECK(report.operations > 0);
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success); // KeepLiteral is not an error
        const std::string body = doc.get_text();
        TEST_CHECK(body.find("IVAN PETROV / ivan petrov / 29.12.2026 / 1 234 567.80 RUB / n/a") != std::string::npos);
        TEST_CHECK(body.find("{{upper unknown_key}}") != std::string::npos);
        TEST_CHECK(doc.header().text().find("Page header: ivan petrov") != std::string::npos);
    }
    {
        // Date inputs/formats and invalid date fallback; money edge cases
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{date d1 \"yyyy-MM-dd HH:mm:ss\"}}|{{date d2 \"yyyy-MM-dd\"}}|"
                          "{{date d3 \"dd.MM.yyyy\"}}|{{money m1 \"USD\"}}|{{money m2 \"\"}}|{{money m3 \"EUR\"}}");
        TemplateContext ctx;
        ctx.replacements["d1"] = "2026-03-05T07:08:09";
        ctx.replacements["d2"] = "29.12.2026";
        ctx.replacements["d3"] = "not a date";
        ctx.replacements["m1"] = "-1234.5";
        ctx.replacements["m2"] = "1 000 000";
        ctx.replacements["m3"] = "oops";
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(report.ok());
        TEST_CHECK(doc.get_text() == "2026-03-05 07:08:09|2026-12-29|not a date|-1 234.50 USD|1 000 000.00|oops\n");
    }
    {
        // MissingKeyPolicy::Empty replaces unresolved braced placeholders (global, row, header)
        Document doc;
        doc.create_empty();
        doc.add_paragraph("A{{missing}}B {{known}}");
        Table tbl = doc.add_table(1, 2);
        tbl.cell(0, 0).set_text("{{#rows}}{{present}}");
        tbl.cell(0, 1).set_text("{{absent_row}}{{/rows}}");
        doc.header().add_paragraph("H{{header_missing}}");
        TemplateContext ctx;
        ctx.replacements["known"] = "K";
        ctx.paragraph_blocks["rows"] = {{{"present", "P"}}};
        ctx.table_blocks["rows"] = {{{"present", "P"}}};
        ctx.missing_key_policy = MissingKeyPolicy::Empty;
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(!report.ok());
        TEST_CHECK(doc.paragraphs()[0].text() == "AB K");
        TEST_CHECK(doc.header().text() == "H\n");
        TEST_CHECK(doc.tables()[0].cell(0, 0).text() == "P\n");
        TEST_CHECK(doc.tables()[0].cell(0, 1).text().find("{{") == std::string::npos);
        TEST_CHECK(doc.tables()[0].cell(0, 1).text().find("absent_row") == std::string::npos);
        TEST_CHECK(report.missing_key_names.size() == 3);
    }
    {
        // MissingKeyPolicy::Strict keeps the placeholders literal and records MissingTemplateKey
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{known}} {{missing_a}} {{missing_b}} {{missing_a}}");
        TemplateContext ctx;
        ctx.replacements["known"] = "K";
        ctx.missing_key_policy = MissingKeyPolicy::Strict;
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(!report.ok());
        TEST_CHECK(report.missing_keys == 3);
        TEST_CHECK(report.missing_key_names.size() == 2);
        TEST_CHECK(report.missing_key_names[0] == "missing_a");
        TEST_CHECK(report.missing_key_names[1] == "missing_b");
        TEST_CHECK(doc.last_error_code() == ErrorCode::MissingTemplateKey);
        TEST_CHECK(doc.paragraphs()[0].text() == "K {{missing_a}} {{missing_b}} {{missing_a}}");
        TEST_CHECK(doc.last_error().find("missing_a") != std::string::npos);
        // A subsequent successful render clears the error code
        TemplateContext ok_ctx;
        ok_ctx.replacements["known"] = "K";
        ok_ctx.missing_key_policy = MissingKeyPolicy::Strict;
        doc.remove_paragraph(doc.paragraphs()[0]);
        doc.add_paragraph("{{known}}");
        (void)doc.render_document_report(ok_ctx);
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
    }
    {
        // Formatters in table rows and paragraph loops; row values shadow globals
        Document doc;
        doc.create_empty();
        Table tbl = doc.add_table(2, 3);
        tbl.cell(0, 0).set_text("Item");
        tbl.cell(0, 1).set_text("Date");
        tbl.cell(0, 2).set_text("Price");
        tbl.cell(1, 0).set_text("{{#items}}{{upper title}}");
        tbl.cell(1, 1).set_text("{{date day \"dd.MM.yyyy\"}}");
        tbl.cell(1, 2).set_text("{{money price \"RUB\"}}{{/items}}");
        doc.add_paragraph("{{#each lines}}");
        doc.add_paragraph("[{{lower label}}: {{default note \"-\"}}]");
        doc.add_paragraph("{{/each}}");
        TemplateContext ctx;
        ctx.replacements["label"] = "global-label";
        ctx.replacements["secret"] = "DO_NOT_LEAK";
        ctx.table_blocks["items"] = {
            {{"title", "Widget {{secret}}"}, {"day", "2026-01-02"}, {"price", "1000"}},
            {{"title", "Gadget"}, {"day", "2026-02-03"}, {"price", "2500.5"}}
        };
        ctx.paragraph_blocks["lines"] = {
            {{"label", "First"}, {"note", "ok"}},
            {{"label", "Second"}}
        };
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(report.ok());
        TEST_CHECK(tbl.row_count() == 3);
        TEST_CHECK(tbl.cell(1, 0).text() == "WIDGET {{SECRET}}\n");
        TEST_CHECK(tbl.cell(1, 1).text() == "02.01.2026\n");
        TEST_CHECK(tbl.cell(1, 2).text() == "1 000.00 RUB\n");
        TEST_CHECK(tbl.cell(2, 0).text() == "GADGET\n");
        TEST_CHECK(tbl.cell(2, 2).text() == "2 500.50 RUB\n");
        const std::string text = doc.get_text();
        TEST_CHECK(text.find("[first: ok]") != std::string::npos);
        TEST_CHECK(text.find("[second: -]") != std::string::npos);
        TEST_CHECK(text.find("DO_NOT_LEAK") == std::string::npos);
        TEST_CHECK(text.find("global-label") == std::string::npos);
    }
    {
        // render_document() return value equals report.operations; second-order protection holds
        Document doc;
        doc.create_empty();
        doc.add_paragraph("Hello {{name}}, {{upper name}}");
        TemplateContext ctx;
        ctx.replacements["name"] = "{{upper name}}";
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(report.operations == 2);
        TEST_CHECK(report.replacements == 2);
        TEST_CHECK(report.ok());
        // The substituted value "{{upper name}}" is not expanded again (single pass)
        TEST_CHECK(doc.paragraphs()[0].text() == "Hello {{upper name}}, {{UPPER NAME}}");

        Document doc2;
        doc2.create_empty();
        doc2.add_paragraph("{{x}} {{y}}");
        TemplateContext ctx2;
        ctx2.replacements["x"] = "1";
        ctx2.replacements["y"] = "2";
        const std::size_t ops = doc2.render_document(ctx2);
        TEST_CHECK(ops == 2);
        TEST_CHECK(doc2.paragraphs()[0].text() == "1 2");
    }
    {
        // Formatter applied in DrawingML text inside a chart-like drawing is still safe for plain
        // paragraphs with braces that are not placeholders
        Document doc;
        doc.create_empty();
        doc.add_paragraph("JSON: {\"a\": 1} {{}} {{ }}");
        TemplateContext ctx;
        const TemplateRenderReport report = doc.render_document_report(ctx);
        TEST_CHECK(report.ok());
        TEST_CHECK(report.replacements == 0);
        TEST_CHECK(doc.paragraphs()[0].text() == "JSON: {\"a\": 1} {{}} {{ }}");
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_v014_features passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
