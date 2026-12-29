// Regression tests for API limits, moved-from Document safety, ID counters, UTF-8
// sanitization, image error handling, table row/cell caches, page geometry clamping
// and error reporting.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
// the shim renames all miniz symbols to ooxpress_*
#include "ooxpress_miniz_prefix.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"";

constexpr std::string_view kRelNs = "http://schemas.openxmlformats.org/package/2006/relationships";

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

std::vector<std::pair<std::string, std::string>> extract_all_xml_parts(const std::vector<std::uint8_t>& docx) {
    std::vector<std::pair<std::string, std::string>> parts;
    if (docx.empty()) return parts;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return parts;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        const std::string name(st.m_filename);
        const bool is_xml = name.ends_with(".xml") || name.ends_with(".rels");
        if (!is_xml) continue;
        std::string data;
        data.resize(static_cast<std::size_t>(st.m_uncomp_size));
        if (mz_zip_reader_extract_to_mem(&zip, i, data.data(), data.size(), 0)) {
            parts.emplace_back(name, std::move(data));
        }
    }
    mz_zip_reader_end(&zip);
    return parts;
}

// Independent strict UTF-8 (RFC 3629) + XML 1.0 allowed characters (production Char) validation
bool is_strict_valid_xml_utf8(std::string_view s) noexcept {
    auto is_cont = [](unsigned char b) noexcept { return b >= 0x80 && b <= 0xBF; };
    for (std::size_t i = 0; i < s.size(); ) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 <= 0x7F) {
            const bool valid_xml_ascii =
                b0 == 0x09 || b0 == 0x0A || b0 == 0x0D || b0 >= 0x20;
            if (!valid_xml_ascii) return false;
            ++i;
        } else if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (i + 1 >= s.size() || !is_cont(static_cast<unsigned char>(s[i + 1]))) return false;
            i += 2;
        } else if (b0 == 0xE0) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0xA0 || b1 > 0xBF || !is_cont(b2)) return false;
            i += 3;
        } else if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (!is_cont(b1) || !is_cont(b2)) return false;
            if (b0 == 0xEF && b1 == 0xBF && (b2 == 0xBE || b2 == 0xBF)) return false; // U+FFFE / U+FFFF
            i += 3;
        } else if (b0 == 0xED) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0x80 || b1 > 0x9F || !is_cont(b2)) return false; // surrogates U+D800..U+DFFF are forbidden
            i += 3;
        } else if (b0 == 0xF0) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x90 || b1 > 0xBF || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else if (b0 >= 0xF1 && b0 <= 0xF3) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (!is_cont(b1) || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else if (b0 == 0xF4) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x80 || b1 > 0x8F || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::vector<std::uint8_t> save_to_u8(ooxpress::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

#ifdef NDEBUG
// Minimum time of three repeats (ms) — resilient to scheduler noise. Complexity estimates
// make sense only in an optimized build: in Debug the cache is additionally checked against the DOM
template <typename Fn>
double min_of_three_ms(Fn&& fn) {
    double best = 1e300;
    for (int i = 0; i < 3; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        best = ms < best ? ms : best;
    }
    return best;
}
#endif

// RAII guard of a temporary file/directory for add_image disk tests
struct TempFileGuard {
    std::filesystem::path path;
    bool remove_dir = false;
    ~TempFileGuard() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (remove_dir) {
            std::filesystem::remove(path.parent_path(), ec);
        }
    }
};

} // namespace

int main() {
    using namespace ooxpress;

    // =========================================================================
    // upper bounds of add_table(rows, cols) at all entry points
    // =========================================================================
    {
        Document doc;
        const std::size_t kMax = std::numeric_limits<std::size_t>::max();
        const std::size_t kU32Max = 4294967295ULL;

        // Hostile and out-of-range sizes are rejected instantly without hanging or OOM
        const auto t0 = std::chrono::steady_clock::now();
        const std::pair<std::size_t, std::size_t> bad_dims[] = {
            {0, 1},
            {1, 0},
            {kMax, 3},
            {3, kMax},
            {kU32Max, 3},
            {1, 64},          // exceeds the Word limit (63 columns)
            {1, 1000000},
            {100001, 1},      // exceeds the row ceiling (100 000)
            {kMax / 2, 2},
            {20000, 63},      // exceeds the default SecurityLimits::max_single_part_bytes (64 MB)
        };
        for (const auto& [r, c] : bad_dims) {
            Table tbl = doc.add_table(r, c);
            TEST_CHECK(!tbl);
            TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        TEST_CHECK(ms < 500.0 * kTimingScale);
        TEST_CHECK(doc.tables().empty());

        // Boundary-allowed sizes pass (63 columns — the Word limit)
        Table ok63 = doc.add_table(1, 63);
        TEST_CHECK(ok63.is_valid());
        TEST_CHECK(ok63.column_count() == 63);
        TEST_CHECK(ok63.row_count() == 1);

        // Agreement with a custom SecurityLimits::max_single_part_bytes
        SecurityLimits tight;
        tight.max_single_part_bytes = 2048; // 1 row x 10 columns ~ 671 bytes, 100x10 ~ 67 KB > 2048
        doc.set_security_limits(tight);
        TEST_CHECK(!doc.add_table(100, 10));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(doc.add_table(1, 10).is_valid());

        // Restore the default limits and check the other 3 add_table overloads:
        // TableCell::add_table, HeaderFooter::add_table, TextBox::add_table
        doc.set_security_limits(SecurityLimits{});
        TEST_CHECK(!ok63.cell(0, 0).add_table(kMax, 2));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(!ok63.cell(0, 0).add_table(1, 64));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(ok63.cell(0, 0).add_table(1, 2).is_valid());

        Header hdr = doc.header();
        TEST_CHECK(!hdr.add_table(kMax, 2));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(!hdr.add_table(1, 64));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(hdr.add_table(1, 2).is_valid());

        TextBox tb = doc.add_text_box();
        TEST_CHECK(!tb.add_table(kMax, 2));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(!tb.add_table(1, 64));
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(tb.add_table(1, 2).is_valid());

        // The document remains fully valid and survives a roundtrip
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
    }

    // =========================================================================
    // safety of a moved-from Document
    // =========================================================================
    {
        Document src;
        src.add_paragraph("payload");
        Document dst(std::move(src));

        // Exhaustive walk over all public Document methods on a moved-from object src
        const Document& csrc = src;
        const Paragraph dummy_p;
        const Table dummy_t;
        std::vector<std::uint8_t> io_u8;
        std::vector<std::byte> io_byte;

        TEST_CHECK(!src.self_anchor().has_anchor());
        TEST_CHECK(src.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(!src.last_error().empty());
        TEST_CHECK(src.last_error_info().code == ErrorCode::InvalidArgument);
        src.report_error(ErrorCode::UnknownError, "ignored");

        TEST_CHECK(src.next_docpr_id() == 0);
        TEST_CHECK(src.next_bookmark_id() == -1);
        TEST_CHECK(src.next_footnote_id() == -1);
        TEST_CHECK(src.next_endnote_id() == -1);
        TEST_CHECK(src.next_comment_id() == -1);
        TEST_CHECK(src.ensure_list_definition(ListType::Bulleted) == 0);
        TEST_CHECK(!src.list_numid_is_numbered(2));

        const SecurityLimits default_limits{};
        src.set_security_limits(default_limits);
        TEST_CHECK(src.security_limits().max_archive_entries == default_limits.max_archive_entries);
        src.set_pretty_print_xml(true);
        TEST_CHECK(!src.pretty_print_xml());
        src.set_update_fields_on_open(true);
        TEST_CHECK(!src.update_fields_on_open());

        TEST_CHECK(!src.open("nonexistent_moved_from.docx"));
        TEST_CHECK(!src.open_from_memory(std::span<const std::uint8_t>(kMinimalPng, sizeof(kMinimalPng))));
        TEST_CHECK(!src.open_from_memory(std::vector<std::byte>{}));
        src.create_empty();
        TEST_CHECK(!src.save("nonexistent_moved_from.docx"));
        TEST_CHECK(!src.save_to_memory(io_u8));
        TEST_CHECK(!src.save_to_memory(io_byte));
        TEST_CHECK(io_u8.empty());
        TEST_CHECK(io_byte.empty());
        src.clear();

        src.add_page_break();
        src.add_break(BreakType::Page);
        src.add_empty_page();
        src.add_section_break();
        src.add_section_break(PageOrientation::Landscape);
        src.add_section_break(PageSizePreset::A4, PageOrientation::Portrait);

        TEST_CHECK(src.sections().empty());
        TEST_CHECK(csrc.sections().empty());
        TEST_CHECK(src.section_count() == 0);
        TEST_CHECK(!src.section(0));
        TEST_CHECK(!src.last_section());
        TEST_CHECK(!csrc.last_section());

        CoverPageData cp;
        src.add_cover_page(cp);
        src.add_table_of_contents();
        src.refresh_table_of_contents();

        DocProperties props;
        props.title = "ignored";
        src.set_properties(props);
        TEST_CHECK(!csrc.properties().title.empty());
        src.set_default_font("Arial", 12.0);
        TEST_CHECK(csrc.default_font().font_family.empty());
        StyleDefinition sd{.style_id = "S1", .name = "Style 1"};
        src.add_style(sd);
        TEST_CHECK(!src.has_style("Normal"));

        TEST_CHECK(src.add_footnote(dummy_p, "fn") == -1);
        TEST_CHECK(src.add_endnote(dummy_p, "en") == -1);
        TEST_CHECK(csrc.footnotes().empty());
        TEST_CHECK(csrc.endnotes().empty());
        TEST_CHECK(src.add_comment(dummy_p, "cm") == -1);
        TEST_CHECK(csrc.comments().empty());
        src.accept_all_revisions_and_strip_comments();

        src.set_page_color("FFFFFF");
        TEST_CHECK(src.page_color().empty());
        src.clear_page_color();
        Border bdr;
        src.set_page_borders(bdr);
        src.set_page_border(BorderPosition::Top, bdr);
        src.clear_page_borders();
        src.set_page_orientation(PageOrientation::Landscape);
        src.set_portrait();
        src.set_landscape();
        TEST_CHECK(src.page_orientation() == PageOrientation::Portrait);
        TEST_CHECK(!src.is_landscape());
        TEST_CHECK(src.is_portrait());
        src.set_page_size(PageSizePreset::A4);
        src.set_page_size(500.0, 700.0);
        TEST_CHECK(src.page_size().width_pt > 0.0);
        src.set_page_margins(PageMarginPreset::Normal);
        src.set_page_margins(PageMargins{});
        src.set_page_margins(10.0, 10.0, 10.0, 10.0);
        TEST_CHECK(src.page_margins().top_pt > 0.0);
        src.set_columns(2);
        src.set_columns(ColumnsConfig{});
        TEST_CHECK(src.columns().count == 1);

        src.set_watermark("WM");
        src.set_watermark(WatermarkOptions{});
        src.clear_watermark();
        TEST_CHECK(!src.has_watermark());

        TEST_CHECK(!src.header());
        TEST_CHECK(!src.footer());
        TEST_CHECK(!src.has_header());
        TEST_CHECK(!src.has_footer());
        TEST_CHECK(!src.remove_header());
        TEST_CHECK(!src.remove_footer());
        src.set_different_first_page(true);
        TEST_CHECK(!csrc.different_first_page());
        src.set_different_odd_even_pages(true);
        TEST_CHECK(!csrc.different_odd_even_pages());

        TEST_CHECK(csrc.get_text().empty());
        TEST_CHECK(src.replace_text("a", "b") == 0);
        TEST_CHECK(src.replace_all({{"a", "b"}}) == 0);
        TEST_CHECK(src.merge_table_rows("blk", {}) == 0);
        TEST_CHECK(src.render_template({{"a", "b"}}) == 0);

        TEST_CHECK(src.paragraphs().empty());
        TEST_CHECK(csrc.paragraphs().empty());
        TEST_CHECK(!src.add_paragraph("x"));
        TEST_CHECK(!src.insert_paragraph_before(dummy_p, "x"));
        TEST_CHECK(!src.insert_paragraph_after(dummy_p, "x"));
        TEST_CHECK(!src.remove_paragraph(dummy_p));

        TEST_CHECK(!src.add_hyperlink(dummy_p, "t", "https://example.com"));
        TEST_CHECK(!src.add_hyperlink("t", "https://example.com"));
        TEST_CHECK(!src.add_internal_hyperlink(dummy_p, "t", "bm"));
        TEST_CHECK(!src.add_internal_hyperlink("t", "bm"));
        TEST_CHECK(src.add_bookmark(dummy_p, "bm") == -1);
        TEST_CHECK(csrc.bookmarks().empty());
        TEST_CHECK(csrc.hyperlinks().empty());

        TEST_CHECK(src.tables().empty());
        TEST_CHECK(csrc.tables().empty());
        TEST_CHECK(!src.add_table(2, 2));
        TEST_CHECK(!src.remove_table(dummy_t));

        TEST_CHECK(!src.add_image(dummy_p, "missing.png", 10.0, 10.0));
        TEST_CHECK(!src.add_image("missing.png", 10.0, 10.0));
        TEST_CHECK(!src.add_image_from_memory(dummy_p, kMinimalPng, sizeof(kMinimalPng), "png", 10.0, 10.0));
        TEST_CHECK(csrc.extract_image_data("rId1").empty());

        ShapeInfo sh;
        TEST_CHECK(!src.add_shape(sh));
        TEST_CHECK(!src.add_text_box());
        TEST_CHECK(!src.add_equation());
        TEST_CHECK(!src.add_symbol(Symbol::Euro));

        ChartData cd;
        TEST_CHECK(!src.add_chart(dummy_p, cd));
        TEST_CHECK(!src.add_chart(cd));
        TEST_CHECK(csrc.charts().empty());
        TEST_CHECK(src.extract_chart_data("rId1").title.empty());

        // The destination dst is fully functional
        TEST_CHECK(dst.paragraphs().size() == 1);
        TEST_CHECK(dst.get_text().find("payload") != std::string::npos);

        // Move self-assignment and re-initialization of the moved-from object
        Document& dst_alias = dst;
        dst = std::move(dst_alias);
        TEST_CHECK(dst.paragraphs().size() == 1);
        src = std::move(dst);
        TEST_CHECK(src.paragraphs().size() == 1);
        TEST_CHECK(!save_to_u8(src).empty());
        // After the move dst is safe too
        TEST_CHECK(dst.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(dst.paragraphs().empty());
    }

    // =========================================================================
    // ID counters protected from sticking at MAX + unsigned docPr
    // =========================================================================
    {
        const std::string footnotes_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
            "<w:footnote w:id=\"2147483647\"><w:p><w:r><w:t>hostile fn</w:t></w:r></w:p></w:footnote>"
            "</w:footnotes>";
        const std::string endnotes_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:endnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:endnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:endnote>"
            "<w:endnote w:id=\"2147483647\"><w:p><w:r><w:t>hostile en</w:t></w:r></w:p></w:endnote>"
            "</w:endnotes>";
        const std::string comments_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:comment w:id=\"2147483647\" w:author=\"a\"><w:p><w:r><w:t>hostile cm</w:t></w:r></w:p></w:comment>"
            "</w:comments>";
        const std::string rels_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId18446744073709551615\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" "
            "Target=\"https://example.com/18446744073709551615\" TargetMode=\"External\"/>"
            "<Relationship Id=\"rId10\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes\" "
            "Target=\"footnotes.xml\"/>"
            "<Relationship Id=\"rId11\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/endnotes\" "
            "Target=\"endnotes.xml\"/>"
            "<Relationship Id=\"rId12\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments\" "
            "Target=\"comments.xml\"/>"
            "</Relationships>";
        const std::string extra_ct =
            "<Override PartName=\"/word/footnotes.xml\" "
            "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml\"/>"
            "<Override PartName=\"/word/endnotes.xml\" "
            "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml\"/>"
            "<Override PartName=\"/word/comments.xml\" "
            "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml\"/>";

        const std::string body =
            "<w:p><w:r><w:drawing>"
            "<wp:anchor distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" simplePos=\"0\" "
            "relativeHeight=\"0\" behindDoc=\"0\" locked=\"0\" layoutInCell=\"1\" allowOverlap=\"1\">"
            "<wp:simplePos/><wp:positionH relativeFrom=\"column\"><wp:posOffset>0</wp:posOffset></wp:positionH>"
            "<wp:positionV relativeFrom=\"paragraph\"><wp:posOffset>0</wp:posOffset></wp:positionV>"
            "<wp:extent cx=\"100000\" cy=\"100000\"/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/><wp:wrapNone/>"
            "<wp:docPr id=\"18446744073709551615\" name=\"maxid\"/>"
            "<wp:cNvGraphicFramePr/>"
            "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"/></a:graphic>"
            "</wp:anchor></w:drawing></w:r></w:p>"
            "<w:p><w:bookmarkStart w:id=\"2147483647\" w:name=\"maxint\"/><w:bookmarkEnd w:id=\"2147483647\"/></w:p>"
            "<w:p><w:r><w:t>body</w:t></w:r></w:p>"
            "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";

        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml(extra_ct)},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(body)},
            {"word/_rels/document.xml.rels", rels_xml},
            {"word/footnotes.xml", footnotes_xml},
            {"word/endnotes.xml", endnotes_xml},
            {"word/comments.xml", comments_xml},
        });

        Document doc;
        TEST_CHECK(doc.open_from_memory(archive));

        // Generate several new objects of each type
        std::set<int> new_bm_ids;
        std::set<int> new_fn_ids;
        std::set<int> new_en_ids;
        std::set<int> new_cm_ids;
        for (int i = 0; i < 4; ++i) {
            Paragraph p = doc.add_paragraph("p");
            const int bm = doc.add_bookmark(p, std::format("bm_{}", i));
            const int fn = doc.add_footnote(p, std::format("fn_{}", i));
            const int en = doc.add_endnote(p, std::format("en_{}", i));
            const int cm = doc.add_comment(p, std::format("cm_{}", i));
            TEST_CHECK(bm > 0 && bm != std::numeric_limits<int>::max());
            TEST_CHECK(fn > 0 && fn != std::numeric_limits<int>::max());
            TEST_CHECK(en > 0 && en != std::numeric_limits<int>::max());
            TEST_CHECK(cm > 0 && cm != std::numeric_limits<int>::max());
            TEST_CHECK(new_bm_ids.insert(bm).second);
            TEST_CHECK(new_fn_ids.insert(fn).second);
            TEST_CHECK(new_en_ids.insert(en).second);
            TEST_CHECK(new_cm_ids.insert(cm).second);
            TEST_CHECK(doc.add_image_from_memory(p, kMinimalPng, sizeof(kMinimalPng), "png", 16.0, 16.0));
            TEST_CHECK(doc.add_text_box().is_valid());
        }

        // Check that all NEW wp:docPr/@id and pic:cNvPr/@id are valid xsd:unsignedInt (no -1 and no > UINT32_MAX)
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(!saved_xml.empty());
        TEST_CHECK(saved_xml.find("id=\"-1\"") == std::string::npos);

        pugi::xml_document parsed;
        TEST_CHECK(static_cast<bool>(parsed.load_string(saved_xml.c_str())));
        std::set<std::uint64_t> seen_wp_docpr_ids;
        std::set<std::uint64_t> seen_pic_cnvpr_ids;
        std::set<std::string> seen_vml_shape_ids;
        std::set<std::string> seen_vml_shape_spids;
        int new_docpr_count = 0;
        std::vector<pugi::xml_node> stack;
        stack.push_back(parsed.child("w:document").child("w:body"));
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            for (pugi::xml_node d : cur.children()) {
                stack.push_back(d);
                const std::string_view nm = d.name();
                // TextBoxes are emitted as VML shapes (w:pict / v:shape), not as DrawingML wp:docPr
                if (nm == "v:shape" || nm == "v:rect" || nm == "v:roundrect" || nm == "v:oval") {
                    const std::string_view shape_id = d.attribute("id").as_string();
                    const std::string_view spid = d.attribute("o:spid").as_string();
                    if (!shape_id.empty()) TEST_CHECK(seen_vml_shape_ids.insert(std::string(shape_id)).second);
                    if (!spid.empty()) TEST_CHECK(seen_vml_shape_spids.insert(std::string(spid)).second);
                    continue;
                }
                if (nm != "wp:docPr" && nm != "pic:cNvPr") continue;
                const std::string_view id_str = d.attribute("id").as_string();
                if (id_str == "18446744073709551615") continue; // original node from the file
                TEST_CHECK(!id_str.empty() && id_str.front() != '-');
                std::uint64_t val = 0;
                const auto [ptr, ec] = std::from_chars(id_str.data(), id_str.data() + id_str.size(), val);
                TEST_CHECK(ec == std::errc{} && ptr == id_str.data() + id_str.size());
                TEST_CHECK(val <= static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()));
                if (nm == "wp:docPr") {
                    TEST_CHECK(seen_wp_docpr_ids.insert(val).second);
                } else {
                    TEST_CHECK(seen_pic_cnvpr_ids.insert(val).second);
                }
                ++new_docpr_count;
            }
        }
        TEST_CHECK(seen_wp_docpr_ids.size() == 4); // 4 images
        TEST_CHECK(seen_pic_cnvpr_ids.size() == 4); // 4 images
        TEST_CHECK(new_docpr_count == 8);
        TEST_CHECK(seen_vml_shape_ids.size() == 4);   // 4 TextBox VML shapes with unique ids
        TEST_CHECK(seen_vml_shape_spids.size() == 4); // and unique o:spid values

        // Edge test of the linear search for a free ID on saturation (w:id="2147483645" + taken id="1")
        const std::vector<std::uint8_t> boundary_docx = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:bookmarkStart w:id=\"1\" w:name=\"one\"/><w:bookmarkEnd w:id=\"1\"/></w:p>"
                "<w:p><w:bookmarkStart w:id=\"2147483645\" w:name=\"nearmax\"/><w:bookmarkEnd w:id=\"2147483645\"/></w:p>"
                "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>")},
        });
        Document bdoc;
        TEST_CHECK(bdoc.open_from_memory(boundary_docx));
        std::set<int> all_bm = {1, 2147483645};
        for (int i = 0; i < 5; ++i) {
            const int nid = bdoc.next_bookmark_id();
            TEST_CHECK(nid > 0);
            TEST_CHECK(all_bm.insert(nid).second); // no duplicates even after passing through INT_MAX
        }
        // A taken id=1 must be skipped by the linear search: returns 2147483646, 2147483647, 2, 3, 4
        TEST_CHECK(all_bm.contains(2));
        TEST_CHECK(all_bm.contains(3));
        TEST_CHECK(all_bm.contains(4));
        TEST_CHECK(all_bm.size() == 7);
    }

    // =========================================================================
    // validation and sanitization of invalid UTF-8 on all paths
    // =========================================================================
    {
        // Surrogate U+D800 (ED A0 80), surrogate U+DFFF (ED BF BF), truncated (C2, E2 82, F0 9F 98),
        // overlong (C0 AF, E0 80 AF, F0 80 80 AF), > U+10FFFF (F4 90 80 80), dangling (80, BF),
        // invalid leads (FE, FF), XML 1.0 non-characters U+FFFE/U+FFFF (EF BF BE / BF)
        // + valid Cyrillic and a 4-byte emoji 🚀 (F0 9F 9A 80) for preservation checks.
        const std::string bad_utf8 =
            "A\xED\xA0\x80" "B\xED\xBF\xBF" "C\xC2" "D\xE2\x82" "E\xF0\x9F\x98"
            "F\xC0\xAF" "G\xE0\x80\xAF" "H\xF0\x80\x80\xAF" "I\xF4\x90\x80\x80"
            "J\x80\xBF\xFE\xFF" "K\xEF\xBF\xBE" "L\xEF\xBF\xBF"
            " Hello \xF0\x9F\x9A\x80\n\tline2";

        Document doc;
        doc.add_paragraph(bad_utf8);
        auto tbl = doc.add_table(1, 1);
        tbl.cell(0, 0).set_text(bad_utf8);

        Paragraph p_attrs = doc.add_paragraph("host");
        const std::string bad_ident = std::string("bm\xED\xA0\x80") + std::string(35, 'x') + "\xE2\x82";
        TEST_CHECK(doc.add_bookmark(p_attrs, bad_ident) > 0);
        TEST_CHECK(doc.add_hyperlink(p_attrs, bad_utf8, "https://example.com/\xED\xA0\x80?q=\xE2\x82", {}, bad_utf8).is_valid());
        TEST_CHECK(doc.add_internal_hyperlink(p_attrs, bad_utf8, bad_ident, {}, bad_utf8).is_valid());

        DocProperties props = doc.properties();
        props.title = bad_utf8;
        props.author = bad_utf8;
        props.subject = bad_utf8;
        props.keywords = bad_utf8;
        props.description = bad_utf8;
        props.company = bad_utf8;
        doc.set_properties(props);

        TEST_CHECK(doc.add_comment(p_attrs, bad_utf8, bad_utf8, bad_utf8, "2026-12-26T00:00:00Z\xED\xA0\x80") > 0);
        TEST_CHECK(doc.add_footnote(p_attrs, bad_utf8) > 0);
        TEST_CHECK(doc.add_endnote(p_attrs, bad_utf8) > 0);

        doc.set_default_font(bad_utf8, 11.0);
        p_attrs.runs().front().set_font_family(bad_utf8);
        p_attrs.runs().front().set_symbol(bad_utf8, "F0FC");
        p_attrs.set_style_id(bad_utf8);
        StyleDefinition sd;
        sd.style_id = "BadStyle";
        sd.name = bad_utf8;
        sd.based_on = "Normal";
        sd.text_style.font_family = bad_utf8;
        doc.add_style(sd);

        ChartData chart;
        chart.title = bad_utf8;
        chart.categories = {bad_utf8, "Q2"};
        chart.series.push_back({bad_utf8, {1.0, 2.0}});
        TEST_CHECK(doc.add_chart(chart).is_valid());

        WatermarkOptions wm;
        wm.text = bad_utf8;
        wm.font_family = bad_utf8;
        doc.set_watermark(wm);

        ShapeInfo sh;
        sh.text = bad_utf8;
        TEST_CHECK(doc.add_shape(sh).is_valid());

        doc.header().add_paragraph().add_run(bad_utf8);
        doc.footer().add_paragraph().add_run(bad_utf8);

        // Valid UTF-8 (Cyrillic and emoji) must be preserved without loss
        TEST_CHECK(doc.paragraphs().front().text().find("Hello \xF0\x9F\x9A\x80") != std::string::npos);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());

        // Every XML and .rels file in the archive must be strictly valid UTF-8 + XML 1.0 Char
        const auto all_parts = extract_all_xml_parts(out);
        TEST_CHECK(all_parts.size() >= 6);
        for (const auto& [name, xml] : all_parts) {
            TEST_CHECK(is_strict_valid_xml_utf8(xml));
            TEST_CHECK(xml.find("\xED\xA0\x80") == std::string::npos);
            TEST_CHECK(xml.find("\xED\xBF\xBF") == std::string::npos);
            TEST_CHECK(xml.find("\xEF\xBF\xBE") == std::string::npos);
            TEST_CHECK(xml.find("\xEF\xBF\xBF") == std::string::npos);
            TEST_CHECK(xml.find('\0') == std::string::npos);
            pugi::xml_document parsed;
            TEST_CHECK(static_cast<bool>(parsed.load_string(xml.c_str())));
        }

        // Re-saving a document opened from a file with raw broken UTF-8 in untouched nodes and a chart
        const std::string raw_bad_doc =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:body><w:p><w:r><w:t>raw\xED\xA0\x80\xE2\x82tail</w:t></w:r></w:p>"
            "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:body></w:document>";
        const std::vector<std::uint8_t> dirty_docx = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", raw_bad_doc},
        });
        Document loaded_dirty;
        TEST_CHECK(loaded_dirty.open_from_memory(dirty_docx));
        std::vector<std::uint8_t> cleaned_out = save_to_u8(loaded_dirty);
        TEST_CHECK(!cleaned_out.empty());
        const std::string cleaned_xml = extract_part(cleaned_out, "word/document.xml");
        TEST_CHECK(is_strict_valid_xml_utf8(cleaned_xml));
        TEST_CHECK(cleaned_xml.find("\xED\xA0\x80") == std::string::npos);
        Document reopened_clean;
        TEST_CHECK(reopened_clean.open_from_memory(cleaned_out));
    }

    // =========================================================================
    // Paragraph add_image(path, w, h, align) on a read error
    // =========================================================================
    {
        const std::filesystem::path tmp_dir =
            std::filesystem::temp_directory_path() /
            std::format("ooxpress_p2e_{}", static_cast<long long>(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        std::filesystem::create_directories(tmp_dir, ec);
        TempFileGuard dir_guard{tmp_dir / "placeholder", true};

        const std::filesystem::path missing_path = tmp_dir / "does_not_exist.png";
        const std::filesystem::path empty_path = tmp_dir / "empty.png";
        const std::filesystem::path valid_path = tmp_dir / "valid.png";
        {
            std::ofstream f(empty_path, std::ios::binary);
        }
        {
            std::ofstream f(valid_path, std::ios::binary);
            f.write(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
        }
        TempFileGuard empty_guard{empty_path, false};
        TempFileGuard valid_guard{valid_path, false};

        Document doc;
        doc.add_paragraph("initial");
        const std::size_t base_count = doc.paragraphs().size();

        // 1) Nonexistent file -> invalid Paragraph, MediaReadFailed, no leak of an empty paragraph
        Paragraph p_missing = doc.add_image(missing_path, 100.0, 100.0);
        TEST_CHECK(!p_missing);
        TEST_CHECK(!p_missing.is_valid());
        TEST_CHECK(doc.last_error_code() == ErrorCode::MediaReadFailed);
        TEST_CHECK(doc.paragraphs().size() == base_count);

        // 2) Empty 0-byte file -> invalid Paragraph, MediaReadFailed, no leak of an empty paragraph
        Paragraph p_empty = doc.add_image(empty_path, 100.0, 100.0, Alignment::Right);
        TEST_CHECK(!p_empty);
        TEST_CHECK(!p_empty.is_valid());
        TEST_CHECK(doc.last_error_code() == ErrorCode::MediaReadFailed);
        TEST_CHECK(doc.paragraphs().size() == base_count);

        // 3) Valid PNG on disk -> valid Paragraph with the image, Success
        Paragraph p_ok = doc.add_image(valid_path, 120.0, 80.0, Alignment::Center);
        TEST_CHECK(p_ok.is_valid());
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
        TEST_CHECK(doc.paragraphs().size() == base_count + 1);
        TEST_CHECK(p_ok.images().size() == 1);

        // 4) A document with an inserted image saves and reopens
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == base_count + 1);
        TEST_CHECK(reopened.paragraphs().back().images().size() == 1);
    }

    // =========================================================================
    // serial insert_row / remove_row / add_row — row list cache
    // =========================================================================
    {
        const std::size_t kMax = std::numeric_limits<std::size_t>::max();

        // 1) Boundary contract: insert_row(index >= row_count()), including SIZE_MAX, appends a row
        //    at the end; remove_row out of bounds — false + InvalidTableCoordinates, the table is unchanged
        Document bounds;
        Table bt = bounds.add_table(3, 2);
        for (std::size_t i = 0; i < 3; ++i) bt.cell(i, 0).set_text(std::format("b{}", i));
        TEST_CHECK(static_cast<bool>(bt.insert_row(kMax)));
        TEST_CHECK(bt.row_count() == 4);
        TEST_CHECK(static_cast<bool>(bt.insert_row(1'000'000)));
        TEST_CHECK(bt.row_count() == 5);
        TEST_CHECK(bt.cell(3, 0).text() == "\n");
        TEST_CHECK(bt.cell(0, 0).text() == "b0\n");
        TEST_CHECK(bt.cell(4, 1).is_valid());
        TEST_CHECK(!bt.remove_row(5));
        TEST_CHECK(bounds.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(!bt.remove_row(kMax));
        TEST_CHECK(bounds.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(bt.row_count() == 5);

        // 2) A random series of insertions and removals by index against a reference model.
        //    The table's starting row is part of the model (add_table never has zero rows)
        Document mix;
        Table mt = mix.add_table(1, 2);
        mt.cell(0, 0).set_text("s0");
        std::vector<std::string> model{"s0"};
        std::mt19937 rng(20261226u);
        std::size_t next_id = 0;
        auto insert_labeled = [&](std::size_t at) {
            // at == model.size() goes through SIZE_MAX — append at the end
            const TableRow row = (at == model.size()) ? mt.insert_row(kMax) : mt.insert_row(at);
            TEST_CHECK(static_cast<bool>(row));
            TableCell cell = mt.cell(at, 0);
            TEST_CHECK(static_cast<bool>(cell));
            cell.set_text(std::format("m{}", next_id));
            model.insert(model.begin() + static_cast<std::ptrdiff_t>(at), std::format("m{}", next_id));
            ++next_id;
        };
        for (int step = 0; step < 4000; ++step) {
            if (model.size() < 2 || rng() % 3 != 0) {
                insert_labeled(rng() % (model.size() + 1));
            } else {
                const std::size_t at = rng() % model.size();
                TEST_CHECK(mt.remove_row(at));
                model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
            }
            if (step % 97 == 96) {
                TEST_CHECK(mt.row_count() == model.size());
                for (std::size_t i = 0; i < model.size(); ++i) {
                    TEST_CHECK(mt.cell(i, 0).text() == model[i] + "\n");
                }
            }
        }
        TEST_CHECK(mt.row_count() == model.size());
        for (std::size_t i = 0; i < model.size(); ++i) {
            TEST_CHECK(mt.cell(i, 0).text() == model[i] + "\n");
        }

        // 3) Full removal from the start and from the end: the last row is replaced with an empty one
        for (const bool from_front : {true, false}) {
            Document drain;
            Table dt = drain.add_table(500, 3);
            for (std::size_t i = 0; i < 500; ++i) dt.cell(i, 0).set_text("x");
            for (std::size_t i = 0; i < 500; ++i) {
                const std::size_t at = from_front ? 0 : dt.row_count() - 1;
                TEST_CHECK(dt.remove_row(at));
            }
            TEST_CHECK(dt.row_count() == 1);
            TEST_CHECK(dt.cell(0, 0).is_valid());
            TEST_CHECK(dt.cell(0, 2).is_valid());
            TEST_CHECK(dt.cell(0, 0).text() == "\n");
            TEST_CHECK(!dt.cell(1, 0));
            TEST_CHECK(drain.last_error_code() == ErrorCode::InvalidTableCoordinates);
        }

        // 4) vMerge under serial operations: removing a row with Restart makes the next row
        //    the start of the merge; a row inserted inside a merge inherits the continuation
        Document vm;
        Table vt = vm.add_table(40, 2);
        for (std::size_t i = 0; i < 40; ++i) vt.cell(i, 0).set_text(std::format("v{}", i));
        TEST_CHECK(vt.merge_cells_vertical(1, 5, 4)); // rows 5..8 in column 1
        TEST_CHECK(vt.cell(6, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(vt.remove_row(5));
        TEST_CHECK(vt.cell(5, 1).vertical_merge() == VerticalMergeType::Restart); // former row 6
        TEST_CHECK(vt.cell(6, 0).text() == "v7\n");
        const TableRow ins = vt.insert_row(6); // between Restart (5) and Continue (7)
        TEST_CHECK(static_cast<bool>(ins));
        TEST_CHECK(vt.cell(6, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(vt.cell(6, 0).text() == "\n");
        TEST_CHECK(vt.cell(7, 0).text() == "v7\n");
        TEST_CHECK(vt.cell(8, 0).text() == "v8\n");
        TEST_CHECK(vt.remove_row(5)); // removing Restart: continuations below become starts
        TEST_CHECK(vt.cell(5, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(vt.cell(6, 1).vertical_merge() == VerticalMergeType::Continue);

        // 5) Cache invalidation on DOM mutations outside insert_row/remove_row (cache warmed up)
        // 5a. Mail Merge clones and removes <w:tr> directly in the DOM
        const std::vector<TemplateRowData> items = {
            {{"k", "A"}, {"name", "Alpha"}, {"qty", "1"}},
            {{"k", "B"}, {"name", "Beta"}, {"qty", "2"}},
            {{"k", "C"}, {"name", "Gamma"}, {"qty", "3"}},
        };
        auto make_merge_doc = [&](Document& d, Table& t) {
            t = d.add_table(12, 2);
            for (std::size_t i = 0; i < 10; ++i) {
                t.cell(i, 0).set_text(std::format("s{}", i));
                t.cell(i, 1).set_text("static");
            }
            t.cell(10, 0).set_text("{{#items}}{{k}}");
            t.cell(10, 1).set_text("{{name}}");
            t.cell(11, 0).set_text("{{qty}}");
            t.cell(11, 1).set_text("{{/items}}");
            // Warm-up: the table is above the cache threshold (12 rows), accesses go past the threshold
            TEST_CHECK(t.cell(11, 1).text() == "{{/items}}\n");
            TEST_CHECK(t.row_count() == 12);
            TEST_CHECK(static_cast<bool>(t.insert_row(kMax)));
            TEST_CHECK(t.remove_row(12));
            TEST_CHECK(t.row_count() == 12);
        };
        {
            Document mm;
            Table mtbl;
            make_merge_doc(mm, mtbl);
            TEST_CHECK(mm.merge_table_rows("items", items) == 6);
            TEST_CHECK(mtbl.row_count() == 16);
            TEST_CHECK(mtbl.cell(9, 0).text() == "s9\n");
            TEST_CHECK(mtbl.cell(10, 1).text() == "Alpha\n");
            TEST_CHECK(mtbl.cell(11, 0).text() == "1\n");
            TEST_CHECK(mtbl.cell(14, 1).text() == "Gamma\n");
            TEST_CHECK(mtbl.cell(15, 0).text() == "3\n");
            TEST_CHECK(mtbl.remove_row(15));
            TEST_CHECK(mtbl.row_count() == 15);
            TEST_CHECK(mtbl.cell(14, 1).text() == "Gamma\n");
            TEST_CHECK(static_cast<bool>(mtbl.insert_row(kMax)));
            TEST_CHECK(mtbl.row_count() == 16);
            TEST_CHECK(mtbl.cell(15, 0).text() == "\n");
        }
        {
            Document rt;
            Table rtbl;
            make_merge_doc(rt, rtbl);
            const std::unordered_map<std::string, std::string> globals = {{"{{client}}", "ACME"}};
            TEST_CHECK(rt.render_template(globals, {{"items", items}}) >= 6);
            TEST_CHECK(rtbl.row_count() == 16);
            TEST_CHECK(rtbl.cell(9, 1).text() == "static\n");
            TEST_CHECK(rtbl.cell(12, 1).text() == "Beta\n");
            TEST_CHECK(rtbl.cell(13, 0).text() == "2\n");
            TEST_CHECK(rtbl.remove_row(0));
            TEST_CHECK(rtbl.cell(8, 0).text() == "s9\n");
            TEST_CHECK(rtbl.cell(11, 1).text() == "Beta\n");
        }

        // 5b. remove_table() and node address reuse: a new table in place of the old one
        Document rt;
        Table a = rt.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) a.cell(i, 0).set_text(std::format("a{}", i));
        Table b = rt.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) b.cell(i, 0).set_text(std::format("b{}", i));
        TEST_CHECK(a.cell(19, 0).text() == "a19\n");
        TEST_CHECK(rt.remove_table(a));
        Table c = rt.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) c.cell(i, 0).set_text(std::format("c{}", i));
        for (std::size_t i = 0; i < 20; ++i) {
            TEST_CHECK(c.cell(i, 0).text() == std::format("c{}\n", i));
            TEST_CHECK(b.cell(i, 0).text() == std::format("b{}\n", i));
        }
        TEST_CHECK(c.row_count() == 20);
        TEST_CHECK(rt.tables().size() == 2);

        // 5c. remove_paragraph() with a table handle: the table is removed from the document body
        const Paragraph table_as_paragraph(c.raw_handle());
        TEST_CHECK(rt.remove_paragraph(table_as_paragraph));
        Table d2 = rt.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) d2.cell(i, 0).set_text(std::format("d{}", i));
        TEST_CHECK(d2.cell(19, 0).text() == "d19\n");
        TEST_CHECK(rt.tables().size() == 2);

        // 5d. Document::clear() and HeaderFooter::clear() destroy tables together with the cache
        Document cl;
        Table t1 = cl.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) t1.cell(i, 0).set_text("old");
        Header hdr = cl.header();
        Table ht = hdr.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) ht.cell(i, 0).set_text("old");
        cl.clear();
        Table t2 = cl.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) t2.cell(i, 0).set_text("new");
        hdr.clear();
        Table ht2 = hdr.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) ht2.cell(i, 0).set_text("hdr");
        for (std::size_t i = 0; i < 20; ++i) {
            TEST_CHECK(t2.cell(i, 0).text() == "new\n");
            TEST_CHECK(ht2.cell(i, 0).text() == "hdr\n");
        }
        TEST_CHECK(hdr.tables().size() == 1);
        TEST_CHECK(cl.tables().size() == 1);

        // 5e. Document reload: old wrappers are invalid (the anchor is rotated), new ones work
        std::vector<std::uint8_t> buf = save_to_u8(cl);
        TEST_CHECK(!buf.empty());
        Document rd;
        Table stale;
        make_merge_doc(rd, stale);
        TEST_CHECK(rd.open_from_memory(buf));
        TEST_CHECK(!stale.is_valid());
        TEST_CHECK(stale.document() == nullptr);
        TEST_CHECK(stale.row_count() == 0);
        TEST_CHECK(rd.tables().size() == 1);
        Table fresh = rd.tables()[0];
        for (std::size_t i = 0; i < 20; ++i) TEST_CHECK(fresh.cell(i, 0).text() == "new\n");
        TEST_CHECK(fresh.remove_row(19));
        TEST_CHECK(fresh.row_count() == 19);

        // 5f. Accepting revisions removes nodes in all document parts
        Document rev;
        Table rvt = rev.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) rvt.cell(i, 0).set_text(std::format("r{}", i));
        TEST_CHECK(rvt.cell(19, 0).text() == "r19\n");
        rev.accept_all_revisions_and_strip_comments();
        TEST_CHECK(rvt.row_count() == 20);
        TEST_CHECK(rvt.cell(19, 0).text() == "r19\n");
        TEST_CHECK(rvt.remove_row(19));
        TEST_CHECK(rvt.row_count() == 19);

        // 6) A DOM change invisible to Table at the edges is detected by the cache-vs-DOM check
        Document ut;
        Table utt = ut.add_table(20, 2);
        for (std::size_t i = 0; i < 20; ++i) utt.cell(i, 0).set_text(std::format("u{}", i));
        pugi::xml_node uttbl = utt.raw_handle();
        uttbl.append_child("w:tr"); // directly in the DOM, bypassing Table::insert_row
        TEST_CHECK(utt.row_count() == 21);
        uttbl.insert_child_before("w:tr", uttbl.child("w:tr"));
        TEST_CHECK(utt.row_count() == 22);
        TEST_CHECK(utt.cell(22, 0).text().empty());
        TEST_CHECK(ut.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(utt.remove_row(21));
        TEST_CHECK(utt.remove_row(0));
        TEST_CHECK(utt.row_count() == 20);
        for (std::size_t i = 0; i < 20; ++i) TEST_CHECK(utt.cell(i, 0).text() == std::format("u{}\n", i));

        // 7) Wrapper without an anchor (no Document — no cache): the same results via direct DOM traversal
        const Table standalone_reader(utt.raw_handle());
        TEST_CHECK(standalone_reader.document() == nullptr);
        TEST_CHECK(standalone_reader.row_count() == 20);
        for (std::size_t i = 0; i < 20; ++i) {
            TEST_CHECK(standalone_reader.cell(i, 1).raw_handle() == utt.cell(i, 1).raw_handle());
        }
        Table standalone(utt.raw_handle());
        TEST_CHECK(standalone.remove_row(19));
        TEST_CHECK(static_cast<bool>(standalone.insert_row(3)));
        TEST_CHECK(utt.row_count() == 20);
        TEST_CHECK(utt.cell(3, 0).text() == "\n");
        TEST_CHECK(utt.cell(4, 0).text() == "u3\n");
        TEST_CHECK(!standalone.remove_row(1000));
        TEST_CHECK(standalone.document() == nullptr); // there is no one to record the error

        // 8) A wrapper without an anchor changes rows and cells of a cached table: the document cannot
        //    learn about it directly, so the cache must discard stale data
        Document ub;
        Table ubt = ub.add_table(40, 2);
        for (std::size_t i = 0; i < 40; ++i) ubt.cell(i, 0).set_text(std::format("u{}", i));
        TEST_CHECK(ubt.cell(39, 0).text() == "u39\n"); // cache built
        Table unbound(ubt.raw_handle());
        TEST_CHECK(unbound.remove_row(10));
        TEST_CHECK(static_cast<bool>(unbound.insert_row(5)));
        TEST_CHECK(ubt.row_count() == 40);
        TEST_CHECK(ubt.cell(5, 0).text() == "\n");
        TEST_CHECK(ubt.cell(6, 0).text() == "u5\n");
        TEST_CHECK(ubt.cell(10, 0).text() == "u9\n");
        TEST_CHECK(ubt.cell(11, 0).text() == "u11\n");
        TEST_CHECK(ubt.cell(39, 0).text() == "u39\n");
        TEST_CHECK(ubt.remove_row(11)); // a bound wrapper changes rows after an unbound one
        TEST_CHECK(ubt.cell(11, 0).text() == "u12\n");
        TEST_CHECK(ubt.row_count() == 39);
        TEST_CHECK(!ubt.remove_row(39)); // out of bounds: false, the table is unchanged
        TEST_CHECK(ub.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(ubt.row_count() == 39);

        TableRow unbound_row(ubt.rows()[12].raw_handle());
        TEST_CHECK(static_cast<bool>(unbound_row.add_cell("added")));
        TEST_CHECK(ubt.cell(12, 2).text() == "added\n");
        TableCell unbound_cell(ubt.cell(12, 0).raw_handle());
        unbound_cell.set_grid_span(2);
        TEST_CHECK(ubt.cell(12, 1).raw_handle() == ubt.cell(12, 0).raw_handle());
        TEST_CHECK(ubt.cell(12, 2).text() == "\n"); // column 2 — the former empty cell col 1
        TEST_CHECK(ubt.cell(12, 3).text() == "added\n");
        TEST_CHECK(unbound.merge_cells_horizontal(20, 0, 2));
        TEST_CHECK(ubt.cell(20, 1).raw_handle() == ubt.cell(20, 0).raw_handle());
        TEST_CHECK(ubt.cell(20, 1).text() == "u21\n");
        // add_cell() padded every row to the new column count: the merged row has an empty cell at column 2
        TEST_CHECK(ubt.cell(20, 2).text() == "\n");
        for (std::size_t i = 13; i < 39; ++i) {
            if (i != 20) TEST_CHECK(ubt.cell(i, 0).text() == std::format("u{}\n", i + 1));
        }
    }

    // =========================================================================
    // Table::cell(r, c) — row cell index instead of a linear scan
    // =========================================================================
    {
        const std::size_t kMax = std::numeric_limits<std::size_t>::max();

        // 1) Filling by rows and by columns: each cell gets its own text
        for (const bool col_major : {true, false}) {
            Document doc;
            Table t = doc.add_table(300, 12);
            for (std::size_t i = 0; i < 300 * 12; ++i) {
                const std::size_t r = col_major ? i % 300 : i / 12;
                const std::size_t c = col_major ? i / 300 : i % 12;
                TableCell cell = t.cell(r, c);
                TEST_CHECK(static_cast<bool>(cell));
                cell.set_text(std::format("R{}C{}", r, c));
            }
            for (std::size_t r = 0; r < 300; ++r) {
                for (std::size_t c = 0; c < 12; ++c) {
                    TEST_CHECK(t.cell(r, c).text() == std::format("R{}C{}\n", r, c));
                }
            }
        }

        // 2) Merges change the column map: all columns of the range yield the merged cell
        Document m;
        Table mt = m.add_table(12, 6);
        for (std::size_t r = 0; r < 12; ++r) {
            for (std::size_t c = 0; c < 6; ++c) mt.cell(r, c).set_text(std::format("R{}C{}", r, c));
        }
        TEST_CHECK(mt.merge_cells_horizontal(0, 1, 3)); // row 0, columns 1..3
        const TableCell c1 = mt.cell(0, 1);
        TEST_CHECK(c1 && c1.grid_span() == 3);
        TEST_CHECK(mt.cell(0, 2).raw_handle() == c1.raw_handle());
        TEST_CHECK(mt.cell(0, 3).raw_handle() == c1.raw_handle());
        TEST_CHECK(mt.cell(0, 4).raw_handle() != c1.raw_handle());
        TEST_CHECK(mt.cell(0, 4).text() == "R0C4\n");
        TEST_CHECK(mt.cell(0, 0).text() == "R0C0\n");
        TEST_CHECK(mt.merge_range(4, 2, 7, 3)); // rectangle 4..7 x 2..3
        for (std::size_t r = 4; r <= 7; ++r) {
            TEST_CHECK(mt.cell(r, 2).raw_handle() == mt.cell(r, 3).raw_handle());
            TEST_CHECK(mt.cell(r, 2).grid_span() == 2);
            TEST_CHECK(mt.cell(r, 1).raw_handle() != mt.cell(r, 2).raw_handle());
            TEST_CHECK(mt.cell(r, 4).text() == std::format("R{}C4\n", r));
        }
        TEST_CHECK(mt.cell(4, 2).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(mt.cell(6, 3).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(mt.merge_cells_vertical(5, 2, 5)); // rows 2..6 in column 5
        TEST_CHECK(mt.cell(3, 5).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(mt.cell(6, 5).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(mt.cell(6, 5).text() == "R6C5\n"); // vMerge does not change cell text
        TEST_CHECK(mt.cell(7, 5).vertical_merge() == VerticalMergeType::None);
        // Other rows are not affected
        for (std::size_t c = 0; c < 6; ++c) {
            TEST_CHECK(mt.cell(11, c).text() == std::format("R11C{}\n", c));
        }

        // 3) Direct modification of gridSpan and adding a cell: the column map is rebuilt
        Document g;
        Table gt = g.add_table(12, 4);
        for (std::size_t r = 0; r < 12; ++r) {
            for (std::size_t c = 0; c < 4; ++c) gt.cell(r, c).set_text(std::format("R{}C{}", r, c));
        }
        gt.cell(3, 1).set_grid_span(2);
        TEST_CHECK(gt.cell(3, 2).raw_handle() == gt.cell(3, 1).raw_handle());
        TEST_CHECK(gt.cell(3, 2).text() == "R3C1\n"); // text stays with its own cell
        TEST_CHECK(gt.cell(3, 3).text() == "R3C2\n"); // column 3 is covered by the neighboring cell
        gt.cell(3, 1).set_grid_span(1);
        TEST_CHECK(gt.cell(3, 2).text() == "R3C2\n");
        TEST_CHECK(gt.column_count() == 4);
        TableRow row5 = gt.rows()[5];
        TEST_CHECK(static_cast<bool>(row5.add_cell("extra")));
        TEST_CHECK(gt.column_count() == 5);
        TEST_CHECK(gt.cell(5, 4).text() == "extra\n");
        TEST_CHECK(gt.cell(5, 3).text() == "R5C3\n");
        // add_cell() keeps the grid consistent: other rows are padded with empty cells
        TEST_CHECK(gt.cell(6, 4).text() == "\n");
        TEST_CHECK(static_cast<bool>(gt.cell(11, 3)));
        TEST_CHECK(gt.cell(11, 4).text() == "\n");
        TEST_CHECK(gt.column_widths().size() == 5);

        // 4) Out of bounds: invalid cell and ErrorCode::InvalidTableCoordinates
        TEST_CHECK(!mt.cell(12, 0));
        TEST_CHECK(m.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(!mt.cell(0, 6));
        TEST_CHECK(m.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(!mt.cell(kMax, kMax));
        TEST_CHECK(m.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(static_cast<bool>(mt.cell(0, 5)));

        // 5) Document loaded from a file: the same column map
        Document src;
        Table st = src.add_table(40, 9);
        for (std::size_t r = 0; r < 40; ++r) {
            for (std::size_t c = 0; c < 9; ++c) st.cell(r, c).set_text(std::format("R{}C{}", r, c));
        }
        TEST_CHECK(st.merge_range(10, 0, 12, 8)); // large rectangle
        std::vector<std::uint8_t> src_buf = save_to_u8(src);
        TEST_CHECK(!src_buf.empty());
        Document loaded;
        TEST_CHECK(loaded.open_from_memory(src_buf));
        Table lt = loaded.tables()[0];
        TEST_CHECK(lt.row_count() == 40);
        for (std::size_t r = 0; r < 40; ++r) {
            for (std::size_t c = 0; c < 9; ++c) {
                TableCell cell = lt.cell(r, c);
                TEST_CHECK(static_cast<bool>(cell));
                if (r >= 10 && r <= 12) {
                    TEST_CHECK(cell.raw_handle() == lt.cell(r, 0).raw_handle());
                    TEST_CHECK(cell.text() == std::format("R{}C0\n", r)); // row text is preserved on merge
                } else {
                    TEST_CHECK(cell.text() == std::format("R{}C{}\n", r, c));
                }
            }
        }

        // 6) A small table and a wrapper without an anchor (uncached traversal) give the same results
        Document small;
        Table sm = small.add_table(4, 3);
        for (std::size_t r = 0; r < 4; ++r) {
            for (std::size_t c = 0; c < 3; ++c) sm.cell(r, c).set_text(std::format("R{}C{}", r, c));
        }
        TEST_CHECK(sm.merge_cells_horizontal(2, 0, 3));
        const Table sm_standalone(sm.raw_handle());
        for (std::size_t r = 0; r < 4; ++r) {
            for (std::size_t c = 0; c < 3; ++c) {
                TEST_CHECK(sm_standalone.cell(r, c).raw_handle() == sm.cell(r, c).raw_handle());
            }
        }
        TEST_CHECK(sm.cell(2, 2).text() == "R2C0\n");
        TEST_CHECK(!sm.cell(2, 3));
        TEST_CHECK(small.last_error_code() == ErrorCode::InvalidTableCoordinates);

        // 7) Nested and outer tables alternate: both stay in the cache
        Document nested;
        Table outer = nested.add_table(60, 4);
        std::vector<Table> inners;
        for (std::size_t r = 0; r < 60; ++r) {
            for (std::size_t c = 0; c < 4; ++c) {
                TableCell oc = outer.cell(r, c);
                TEST_CHECK(static_cast<bool>(oc));
                Table inner = oc.add_table(12, 2);
                TEST_CHECK(static_cast<bool>(inner));
                inners.push_back(inner);
                for (std::size_t ir = 0; ir < 12; ++ir) {
                    for (std::size_t ic = 0; ic < 2; ++ic) {
                        inner.cell(ir, ic).set_text(std::format("I{}:{}:{}", r, ir, ic));
                    }
                }
            }
        }
        for (std::size_t r = 0; r < 60; ++r) {
            for (std::size_t c = 0; c < 4; ++c) {
                Table& inner = inners[r * 4 + c];
                TEST_CHECK(inner.cell(11, 1).text() == std::format("I{}:11:1\n", r));
                TEST_CHECK(inner.cell(0, 0).text() == std::format("I{}:0:0\n", r));
                TEST_CHECK(outer.cell(r, c).is_valid());
            }
        }

#ifdef NDEBUG
        // 8) Complexity: time grows linearly with the number of cells, not quadratically with rows
        //    (before the fix 800x40 -> 1600x40 gave x4). Estimate — only in an optimized build
        const auto fill_ms = [](std::size_t rows_n) {
            return min_of_three_ms([&] {
                Document d;
                Table t = d.add_table(rows_n, 40);
                for (std::size_t r = 0; r < rows_n; ++r) {
                    for (std::size_t c = 0; c < 40; ++c) t.cell(r, c).set_text("x");
                }
            });
        };
        const double fill_800 = fill_ms(800);
        const double fill_1600 = fill_ms(1600);
        TEST_CHECK(fill_800 > 0.0);
        TEST_CHECK(fill_1600 < fill_800 * 3.0 + 5.0);

        const auto remove_ms = [](std::size_t rows_n) {
            return min_of_three_ms([&] {
                Document d;
                Table t = d.add_table(rows_n, 2);
                for (std::size_t i = 0; i < rows_n; ++i) TEST_CHECK(t.remove_row(t.row_count() - 1));
            });
        };
        const double remove_8000 = remove_ms(8000);
        const double remove_16000 = remove_ms(16000);
        TEST_CHECK(remove_8000 > 0.0);
        TEST_CHECK(remove_16000 < remove_8000 * 3.0 + 5.0);
#endif
    }

    // =========================================================================
    // clamping of page and margin geometry when writing
    // =========================================================================
    {
        const double kInf = std::numeric_limits<double>::infinity();
        const double kNaN = std::numeric_limits<double>::quiet_NaN();
        auto attr_is = [](pugi::xml_node node, const char* name, long long expected) {
            return node && node.attribute(name).as_llong(std::numeric_limits<long long>::min()) == expected;
        };

        // 1) Page sides are clamped to [1 .. 100000] pt: negative, NaN, inf, 1e300
        Document doc;
        doc.set_page_size(-12345.0, 1e300, PageOrientation::Portrait);
        PageSize ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 1.0);
        TEST_CHECK(ps.height_pt == 100000.0);
        TEST_CHECK(ps.orientation == PageOrientation::Portrait);
        pugi::xml_node sect = doc.last_section().raw_handle();
        TEST_CHECK(attr_is(sect.child("w:pgSz"), "w:w", 20));
        TEST_CHECK(attr_is(sect.child("w:pgSz"), "w:h", 2000000));

        doc.set_page_size(kNaN, kInf);
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 1.0 && ps.height_pt == 100000.0);
        doc.set_page_size(200.0, -kInf); // Portrait orders the sides: 1 x 200
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 1.0 && ps.height_pt == 200.0);
        TEST_CHECK(std::isfinite(ps.width_pt) && std::isfinite(ps.height_pt));
        doc.set_page_size(0.0, 0.0);
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 1.0 && ps.height_pt == 1.0);
        doc.set_page_size(200000.0, 150000.0, PageOrientation::Landscape);
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 100000.0 && ps.height_pt == 100000.0);

        // 2) Normal values are not changed
        doc.set_page_size(PageSizePreset::A4);
        ps = doc.page_size();
        TEST_CHECK(std::abs(ps.width_pt - 595.3) < 0.06 && std::abs(ps.height_pt - 841.9) < 0.06);
        TEST_CHECK(ps.orientation == PageOrientation::Portrait);
        doc.set_page_size(300.0, 500.0, PageOrientation::Landscape);
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 500.0 && ps.height_pt == 300.0);
        TEST_CHECK(ps.orientation == PageOrientation::Landscape);
        doc.set_page_size(300.0, 500.0, PageOrientation::Portrait);
        ps = doc.page_size();
        TEST_CHECK(ps.width_pt == 300.0 && ps.height_pt == 500.0);
        TEST_CHECK(ps.orientation == PageOrientation::Portrait);

        // 3) Margins are clamped to [0 .. 100000] pt; zero margins are allowed
        const PageMargins base = doc.page_margins();
        doc.set_page_margins(-1e300, 1e300, 0.0, 72.0);
        PageMargins pm = doc.page_margins();
        TEST_CHECK(pm.top_pt == 0.0);
        TEST_CHECK(pm.bottom_pt == 100000.0);
        TEST_CHECK(pm.left_pt == 0.0);
        TEST_CHECK(pm.right_pt == 72.0);
        // Values not set by this overload are preserved
        TEST_CHECK(pm.header_pt == base.header_pt && pm.footer_pt == base.footer_pt && pm.gutter_pt == base.gutter_pt);
        pugi::xml_node mar = sect.child("w:pgMar");
        TEST_CHECK(attr_is(mar, "w:top", 0));
        TEST_CHECK(attr_is(mar, "w:bottom", 2000000));
        TEST_CHECK(attr_is(mar, "w:left", 0));
        TEST_CHECK(attr_is(mar, "w:right", 1440));
        for (pugi::xml_attribute a : mar.attributes()) {
            TEST_CHECK(a.as_llong(0) >= 0);
        }
        TEST_CHECK(std::isfinite(pm.bottom_pt) && std::isfinite(pm.top_pt));

        PageMargins custom;
        custom.top_pt = kNaN;
        custom.gutter_pt = 1e300;
        custom.header_pt = -5.0;
        // The struct argument sets ALL fields: unset ones remain default (72/36)
        doc.set_page_margins(custom);
        pm = doc.page_margins();
        TEST_CHECK(pm.top_pt == 0.0);
        TEST_CHECK(pm.gutter_pt == 100000.0);
        TEST_CHECK(pm.header_pt == 0.0);
        TEST_CHECK(pm.bottom_pt == 72.0 && pm.left_pt == 72.0 && pm.right_pt == 72.0 && pm.footer_pt == 36.0);

        doc.set_page_margins(PageMarginPreset::Narrow);
        pm = doc.page_margins();
        TEST_CHECK(pm.top_pt == 36.0 && pm.bottom_pt == 36.0 && pm.left_pt == 36.0 && pm.right_pt == 36.0);

        // 4) Section overloads: Document::set_page_* delegate to the last section
        Section s = doc.last_section();
        s.set_page_size(-1.0, -1.0);
        TEST_CHECK(s.page_size().width_pt == 1.0 && s.page_size().height_pt == 1.0);
        TEST_CHECK(doc.page_size().width_pt == 1.0);
        s.set_page_margins(-1.0, -1.0, -1.0, -1.0);
        TEST_CHECK(s.page_margins().top_pt == 0.0 && s.page_margins().right_pt == 0.0);
        TEST_CHECK(doc.page_margins().left_pt == 0.0);

        // 5) Roundtrip: after saving and reopening the same (clamped) values are read
        Document keep;
        keep.set_page_size(-12345.0, 1e300);
        keep.set_page_margins(-1e300, 1e300, 0.0, 72.0);
        std::vector<std::uint8_t> out = save_to_u8(keep);
        TEST_CHECK(!out.empty());
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        ps = reopened.page_size();
        TEST_CHECK(ps.width_pt == 1.0 && ps.height_pt == 100000.0);
        TEST_CHECK(std::isfinite(ps.width_pt) && std::isfinite(ps.height_pt));
        pm = reopened.page_margins();
        TEST_CHECK(pm.top_pt == 0.0 && pm.bottom_pt == 100000.0 && pm.left_pt == 0.0 && pm.right_pt == 72.0);
        pugi::xml_node rsect = reopened.last_section().raw_handle();
        TEST_CHECK(attr_is(rsect.child("w:pgSz"), "w:w", 20));
        TEST_CHECK(attr_is(rsect.child("w:pgSz"), "w:h", 2000000));
        TEST_CHECK(attr_is(rsect.child("w:pgMar"), "w:top", 0));
        TEST_CHECK(attr_is(rsect.child("w:pgMar"), "w:bottom", 2000000));
        const std::string xml = extract_part(out, "word/document.xml");
        TEST_CHECK(xml.find("-12345") == std::string::npos);
        TEST_CHECK(xml.find("1e+") == std::string::npos);
    }

    // =========================================================================
    // exact save/open error texts
    // =========================================================================
    {
        // 1) open(directory) — a separate NotAFile code instead of a "corrupted archive"
        {
            const auto dir = std::filesystem::temp_directory_path() / "ooxpress_not_a_file_dir";
            std::filesystem::create_directories(dir);
            Document doc;
            TEST_CHECK(!doc.open(dir));
            TEST_CHECK(doc.last_error_code() == ErrorCode::NotAFile);
            const auto info = doc.last_error_info();
            TEST_CHECK(info.code == ErrorCode::NotAFile);
            TEST_CHECK(info.message.find("directory") != std::string::npos);
            std::filesystem::remove(dir);
        }

        // 2) save over a file locked by another program — a message
        //    by the Win32 code (sharing violation), without an unconditional hint about Word
#if defined(_WIN32)
        {
            const auto target = std::filesystem::temp_directory_path() / "ooxpress_locked_target.docx";
            {
                std::ofstream holder(target, std::ios::binary | std::ios::trunc);
                holder << "locked";
            }
            // Keep the file open without FILE_SHARE_DELETE: MoveFileEx over it
            // fails; libstdc++ opens the file so that this is ERROR_ACCESS_DENIED (5)
            std::ofstream lock(target, std::ios::binary);
            TEST_CHECK(static_cast<bool>(lock));
            Document doc;
            doc.add_paragraph("locked target probe");
            TEST_CHECK(!doc.save(target));
            TEST_CHECK(doc.last_error_code() == ErrorCode::TempFileRenameFailed);
            const auto info = doc.last_error_info();
            // The OS code is passed through to ErrorInfo, and the message matches it:
            // access denied — instead of the unconditional hint "open in Microsoft Word"
            TEST_CHECK(info.system_code == 5 /* ERROR_ACCESS_DENIED */);
            TEST_CHECK(info.message.find("access denied") != std::string::npos);
            TEST_CHECK(info.message.find("Microsoft Word") == std::string::npos);
            lock.close();
            std::filesystem::remove(target);
        }
#endif
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_2 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_2: %d failures\n", g_failures);
    return 1;
}
