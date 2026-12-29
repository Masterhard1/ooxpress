// Regression tests for mail merge, lists, table merges, image/chart handling, wrapper
// invalidation, ID counter saturation and related fixes.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
// the shim renames all miniz symbols to ooxpress_*
#include "ooxpress_miniz_prefix.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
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

// Absolute wall-clock thresholds are meaningful only in optimized non-instrumented builds:
// Debug and AddressSanitizer builds are an order of magnitude slower
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
constexpr double kTimingScale = 1.0;
#else
constexpr double kTimingScale = 20.0;
#endif

// Minimal valid 1x1 PNG in memory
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

std::string minimal_png_string() {
    return std::string(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
}

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"";

constexpr std::string_view kRelNs = "http://schemas.openxmlformats.org/package/2006/relationships";
constexpr std::string_view kHeaderRelType =
    "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header";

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

std::string minimal_document_xml(const std::string& body) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>{}</w:body></w:document>",
        kWordNs, body);
}

// [Content_Types].xml: mandatory entries for word/document.xml plus extra Default/Override
std::string content_types_xml(std::string_view extra = {}) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "{}</Types>",
        extra);
}

// ---- Manual DOCX build/extract helpers (miniz) ----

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

// Minimal raw STORE-only ZIP writer: unlike miniz, it accepts entry names rejected by the writer
// (for example a leading slash), which is needed to test how the library treats hostile archive names.
std::vector<std::uint8_t> build_stored_zip_raw(const std::vector<std::pair<std::string, std::string>>& entries) {
    auto crc32_bytes = [](const std::string& data) {
        std::uint32_t crc = 0xFFFFFFFFu;
        for (const unsigned char ch : data) {
            crc ^= ch;
            for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        return crc ^ 0xFFFFFFFFu;
    };
    auto push16 = [](std::vector<std::uint8_t>& v, std::uint16_t x) {
        v.push_back(static_cast<std::uint8_t>(x & 0xFF));
        v.push_back(static_cast<std::uint8_t>((x >> 8) & 0xFF));
    };
    auto push32 = [](std::vector<std::uint8_t>& v, std::uint32_t x) {
        for (int i = 0; i < 4; ++i) v.push_back(static_cast<std::uint8_t>((x >> (i * 8)) & 0xFF));
    };
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> central;
    for (const auto& [name, data] : entries) {
        const std::uint32_t crc = crc32_bytes(data);
        const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        push32(out, 0x04034b50u); push16(out, 20); push16(out, 0); push16(out, 0); push16(out, 0); push16(out, 0);
        push32(out, crc); push32(out, static_cast<std::uint32_t>(data.size())); push32(out, static_cast<std::uint32_t>(data.size()));
        push16(out, static_cast<std::uint16_t>(name.size())); push16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), data.begin(), data.end());

        push32(central, 0x02014b50u); push16(central, 20); push16(central, 20); push16(central, 0); push16(central, 0);
        push16(central, 0); push16(central, 0); push32(central, crc);
        push32(central, static_cast<std::uint32_t>(data.size())); push32(central, static_cast<std::uint32_t>(data.size()));
        push16(central, static_cast<std::uint16_t>(name.size())); push16(central, 0); push16(central, 0);
        push16(central, 0); push16(central, 0); push32(central, 0); push32(central, offset);
        central.insert(central.end(), name.begin(), name.end());
    }
    const std::uint32_t cd_offset = static_cast<std::uint32_t>(out.size());
    out.insert(out.end(), central.begin(), central.end());
    push32(out, 0x06054b50u); push16(out, 0); push16(out, 0);
    push16(out, static_cast<std::uint16_t>(entries.size())); push16(out, static_cast<std::uint16_t>(entries.size()));
    push32(out, static_cast<std::uint32_t>(central.size())); push32(out, cd_offset); push16(out, 0);
    return out;
}

// Extracts an OPC container part as a string (empty string = part missing or error)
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

// Direct parent of a body paragraph is <w:body> (inspection of the order of direct body children; save_to_memory is non-const)
pugi::xml_node body_of(const ooxpress::Paragraph& paragraph) {
    return static_cast<pugi::xml_node>(paragraph.raw_node()).parent();
}

std::vector<std::uint8_t> save_to_u8(ooxpress::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

// ZIP entry names in central directory order (with repeats if the archive contains duplicates)
std::vector<std::string> list_zip_entries(const std::vector<std::uint8_t>& docx) {
    std::vector<std::string> names;
    if (docx.empty()) return names;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return names;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    names.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, i, &st)) {
            names.emplace_back(st.m_filename);
        }
    }
    mz_zip_reader_end(&zip);
    return names;
}

std::size_t count_entry(const std::vector<std::string>& names, std::string_view name) {
    return static_cast<std::size_t>(std::count(names.begin(), names.end(), std::string(name)));
}

std::size_t count_duplicates(const std::vector<std::string>& names) {
    const std::set<std::string> unique(names.begin(), names.end());
    return names.size() - unique.size();
}

std::size_t count_parts_matching(const std::vector<std::string>& names, std::string_view needle) {
    return static_cast<std::size_t>(std::count_if(names.begin(), names.end(), [needle](const std::string& n) {
        return n.find(needle) != std::string::npos;
    }));
}

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    if (!xml.empty()) {
        doc.load_string(xml.c_str(), kParseFlags);
    }
    return doc;
}

// All XML and .rels parts of the archive parse with pugixml without errors
bool all_xml_parts_are_well_formed(const std::vector<std::uint8_t>& docx) {
    for (const std::string& name : list_zip_entries(docx)) {
        if (!name.ends_with(".xml") && !name.ends_with(".rels")) continue;
        const std::string xml = extract_part(docx, name.c_str());
        pugi::xml_document parsed;
        const pugi::xml_parse_result res = parsed.load_string(xml.c_str(), kParseFlags);
        if (!res) {
            std::fprintf(stderr, "[INFO] invalid XML part %s: %s\n", name.c_str(), res.description());
            return false;
        }
    }
    return true;
}

// The text contains a raw C0 byte not allowed in XML 1.0 (except \t, \n, \r), or a reference to it (&#11;, etc.)
bool has_invalid_xml_control_chars(const std::string& xml) {
    for (const char c : xml) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r') return true;
    }
    for (int code = 1; code <= 31; ++code) {
        if (code == 9 || code == 10 || code == 13) continue;
        if (xml.find(std::format("&#{};", code)) != std::string::npos) return true;
    }
    return false;
}

// Child sequence of <w:numbering>: A = w:abstractNum, N = w:num, C = w:numIdMacAtCleanup
std::string numbering_order(const std::vector<std::uint8_t>& docx) {
    pugi::xml_document numbering = parse_xml(extract_part(docx, "word/numbering.xml"));
    std::string order;
    for (pugi::xml_node c = numbering.child("w:numbering").first_child(); c; c = c.next_sibling()) {
        if (c.type() != pugi::node_element) continue;
        const std::string_view name = c.name();
        if (name == "w:abstractNum") order += 'A';
        else if (name == "w:num") order += 'N';
        else if (name == "w:numIdMacAtCleanup") order += 'C';
        else order += '?';
    }
    return order;
}

// Orphaned vertical merge continuation: <w:vMerge/> (Continue) with no vertically merged cell
// in the same logical column of the previous row
bool has_orphan_vmerge(const ooxpress::Table& table) {
    const std::size_t rows = table.row_count();
    const std::size_t cols = table.column_count();
    for (std::size_t r = 1; r < rows; ++r) {
        for (std::size_t c = 0; c < cols; ++c) {
            const ooxpress::TableCell cur = table.cell(r, c);
            if (!cur || cur.vertical_merge() != ooxpress::VerticalMergeType::Continue) continue;
            std::size_t start = c;
            while (start > 0 && table.cell(r, start - 1).raw_handle() == cur.raw_handle()) --start;
            const ooxpress::TableCell above = table.cell(r - 1, start);
            if (!above || above.vertical_merge() == ooxpress::VerticalMergeType::None) return true;
        }
    }
    return false;
}

bool table_has_no_vmerge(const ooxpress::Table& table) {
    for (std::size_t r = 0; r < table.row_count(); ++r) {
        for (std::size_t c = 0; c < table.column_count(); ++c) {
            const ooxpress::TableCell cell = table.cell(r, c);
            if (cell && cell.vertical_merge() != ooxpress::VerticalMergeType::None) return false;
        }
    }
    return true;
}

// ---- Fixture A5: numbering.xml with only a numbered definition and numIdMacAtCleanup at the end ----

std::vector<std::uint8_t> build_decimal_only_numbering_docx() {
    const std::string numbering =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:abstractNum w:abstractNumId=\"0\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"
        "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
        "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/></w:lvl></w:abstractNum>"
        "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"
        "<w:numIdMacAtCleanup w:val=\"99\"/>"
        "</w:numbering>";
    const std::string body =
        "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr>"
        "<w:r><w:t>numbered</w:t></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";
    const std::string doc_rels = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rIdNum\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" "
        "Target=\"numbering.xml\"/>"
        "</Relationships>",
        kRelNs);
    return build_docx({
        {"[Content_Types].xml",
         content_types_xml(
             "<Override PartName=\"/word/numbering.xml\" "
             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>")},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", minimal_document_xml(body)},
        {"word/_rels/document.xml.rels", doc_rels},
        {"word/numbering.xml", numbering},
    });
}

// ---- Fixtures A6: several relationships to one header/footer part ----

std::string header_with_image_xml() {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:hdr {}>"
        "<w:p><w:r><w:t>Common header</w:t></w:r></w:p>"
        "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"304800\" cy=\"304800\"/>"
        "<wp:docPr id=\"901\" name=\"hdr-img\"/>"
        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"901\" name=\"hdr-img\"/><pic:cNvPicPr/></pic:nvPicPr>"
        "<pic:blipFill><a:blip r:embed=\"rIdImg\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
        "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"304800\" cy=\"304800\"/></a:xfrm>"
        "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>"
        "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>"
        "</w:hdr>",
        kWordNs);
}

// Two sections; the default-type header references in them are first_ref and second_ref (empty string = no reference)
std::string two_sections_xml(const std::string& first_ref, const std::string& second_ref) {
    const auto reference = [](const std::string& rid) {
        return rid.empty()
            ? std::string{}
            : std::format("<w:headerReference w:type=\"default\" r:id=\"{}\"/>", rid);
    };
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>"
        "<w:p><w:pPr><w:sectPr>{}<w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:pPr></w:p>"
        "<w:p><w:r><w:t>second section body</w:t></w:r></w:p>"
        "<w:sectPr>{}<w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
        "</w:body></w:document>",
        kWordNs, reference(first_ref), reference(second_ref));
}

// A document with one part word/header1.xml (text + image via rIdImg), referenced by
// relationships first_ref and second_ref
std::vector<std::uint8_t> build_shared_header_docx(const std::string& first_ref, const std::string& second_ref) {
    std::string relationships;
    for (const std::string& rid : {first_ref, second_ref}) {
        if (rid.empty()) continue;
        relationships += std::format("<Relationship Id=\"{}\" Type=\"{}\" Target=\"header1.xml\"/>", rid, kHeaderRelType);
    }
    return build_docx({
        {"[Content_Types].xml",
         content_types_xml(
             "<Default Extension=\"png\" ContentType=\"image/png\"/>"
             "<Override PartName=\"/word/header1.xml\" "
             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>")},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", two_sections_xml(first_ref, second_ref)},
        {"word/_rels/document.xml.rels",
         std::format(
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"{}\">{}</Relationships>",
             kRelNs, relationships)},
        {"word/header1.xml", header_with_image_xml()},
        {"word/_rels/header1.xml.rels",
         std::format(
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"{}\">"
             "<Relationship Id=\"rIdImg\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
             "Target=\"media/image1.png\"/>"
             "</Relationships>",
             kRelNs)},
        {"word/media/image1.png", minimal_png_string()},
    });
}

// Number of Relationship elements in a .rels part; with a non-empty type_suffix, only relationships
// whose Type ends with this suffix are counted (e.g. "/header")
std::size_t count_relationships(const std::string& rels_xml, std::string_view type_suffix = {}) {
    pugi::xml_document rels = parse_xml(rels_xml);
    std::size_t n = 0;
    for (pugi::xml_node r = rels.child("Relationships").first_child(); r; r = r.next_sibling()) {
        if (std::strcmp(r.name(), "Relationship") != 0) continue;
        if (!type_suffix.empty() && !std::string_view(r.attribute("Type").as_string()).ends_with(type_suffix)) {
            continue;
        }
        ++n;
    }
    return n;
}

} // namespace

int main() {
    using ooxpress::ErrorCode;
    using ooxpress::VerticalMergeType;

    // =========================================================================
    // Document::add_paragraph — insertion before the trailing sectPr in O(1); sectPr cache
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.add_table(1, 1);
        doc.add_table_of_contents();
        auto p1 = doc.add_paragraph("first");
        auto p2 = doc.add_paragraph("second");

        // Paragraphs, tables, and the TOC are inserted before sectPr; it remains the last child of body
        pugi::xml_node body = body_of(p1);
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
        TEST_CHECK(std::strcmp(body.first_child().name(), "w:tbl") == 0);
        TEST_CHECK(doc.paragraphs().size() == 2);
        TEST_CHECK(doc.tables().size() == 1);
        TEST_CHECK(doc.section_count() == 1);
        TEST_CHECK(doc.sections().size() == 1);
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.last_section().is_portrait());
        TEST_CHECK(p2.text() == "second");

        // clear() preserves the trailing sectPr
        doc.clear();
        TEST_CHECK(doc.paragraphs().empty());
        TEST_CHECK(doc.tables().empty());
        TEST_CHECK(doc.section_count() == 1);
        TEST_CHECK(doc.add_paragraph("after clear").is_valid());

        // A section break does not break the cache: the trailing sectPr is still found
        doc.add_section_break();
        TEST_CHECK(doc.section_count() == 2);
        doc.set_landscape();
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.sections()[0].is_portrait());
        body = body_of(doc.paragraphs().back());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
    }
    // Linearity: before the fix, a linear search for sectPr on every insertion gave O(N^2)
    // (80 000 paragraphs with text — 121 s in Release). The threshold has a ~100x margin over the linear case
    {
        constexpr int kParagraphs = 80000;
        const auto t0 = std::chrono::steady_clock::now();
        ooxpress::Document big;
        for (int i = 0; i < kParagraphs; ++i) {
            big.add_paragraph(std::format("Paragraph {}", i), {.bold = (i % 2 == 0)});
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        TEST_CHECK(big.paragraphs().size() == std::size_t{80000});
        TEST_CHECK(big.section_count() == 1);
        TEST_CHECK(ms < 10000.0 * kTimingScale);
        std::printf("[INFO] A1: %d text paragraphs added in %.1f ms\n", kParagraphs, ms);
    }
    // Cache invalidation: a sectPr node handle can be passed to remove_paragraph / remove_table
    // (a Paragraph/Table wrapper around an arbitrary node); without resetting the cache the next insertion
    // would access a destroyed node
    {
        ooxpress::Document doc;
        doc.add_paragraph("a");
        ooxpress::Section last = doc.last_section();
        ooxpress::Paragraph sect_as_paragraph(last.raw_handle(), doc.self_anchor());
        TEST_CHECK(doc.remove_paragraph(sect_as_paragraph));
        TEST_CHECK(doc.section_count() == 0);

        auto p = doc.add_paragraph("after removal");
        TEST_CHECK(p.is_valid());
        TEST_CHECK(doc.paragraphs().size() == 2);
        TEST_CHECK(doc.section_count() == 0);

        // last_section() (non-const) restores the trailing sectPr to the end of body
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(p);
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == 2);
        TEST_CHECK(reopened.section_count() == 1);
    }
    {
        ooxpress::Document doc;
        doc.add_paragraph("a");
        ooxpress::Table sect_as_table(doc.last_section().raw_handle(), &doc);
        TEST_CHECK(doc.remove_table(sect_as_table));
        doc.add_table(1, 1);
        TEST_CHECK(doc.section_count() == 0);
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(doc.paragraphs().front());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
    }
    // An opened document without a trailing sectPr: "absence" is cached, insertion goes at the end
    {
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>no sectPr</w:t></w:r></w:p>")},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.section_count() == 0);
        TEST_CHECK(doc.sections().empty());

        for (int i = 0; i < 4000; ++i) {
            doc.add_paragraph();
        }
        TEST_CHECK(doc.paragraphs().size() == std::size_t{4001});
        TEST_CHECK(doc.section_count() == 0);

        ooxpress::Section section = doc.last_section();
        TEST_CHECK(section.is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(doc.paragraphs().back());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);

        section.set_page_orientation(ooxpress::PageOrientation::Landscape);
        TEST_CHECK(doc.is_landscape());
        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.section_count() == 1);
        TEST_CHECK(reopened.is_landscape());
    }
    // After open() the cache points to the sectPr of the new DOM
    {
        std::vector<std::uint8_t> out;
        {
            ooxpress::Document doc;
            doc.set_landscape();
            doc.add_paragraph("landscape source");
            out = save_to_u8(doc);
        }
        ooxpress::Document doc;
        doc.set_portrait();
        doc.add_paragraph("portrait draft");
        TEST_CHECK(doc.is_portrait());
        TEST_CHECK(doc.open_from_memory(out));
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.paragraphs().size() == 1);
        doc.add_paragraph("added after open");
        pugi::xml_node body = body_of(doc.paragraphs().front());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
        doc.set_portrait();
        std::vector<std::uint8_t> out2 = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out2));
        TEST_CHECK(reopened.is_portrait());
    }

    // =========================================================================
    // C0 control characters and an embedded NUL in text
    // =========================================================================
    {
        ooxpress::Document doc;
        auto p = doc.add_paragraph();

        // C0 characters invalid for XML 1.0 are removed; \t and \n are kept as <w:tab/> and <w:br/>, \r is dropped
        auto run_vt = p.add_run("A\x0B B\x1F");
        TEST_CHECK(run_vt.text() == "A B");
        auto run_all = p.add_run(
            "x\ty\nz\r\nq\x01\x02\x03\x04\x05\x06\x07\x08\x0C\x0E\x0F"
            "\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1A\x1B\x1C\x1D\x1E\x1F");
        TEST_CHECK(run_all.text() == "x\ty\nz\nq");
        // 0x7F (DEL) and multi-byte UTF-8 are allowed in XML 1.0 and are preserved
        auto run_del = p.add_run("del\x7F! \xD0\xB0\xF0\x9F\x8E\x89");
        TEST_CHECK(run_del.text() == "del\x7F! \xD0\xB0\xF0\x9F\x8E\x89");

        // set_text replaces content with the same normalization (literals are separated: otherwise \x0Bb
        // is parsed as the hexadecimal escape sequence 0x0BB)
        auto run_set = p.add_run("old");
        run_set.set_text("a\x0B" "b\tc\nd");
        TEST_CHECK(run_set.text() == "ab\tc\nd");

        // Level 2 (package serialization): C0 in metadata also does not reach the file
        ooxpress::DocProperties props;
        props.title = std::string("Title\x0B with \x1F control");
        props.author = std::string("Author\x01\x02");
        doc.set_properties(props);
        auto header = doc.header();
        header.add_paragraph(std::string("header \x0B\x1F"));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string document_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(!document_xml.empty());
        TEST_CHECK(!has_invalid_xml_control_chars(document_xml));
        TEST_CHECK(document_xml.find("&#11;") == std::string::npos);
        TEST_CHECK(document_xml.find("&#31;") == std::string::npos);
        TEST_CHECK(document_xml.find("<w:br/>") != std::string::npos);
        TEST_CHECK(document_xml.find("<w:tab/>") != std::string::npos);
        TEST_CHECK(!has_invalid_xml_control_chars(extract_part(out, "docProps/core.xml")));
        TEST_CHECK(!has_invalid_xml_control_chars(extract_part(out, "docProps/app.xml")));
        // ooxpress creates the header as word/header{uid}.xml
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_parts_matching(names, "word/header") == 1);
        for (const std::string& name : names) {
            if (name.find("word/header") == std::string::npos) continue;
            const std::string header_xml = extract_part(out, name.c_str());
            TEST_CHECK(!has_invalid_xml_control_chars(header_xml));
            TEST_CHECK(header_xml.find("header ") != std::string::npos);
        }
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == 1);
        TEST_CHECK(reopened.paragraphs()[0].runs().size() == 4);
        TEST_CHECK(reopened.paragraphs()[0].runs()[0].text() == "A B");
        TEST_CHECK(reopened.properties().title == "Title with  control");
        TEST_CHECK(reopened.properties().author == "Author");
    }
    // Embedded NUL: ErrorCode::InvalidArgument instead of silently truncating to "BEFORE"
    {
        const std::string with_nul = std::string("BEFORE") + '\0' + std::string("AFTER");

        ooxpress::Document doc;
        auto p = doc.add_paragraph();
        auto run = p.add_run("previous text");
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
        run.set_text(with_nul);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(run.text() == "previous text");

        ooxpress::Document doc_add;
        auto p_add = doc_add.add_paragraph();
        auto bad_run = p_add.add_run(with_nul);
        TEST_CHECK(!bad_run.is_valid());
        TEST_CHECK(doc_add.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p_add.runs().empty());

        // Paragraph::set_text and TableCell::set_text reject the call without emptying the content
        ooxpress::Document doc_sets;
        auto p_set = doc_sets.add_paragraph("do not touch");
        p_set.set_text(with_nul);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p_set.text() == "do not touch");

        auto tbl = doc_sets.add_table(1, 1);
        tbl.cell(0, 0).set_text("cell");
        tbl.cell(0, 0).set_text(with_nul);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(tbl.cell(0, 0).text() == "cell\n");

        // Paragraph factories (Document / TableCell) reject the call entirely: no paragraph is created
        auto p_empty = doc_sets.add_paragraph(with_nul);
        TEST_CHECK(!p_empty.is_valid());
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(doc_sets.paragraphs().size() == 1);
        TEST_CHECK(tbl.cell(0, 0).add_paragraph(with_nul).text().empty());
        TEST_CHECK(tbl.cell(0, 0).paragraphs().size() == 1);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);

        std::vector<std::uint8_t> out = save_to_u8(doc_sets);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs()[0].text() == "do not touch");
        TEST_CHECK(reopened.tables()[0].cell(0, 0).text() == "cell\n");
    }
    // A replacement value with an embedded NUL is not written (Mail Merge)
    {
        ooxpress::Document doc;
        auto p = doc.add_paragraph("Hello, {{name}}!");
        const std::string nul_value = std::string("Ivan") + '\0' + std::string("ov");
        TEST_CHECK(nul_value.size() == std::size_t{7});
        const std::size_t replaced = p.replace_text("{{name}}", nul_value);
        TEST_CHECK(replaced == 0);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p.text() == "Hello, {{name}}!");

        // Other pairs are replaced even if one of them is invalid
        ooxpress::Document doc2;
        auto p2 = doc2.add_paragraph("{{a}} and {{b}}");
        const std::pair<std::string_view, std::string_view> pairs[] = {
            {"{{a}}", std::string_view("A\0A", 3)},
            {"{{b}}", "B"},
        };
        TEST_CHECK(p2.replace_all(pairs) == 1);
        TEST_CHECK(doc2.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p2.text() == "{{a}} and B");
    }
    // escape_xml (chart data is assembled into XML manually, bypassing DOM serialization)
    {
        ooxpress::Document doc;
        ooxpress::ChartData chart;
        chart.title = std::string("Chart title\x0B & < co>\x1F");
        chart.categories = {std::string("A\x01"), std::string("B\x1F&"), "C"};
        ooxpress::ChartSeries series;
        series.name = std::string("Series\x11");
        series.values = {1.0, 2.0, 3.0};
        chart.series.push_back(series);
        TEST_CHECK(doc.add_chart(chart, ooxpress::Alignment::Center).is_valid());

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_parts_matching(names, "charts/chart") == 1);
        TEST_CHECK(count_duplicates(names) == 0);
        for (const std::string& name : names) {
            if (name.find("charts/chart") == std::string::npos) continue;
            const std::string xml = extract_part(out, name.c_str());
            TEST_CHECK(!has_invalid_xml_control_chars(xml));
            TEST_CHECK(xml.find("Chart title &amp; &lt; co&gt;") != std::string::npos);
            TEST_CHECK(xml.find("B&amp;") != std::string::npos);
        }
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.charts().size() == 1);
        TEST_CHECK(reopened.extract_chart_data(reopened.charts()[0].relationship_id).title ==
                   "Chart title & < co>");
    }

    // =========================================================================
    // merge_cells_horizontal does not leave orphaned vMerge Continue cells
    // =========================================================================
    {
        // Vertical merge of column 1 in rows 0..2; in row 1 both cells are merged horizontally
        ooxpress::Document doc;
        auto t = doc.add_table(3, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);

        TEST_CHECK(t.merge_cells_horizontal(1, 0, 2));
        TEST_CHECK(t.rows()[1].cells().size() == 1);
        TEST_CHECK(t.rows()[1].cells()[0].grid_span() == 2);
        TEST_CHECK(t.cell(0, 1).vertical_merge() == VerticalMergeType::Restart);
        // The cell below the removed Continue gets its own merge start
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(t));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(all_xml_parts_are_well_formed(out));
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const ooxpress::Table rt = reopened.tables()[0];
        TEST_CHECK(rt.rows()[1].cells().size() == 1);
        TEST_CHECK(rt.rows()[1].cells()[0].grid_span() == 2);
        TEST_CHECK(rt.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(rt));
    }
    // A chain of several Continue cells below the removed one: only the first gets a start
    {
        ooxpress::Document doc;
        auto t = doc.add_table(4, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        for (std::size_t r = 1; r < 4; ++r) {
            t.cell(r, 1).set_vertical_merge(VerticalMergeType::Continue);
        }
        TEST_CHECK(t.merge_cells_horizontal(1, 0, 2));
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(3, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t));

        // There is no continuation below the removed Continue — nothing to change
        ooxpress::Document doc2;
        auto t2 = doc2.add_table(3, 2);
        t2.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t2.merge_cells_horizontal(2, 0, 2));
        TEST_CHECK(t2.cell(1, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t2));
    }
    // Removing Restart (previous behavior preserved) and rejection of an invalid range
    {
        ooxpress::Document doc;
        auto t = doc.add_table(3, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t.merge_cells_horizontal(0, 0, 2));
        TEST_CHECK(t.rows()[0].cells().size() == 1);
        TEST_CHECK(t.cell(1, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t));

        ooxpress::Document doc2;
        auto t2 = doc2.add_table(2, 2);
        TEST_CHECK(!t2.merge_cells_horizontal(1, 1, 2));
        TEST_CHECK(doc2.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(t2.rows()[1].cells().size() == 2);
    }

    // =========================================================================
    // merge_cells_vertical(..., SIZE_MAX) returns false instead of throwing
    // =========================================================================
    {
        const std::size_t max_size = std::numeric_limits<std::size_t>::max();

        ooxpress::Document doc;
        auto t = doc.add_table(4, 4);

        bool threw = false;
        bool ok = true;
        try {
            ok = t.merge_cells_vertical(0, 0, max_size);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(table_has_no_vmerge(t));

        threw = false;
        try {
            ok = t.merge_cells_vertical(0, max_size, 2);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidTableCoordinates);

        threw = false;
        try {
            ok = t.merge_range(0, 0, max_size, max_size);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(table_has_no_vmerge(t));

        // count exceeds the row count but without overflow — the same rejection
        TEST_CHECK(!t.merge_cells_vertical(0, 0, t.row_count() + 1));
        TEST_CHECK(table_has_no_vmerge(t));

        // Valid ranges still work, including over all table rows
        TEST_CHECK(t.merge_cells_vertical(1, 1, 3));
        TEST_CHECK(t.cell(1, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(3, 1).vertical_merge() == VerticalMergeType::Continue);
        auto t2 = doc.add_table(3, 1);
        TEST_CHECK(t2.merge_cells_vertical(0, 0, t2.row_count()));
        TEST_CHECK(t2.cell(2, 0).vertical_merge() == VerticalMergeType::Continue);
    }

    // =========================================================================
    // abstractNum / num ordering in numbering.xml (CT_Numbering)
    // =========================================================================
    // numbering.xml of the opened document has no definition of the required type: the new definition
    // is inserted before the first w:num, and the new w:num — before the closing numIdMacAtCleanup
    {
        const std::vector<std::uint8_t> archive = build_decimal_only_numbering_docx();
        TEST_CHECK(numbering_order(archive) == "ANC");

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.list_numid_is_numbered(1));
        auto bulleted = doc.add_paragraph("bulleted");
        bulleted.set_list(ooxpress::ListType::Bulleted);
        const int bullet_numid =
            bulleted.raw_node().child("w:pPr").child("w:numPr").child("w:numId").attribute("w:val").as_int(0);
        TEST_CHECK(bullet_numid > 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(numbering_order(out) == "AANNC");
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.list_numid_is_numbered(1));
        TEST_CHECK(!reopened.list_numid_is_numbered(bullet_numid));
        TEST_CHECK(reopened.paragraphs().size() == 2);
        TEST_CHECK(reopened.paragraphs()[0].list_type() == ooxpress::ListType::Numbered);
        TEST_CHECK(reopened.paragraphs()[1].list_type() == ooxpress::ListType::Bulleted);
    }
    // Scenario: bulleted -> save -> open -> numbered. Both types are already defined
    // in the default numbering.xml, the element order is not violated
    {
        std::vector<std::uint8_t> first;
        {
            ooxpress::Document doc;
            doc.add_paragraph("bullets").set_list(ooxpress::ListType::Bulleted);
            first = save_to_u8(doc);
        }
        TEST_CHECK(!first.empty());
        TEST_CHECK(numbering_order(first) == "AANN");

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(first));
        doc.add_paragraph("numbers").set_list(ooxpress::ListType::Numbered);
        doc.add_paragraph("more bullets").set_list(ooxpress::ListType::Bulleted);
        std::vector<std::uint8_t> second = save_to_u8(doc);
        TEST_CHECK(!second.empty());
        TEST_CHECK(numbering_order(second) == "AANN");

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(second));
        TEST_CHECK(reopened.paragraphs().size() == 3);
        TEST_CHECK(reopened.paragraphs()[0].list_type() == ooxpress::ListType::Bulleted);
        TEST_CHECK(reopened.paragraphs()[1].list_type() == ooxpress::ListType::Numbered);
        TEST_CHECK(reopened.paragraphs()[2].list_type() == ooxpress::ListType::Bulleted);
    }

    // =========================================================================
    // several relationships to one header/footer part — no duplicate ZIP entries
    // =========================================================================
    {
        const std::vector<std::uint8_t> archive = build_shared_header_docx("rId4", "rId5");
        TEST_CHECK(!archive.empty());
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.sections().size() == 2);
        TEST_CHECK(doc.sections()[0].has_header());
        TEST_CHECK(doc.sections()[1].has_header());

        // Both relationships point to one part: an edit through the second relationship is visible in the shared DOM
        ooxpress::Header via_rid4 = doc.sections()[0].header();
        ooxpress::Header via_rid5 = doc.sections()[1].header();
        TEST_CHECK(via_rid4.is_valid() && via_rid5.is_valid());
        TEST_CHECK(via_rid4.raw_handle() == via_rid5.raw_handle());
        via_rid5.add_paragraph("Edited via rId5");
        TEST_CHECK(via_rid4.text().find("Edited via rId5") != std::string::npos);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_duplicates(names) == 0);
        TEST_CHECK(count_entry(names, "word/header1.xml") == 1);
        TEST_CHECK(count_entry(names, "word/_rels/header1.xml.rels") == 1);
        TEST_CHECK(count_entry(names, "word/media/image1.png") == 1);
        const std::string header_xml = extract_part(out, "word/header1.xml");
        TEST_CHECK(header_xml.find("Common header") != std::string::npos);
        TEST_CHECK(header_xml.find("Edited via rId5") != std::string::npos);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/document.xml.rels"), "/header") == 2);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/header1.xml.rels")) == 1);
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.sections().size() == 2);
        TEST_CHECK(reopened.header().text().find("Edited via rId5") != std::string::npos);
        TEST_CHECK(!reopened.extract_image_data("rIdImg").empty());
        std::vector<std::uint8_t> again = save_to_u8(reopened);
        TEST_CHECK(count_duplicates(list_zip_entries(again)) == 0);
    }
    // The relationship of the first record is removed from the section: the part's accumulated relationships (a new header image)
    // are transferred to the surviving record with the shared DOM, otherwise the part's rels are lost on save
    {
        const std::vector<std::uint8_t> archive = build_shared_header_docx("rId4", "rId5");
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.sections()[0].remove_header());
        TEST_CHECK(!doc.sections()[0].has_header());
        TEST_CHECK(doc.sections()[1].has_header());

        ooxpress::Header header = doc.sections()[1].header();
        std::vector<ooxpress::Paragraph> paragraphs = header.paragraphs();
        TEST_CHECK(!paragraphs.empty());
        TEST_CHECK(doc.add_image_from_memory(paragraphs.front(), kMinimalPng, sizeof(kMinimalPng), "png", 16.0, 16.0));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_duplicates(names) == 0);
        TEST_CHECK(count_entry(names, "word/header1.xml") == 1);
        TEST_CHECK(count_parts_matching(names, "word/media/") == 2);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/document.xml.rels"), "/header") == 1);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/header1.xml.rels")) == 2);
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(!reopened.sections()[0].has_header());
        TEST_CHECK(reopened.sections()[1].has_header());
        TEST_CHECK(!reopened.extract_image_data("rIdImg").empty());
    }

    // =========================================================================
    // the metadata structure is named DocProperties (conflict with the windows.h macro);
    // the conflict check itself with windows.h included is in test_windows_header
    // =========================================================================
    {
        static_assert(std::is_same_v<decltype(std::declval<const ooxpress::Document&>().properties()),
                                       const ooxpress::DocProperties&>);
        ooxpress::Document doc;
        ooxpress::DocProperties props;
        props.title = "DocProperties by name";
        props.author = "Author";
        props.revision = 7;
        doc.set_properties(props);
        TEST_CHECK(doc.properties().title == "DocProperties by name");
        TEST_CHECK(doc.properties().revision == 7);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.properties().title == "DocProperties by name");
        TEST_CHECK(reopened.properties().author == "Author");
    }

    // =========================================================================
    // own output with a high compression ratio reopens with default limits
    // =========================================================================
    {
        for (const std::size_t repeat : {std::size_t{100000}, std::size_t{1000000}}) {
            ooxpress::Document doc;
            const std::string payload(repeat, '&');
            doc.add_paragraph(payload);
            std::vector<std::uint8_t> out = save_to_u8(doc);
            TEST_CHECK(!out.empty());

            ooxpress::Document reopened;
            TEST_CHECK(reopened.open_from_memory(out));
            TEST_CHECK(reopened.paragraphs().size() == 1);
            TEST_CHECK(reopened.paragraphs()[0].runs().size() == 1);
            TEST_CHECK(reopened.paragraphs()[0].runs()[0].text() == payload);

            // Re-saving and reopening (re-saving) also pass
            std::vector<std::uint8_t> again = save_to_u8(reopened);
            ooxpress::Document once_more;
            TEST_CHECK(once_more.open_from_memory(again));
        }
    }

    // =========================================================================
    // filling a large table and remove_row without quadratic behavior; vMerge correctness
    // =========================================================================
    {
        // 36 000 cells: used to take 717 ms in Release (quadratic column lookup on every cell(r,c))
        ooxpress::Document doc;
        auto t = doc.add_table(600, 60);
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t r = 0; r < 600; ++r) {
            for (std::size_t c = 0; c < 60; ++c) {
                t.cell(r, c).set_text(std::format("R{}C{}", r, c));
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("[INFO] B2: 36000 cells filled in %.1f ms\n", ms);
        TEST_CHECK(ms < 8000.0 * kTimingScale);
        TEST_CHECK(t.cell(599, 59).text() == "R599C59\n");

        // remove_row with intersecting vertical merges: no orphans remain.
        // col0: Restart, Continue, Continue; col2: Restart, Continue (chains valid before removal)
        auto t2 = doc.add_table(3, 3);
        t2.cell(0, 0).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 0).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(2, 0).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(0, 2).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 2).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t2));
        TEST_CHECK(t2.remove_row(0));
        TEST_CHECK(t2.cell(0, 0).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t2.cell(1, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(t2.cell(0, 2).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t2.cell(2, 2).vertical_merge() == VerticalMergeType::None);
        TEST_CHECK(!has_orphan_vmerge(t2));

        // A case found by invariant fuzzing: the removed row is a BRIDGE (Continue) of a chain.
        // row 2: Restart(col1); row 3: Continue(span 1..5); row 4: Continue(col4).
        // Removing row 3 removes the continuation bridge of col4: it gets its own Restart.
        auto t3 = doc.add_table(5, 6);
        t3.cell(2, 1).set_vertical_merge(VerticalMergeType::Restart);
        {
            ooxpress::TableCell bridge = t3.cell(3, 1);
            bridge.set_grid_span(5);
            bridge.set_vertical_merge(VerticalMergeType::Continue);
        }
        t3.cell(4, 4).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t3));

        TEST_CHECK(t3.remove_row(3));
        TEST_CHECK(t3.row_count() == 4);
        TEST_CHECK(t3.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        // The bridge is removed: the continuation of col4 closes onto a row above without vMerge -> its own start
        TEST_CHECK(t3.cell(3, 4).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(t3));

        // An active bridge keeps Continue: removing the middle Continue does not break the chain
        auto t4 = doc.add_table(4, 1);
        t4.cell(0, 0).set_vertical_merge(VerticalMergeType::Restart);
        t4.cell(1, 0).set_vertical_merge(VerticalMergeType::Continue);
        t4.cell(2, 0).set_vertical_merge(VerticalMergeType::Continue);
        t4.cell(3, 0).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t4.remove_row(1));
        TEST_CHECK(t4.cell(0, 0).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t4.cell(1, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(t4.cell(2, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t4));
    }

    // =========================================================================
    // orientation by w>h when the w:orient attribute is absent
    // =========================================================================
    {
        const auto landscape_without_orient = minimal_document_xml(
            "<w:p><w:r><w:t>landscape page without w:orient</w:t></w:r></w:p>"
            "<w:sectPr><w:pgSz w:w=\"16838\" w:h=\"11906\"/></w:sectPr>");
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", landscape_without_orient},
        });

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.page_size().width_pt > doc.page_size().height_pt);
        TEST_CHECK(doc.sections()[0].is_landscape());

        // set_portrait() corrects the geometry instead of corrupting w/h
        doc.set_portrait();
        TEST_CHECK(doc.is_portrait());
        TEST_CHECK(doc.page_size().width_pt < doc.page_size().height_pt);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.is_portrait());
        TEST_CHECK(reopened.page_size().width_pt < reopened.page_size().height_pt);

        // An explicit w:orient="portrait" with w>h (a quirk of a foreign file) takes priority over the aspect ratio
        const std::vector<std::uint8_t> odd = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p/><w:sectPr><w:pgSz w:w=\"16838\" w:h=\"11906\" w:orient=\"portrait\"/></w:sectPr>")},
        });
        ooxpress::Document odd_doc;
        TEST_CHECK(odd_doc.open_from_memory(odd));
        TEST_CHECK(odd_doc.is_portrait());
        odd_doc.set_landscape();
        TEST_CHECK(odd_doc.is_landscape());
        TEST_CHECK(odd_doc.page_size().width_pt > odd_doc.page_size().height_pt);
    }

    // =========================================================================
    // insert_row creates a missing <w:tblGrid>
    // =========================================================================
    {
        const std::string table_without_grid =
            "<w:tbl>"
            "<w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/></w:tblPr>"
            "<w:tr><w:tc><w:p/></w:tc><w:tc><w:p/></w:tc><w:tc><w:p/></w:tc></w:tr>"
            "</w:tbl>"
            "<w:p/><w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(table_without_grid)},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.tables().size() == 1);
        ooxpress::Table t = doc.tables()[0];
        TEST_CHECK(t.column_widths().empty()); // there was no grid

        TEST_CHECK(t.insert_row(1).is_valid());
        TEST_CHECK(t.column_widths().size() == 3);
        TEST_CHECK(t.row_count() == 2);
        TEST_CHECK(t.column_count() == 3);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.tables()[0].row_count() == 2);
        TEST_CHECK(reopened.tables()[0].column_widths().size() == 3);
    }

    // =========================================================================
    // the footnote/comment contract is documented; a footnote on a cell paragraph
    // works and is cleaned up by purge_unused_resources after removing the table (fix #5 of the first round)
    // =========================================================================
    {
        ooxpress::Document doc;
        auto tbl = doc.add_table(2, 2);
        auto cell_para = tbl.cell(1, 1).add_paragraph("paragraph inside a cell");
        TEST_CHECK(cell_para.is_valid());

        const int fn_id = doc.add_footnote(cell_para, "footnote in cell");
        TEST_CHECK(fn_id > 0);
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
        TEST_CHECK(doc.footnotes().size() == 1);
        TEST_CHECK(doc.footnotes()[0].id == fn_id);
        TEST_CHECK(doc.footnotes()[0].text == "footnote in cell");

        const int en_id = doc.add_endnote(cell_para, "endnote in cell");
        TEST_CHECK(en_id > 0);
        TEST_CHECK(doc.endnotes().size() == 1);

        const int cm_id = doc.add_comment(cell_para, "comment in cell", "Rev");
        TEST_CHECK(cm_id > 0);
        TEST_CHECK(doc.comments().size() == 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.footnotes().size() == 1);
        TEST_CHECK(reopened.footnotes()[0].text == "footnote in cell");
        TEST_CHECK(reopened.endnotes().size() == 1);
        TEST_CHECK(reopened.comments().size() == 1);

        // Cross-check with fix #5 of the first round: removing the table removes the references,
        // save() (purge_unused_resources) removes orphaned footnotes/endnotes/comments
        TEST_CHECK(doc.remove_table(tbl));
        TEST_CHECK(doc.tables().empty());
        std::vector<std::uint8_t> purged = save_to_u8(doc);
        TEST_CHECK(!purged.empty());
        TEST_CHECK(doc.footnotes().empty());
        TEST_CHECK(doc.endnotes().empty());
        TEST_CHECK(doc.comments().empty());
        ooxpress::Document repened2;
        TEST_CHECK(repened2.open_from_memory(purged));
        TEST_CHECK(repened2.footnotes().empty());
        TEST_CHECK(repened2.endnotes().empty());
        TEST_CHECK(repened2.comments().empty());
    }

    // =========================================================================
    // remove_row of the only row leaves one empty row (documented)
    // =========================================================================
    {
        ooxpress::Document doc;
        auto t = doc.add_table(1, 2);
        t.cell(0, 0).set_text("A");
        t.cell(0, 1).set_text("B");
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.row_count() == 1);
        TEST_CHECK(t.rows()[0].cells().size() == 2);
        TEST_CHECK(t.cell(0, 0).text() == "\n"); // empty cell: the text() contract appends '\n'
        // Repeated removals do not break the table and do not yield row_count == 0
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.row_count() == 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.tables()[0].row_count() == 1);
    }

    // =========================================================================
    // charts()/extract_chart_data() without re-parsing — data survives a roundtrip
    // =========================================================================
    {
        ooxpress::Document doc;
        ooxpress::ChartData chart;
        chart.title = "Quarterly metrics";
        chart.type = ooxpress::ChartType::Line;
        chart.categories = {"Q1", "Q2", "Q3", "Q4"};
        ooxpress::ChartSeries s1;
        s1.name = "Revenue";
        s1.values = {10.5, 20.0, 30.25, 40.0};
        ooxpress::ChartSeries s2;
        s2.name = "Costs";
        s2.values = {5.0, 8.0, 12.0, 15.0};
        chart.series = {s1, s2};
        chart.width_px = 640.0;
        chart.height_px = 360.0;
        TEST_CHECK(doc.add_chart(chart, ooxpress::Alignment::Center).is_valid());

        // First call: data from the cache created by add_chart
        const std::vector<ooxpress::ChartInfo> infos = doc.charts();
        TEST_CHECK(infos.size() == 1);
        TEST_CHECK(infos[0].title == "Quarterly metrics");
        TEST_CHECK(infos[0].type == ooxpress::ChartType::Line);
        TEST_CHECK(infos[0].archive_path.starts_with("word/charts/chart"));
        TEST_CHECK(infos[0].archive_path.ends_with(".xml"));
        const std::string expected_chart_path = infos[0].archive_path;

        const ooxpress::ChartData cd = doc.extract_chart_data(infos[0].relationship_id);
        TEST_CHECK(cd.title == "Quarterly metrics");
        TEST_CHECK(cd.type == ooxpress::ChartType::Line);
        TEST_CHECK(cd.categories.size() == 4);
        TEST_CHECK(cd.series.size() == 2);
        TEST_CHECK(cd.series[0].name == "Revenue");
        TEST_CHECK(cd.series[0].values.size() == 4);
        TEST_CHECK(std::abs(cd.series[0].values[2] - 30.25) < 1e-9);
        TEST_CHECK(std::abs(cd.width_px - 640.0) < 1e-9);

        // Roundtrip: after open() the data is parsed once from the saved XML
        std::vector<std::uint8_t> out = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const std::vector<ooxpress::ChartInfo> rinfo = reopened.charts();
        TEST_CHECK(rinfo.size() == 1);
        TEST_CHECK(rinfo[0].title == "Quarterly metrics");
        TEST_CHECK(rinfo[0].type == ooxpress::ChartType::Line);
        TEST_CHECK(rinfo[0].archive_path == expected_chart_path);
        const ooxpress::ChartData rcd = reopened.extract_chart_data(rinfo[0].relationship_id);
        TEST_CHECK(rcd.categories.size() == 4);
        TEST_CHECK(rcd.series.size() == 2);
        TEST_CHECK(rcd.series[1].name == "Costs");
        TEST_CHECK(rcd.series[1].values.size() == 4);
        TEST_CHECK(std::abs(rcd.series[1].values[3] - 15.0) < 1e-9);
        TEST_CHECK(std::abs(rcd.height_px - 360.0) < 1e-9);
        // Lookup by archive_path and target also works
        TEST_CHECK(reopened.extract_chart_data(expected_chart_path).title == "Quarterly metrics");
        TEST_CHECK(reopened.extract_chart_data("no such chart").title.empty());
    }

    // =========================================================================
    // Cross-check of rounds: A1 (sectPr cache) does not break fix #3 of the first round
    // (TOC with <w:updateFields/>), and fix #9 of the first round (TOC rebuild on save)
    // works on top of many paragraph insertions with a cached sectPr
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.add_table_of_contents();
        for (int i = 1; i <= 5; ++i) {
            auto h = doc.add_paragraph(std::format("Heading {}", i));
            h.set_heading_level((i % 3) + 1);
        }
        auto tail = doc.add_paragraph("plain text");
        TEST_CHECK(doc.update_fields_on_open());

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.update_fields_on_open());
        const std::string document_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(document_xml.find("PAGEREF") != std::string::npos);
        TEST_CHECK(document_xml.find("TOC \\o") != std::string::npos);
        TEST_CHECK(!reopened.bookmarks().empty());
        TEST_CHECK(tail.is_valid());
    }

    // =========================================================================
    // ID counter saturation on hostile input, m_known_rels cleanup in purge,
    // w:char sanitization at <w:sym>, column width at cols >= 26
    // =========================================================================
    {
        // w:id = INT_MAX does not overflow bookmark counters (UB on +1) and does not cause sticking/duplicates
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:bookmarkStart w:id=\"2147483647\" w:name=\"_GoBack\"/>"
                "<w:bookmarkEnd w:id=\"2147483647\"/><w:r><w:t>x</w:t></w:r></w:p>"
                "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>")},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const int bm1 = doc.next_bookmark_id();
        const int bm2 = doc.next_bookmark_id();
        // repeated calls return unique positive IDs and do not duplicate INT_MAX
        TEST_CHECK(bm1 > 0 && bm2 > 0);
        TEST_CHECK(bm1 != std::numeric_limits<int>::max());
        TEST_CHECK(bm2 != std::numeric_limits<int>::max());
        TEST_CHECK(bm1 != bm2);
        TEST_CHECK(doc.add_bookmark(doc.paragraphs().front(), "after saturation") > 0);
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
    }
    {
        // purge_unused_resources cleans m_known_rels: after removing a paragraph with an image
        // and save(), the relationship is no longer resolved via extract_image_data
        ooxpress::Document doc;
        doc.add_paragraph("heading");
        auto p = doc.add_paragraph("with an image");
        TEST_CHECK(doc.add_image_from_memory(p, kMinimalPng, sizeof(kMinimalPng), "png", 16.0, 16.0));
        const std::vector<ooxpress::ImageInfo> imgs = p.images();
        TEST_CHECK(imgs.size() == 1);
        TEST_CHECK(doc.extract_image_data(imgs[0].relationship_id).size() == sizeof(kMinimalPng));

        TEST_CHECK(doc.remove_paragraph(p));
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(doc.extract_image_data(imgs[0].relationship_id).empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.extract_image_data(imgs[0].relationship_id).empty());
    }
    {
        // set_symbol: non-hex characters are dropped, case is normalized,
        // length is limited to 4 digits; "#F0FC" stays "F0FC"
        ooxpress::Document doc;
        auto p = doc.add_paragraph();
        p.add_symbol("Wingdings", "#F0FC");
        p.add_symbol("Wingdings", "f0fc");
        p.add_symbol("Wingdings", "XYZ!");
        p.add_symbol("Wingdings", "1234567890abcdef");
        std::vector<std::string> chars;
        for (const auto& r : p.runs()) {
            chars.push_back(r.symbol_char());
        }
        TEST_CHECK(chars.size() == 4);
        TEST_CHECK(chars[0] == "F0FC");
        TEST_CHECK(chars[1] == "F0FC");
        TEST_CHECK(chars[2] == "0020"); // non-hex input -> schema-mandatory space
        TEST_CHECK(chars[3] == "1234"); // length limited to 4 digits
    }
    {
        // The default table width with a large number of columns does not exceed the page
        ooxpress::Document doc;
        for (const std::size_t cols : {std::size_t{26}, std::size_t{40}, std::size_t{60}}) {
            auto t = doc.add_table(1, cols);
            const std::vector<double> widths = t.column_widths();
            TEST_CHECK(widths.size() == cols);
            double total_twips = 0.0;
            for (const double w : widths) total_twips += w * 20.0;
            TEST_CHECK(total_twips <= 11906.0 + 1e-6);
        }
    }

    // =========================================================================
    // Shapes and text boxes are emitted as VML (w:pict), not Word 2010 wps markup,
    // so they stay inside the ECMA-376 schema; readers understand VML and legacy wps
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();

        auto p_tb = doc.add_paragraph("Text boxes:");
        ooxpress::TextBox tb = p_tb.add_text_box({
            .width_pt = 200.0, .height_pt = 80.0, .fill_color_hex = "F2F4F8",
            .border_color_hex = "1F4E79", .border_size_pt = 1.0, .rounded_corners = false
        });
        TEST_CHECK(tb.is_valid());
        tb.add_paragraph("Box text", {.bold = true});
        auto p_round = doc.add_paragraph();
        ooxpress::TextBox tb2 = p_round.add_text_box({
            .width_pt = 180.0, .height_pt = 70.0, .rounded_corners = true
        });
        TEST_CHECK(tb2.is_valid());
        tb2.add_paragraph("Rounded box");

        auto p_shape = doc.add_paragraph();
        ooxpress::TextRun rect_run = p_shape.add_shape({
            .type = ooxpress::ShapeType::Rectangle, .width_pt = 120.0, .height_pt = 40.0,
            .fill_color_hex = "D9E1F2", .stroke_color_hex = "2F5597", .stroke_weight_pt = 1.5,
            .text = "Rect"
        });
        TEST_CHECK(rect_run.has_shape());
        const ooxpress::ShapeInfo rect_info = rect_run.shape_info();
        TEST_CHECK(rect_info.type == ooxpress::ShapeType::Rectangle);
        TEST_CHECK(std::abs(rect_info.width_pt - 120.0) < 1e-3);
        TEST_CHECK(std::abs(rect_info.height_pt - 40.0) < 1e-3);
        TEST_CHECK(rect_info.fill_color_hex == "D9E1F2");
        TEST_CHECK(rect_info.stroke_color_hex == "2F5597");
        TEST_CHECK(std::abs(rect_info.stroke_weight_pt - 1.5) < 1e-6);
        TEST_CHECK(rect_info.text == "Rect");

        auto p_types = doc.add_paragraph();
        p_types.add_shape({.type = ooxpress::ShapeType::RoundedRectangle, .width_pt = 100.0, .height_pt = 50.0, .text = "Rounded"});
        p_types.add_shape({.type = ooxpress::ShapeType::Ellipse, .width_pt = 80.0, .height_pt = 60.0});
        p_types.add_shape({.type = ooxpress::ShapeType::Line, .width_pt = 150.0, .height_pt = 0.0});
        const auto shapes = p_types.shapes();
        TEST_CHECK(shapes.size() == 3);
        if (shapes.size() == 3) {
            TEST_CHECK(shapes[0].type == ooxpress::ShapeType::RoundedRectangle && shapes[0].text == "Rounded");
            TEST_CHECK(shapes[1].type == ooxpress::ShapeType::Ellipse);
            TEST_CHECK(shapes[2].type == ooxpress::ShapeType::Line);
        }

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string xml = extract_part(out, "word/document.xml");
        TEST_CHECK(!xml.empty());
        TEST_CHECK(xml.find("wps:") == std::string::npos);
        TEST_CHECK(xml.find("w:pict") != std::string::npos);
        TEST_CHECK(xml.find("v:shape") != std::string::npos);
        TEST_CHECK(xml.find("v:roundrect") != std::string::npos);
        TEST_CHECK(xml.find("v:rect") != std::string::npos);
        TEST_CHECK(xml.find("v:oval") != std::string::npos);
        TEST_CHECK(xml.find("v:line") != std::string::npos);

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        bool found_box = false, found_rounded = false, found_three_shapes = false;
        bool roundtrip_rect_ok = false;
        for (const auto& para : reopened.paragraphs()) {
            for (const auto& box : para.text_boxes()) {
                if (box.text().find("Box text") != std::string::npos) found_box = true;
                if (box.text().find("Rounded box") != std::string::npos) found_rounded = true;
            }
            const auto re_shapes = para.shapes();
            if (re_shapes.size() == 3) found_three_shapes = true;
            if (re_shapes.size() == 1 && re_shapes[0].text == "Rect") {
                const auto& si = re_shapes[0];
                roundtrip_rect_ok = si.type == ooxpress::ShapeType::Rectangle &&
                    std::abs(si.width_pt - 120.0) < 1e-3 && std::abs(si.height_pt - 40.0) < 1e-3 &&
                    si.fill_color_hex == "D9E1F2" && si.stroke_color_hex == "2F5597" &&
                    std::abs(si.stroke_weight_pt - 1.5) < 1e-6;
            }
        }
        TEST_CHECK(found_box);
        TEST_CHECK(found_rounded);
        TEST_CHECK(found_three_shapes);
        TEST_CHECK(roundtrip_rect_ok);
    }

    // =========================================================================
    // restart_list_numbering and ensure_list_definition with saturated INT_MAX IDs
    // allocate a free ID instead of duplicating an existing w:numId / w:abstractNumId
    // =========================================================================
    {
        const std::string numbering_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:numbering {}>"
            "<w:abstractNum w:abstractNumId=\"2147483647\">"
            "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"•\"/></w:lvl>"
            "</w:abstractNum>"
            "<w:num w:numId=\"2147483647\"><w:abstractNumId w:val=\"2147483647\"/></w:num>"
            "</w:numbering>", kWordNs);
        const std::string doc_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rId2\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" "
            "Target=\"numbering.xml\"/></Relationships>", kRelNs);
        const std::string body =
            "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"2147483647\"/></w:numPr></w:pPr>"
            "<w:r><w:t>item</w:t></w:r></w:p><w:sectPr/>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml(
                "<Override PartName=\"/word/numbering.xml\" "
                "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>")},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(body)},
            {"word/_rels/document.xml.rels", doc_rels},
            {"word/numbering.xml", numbering_xml},
        });

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        auto p = doc.paragraphs().front();
        TEST_CHECK(p.list_num_id() == std::numeric_limits<int>::max());
        TEST_CHECK(doc.restart_list_numbering(p));
        const int restarted_id = p.list_num_id();
        TEST_CHECK(restarted_id > 0 && restarted_id != std::numeric_limits<int>::max());
        const int new_list_id = doc.ensure_list_definition(ooxpress::ListType::Numbered);
        TEST_CHECK(new_list_id > 0 && new_list_id != std::numeric_limits<int>::max());
        TEST_CHECK(new_list_id != restarted_id);

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string out_numbering = extract_part(out, "word/numbering.xml");
        TEST_CHECK(!out_numbering.empty());
        pugi::xml_document parsed = parse_xml(out_numbering);
        pugi::xml_node root = parsed.child("w:numbering");
        TEST_CHECK(static_cast<bool>(root));
        std::set<int> num_ids;
        std::set<int> abstract_ids;
        int num_count = 0;
        int abstract_count = 0;
        for (pugi::xml_node num : root.children("w:num")) {
            ++num_count;
            const int id = num.attribute("w:numId").as_int(0);
            TEST_CHECK(num_ids.insert(id).second);
        }
        for (pugi::xml_node abs : root.children("w:abstractNum")) {
            ++abstract_count;
            const int id = abs.attribute("w:abstractNumId").as_int(0);
            TEST_CHECK(abstract_ids.insert(id).second);
        }
        TEST_CHECK(num_count == static_cast<int>(num_ids.size()));
        TEST_CHECK(abstract_count == static_cast<int>(abstract_ids.size()));
        TEST_CHECK(num_count >= 3);     // original + restarted + newly added numbered list
        TEST_CHECK(abstract_count >= 2); // original + newly added numbered abstract definition
    }

    // =========================================================================
    // Equation slot builders on an invalid/removed Equation are safe no-ops
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        auto p = doc.add_paragraph("eq");
        ooxpress::Equation eq = p.add_equation();
        eq.add_text("x");
        TEST_CHECK(eq.add_subscript().base.is_valid());
        TEST_CHECK(eq.add_sub_superscript().base.is_valid());
        TEST_CHECK(doc.remove_paragraph(p));
        TEST_CHECK(!eq.is_valid());
        const ooxpress::EquationScript sub = eq.add_subscript();
        TEST_CHECK(!sub.base.is_valid() && !sub.script.is_valid());
        const ooxpress::EquationSubSuperscript sub_sup = eq.add_sub_superscript();
        TEST_CHECK(!sub_sup.base.is_valid() && !sub_sup.subscript.is_valid() && !sub_sup.superscript.is_valid());
        ooxpress::Equation empty_eq;
        TEST_CHECK(!empty_eq.add_subscript().base.is_valid());
        TEST_CHECK(!empty_eq.add_sub_superscript().base.is_valid());
    }

    // =========================================================================
    // UTF-16 XML parts are rejected with XmlParseError and a clear message
    // =========================================================================
    {
        std::string utf16 = "\xFF\xFE";
        const std::u16string content = u"<?xml version=\"1.0\"?><w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body><w:p/></w:body></w:document>";
        for (const char16_t ch : content) {
            utf16.push_back(static_cast<char>(ch & 0xFF));
            utf16.push_back(static_cast<char>((ch >> 8) & 0xFF));
        }
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", utf16},
        });
        ooxpress::Document doc;
        TEST_CHECK(!doc.open_from_memory(archive));
        TEST_CHECK(doc.last_error_code() == ErrorCode::XmlParseError);
        TEST_CHECK(doc.last_error().find("UTF-16") != std::string::npos);
    }

    // =========================================================================
    // Unknown archive entries with a leading slash are not copied into the saved package
    // =========================================================================
    {
        const std::vector<std::uint8_t> archive = build_stored_zip_raw({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>ok</w:t></w:r></w:p>")},
            {"/abs.txt", "absolute"},
            {"../evil.txt", "traversal"},
            {"word/./dot.txt", "dot"},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(extract_part(out, "/abs.txt").empty());
        TEST_CHECK(extract_part(out, "../evil.txt").empty());
        TEST_CHECK(extract_part(out, "word/./dot.txt").empty());
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_6 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_6: %d failures\n", g_failures);
    return 1;
}
