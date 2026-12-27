#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"

#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
// the shim renames all miniz symbols to docxlite_* (CORRECTIONS.md, item 8)
#include "docxlite_miniz_prefix.h"
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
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

constexpr std::uint8_t kBodyImgBytes[] = {0x89, 0x50, 0x4E, 0x47, 0x01, 0x02, 0x03, 0x04};
constexpr std::uint8_t kHeaderImgBytes[] = {0x89, 0x50, 0x4E, 0x47, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE};

// Builds a valid .docx with an intentional rId1 collision in three package parts at once:
// 1. word/document.xml.rels   -> rId1 = media/body_img.png
// 2. word/header1.xml.rels    -> rId1 = media/hdr_img.png
// 3. word/footnotes.xml.rels  -> rId1 = https://footnote.example.org (External)
std::vector<std::byte> build_colliding_rid_docx() {
    mz_zip_archive zip{};
    mz_zip_writer_init_heap(&zip, 0, 16384);

    auto add_str = [&](const char* path, std::string_view content) {
        mz_zip_writer_add_mem(&zip, path, content.data(), content.size(), 6);
    };

    add_str("[Content_Types].xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/header1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>"
        "<Override PartName=\"/word/footnotes.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml\"/>"
        "</Types>");

    add_str("_rels/.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>");

    add_str("word/document.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<w:body>"
        "<w:p><w:r><w:t>Body text</w:t></w:r><w:r><w:footnoteReference w:id=\"1\"/></w:r></w:p>"
        "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"95250\" cy=\"95250\"/>"
        "<wp:docPr id=\"1\" name=\"body_img.png\"/><a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic><pic:blipFill><a:blip r:embed=\"rId1\"/></pic:blipFill></pic:pic>"
        "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>"
        "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rId2\"/>"
        "<w:pgSz w:w=\"11906\" w:h=\"16838\" w:orient=\"portrait\"/>"
        "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\" w:header=\"720\" w:footer=\"720\" w:gutter=\"0\"/>"
        "</w:sectPr>"
        "</w:body></w:document>");

    add_str("word/_rels/document.xml.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/body_img.png\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" Target=\"header1.xml\"/>"
        "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes\" Target=\"footnotes.xml\"/>"
        "</Relationships>");

    add_str("word/header1.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:hdr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<w:p><w:r><w:t>Header Logo</w:t></w:r><w:r><w:drawing><wp:inline><wp:extent cx=\"95250\" cy=\"95250\"/>"
        "<wp:docPr id=\"2\" name=\"hdr_img.png\"/><a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic><pic:blipFill><a:blip r:embed=\"rId1\"/></pic:blipFill></pic:pic>"
        "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>"
        "</w:hdr>");

    add_str("word/_rels/header1.xml.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/hdr_img.png\"/>"
        "</Relationships>");

    add_str("word/footnotes.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
        "<w:footnote w:type=\"continuationSeparator\" w:id=\"0\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:footnote>"
        "<w:footnote w:id=\"1\"><w:p><w:hyperlink r:id=\"rId1\"><w:r><w:t>Footnote Link</w:t></w:r></w:hyperlink></w:p></w:footnote>"
        "</w:footnotes>");

    add_str("word/_rels/footnotes.xml.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"https://footnote.example.org\" TargetMode=\"External\"/>"
        "</Relationships>");

    mz_zip_writer_add_mem(&zip, "word/media/body_img.png", kBodyImgBytes, sizeof(kBodyImgBytes), 0);
    mz_zip_writer_add_mem(&zip, "word/media/hdr_img.png", kHeaderImgBytes, sizeof(kHeaderImgBytes), 0);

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
    // 1. Test rId1 isolation between package parts and cleanup of broken header/footer relationships + Round-Trip footnotes.xml.rels
    {
        auto src_zip = build_colliding_rid_docx();
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src_zip));

        // Clear the header (removing the rId1 image -> media/hdr_img.png), but DO NOT touch the body (rId1 -> media/body_img.png)
        auto hdr = doc.header(docxlite::HeaderFooterType::Default);
        hdr.clear();
        hdr.add_paragraph("Header text without image");

        std::vector<std::byte> out_zip;
        TEST_CHECK(doc.save_to_memory(out_zip));
        TEST_CHECK(!out_zip.empty());

        mz_zip_archive zip{};
        TEST_CHECK(mz_zip_reader_init_mem(&zip, out_zip.data(), out_zip.size(), 0) != 0);

        // 1a. The body image (media/body_img.png) must remain intact
        int body_img_idx = mz_zip_reader_locate_file(&zip, "word/media/body_img.png", nullptr, 0);
        TEST_CHECK(body_img_idx >= 0);
        if (body_img_idx >= 0) {
            size_t sz = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(body_img_idx), &sz, 0);
            TEST_CHECK(data != nullptr && sz == sizeof(kBodyImgBytes));
            if (data) {
                TEST_CHECK(std::memcmp(data, kBodyImgBytes, sizeof(kBodyImgBytes)) == 0);
                mz_free(data);
            }
        }

        // 1b. The removed header image (media/hdr_img.png) must be purged from the archive
        TEST_CHECK(mz_zip_reader_locate_file(&zip, "word/media/hdr_img.png", nullptr, 0) < 0);

        // 1c. word/_rels/header1.xml.rels must not keep a dangling reference to the removed media/hdr_img.png
        int hdr_rels_idx = mz_zip_reader_locate_file(&zip, "word/_rels/header1.xml.rels", nullptr, 0);
        if (hdr_rels_idx >= 0) {
            size_t sz = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(hdr_rels_idx), &sz, 0);
            if (data) {
                std::string_view sv(static_cast<const char*>(data), sz);
                TEST_CHECK(sv.find("hdr_img.png") == std::string_view::npos);
                mz_free(data);
            }
        }

        // 1d. The footnote hyperlink relationship (word/_rels/footnotes.xml.rels) must survive the Round-Trip
        int fn_rels_idx = mz_zip_reader_locate_file(&zip, "word/_rels/footnotes.xml.rels", nullptr, 0);
        TEST_CHECK(fn_rels_idx >= 0);
        if (fn_rels_idx >= 0) {
            size_t sz = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(fn_rels_idx), &sz, 0);
            TEST_CHECK(data != nullptr && sz > 0);
            if (data) {
                std::string_view sv(static_cast<const char*>(data), sz);
                TEST_CHECK(sv.find("https://footnote.example.org") != std::string_view::npos);
                mz_free(data);
            }
        }

        mz_zip_reader_end(&zip);
    }

    // 2. Test dynamic calculation of the TOC right tab on a landscape page (Landscape + Narrow margins)
    {
        docxlite::Document doc;
        doc.create_empty();
        doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Landscape);
        doc.set_page_margins(docxlite::PageMarginPreset::Narrow); // left = 36pt (720 twip), right = 36pt (720 twip)

        doc.add_table_of_contents("Table of Contents", 2);
        auto h1 = doc.add_paragraph("Section 1. Landscape layout");
        h1.set_heading_level(1);

        std::vector<std::byte> out_zip;
        TEST_CHECK(doc.save_to_memory(out_zip));

        mz_zip_archive zip{};
        TEST_CHECK(mz_zip_reader_init_mem(&zip, out_zip.data(), out_zip.size(), 0) != 0);
        int doc_idx = mz_zip_reader_locate_file(&zip, "word/document.xml", nullptr, 0);
        TEST_CHECK(doc_idx >= 0);
        if (doc_idx >= 0) {
            size_t sz = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(doc_idx), &sz, 0);
            TEST_CHECK(data != nullptr);
            if (data) {
                pugi::xml_document xdoc;
                TEST_CHECK(static_cast<bool>(xdoc.load_buffer(data, sz)));
                pugi::xml_node tab = xdoc.select_node(".//w:sdtContent//w:tabs/w:tab").node();
                TEST_CHECK(static_cast<bool>(tab));
                // A4 Landscape width = round(841.9 * 20) = 16838 twips; margins = 720 + 720 -> 15398 twips
                const long long tab_pos = tab.attribute("w:pos").as_llong(0);
                TEST_CHECK(tab_pos > 15000 && tab_pos < 15600);
                mz_free(data);
            }
        }
        mz_zip_reader_end(&zip);
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_opc_isolation passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}