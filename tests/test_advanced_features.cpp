#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"

#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
// the shim renames all miniz symbols to ooxpress_* (CORRECTIONS.md, item 8)
#include "ooxpress_miniz_prefix.h"
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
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

std::vector<std::byte> build_custom_zip(const char* rel_target,
                                        std::size_t doc_xml_padding_bytes,
                                        const char* rel_type = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image") {
    mz_zip_archive zip{};
    mz_zip_writer_init_heap(&zip, 0, 8192);

    std::string doc_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:body><w:p><w:r><w:t>";
    doc_xml.append(doc_xml_padding_bytes, 'A');
    doc_xml += "</w:t></w:r></w:p></w:body></w:document>";

    mz_zip_writer_add_mem(&zip, "word/document.xml", doc_xml.data(), doc_xml.size(), 9);

    if (rel_target) {
        std::string rels_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rIdTest\" Type=\"{}\" Target=\"{}\"/>"
            "</Relationships>",
            rel_type,
            rel_target
        );
        mz_zip_writer_add_mem(&zip, "word/_rels/document.xml.rels", rels_xml.data(), rels_xml.size(), 6);
    }

    void* buf = nullptr;
    size_t sz = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &buf, &sz);
    mz_zip_writer_end(&zip);

    std::vector<std::byte> res;
    if (buf && sz > 0) {
        const auto* p = static_cast<const std::byte*>(buf);
        res.assign(p, p + sz);
        mz_free(buf);
    }
    return res;
}

} // namespace

int main() {
    // 0. Check that all wrappers (including TextRun) have no Heap Use-After-Free after ~Document()
    {
        ooxpress::Paragraph dangling_para;
        ooxpress::TextRun dangling_run;
        ooxpress::Table dangling_table;
        ooxpress::Section dangling_section;
        {
            ooxpress::Document temp_doc;
            temp_doc.create_empty();
            dangling_para = temp_doc.add_paragraph("Temporary paragraph");
            dangling_run = dangling_para.runs().front();
            dangling_table = temp_doc.add_table(1, 1);
            dangling_section = temp_doc.last_section();
            TEST_CHECK(dangling_para.is_valid());
            TEST_CHECK(dangling_run.is_valid());
            TEST_CHECK(dangling_table.is_valid());
            TEST_CHECK(dangling_section.is_valid());
        }
        // temp_doc is destroyed — all handles must safely return is_valid() == false
        TEST_CHECK(!dangling_para.is_valid());
        TEST_CHECK(!dangling_run.is_valid());
        TEST_CHECK(!dangling_table.is_valid());
        TEST_CHECK(!dangling_section.is_valid());
        TEST_CHECK(dangling_para.text().empty());
        TEST_CHECK(dangling_run.text().empty());
        TEST_CHECK(dangling_table.row_count() == 0);
    }

    // 1. Testing Bidirectional DOM, styles, footnotes, revisions, tables, and section isolation
    std::vector<std::byte> mem_archive_step1;
    {
        ooxpress::Document doc;
        doc.create_empty();

        // Check protection against zero-size tables and OMML matrices
        auto bad_tbl = doc.add_table(0, 2);
        TEST_CHECK(!bad_tbl.is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);

        doc.set_default_font("Times New Roman", 14.0, "000000");
        doc.add_style({
            .style_id = "GOSTQuote",
            .name = "GOST Quote",
            .based_on = "Normal",
            .alignment = ooxpress::Alignment::Justify,
            .space_before_pt = 6.0,
            .space_after_pt = 6.0,
            .text_style = {.italic = true, .font_size_pt = 12.0, .color_hex = "1F4E79"}
        });
        TEST_CHECK(doc.has_style("GOSTQuote"));

        auto p1 = doc.add_paragraph("Paragraph 1");
        p1.set_alignment(ooxpress::Alignment::Center);
        p1.set_style_id("GOSTQuote");
        auto p2 = doc.add_paragraph("Paragraph 2");
        auto p0 = doc.insert_paragraph_before(p1, "Paragraph 0 (inserted before 1)", {.bold = true, .color_hex = "C00000"});
        auto p1_5 = doc.insert_paragraph_after(p1, "Paragraph 1.5 (inserted after 1)");
        (void)p0;
        (void)p1_5;
        TEST_CHECK(doc.remove_paragraph(p2));

        const int fn_id = p1.add_footnote("Footnote text");
        const int en_id = p1.add_endnote("Endnote text");
        const int cm_id = p1.add_comment("Reviewer comment", "Architect", "AR");
        TEST_CHECK(fn_id == 1);
        TEST_CHECK(en_id == 1);
        TEST_CHECK(cm_id == 1);

        pugi::xml_node ins_node = p1.raw_node().append_child("w:ins");
        ins_node.append_child("w:r").append_child("w:t").text().set(" [Added in revision]");
        pugi::xml_node del_node = p1.raw_node().append_child("w:del");
        del_node.append_child("w:r").append_child("w:delText").text().set(" [Deleted text]");

        auto tbl = doc.add_table(3, 2);
        tbl.set_column_widths({150.0, 200.0});
        tbl.merge_cells_vertical(/*col=*/0, /*start_row=*/0, /*count=*/3);

        tbl.insert_row(1);
        TEST_CHECK(tbl.row_count() == 4);
        TEST_CHECK(tbl.cell(1, 0).get_vertical_merge() == ooxpress::VerticalMergeType::Continue);

        TEST_CHECK(tbl.remove_row(0));
        TEST_CHECK(tbl.row_count() == 3);
        TEST_CHECK(tbl.cell(0, 0).get_vertical_merge() == ooxpress::VerticalMergeType::Restart);
        TEST_CHECK(tbl.cell(1, 0).get_vertical_merge() == ooxpress::VerticalMergeType::Continue);

        auto p_img = doc.add_paragraph();
        // Check image extension sanitization (Path Traversal in extension must be dropped)
        TEST_CHECK(doc.add_image_from_memory(p_img, kTinyPng, sizeof(kTinyPng), "../../png", 32.0, 32.0));

        // Image inside the header of the first section
        auto hdr = doc.header();
        auto hdr_p = hdr.add_paragraph("Section 1 header: ");
        TEST_CHECK(doc.add_image_from_memory(hdr_p, kTinyPng, sizeof(kTinyPng), "png", 16.0, 16.0));

        // Section break: the header of the second section must be isolated from the first
        doc.add_section_break(ooxpress::PageOrientation::Landscape);
        auto hdr2 = doc.header();
        hdr2.add_paragraph("Section 2 header");
        TEST_CHECK(doc.sections().size() == 2);
        TEST_CHECK(doc.section(0).header().text().find("Section 1 header") != std::string::npos);
        TEST_CHECK(doc.section(0).header().text().find("Section 2 header") == std::string::npos);
        TEST_CHECK(doc.section(1).header().text().find("Section 2 header") != std::string::npos);

        TEST_CHECK(doc.save_to_memory(mem_archive_step1));
        TEST_CHECK(!mem_archive_step1.empty());
    }

    // 2. Open from RAM, getter introspection, revision sanitization, and re-save to memory
    std::vector<std::byte> mem_archive_step2;
    {
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(mem_archive_step1));

        const auto def_font = doc.default_font();
        TEST_CHECK(def_font.font_family == "Times New Roman");
        TEST_CHECK(std::abs(def_font.font_size_pt - 14.0) < 0.01);
        TEST_CHECK(doc.has_style("GOSTQuote"));

        auto paras = doc.paragraphs();
        TEST_CHECK(paras.size() == 5); // 4 paragraphs + an empty paragraph of the section break
        TEST_CHECK(paras[0].get_text() == "Paragraph 0 (inserted before 1)");
        TEST_CHECK(paras[0].runs().front().get_style().bold);
        TEST_CHECK(paras[0].runs().front().get_style().color_hex == "C00000");
        TEST_CHECK(paras[1].get_alignment() == ooxpress::Alignment::Center);
        TEST_CHECK(paras[1].style_id() == "GOSTQuote");

        auto fns = doc.footnotes();
        TEST_CHECK(fns.size() == 1);
        TEST_CHECK(fns[0].text == "Footnote text");

        auto ens = doc.endnotes();
        TEST_CHECK(ens.size() == 1);
        TEST_CHECK(ens[0].text == "Endnote text");

        auto cms = doc.comments();
        TEST_CHECK(cms.size() == 1);
        TEST_CHECK(cms[0].author == "Architect");
        TEST_CHECK(cms[0].text == "Reviewer comment");
        TEST_CHECK(!cms[0].date_iso8601.empty());

        doc.accept_all_revisions_and_strip_comments();
        TEST_CHECK(doc.comments().empty());
        TEST_CHECK(doc.paragraphs()[1].get_text().find("[Added in revision]") != std::string::npos);
        TEST_CHECK(doc.paragraphs()[1].get_text().find("[Deleted text]") == std::string::npos);

        auto tbl = doc.tables().front();
        auto bad_cell = tbl.cell(99, 99);
        TEST_CHECK(!bad_cell.is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(!tbl.merge_range(0, 0, 50, 50));
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidTableCoordinates);

        TEST_CHECK(doc.save_to_memory(mem_archive_step2));
        TEST_CHECK(!mem_archive_step2.empty());
    }

    // 3. Check lazy media streaming is preserved after a RAM -> RAM -> RAM chain (including the image in the section 0 header)
    {
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(mem_archive_step2));
        TEST_CHECK(doc.comments().empty());
        TEST_CHECK(doc.section_count() == 2);

        bool body_img_verified = false;
        for (const auto& p : doc.paragraphs()) {
            for (const auto& img : p.images()) {
                auto bytes = doc.extract_image_data(img.relationship_id);
                TEST_CHECK(bytes.size() == sizeof(kTinyPng));
                TEST_CHECK(std::memcmp(bytes.data(), kTinyPng, sizeof(kTinyPng)) == 0);
                body_img_verified = true;
            }
        }
        TEST_CHECK(body_img_verified);

        bool hdr_img_verified = false;
        for (const auto& p : doc.section(0).header().paragraphs()) {
            for (const auto& img : p.images()) {
                auto bytes = doc.extract_image_data(img.relationship_id);
                TEST_CHECK(bytes.size() == sizeof(kTinyPng));
                TEST_CHECK(std::memcmp(bytes.data(), kTinyPng, sizeof(kTinyPng)) == 0);
                hdr_img_verified = true;
            }
        }
        TEST_CHECK(hdr_img_verified);
    }

    // 4. Security Hardening: allow legitimate ../ inside the archive, block root escapes, ZIP bombs, and deep nesting
    {
        // Legitimate relative relationship from word/_rels/document.xml.rels -> ../customXml/item1.xml (normalized to customXml/item1.xml)
        auto legal_rel_zip = build_custom_zip(
            "../customXml/item1.xml",
            32,
            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/customXml");
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(legal_rel_zip));
    }
    {
        // Escaping the ZIP archive root (word/ + ../../etc/passwd -> escape) must be blocked
        auto traversal_zip = build_custom_zip("../../etc/passwd", 32);
        ooxpress::Document doc;
        TEST_CHECK(!doc.open_from_memory(traversal_zip));
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::SecurityViolation);
    }
    {
        auto bomb_zip = build_custom_zip(nullptr, 200 * 1024);
        ooxpress::Document doc;
        doc.set_security_limits({
            .max_single_part_bytes = 64 * 1024 * 1024,
            .max_total_xml_bytes = 256 * 1024 * 1024,
            .max_compression_ratio = 50.0,
            .max_archive_entries = 100
        });
        TEST_CHECK(!doc.open_from_memory(bomb_zip));
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::DecompressionLimitExceeded);
    }
    {
        // Ultra-deep tag nesting (500 levels of <w:ins>) must not cause a stack overflow
        ooxpress::Document doc;
        doc.create_empty();
        auto p = doc.add_paragraph();
        pugi::xml_node cur = p.raw_node();
        for (int i = 0; i < 500; ++i) {
            cur = cur.append_child("w:ins");
        }
        cur.append_child("w:r").append_child("w:t").text().set("Deep");
        (void)doc.get_text();
        doc.accept_all_revisions_and_strip_comments();
        TEST_CHECK(true);
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_advanced_features passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}