// Regression tests for the defects fixed after the 0.1.2-alpha release:
//   - tombstone registry overflow no longer loses invalidations (conservative floor epoch);
//   - heading detection through word/styles.xml (Word integer/localized styleIds) and safe set_heading_level;
//   - a failed open() does not bind the save() path;
//   - row text extraction for template blocks no longer coalesces runs in unrelated tables;
//   - arbitrary WordprocessingML namespace prefixes are normalized on load;
//   - image/chart relationship targets of header/footer parts in subdirectories are relative to the part;
//   - TableRow::add_cell() keeps the table grid consistent by padding other rows;
//   - template block marker matching is linear on unclosed/nested markers;
//   - Paragraph::runs()/remove_run() support runs in inline containers (w:hyperlink, w:ins, ...);
//   - TextRun image introspection supports linked (r:link) and VML (v:imagedata) images;
//   - Document::charts()/hyperlinks() include secondary parts (headers/footers/notes/comments);
//   - replace_all() reports embedded NUL consistently for DrawingML/VML text;
//   - numbering.xml lookups use a cache and stay correct after modifications;
// Report 3 fixes:
//   - {{#each name}} ... {{/each}} paragraph loops work (close alias resolves the last open loop);
//   - a dangling image relationship no longer blocks save() (missing media skipped at load);
//   - set_spacing()/set_columns() clamp unsigned-twips attributes to the XSD-valid range;
//   - add_cell() enforces the 63-column Word limit; set_grid_span() is documented low-level;
//   - insert_paragraph_before/after() reject invalid targets with InvalidArgument;
//   - remove_run() removes the emptied w:hyperlink; runs() skips w:del/w:moveFrom;
//   - replace_all() sanitizes replacement values on input;
//   - set_heading_level() accepts levels 1..9;
//   - save() is transactional: a failed write rolls the document back (Windows lock test).
// Additional fixes:
//   - add_style() clamps negative/NaN space_before_pt/space_after_pt to 0;
//   - SaveSnapshot restores m_hyperlinks on rollback (no orphaned hyperlink relationship);
//   - lazy transactional snapshot still rolls back TOC refresh and footnotes purge;
//   - nested paragraph loops with different collection names keep working.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The transactional-save rollback test locks the target file with a no-sharing handle
#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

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

constexpr std::uint8_t kMinimalPng[] = {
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

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" "
    "xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
    "xmlns:v=\"urn:schemas-microsoft-com:vml\" "
    "xmlns:o=\"urn:schemas-microsoft-com:office:office\"";

constexpr std::string_view kRelNs = "http://schemas.openxmlformats.org/package/2006/relationships";
constexpr auto kParseFlags = pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single;

std::string minimal_root_rels() {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "</Relationships>",
        kRelNs);
}

std::string content_types_xml(std::string_view extra = {}) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "{}</Types>",
        extra);
}

std::vector<std::uint8_t> build_docx(const std::vector<std::pair<std::string, std::string>>& entries) {
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_heap(&zip, 0, 1024 * 1024)) return {};

    for (const auto& [name, content] : entries) {
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(),
                                   static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION))) {
            mz_zip_writer_end(&zip);
            return {};
        }
    }

    void* buf_ptr = nullptr;
    std::size_t buf_size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &buf_ptr, &buf_size)) {
        mz_zip_writer_end(&zip);
        return {};
    }
    const auto* bytes = static_cast<const std::uint8_t*>(buf_ptr);
    std::vector<std::uint8_t> result(bytes, bytes + buf_size);
    mz_zip_writer_end(&zip);
    std::free(buf_ptr);
    return result;
}

std::string extract_part(const std::vector<std::uint8_t>& docx, const char* part_name) {
    if (docx.empty()) return {};
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return {};

    std::string result;
    const int idx = mz_zip_reader_locate_file(&zip, part_name, nullptr, 0);
    if (idx >= 0) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, static_cast<mz_uint>(idx), &st)) {
            result.resize(static_cast<std::size_t>(st.m_uncomp_size));
            if (!mz_zip_reader_extract_to_mem(&zip, static_cast<mz_uint>(idx), result.data(), result.size(), 0)) {
                result.clear();
            }
        }
    }
    mz_zip_reader_end(&zip);
    return result;
}

std::vector<std::uint8_t> save_to_u8(ooxpress::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    if (!xml.empty()) doc.load_string(xml.c_str(), kParseFlags);
    return doc;
}

// First descendant element with the given (prefixed) name, breadth-first
pugi::xml_node find_first_descendant(pugi::xml_node root, std::string_view name) {
    if (!root) return {};
    for (pugi::xml_node cur : root.children()) {
        if (name == cur.name()) return cur;
    }
    for (pugi::xml_node cur : root.children()) {
        pugi::xml_node found = find_first_descendant(cur, name);
        if (found) return found;
    }
    return {};
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void write_file(const std::filesystem::path& path, std::string_view content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
}

} // namespace

int main() {
    // =========================================================================
    // Tombstone registry overflow: wrappers on retired nodes stay invalid
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        constexpr int kParagraphs = 90000; // >= 3 nodes per paragraph -> > 262144 retired nodes
        for (int i = 0; i < kParagraphs; ++i) doc.add_paragraph("x");
        std::vector<ooxpress::Paragraph> paras = doc.paragraphs();
        TEST_CHECK(paras.size() == static_cast<std::size_t>(kParagraphs));
        if (paras.size() == static_cast<std::size_t>(kParagraphs)) {
            ooxpress::Paragraph victim = paras[100];
            ooxpress::TextRun victim_run = victim.runs().front();
            TEST_CHECK(victim.is_valid() && victim_run.is_valid());
            int removed = 0;
            for (int i = 0; i < kParagraphs; ++i) {
                // After the registry overflows, wrappers created before the clear are conservatively
                // invalidated (remove_paragraph returns false for them); the stale wrappers below
                // must never become valid again and must never be read
                if (doc.remove_paragraph(paras[static_cast<std::size_t>(i)])) ++removed;
            }
            // The registry overflow happened while the loop was running: the clear conservatively
            // invalidated every wrapper created before it, including wrappers of still-live paragraphs
            TEST_CHECK(removed > 30000);
            TEST_CHECK(!paras.back().is_valid());
            TEST_CHECK(doc.paragraphs().size() == paras.size() - static_cast<std::size_t>(removed));
            TEST_CHECK(!victim.is_valid());
            TEST_CHECK(!victim_run.is_valid());
            // A wrapper created after the overflow works normally
            ooxpress::Paragraph fresh = doc.add_paragraph("fresh");
            TEST_CHECK(fresh.is_valid());
            TEST_CHECK(fresh.text() == "fresh");
            ooxpress::TextRun fresh_run = fresh.runs().front();
            TEST_CHECK(fresh_run.is_valid() && fresh_run.text() == "fresh");
        }
    }

    // =========================================================================
    // Heading detection through styles.xml, outlineLvl and TOC refresh
    // =========================================================================
    {
        // Word-like package: built-in heading styles are saved under integer styleIds "1"/"2"
        // with the English name "heading N" and w:outlineLvl
        const std::string styles_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"1\"><w:name w:val=\"heading 1\"/>"
            "<w:basedOn w:val=\"Normal\"/><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"2\"><w:name w:val=\"heading 2\"/>"
            "<w:basedOn w:val=\"Normal\"/><w:pPr><w:outlineLvl w:val=\"1\"/></w:pPr></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"Custom\"><w:name w:val=\"Custom Heading\"/>"
            "<w:pPr><w:outlineLvl w:val=\"1\"/></w:pPr></w:style>"
            "</w:styles>";
        const std::string document_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:document {}><w:body>"
            "<w:p><w:pPr><w:pStyle w:val=\"1\"/></w:pPr><w:r><w:t>Word style heading</w:t></w:r></w:p>"
            "<w:p><w:pPr><w:pStyle w:val=\"2\"/></w:pPr><w:r><w:t>Second level</w:t></w:r></w:p>"
            "<w:p><w:pPr><w:pStyle w:val=\"Custom\"/></w:pPr><w:r><w:t>Custom outline</w:t></w:r></w:p>"
            "<w:p><w:r><w:t>Outline level 3</w:t></w:r></w:p>"
            "<w:sectPr/></w:body></w:document>", kWordNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
            {"word/styles.xml", styles_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        auto paragraphs = doc.paragraphs();
        TEST_CHECK(paragraphs.size() == 4);
        if (paragraphs.size() == 4) {
            TEST_CHECK(paragraphs[0].heading_level() == 1);
            TEST_CHECK(paragraphs[1].heading_level() == 2);
            TEST_CHECK(paragraphs[2].heading_level() == 2); // resolved through style w:outlineLvl
            pugi::xml_node pPr = paragraphs[3].raw_node().append_child("w:pPr");
            pPr.append_child("w:outlineLvl").append_attribute("w:val") = "2";
            TEST_CHECK(paragraphs[3].heading_level() == 3); // direct paragraph outlineLvl
            // set_heading_level reuses the existing styleId of the level instead of a dangling reference
            paragraphs[0].set_heading_level(2);
            TEST_CHECK(paragraphs[0].style_id() == "2");
            TEST_CHECK(paragraphs[0].heading_level() == 2);
            paragraphs[0].set_heading_level(1);
            TEST_CHECK(paragraphs[0].style_id() == "1");
            // A missing level 3 style is created in styles.xml
            paragraphs[1].set_heading_level(3);
            TEST_CHECK(paragraphs[1].style_id() == "Heading3");
            TEST_CHECK(paragraphs[1].heading_level() == 3);
        }
        // TOC refresh on save recognizes the Word-style headings (no placeholder)
        doc.add_table_of_contents("", 3);
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_doc = extract_part(out, "word/document.xml");
        TEST_CHECK(saved_doc.find("Word style heading") != std::string::npos);
        TEST_CHECK(saved_doc.find("Second level") != std::string::npos);
        TEST_CHECK(saved_doc.find("Custom outline") != std::string::npos);
        TEST_CHECK(saved_doc.find("No headings of the requested level were found") == std::string::npos);
        const std::string saved_styles = extract_part(out, "word/styles.xml");
        TEST_CHECK(saved_styles.find("w:styleId=\"Heading3\"") != std::string::npos);
        TEST_CHECK(saved_styles.find("w:val=\"heading 3\"") != std::string::npos);
    }

    // =========================================================================
    // A failed open() must not bind the save() path
    // =========================================================================
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path temp_dir =
            std::filesystem::temp_directory_path() / std::format("ooxpress_reg8_{}", stamp);
        std::filesystem::create_directories(temp_dir);

        const auto corrupt = temp_dir / "corrupt.docx";
        write_file(corrupt, "garbage not a zip");
        {
            ooxpress::Document d;
            TEST_CHECK(!d.open(corrupt));
            TEST_CHECK(!d.save());
            TEST_CHECK(read_file(corrupt) == "garbage not a zip");
        }

        const auto good = temp_dir / "good.docx";
        {
            ooxpress::Document src;
            src.create_empty();
            src.add_paragraph("keep-me");
            TEST_CHECK(src.save(good));
        }
        {
            ooxpress::Document d;
            TEST_CHECK(d.open(good));
            TEST_CHECK(!d.open(temp_dir / "missing.docx"));
            // The previously opened file is no longer bound: save() without a path fails
            TEST_CHECK(!d.save());
            ooxpress::Document check_doc;
            TEST_CHECK(check_doc.open(good));
            TEST_CHECK(check_doc.get_text().find("keep-me") != std::string::npos);
        }
        std::error_code ec;
        std::filesystem::remove_all(temp_dir, ec);
    }

    // =========================================================================
    // M-1: template row search must not coalesce runs in unrelated tables
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Table tbl = doc.add_table(2, 2);
        ooxpress::Paragraph cell_p = tbl.cell(0, 0).paragraphs().front();
        ooxpress::TextRun r1 = cell_p.add_run("Hello ");
        ooxpress::TextRun r2 = cell_p.add_run("World");
        TEST_CHECK(r1.is_valid() && r2.is_valid());
        TEST_CHECK(doc.merge_table_rows("no_such_block", {}) == 0);
        TEST_CHECK(r1.is_valid());
        TEST_CHECK(r2.is_valid());
        TEST_CHECK(cell_p.runs().size() == 2);
        TEST_CHECK(tbl.cell(0, 0).text() == "Hello World\n");

        ooxpress::TemplateContext ctx;
        ctx.table_blocks["missing"] = {ooxpress::TemplateRowData{{"k", "v"}}};
        TEST_CHECK(doc.render_document(ctx) == 0);
        TEST_CHECK(r1.is_valid() && r2.is_valid());
        TEST_CHECK(cell_p.runs().size() == 2);
    }

    // =========================================================================
    // M-2: arbitrary WordprocessingML namespace prefixes on load
    // =========================================================================
    {
        const std::string document_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<ns0:document xmlns:ns0=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<ns0:body>"
            "<ns0:p><ns0:pPr><ns0:jc ns0:val=\"center\"/></ns0:pPr>"
            "<ns0:r><ns0:t ns0:space=\"preserve\">Custom prefix document</ns0:t></ns0:r></ns0:p>"
            "<ns0:sectPr/></ns0:body></ns0:document>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const std::vector<ooxpress::Paragraph> paragraphs = doc.paragraphs();
        TEST_CHECK(paragraphs.size() == 1);
        if (!paragraphs.empty()) {
            TEST_CHECK(paragraphs[0].text() == "Custom prefix document");
            TEST_CHECK(paragraphs[0].alignment() == ooxpress::Alignment::Center);
        }
        TEST_CHECK(doc.get_text().find("Custom prefix document") != std::string::npos);
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(saved_xml.find("<ns0:") == std::string::npos);
        TEST_CHECK(saved_xml.find("w:document") != std::string::npos);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.get_text().find("Custom prefix document") != std::string::npos);
    }

    // =========================================================================
    // M-3: relative relationship targets of header/footer parts in subdirectories
    // =========================================================================
    {
        const std::string document_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:document {}><w:body><w:p><w:r><w:t>body</w:t></w:r></w:p>"
            "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rIdHdr\"/></w:sectPr>"
            "</w:body></w:document>", kWordNs);
        const std::string document_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdHdr\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" "
            "Target=\"headers/header1.xml\"/>"
            "</Relationships>", kRelNs);
        const std::string header_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:hdr {}><w:p><w:r><w:t>nested header</w:t></w:r></w:p></w:hdr>", kWordNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml(
                "<Override PartName=\"/word/headers/header1.xml\" "
                "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>")},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
            {"word/_rels/document.xml.rels", document_rels},
            {"word/headers/header1.xml", header_xml},
        });

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        ooxpress::Header hdr = doc.header();
        TEST_CHECK(static_cast<bool>(hdr));
        ooxpress::Paragraph hp = hdr.add_paragraph("Added in nested header");
        TEST_CHECK(doc.add_image_from_memory(hp, kMinimalPng, sizeof(kMinimalPng), "png", 8.0, 8.0));

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string rels_xml = extract_part(out, "word/headers/_rels/header1.xml.rels");
        TEST_CHECK(!rels_xml.empty());
        pugi::xml_document rels_doc = parse_xml(rels_xml);
        pugi::xml_node rels_root;
        for (pugi::xml_node n : rels_doc.children()) {
            if (n.type() == pugi::node_element) {
                rels_root = n;
                break;
            }
        }
        std::string image_target;
        for (pugi::xml_node r : rels_root.children()) {
            if (std::string_view(r.attribute("Type").as_string()).ends_with("/image")) {
                image_target = r.attribute("Target").as_string();
            }
        }
        TEST_CHECK(image_target.starts_with("../media/"));
        TEST_CHECK(extract_part(out, ("word/" + image_target.substr(3)).c_str()).size() == sizeof(kMinimalPng));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const auto paras = reopened.header().paragraphs();
        TEST_CHECK(!paras.empty());
        if (!paras.empty()) {
            const auto images = paras.back().images();
            TEST_CHECK(images.size() == 1);
            if (!images.empty()) {
                TEST_CHECK(images[0].relationship_id.starts_with("rIdImg"));
                const std::vector<std::uint8_t> bytes =
                    reopened.extract_image_data(images[0].relationship_id);
                TEST_CHECK(bytes.size() == sizeof(kMinimalPng));
            }
        }
        const std::vector<std::uint8_t> out2 = save_to_u8(reopened);
        TEST_CHECK(!out2.empty());
    }

    // =========================================================================
    // M-4: TableRow::add_cell() pads the other rows and keeps the grid consistent
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Table tbl = doc.add_table(2, 2);
        TEST_CHECK(tbl.rows()[0].add_cell("extra").is_valid());
        TEST_CHECK(tbl.rows()[0].cells().size() == 3);
        TEST_CHECK(tbl.rows()[1].cells().size() == 3);
        TEST_CHECK(tbl.cell(1, 2).text() == "\n");
        TEST_CHECK(tbl.column_count() == 3);

        // A row with a horizontal merge is padded logically (gridSpan aware)
        ooxpress::Table merged = doc.add_table(2, 3);
        TEST_CHECK(merged.merge_cells_horizontal(1, 0, 2));
        TEST_CHECK(merged.rows()[0].add_cell("x").is_valid());
        TEST_CHECK(merged.column_count() == 4);
        TEST_CHECK(merged.cell(1, 2).text() == "\n");
        TEST_CHECK(merged.cell(1, 3).text() == "\n");
        TEST_CHECK(merged.cell(0, 3).text() == "x\n");

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        const std::string doc_xml = extract_part(out, "word/document.xml");
        pugi::xml_document parsed = parse_xml(doc_xml);
        pugi::xml_node saved_root;
        for (pugi::xml_node n : parsed.children()) { if (n.type() == pugi::node_element) { saved_root = n; break; } }
        for (pugi::xml_node tbl_node : saved_root.child("w:body").children("w:tbl")) {
            std::size_t grid_cols = 0;
            for ([[maybe_unused]] pugi::xml_node gc : tbl_node.child("w:tblGrid").children("w:gridCol")) {
                ++grid_cols;
            }
            for (pugi::xml_node tr : tbl_node.children("w:tr")) {
                std::size_t logical = 0;
                for (pugi::xml_node tc : tr.children("w:tc")) {
                    const int span = tc.child("w:tcPr").child("w:gridSpan").attribute("w:val").as_int(1);
                    logical += static_cast<std::size_t>(span > 0 ? span : 1);
                }
                TEST_CHECK(logical == grid_cols);
            }
        }
    }

    // =========================================================================
    // M-5: template block matching is linear on unclosed and nested markers
    // =========================================================================
    {
        using Clock = std::chrono::steady_clock;
#if defined(__SANITIZE_ADDRESS__)
        constexpr double kSanitizerScale = 10.0; // ASan instrumentation slows execution down
#else
        constexpr double kSanitizerScale = 1.0;
#endif
        {
            ooxpress::Document doc;
            doc.create_empty();
            for (int i = 0; i < 4000; ++i) doc.add_paragraph("{{#if flag}}");
            ooxpress::TemplateContext ctx;
            ctx.conditions["flag"] = true;
            const auto t0 = Clock::now();
            const std::size_t ops = doc.render_document(ctx);
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            TEST_CHECK(ops == 0);
            TEST_CHECK(doc.paragraphs().size() == 4000);
            TEST_CHECK(ms < 400.0 * kSanitizerScale); // quadratic rescan took ~1.8 s
        }
        {
            // Matched conditional blocks: compare the render time at two sizes. Linear growth
            // gives a ratio of ~3, the old quadratic rescan ~9; a relative ratio stays stable
            // under CPU contention where an absolute millisecond threshold is not.
            auto measure_matched = [&](int n, bool verify) -> double {
                ooxpress::Document doc;
                doc.create_empty();
                for (int i = 0; i < n; ++i) doc.add_paragraph("{{#if flag}}");
                doc.add_paragraph("kept");
                for (int i = 0; i < n; ++i) doc.add_paragraph("{{/if}}");
                ooxpress::TemplateContext ctx;
                ctx.conditions["flag"] = true;
                const auto t0 = Clock::now();
                const std::size_t ops = doc.render_document(ctx);
                const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                if (verify) {
                    TEST_CHECK(ops >= static_cast<std::size_t>(n));
                    const auto paras = doc.paragraphs();
                    TEST_CHECK(paras.size() == 1);
                    if (!paras.empty()) TEST_CHECK(paras[0].text() == "kept");
                }
                return ms;
            };
            const double small = std::min(measure_matched(1000, false), measure_matched(1000, true));
            const double large = std::min(measure_matched(3000, false), measure_matched(3000, true));
            TEST_CHECK(small > 0.0);
            if (small > 0.0) TEST_CHECK(large < small * 6.5); // linear ~3x; old quadratic ~9x
        }
    }

    // =========================================================================
    // L-2: Paragraph::runs()/remove_run() support runs in inline containers
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph();
        TEST_CHECK(static_cast<bool>(doc.add_hyperlink(p, "link text", "https://example.com/")));
        TEST_CHECK(p.runs().size() == 1);
        if (!p.runs().empty()) {
            TEST_CHECK(p.runs()[0].text() == "link text");
            TEST_CHECK(p.remove_run(p.runs()[0]));
            TEST_CHECK(p.runs().empty());
            TEST_CHECK(p.text().empty());
        }
        pugi::xml_node pn = p.raw_node();
        pugi::xml_node ins = pn.append_child("w:ins");
        pugi::xml_node r = ins.append_child("w:r");
        r.append_child("w:t").text().set("inserted");
        TEST_CHECK(p.runs().size() == 1);
        if (!p.runs().empty()) {
            TEST_CHECK(p.runs()[0].text() == "inserted");
            TEST_CHECK(p.remove_run(p.runs()[0]));
        }
        pugi::xml_node sdt = pn.append_child("w:sdt");
        pugi::xml_node sdt_content = sdt.append_child("w:sdtContent");
        pugi::xml_node sdt_r = sdt_content.append_child("w:r");
        sdt_r.append_child("w:t").text().set("in sdt");
        TEST_CHECK(p.runs().size() == 1);
        if (!p.runs().empty()) TEST_CHECK(p.runs()[0].text() == "in sdt");
        TEST_CHECK(p.text() == "in sdt");
    }

    // =========================================================================
    // L-3: linked and VML images, charts/hyperlinks in secondary parts
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph();
        pugi::xml_node rn = p.raw_node().append_child("w:r");
        pugi::xml_node blip = rn.append_child("w:drawing")
                                  .append_child("wp:inline")
                                  .append_child("a:graphic")
                                  .append_child("a:graphicData")
                                  .append_child("pic:pic")
                                  .append_child("pic:blipFill")
                                  .append_child("a:blip");
        blip.append_attribute("r:link") = "rIdLinkedImg";
        ooxpress::TextRun linked_run(ooxpress::detail::XmlNodeHandle{rn.internal_object()}, &doc);
        TEST_CHECK(linked_run.is_valid() && linked_run.has_image());
        TEST_CHECK(linked_run.image_info().relationship_id == "rIdLinkedImg");
        const auto images_linked = p.images();
        TEST_CHECK(images_linked.size() == 1);
        if (!images_linked.empty()) TEST_CHECK(images_linked[0].relationship_id == "rIdLinkedImg");

        ooxpress::Paragraph pv = doc.add_paragraph();
        pugi::xml_node rv = pv.raw_node().append_child("w:r");
        pugi::xml_node shape = rv.append_child("w:pict").append_child("v:shape");
        shape.append_attribute("style") = "width:48pt;height:24pt";
        pugi::xml_node imagedata = shape.append_child("v:imagedata");
        imagedata.append_attribute("r:id") = "rIdVmlImg";
        ooxpress::TextRun vml_run(ooxpress::detail::XmlNodeHandle{rv.internal_object()}, &doc);
        TEST_CHECK(vml_run.is_valid() && vml_run.has_image());
        const ooxpress::ImageInfo vi = vml_run.image_info();
        TEST_CHECK(vi.relationship_id == "rIdVmlImg");
        TEST_CHECK(vi.width_px > 63.9 && vi.width_px < 64.1);
        TEST_CHECK(vi.height_px > 31.9 && vi.height_px < 32.1);
        const auto images_vml = pv.images();
        TEST_CHECK(images_vml.size() == 1);

        // Hyperlink and chart in a header are included by Document::hyperlinks() / charts()
        ooxpress::Header hdr = doc.header();
        ooxpress::Paragraph hp = hdr.add_paragraph();
        TEST_CHECK(static_cast<bool>(doc.add_hyperlink(hp, "header link", "https://example.com/header")));
        ooxpress::ChartData chart;
        chart.title = "HeaderChart";
        chart.categories = {"A"};
        chart.series.push_back(ooxpress::ChartSeries{.name = "S", .values = {1.0}});
        TEST_CHECK(doc.add_chart(hp, chart));

        bool found_header_link = false;
        for (const auto& hl : doc.hyperlinks()) {
            if (hl.url == "https://example.com/header") found_header_link = true;
        }
        TEST_CHECK(found_header_link);
        bool found_header_chart = false;
        for (const auto& ci : doc.charts()) {
            if (ci.title == "HeaderChart" && ci.archive_path.starts_with("word/charts/")) {
                found_header_chart = true;
            }
        }
        TEST_CHECK(found_header_chart);
    }

    // =========================================================================
    // L-6: replace_all() reports embedded NUL for DrawingML text too
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph();
        pugi::xml_node rn = p.raw_node().append_child("w:r");
        pugi::xml_node at = rn.append_child("w:drawing")
                                .append_child("a:p")
                                .append_child("a:r")
                                .append_child("a:t");
        at.text().set("X");
        const std::string with_nul("A\0B", 3);
        TEST_CHECK(doc.replace_text("X", with_nul) == 0);
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(std::string_view(at.child_value()) == "X");
        TEST_CHECK(doc.replace_text("X", "Y") == 1);
        TEST_CHECK(std::string_view(at.child_value()) == "Y");
    }

    // =========================================================================
    // L-9: numbering.xml cache stays correct across list creation and restart
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph b1 = doc.add_paragraph("bullet 1");
        ooxpress::Paragraph n1 = doc.add_paragraph("numbered 1");
        b1.set_list(ooxpress::ListType::Bulleted);
        n1.set_list(ooxpress::ListType::Numbered);
        TEST_CHECK(b1.list_type() == ooxpress::ListType::Bulleted);
        TEST_CHECK(n1.list_type() == ooxpress::ListType::Numbered);
        const int bullet_id = b1.list_num_id();
        const int numbered_id = n1.list_num_id();
        TEST_CHECK(!doc.list_numid_is_numbered(bullet_id));
        TEST_CHECK(doc.list_numid_is_numbered(numbered_id));
        ooxpress::Paragraph b2 = doc.add_paragraph("bullet 2");
        b2.set_list(ooxpress::ListType::Bulleted);
        TEST_CHECK(b2.list_num_id() == bullet_id); // cache returns the same definition
        TEST_CHECK(doc.restart_list_numbering(n1));
        TEST_CHECK(n1.list_num_id() != numbered_id);
        TEST_CHECK(doc.list_numid_is_numbered(n1.list_num_id()));
    }

    // =========================================================================
    // Additional edge cases: chart size validation, dangling header reference
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::ChartData bad;
        bad.title = "bad";
        bad.width_px = -10.0;
        TEST_CHECK(!doc.add_chart(bad).is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        bad.width_px = std::numeric_limits<double>::quiet_NaN();
        ooxpress::Paragraph target = doc.add_paragraph();
        TEST_CHECK(!doc.add_chart(target, bad));
        TEST_CHECK(!static_cast<bool>(target.raw_node().child("w:r")));
    }
    {
        const std::string document_xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><w:body><w:p/><w:sectPr><w:headerReference w:type="default" r:id="rIdMissing"/></w:sectPr></w:body></w:document>)";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        ooxpress::Header hdr = doc.header();
        TEST_CHECK(static_cast<bool>(hdr));
        hdr.add_paragraph("created header");
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved = extract_part(out, "word/document.xml");
        pugi::xml_document parsed = parse_xml(saved);
        pugi::xml_node root_node;
        for (pugi::xml_node n : parsed.children()) {
            if (n.type() == pugi::node_element) {
                root_node = n;
                break;
            }
        }
        pugi::xml_node body = root_node.child("w:body");
        pugi::xml_node sect;
        for (pugi::xml_node c : body.children()) {
            if (std::string_view(c.name()) == "w:sectPr") {
                sect = c;
                break;
            }
        }
        int count = 0;
        for (pugi::xml_node ref : sect.children("w:headerReference")) {
            if (std::string_view(ref.attribute("w:type").as_string()) == "default") ++count;
        }
        TEST_CHECK(count == 1);
    }

    // =========================================================================
    // M-1: the documented {{#each name}} ... {{/each}} paragraph loop works;
    //      {{/each}} closes the most recently opened loop ({{#each name}} and {{#name}} alike)
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        doc.add_paragraph("{{#each items}}");
        doc.add_paragraph("Item {{val}}");
        doc.add_paragraph("{{/each}}");
        doc.add_paragraph("{{#items2}}");
        doc.add_paragraph("Alt {{a}}");
        doc.add_paragraph("{{/each}}"); // mixed close alias: {{#name}} ... {{/each}}

        ooxpress::TemplateContext ctx;
        ctx.paragraph_blocks["items"] = { {{"val", "I1"}}, {{"val", "I2"}} };
        ctx.paragraph_blocks["items2"] = { {{"a", "A1"}} };
        const std::size_t ops = doc.render_document(ctx);
        TEST_CHECK(ops > 0);
        const std::string all = doc.get_text();
        TEST_CHECK(all.find("Item I1") != std::string::npos);
        TEST_CHECK(all.find("Item I2") != std::string::npos);
        TEST_CHECK(all.find("Alt A1") != std::string::npos);
        TEST_CHECK(all.find("{{") == std::string::npos);
        // Close-by-name matching still works ({{#name}} ... {{/name}})
        ooxpress::Document doc2;
        doc2.create_empty();
        doc2.add_paragraph("{{#rows}}");
        doc2.add_paragraph("R {{v}}");
        doc2.add_paragraph("{{/rows}}");
        ooxpress::TemplateContext ctx2;
        ctx2.paragraph_blocks["rows"] = { {{"v", "1"}}, {{"v", "2"}} };
        doc2.render_document(ctx2);
        const std::string all2 = doc2.get_text();
        TEST_CHECK(all2.find("R 1") != std::string::npos);
        TEST_CHECK(all2.find("R 2") != std::string::npos);
        TEST_CHECK(all2.find("{{") == std::string::npos);
    }

    // =========================================================================
    // M-2: a dangling image relationship (media part missing from the archive)
    //      opens AND saves; the round trip does not fail with MediaReadFailed
    // =========================================================================
    {
        const std::string document_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:document {}><w:body>"
            "<w:p><w:r><w:t>Text before image</w:t></w:r></w:p>"
            "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"9525\" cy=\"9525\"/>"
            "<wp:docPr id=\"1\" name=\"missing\"/>"
            "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
            "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"1\" name=\"missing\"/><pic:cNvPicPr/></pic:nvPicPr>"
            "<pic:blipFill><a:blip r:embed=\"rIdImg\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
            "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"9525\" cy=\"9525\"/></a:xfrm>"
            "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
            "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>"
            "<w:sectPr/></w:body></w:document>", kWordNs);
        const std::string rels_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdImg\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
            "Target=\"media/missing_image.png\"/>"
            "</Relationships>", kRelNs);
        // NOTE: word/media/missing_image.png is intentionally NOT in the archive
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
            {"word/_rels/document.xml.rels", rels_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::Success);
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty()); // before the fix: save() failed with MediaReadFailed
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == 2);
        TEST_CHECK(reopened.get_text().find("Text before image") != std::string::npos);
    }

    // =========================================================================
    // M-3: set_spacing() / set_columns() produce XSD-valid unsigned twips
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph("s");
        p.set_spacing(-12.0, -6.0);
        pugi::xml_node sp = p.raw_node().child("w:pPr").child("w:spacing");
        TEST_CHECK(static_cast<bool>(sp));
        TEST_CHECK(std::string_view(sp.attribute("w:before").as_string()) == "0");
        TEST_CHECK(std::string_view(sp.attribute("w:after").as_string()) == "0");
        p.set_spacing(std::numeric_limits<double>::quiet_NaN(),
                      std::numeric_limits<double>::quiet_NaN(), 1.0);
        TEST_CHECK(std::string_view(sp.attribute("w:before").as_string()) == "0");
        TEST_CHECK(std::string_view(sp.attribute("w:after").as_string()) == "0");
        p.set_spacing(10.0, 5.0);
        TEST_CHECK(std::string_view(sp.attribute("w:before").as_string()) == "200");
        TEST_CHECK(std::string_view(sp.attribute("w:after").as_string()) == "100");

        std::vector<ooxpress::Section> secs = doc.sections();
        TEST_CHECK(!secs.empty());
        if (!secs.empty()) {
            ooxpress::Section& sec = secs.front();
            sec.set_columns(1000, -12.0); // count clamped to Word's real maximum of 45
            pugi::xml_node cols = sec.raw_node().child("w:cols");
            TEST_CHECK(static_cast<bool>(cols));
            TEST_CHECK(cols.attribute("w:num").as_int(0) == 45);
            TEST_CHECK(std::string_view(cols.attribute("w:space").as_string()) == "0");
            sec.set_columns(-3, 0.0);
            TEST_CHECK(cols.attribute("w:num").as_int(0) == 1);
            sec.set_columns(2, 24.0);
            TEST_CHECK(cols.attribute("w:num").as_int(0) == 2);
            TEST_CHECK(std::string_view(cols.attribute("w:space").as_string()) == "480");
        }
    }

    // =========================================================================
    // add_style() clamps negative/NaN space_before_pt/space_after_pt to 0
    // (w:spacing/@before|@after are unsigned ST_TwipsMeasure)
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::StyleDefinition neg;
        neg.style_id = "NegStyle";
        neg.name = "NegStyle";
        neg.space_before_pt = -12.0;
        neg.space_after_pt = -6.0;
        doc.add_style(neg);

        ooxpress::StyleDefinition nan_style;
        nan_style.style_id = "NanStyle";
        nan_style.name = "NanStyle";
        nan_style.space_before_pt = std::numeric_limits<double>::quiet_NaN();
        nan_style.space_after_pt = std::numeric_limits<double>::quiet_NaN();
        doc.add_style(nan_style);

        ooxpress::StyleDefinition positive;
        positive.style_id = "PosStyle";
        positive.name = "PosStyle";
        positive.space_before_pt = 12.0;
        positive.space_after_pt = 6.0;
        doc.add_style(positive);

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string styles_xml = extract_part(out, "word/styles.xml");
        TEST_CHECK(styles_xml.find("w:before=\"-\"") == std::string::npos);
        TEST_CHECK(styles_xml.find("w:after=\"-\"") == std::string::npos);
        pugi::xml_document parsed = parse_xml(styles_xml);
        pugi::xml_node root;
        for (pugi::xml_node n : parsed.children()) {
            if (n.type() == pugi::node_element) { root = n; break; }
        }
        auto spacing_of = [&](std::string_view style_id) -> pugi::xml_node {
            for (pugi::xml_node st : root.children("w:style")) {
                if (std::string_view(st.attribute("w:styleId").as_string()) == style_id) {
                    return st.child("w:pPr").child("w:spacing");
                }
            }
            return {};
        };
        pugi::xml_node neg_sp = spacing_of("NegStyle");
        TEST_CHECK(static_cast<bool>(neg_sp));
        if (neg_sp) {
            TEST_CHECK(std::string_view(neg_sp.attribute("w:before").as_string()) == "0");
            TEST_CHECK(std::string_view(neg_sp.attribute("w:after").as_string()) == "0");
        }
        pugi::xml_node nan_sp = spacing_of("NanStyle");
        TEST_CHECK(static_cast<bool>(nan_sp));
        if (nan_sp) {
            TEST_CHECK(std::string_view(nan_sp.attribute("w:before").as_string()) == "0");
            TEST_CHECK(std::string_view(nan_sp.attribute("w:after").as_string()) == "0");
        }
        pugi::xml_node pos_sp = spacing_of("PosStyle");
        TEST_CHECK(static_cast<bool>(pos_sp));
        if (pos_sp) {
            TEST_CHECK(std::string_view(pos_sp.attribute("w:before").as_string()) == "240");
            TEST_CHECK(std::string_view(pos_sp.attribute("w:after").as_string()) == "120");
        }
    }

    // =========================================================================
    // nested paragraph loops with different collection names keep working
    // (nested loops with the SAME name are a documented limitation)
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        doc.add_paragraph("{{#each outer}}");
        doc.add_paragraph("O={{o}}");
        doc.add_paragraph("{{#each inner}}");
        doc.add_paragraph("I={{i}}");
        doc.add_paragraph("{{/each}}");
        doc.add_paragraph("{{/each}}");
        ooxpress::TemplateContext ctx;
        ctx.paragraph_blocks["outer"] = { {{"o", "1"}}, {{"o", "2"}} };
        ctx.paragraph_blocks["inner"] = { {{"i", "a"}}, {{"i", "b"}} };
        doc.render_document(ctx);
        const std::string all = doc.get_text();
        TEST_CHECK(all.find("O=1") != std::string::npos);
        TEST_CHECK(all.find("O=2") != std::string::npos);
        TEST_CHECK(all.find("I=a") != std::string::npos);
        TEST_CHECK(all.find("I=b") != std::string::npos);
        TEST_CHECK(all.find("{{") == std::string::npos);
    }

    // =========================================================================
    // M-4a: add_cell() enforces the hard Word limit of 63 columns like add_table()
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Table t63 = doc.add_table(1, 63);
        TEST_CHECK(t63.is_valid() && t63.column_count() == 63);
        TEST_CHECK(!t63.rows()[0].add_cell("overflow").is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(t63.column_count() == 63); // the rejected call changed nothing
        ooxpress::Table t = doc.add_table(2, 3);
        ooxpress::TableCell extra = t.rows()[0].add_cell("extra");
        TEST_CHECK(extra.is_valid());
        TEST_CHECK(t.column_count() == 4);
    }

    // =========================================================================
    // M-4b: set_grid_span() is a documented low-level setter (writes only the
    //       cell gridSpan); add_cell() and horizontal merge keep the grid sums
    //       equal to the table grid
    // =========================================================================
    {
        auto check_grid_consistency = [](const std::string& document_xml) {
            pugi::xml_document parsed = parse_xml(document_xml);
            pugi::xml_node tbl = find_first_descendant(parsed, "w:tbl");
            TEST_CHECK(static_cast<bool>(tbl));
            if (!tbl) return;
            std::size_t grid_cols = 0;
            if (pugi::xml_node grid = tbl.child("w:tblGrid")) {
                for ([[maybe_unused]] pugi::xml_node col : grid.children("w:gridCol")) ++grid_cols;
            }
            TEST_CHECK(grid_cols > 0);
            for (pugi::xml_node tr : tbl.children("w:tr")) {
                std::size_t row_cols = 0;
                for (pugi::xml_node tc : tr.children("w:tc")) {
                    row_cols += static_cast<std::size_t>(
                        tc.child("w:tcPr").child("w:gridSpan").attribute("w:val").as_int(1));
                }
                TEST_CHECK(row_cols == grid_cols);
            }
        };

        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Table t = doc.add_table(2, 3);
        t.cell(0, 1).set_grid_span(5); // raw write: row 0 logical width becomes 7
        TEST_CHECK(t.cell(0, 1).grid_span() == 5);
        // add_cell() widens the table to the widest logical row and pads the other rows,
        // restoring grid consistency (row 0 is 7 logical columns wide: tblGrid == 7)
        ooxpress::TableCell extra = t.rows()[1].add_cell("extra");
        TEST_CHECK(extra.is_valid());
        TEST_CHECK(t.column_count() == 7);
        TEST_CHECK(t.cell(1, 3).text() == "extra\n");
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        check_grid_consistency(extract_part(out, "word/document.xml"));

        // Horizontal merge keeps the row sums equal to the grid (raw gridSpan write path)
        ooxpress::Document doc2;
        doc2.create_empty();
        ooxpress::Table t2 = doc2.add_table(2, 3);
        TEST_CHECK(t2.merge_cells_horizontal(0, 1, 2));
        const std::vector<std::uint8_t> out2 = save_to_u8(doc2);
        TEST_CHECK(!out2.empty());
        check_grid_consistency(extract_part(out2, "word/document.xml"));
    }

    // =========================================================================
    // L-1: insert_paragraph_before/after with an invalid target fail with
    //      InvalidArgument instead of appending to the end of the body
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        doc.add_paragraph("A");
        ooxpress::Paragraph bogus;
        ooxpress::Paragraph p1 = doc.insert_paragraph_before(bogus, "X");
        TEST_CHECK(!p1.is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(doc.paragraphs().size() == 1);
        ooxpress::Paragraph victim = doc.add_paragraph("B");
        TEST_CHECK(doc.remove_paragraph(victim));
        ooxpress::Paragraph p2 = doc.insert_paragraph_after(victim, "Y");
        TEST_CHECK(!p2.is_valid());
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(doc.paragraphs().size() == 1);
        TEST_CHECK(doc.paragraphs()[0].text() == "A");
        const std::string body_text = doc.get_text();
        TEST_CHECK(body_text.find("X") == std::string::npos);
        TEST_CHECK(body_text.find("Y") == std::string::npos);
    }

    // =========================================================================
    // L-2: removing the only run of a hyperlink removes the empty w:hyperlink
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph("text ");
        ooxpress::TextRun link = doc.add_hyperlink(p, "click", "https://example.com");
        TEST_CHECK(link.is_valid());
        TEST_CHECK(doc.hyperlinks().size() == 1);
        TEST_CHECK(p.remove_run(link));
        TEST_CHECK(doc.hyperlinks().empty()); // the dead empty link is not reported anymore
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved = extract_part(out, "word/document.xml");
        TEST_CHECK(saved.find("<w:hyperlink") == std::string::npos);
    }

    // =========================================================================
    // L-3: runs() excludes deleted (w:del) / moved-from (w:moveFrom) content,
    //      consistent with text()
    // =========================================================================
    {
        const std::string document_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:document {}><w:body>"
            "<w:p><w:r><w:t>keep</w:t></w:r>"
            "<w:del><w:r><w:delText>deleted</w:delText></w:r></w:del>"
            "<w:ins><w:r><w:t>inserted</w:t></w:r></w:ins>"
            "<w:moveFrom><w:r><w:t>movedaway</w:t></w:r></w:moveFrom>"
            "</w:p><w:sectPr/></w:body></w:document>", kWordNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const auto paras = doc.paragraphs();
        TEST_CHECK(paras.size() == 1);
        if (paras.size() == 1) {
            TEST_CHECK(paras[0].text() == "keepinserted");
            const auto runs = paras[0].runs();
            TEST_CHECK(runs.size() == 2);
            if (runs.size() == 2) {
                TEST_CHECK(runs[0].text() == "keep");
                TEST_CHECK(runs[1].text() == "inserted");
            }
        }
    }

    // =========================================================================
    // L-4: replacement values are sanitized on input (no raw control bytes /
    //      broken UTF-8 in the DOM), NUL values are still rejected
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p1 = doc.add_paragraph("A_B");
        const std::string ctrl_value = std::string("bad") + '\x01' + "ctrl"; // 0x01 is not an XML 1.0 Char
        TEST_CHECK(p1.replace_text("_B", ctrl_value) == 1);
        TEST_CHECK(p1.text() == "Abadctrl"); // the C0 control character was dropped

        ooxpress::Paragraph p2 = doc.add_paragraph("C_D");
        const std::string broken = std::string("\xC3" "\x28" "end", 5); // invalid UTF-8
        TEST_CHECK(p2.replace_text("_D", broken) == 1);
        const std::string p2_text = p2.text();
        TEST_CHECK(p2_text.find("end") != std::string::npos);
        TEST_CHECK(p2_text.find("\xEF\xBF\xBD") != std::string::npos); // U+FFFD
        TEST_CHECK(p2_text.find(std::string("\xC3\x28", 2)) == std::string::npos);

        ooxpress::Paragraph p3 = doc.add_paragraph("E_F");
        TEST_CHECK(p3.replace_text("_F", std::string("x\0y", 3)) == 0);
        TEST_CHECK(p3.text() == "E_F"); // the placeholder stays in place
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
    }

    // =========================================================================
    // L-9: set_heading_level() accepts levels 7..9 like heading_level() reports
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph h = doc.add_paragraph("H7");
        h.set_heading_level(7);
        TEST_CHECK(h.heading_level() == 7);
        h.set_heading_level(9);
        TEST_CHECK(h.heading_level() == 9);
        h.set_heading_level(0);
        TEST_CHECK(h.heading_level() == 0);
        h.set_heading_level(7);
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string styles = extract_part(out, "word/styles.xml");
        TEST_CHECK(styles.find("Heading7") != std::string::npos);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const auto paras = reopened.paragraphs();
        TEST_CHECK(paras.size() == 1);
        if (paras.size() == 1) {
            TEST_CHECK(paras[0].heading_level() == 7);
        }
    }

#if defined(_WIN32)
    // =========================================================================
    // L-10: transactional save — a failed write (locked target file) rolls the
    //       document back instead of leaving the purge/TOC mutations applied
    // =========================================================================
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path temp_dir =
            std::filesystem::temp_directory_path() / std::format("ooxpress_reg8_tx_{}", stamp);
        std::filesystem::create_directories(temp_dir);
        const std::filesystem::path target = temp_dir / "locked.docx";

        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph with_note = doc.add_paragraph("noted");
        TEST_CHECK(doc.add_footnote(with_note, "note text") > 0);
        // The footnote reference lives in this paragraph: removing it orphans the footnote,
        // so the next save() would normally purge it from word/footnotes.xml
        TEST_CHECK(doc.footnotes().size() == 1);
        TEST_CHECK(doc.remove_paragraph(with_note));
        TEST_CHECK(doc.footnotes().size() == 1);

        // Pre-create and lock the target file (no sharing): the atomic replacement rename fails
        HANDLE lock = CreateFileW(target.c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        TEST_CHECK(lock != INVALID_HANDLE_VALUE);
        if (lock != INVALID_HANDLE_VALUE) {
            TEST_CHECK(!doc.save(target));
            TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::TempFileRenameFailed);
            // Rollback: the purge that ran inside the failed save is undone
            TEST_CHECK(doc.footnotes().size() == 1);
            CloseHandle(lock);
            lock = nullptr;
        }
        // Without the lock the save succeeds; the orphaned footnote is purged as usual
        TEST_CHECK(doc.save(target));
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open(target));
        TEST_CHECK(reopened.footnotes().empty());
        std::error_code cleanup_ec;
        std::filesystem::remove(target, cleanup_ec);
        std::filesystem::remove(temp_dir, cleanup_ec);
    }

    // =========================================================================
    // rollback of a failed save restores m_hyperlinks — the next
    //        successful save must not leave an orphaned hyperlink relationship
    // =========================================================================
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path temp_dir =
            std::filesystem::temp_directory_path() / std::format("ooxpress_reg8_hl_{}", stamp);
        std::filesystem::create_directories(temp_dir);
        const std::filesystem::path target = temp_dir / "hyperlink.docx";

        {
            ooxpress::Document seed;
            seed.create_empty();
            ooxpress::Paragraph p = seed.add_paragraph("old link");
            TEST_CHECK(static_cast<bool>(seed.add_hyperlink(p, "old", "https://old.example/page")));
            TEST_CHECK(seed.save(target));
        }
        {
            ooxpress::Document doc;
            TEST_CHECK(doc.open(target)); // loads m_hyperlinks from the package
            bool found = false;
            for (const auto& hl : doc.hyperlinks()) {
                if (hl.url == "https://old.example/page") found = true;
            }
            TEST_CHECK(found);
            const auto paras = doc.paragraphs();
            TEST_CHECK(!paras.empty());
            if (!paras.empty()) TEST_CHECK(doc.remove_paragraph(paras[0]));

            HANDLE lock = CreateFileW(target.c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            TEST_CHECK(lock != INVALID_HANDLE_VALUE);
            if (lock != INVALID_HANDLE_VALUE) {
                TEST_CHECK(!doc.save(target));
                TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::TempFileRenameFailed);
                CloseHandle(lock);
            }
            // The purge applied by the failed save was rolled back together with m_hyperlinks,
            // so this successful save removes the stale relationship and the hyperlink entry
            TEST_CHECK(doc.save(target));
        }
        std::ifstream in(target, std::ios::binary);
        const std::string bytes_str((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::vector<std::uint8_t> bytes(bytes_str.begin(), bytes_str.end());
        const std::string rels = extract_part(bytes, "word/_rels/document.xml.rels");
        TEST_CHECK(!rels.empty());
        TEST_CHECK(rels.find("https://old.example/page") == std::string::npos);
        TEST_CHECK(rels.find("/hyperlink") == std::string::npos);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open(target));
        TEST_CHECK(reopened.hyperlinks().empty());
        std::error_code cleanup_ec;
        std::filesystem::remove(target, cleanup_ec);
        std::filesystem::remove(temp_dir, cleanup_ec);
    }

    // =========================================================================
    // lazy SaveSnapshot still rolls back TOC refresh mutations
    // =========================================================================
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path temp_dir =
            std::filesystem::temp_directory_path() / std::format("ooxpress_reg8_toc_{}", stamp);
        std::filesystem::create_directories(temp_dir);
        const std::filesystem::path target = temp_dir / "toc.docx";

        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph heading = doc.add_paragraph("Chapter One");
        heading.set_heading_level(1);
        doc.add_table_of_contents("Contents");
        const std::string before = doc.get_text();
        TEST_CHECK(before.find("Chapter One") != std::string::npos);
        TEST_CHECK(before.find("{{") == std::string::npos);
        // No refreshed TOC entry / generated bookmark before save
        TEST_CHECK(before.find("_Tocooxpress") == std::string::npos);

        HANDLE lock = CreateFileW(target.c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        TEST_CHECK(lock != INVALID_HANDLE_VALUE);
        if (lock != INVALID_HANDLE_VALUE) {
            TEST_CHECK(!doc.save(target));
            TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::TempFileRenameFailed);
            // The lazy DOM snapshot restored the TOC to its pre-save placeholder state
            TEST_CHECK(doc.get_text() == before);
            CloseHandle(lock);
        }
        // A successful save refreshes the TOC as usual
        TEST_CHECK(doc.save(target));
        TEST_CHECK(doc.get_text().find("Chapter One") != std::string::npos);
        TEST_CHECK(doc.get_text().find("The table of contents will be generated automatically") == std::string::npos);
        std::error_code cleanup_ec;
        std::filesystem::remove(target, cleanup_ec);
        std::filesystem::remove(temp_dir, cleanup_ec);
    }
#endif

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_8 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_8: %d failures\n", g_failures);
    return 1;
}
