// Regression tests for fixes of the 3rd audit round (CORRECTIONS.md, items 1-3):
//   - Item 1: struct/class TableStructureCache mismatch and signed MZ_DEFAULT_COMPRESSION —
//     compile-time checks, covered by a build with DOCXLITE_STRICT_WARNINGS=ON (/W4 /WX);
//   - Item 2: case-insensitivity of OPC paths on save — leak of word/Comments.xml after
//     accept_all_revisions_and_strip_comments() and duplicate parts differing only in case;
//   - Item 3: defaults of DOCXLITE_BUILD_TESTS/EXAMPLES/BENCHMARKS = PROJECT_IS_TOP_LEVEL,
//     the Conan recipe, and LICENSE — build-system checks, outside this file.
#include "docxlite/docxlite.hpp"
// the shim renames all miniz symbols to docxlite_* (CORRECTIONS.md, item 8)
#include "docxlite_miniz_prefix.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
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

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"";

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

std::string minimal_document_xml(bool reference_comment = false) {
    // reference_comment=true adds a comment anchor w:id="11" — without it purge_unused_resources
    // on save removes the orphaned comment from word/comments.xml (normal library behavior)
    const char* anchor = reference_comment
        ? "<w:commentRangeStart w:id=\"11\"/>"
          "<w:r><w:t>Hello</w:t></w:r>"
          "<w:commentRangeEnd w:id=\"11\"/>"
          "<w:r><w:commentReference w:id=\"11\"/></w:r>"
        : "<w:r><w:t>Hello</w:t></w:r>";
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body><w:p>{}</w:p></w:body></w:document>",
        kWordNs, anchor);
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

// The comments part with an uppercase name: OPC paths are case-insensitive, so Word
// treats it as a full word/comments.xml, and mz_zip_reader_locate_file(flags=0) finds it
// when searching for "word/comments.xml"
std::string comments_xml_upper(std::string_view note_text) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:comments {}>"
        "<w:comment w:id=\"11\" w:author=\"Audit\" w:initials=\"AU\" w:date=\"2026-01-01T00:00:00Z\">"
        "<w:p><w:r><w:t>{}</w:t></w:r></w:p>"
        "</w:comment>"
        "</w:comments>",
        kWordNs, note_text);
}

std::string minimal_styles_xml_upper() {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:styles {}>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "</w:styles>",
        kWordNs);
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

std::vector<std::string> list_entries(const std::vector<std::uint8_t>& docx) {
    std::vector<std::string> entries;
    if (docx.empty()) return entries;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return entries;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, i, &st)) {
            entries.emplace_back(st.m_filename);
        }
    }
    mz_zip_reader_end(&zip);
    return entries;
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

std::vector<std::pair<std::string, std::string>> list_all_parts(const std::vector<std::uint8_t>& docx) {
    std::vector<std::pair<std::string, std::string>> parts;
    if (docx.empty()) return parts;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return parts;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        std::string data;
        data.resize(static_cast<std::size_t>(st.m_uncomp_size));
        if (mz_zip_reader_extract_to_mem(&zip, i, data.data(), data.size(), 0)) {
            parts.emplace_back(std::string(st.m_filename), std::move(data));
        }
    }
    mz_zip_reader_end(&zip);
    return parts;
}

bool ci_equals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// How many archive entries match name case-insensitively
std::size_t count_entries_ci(const std::vector<std::string>& entries, std::string_view name) {
    std::size_t n = 0;
    for (const auto& e : entries) {
        if (ci_equals(e, name)) ++n;
    }
    return n;
}

// Whether the archive contains two distinct entries matching case-insensitively (duplicate OPC parts)
bool has_case_only_duplicates(const std::vector<std::string>& entries) {
    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (std::size_t j = i + 1; j < entries.size(); ++j) {
            if (ci_equals(entries[i], entries[j])) return true;
        }
    }
    return false;
}

// Source parts that save must rewrite itself — their names in the test archives
// match the save literals, so the leftover copying does not affect them
std::vector<std::pair<std::string, std::string>> base_entries(bool reference_comment = false) {
    return {
        {"[Content_Types].xml", content_types_xml()},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", minimal_document_xml(reference_comment)},
    };
}

std::vector<std::uint8_t> save_to_u8(docxlite::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

// ——— Item 2, scenario 1: sanitization does not leave word/Comments.xml (any case) ———

void run_sanitize_does_not_leak_uppercase_comments_part() {
    std::printf("-- sanitize does not leak uppercase word/Comments.xml\n");
    auto entries = base_entries();
    entries.emplace_back("word/Comments.xml", comments_xml_upper("SecretAudit note"));

    const auto archive = build_docx(entries);
    TEST_CHECK(!archive.empty());

    docxlite::Document doc;
    TEST_CHECK(doc.open_from_memory(archive));
    TEST_CHECK(!doc.comments().empty()); // part found and loaded (case-insensitive lookup)

    doc.accept_all_revisions_and_strip_comments();

    const auto out = save_to_u8(doc);
    TEST_CHECK(!out.empty());

    const auto out_entries = list_entries(out);
    TEST_CHECK(count_entries_ci(out_entries, "word/comments.xml") == 0);

    // Content of removed comments did not leak into any part of the cleaned archive
    for (const auto& [name, content] : list_all_parts(out)) {
        std::string_view sv(content);
        TEST_CHECK(sv.find("SecretAudit note") == std::string_view::npos);
    }
}

// ——— Item 2, scenario 2: the word/comments.xml entry does not duplicate a source part ———

void run_api_comment_writes_single_part() {
    std::printf("-- uppercase source comments part is not duplicated alongside saved comments\n");
    auto entries = base_entries(/*reference_comment=*/true);
    entries.emplace_back("word/Comments.xml", comments_xml_upper("SecretAudit note"));

    const auto archive = build_docx(entries);
    TEST_CHECK(!archive.empty());

    docxlite::Document doc;
    TEST_CHECK(doc.open_from_memory(archive));
    TEST_CHECK(doc.comments().size() == 1); // source comment loaded

    const auto paras = doc.paragraphs();
    TEST_CHECK(!paras.empty());
    TEST_CHECK(doc.add_comment(paras.front(), "PublicReview note") > 0);

    const auto out = save_to_u8(doc);
    TEST_CHECK(!out.empty());

    const auto out_entries = list_entries(out);
    TEST_CHECK(count_entries_ci(out_entries, "word/comments.xml") == 1);
    TEST_CHECK(!has_case_only_duplicates(out_entries));

    const std::string comments = extract_part(out, "word/comments.xml");
    TEST_CHECK(comments.find("SecretAudit note") != std::string::npos);
    TEST_CHECK(comments.find("PublicReview note") != std::string::npos);
}

// ——— Item 2, scenario 3: the source part word/Styles.xml is not duplicated ———

void run_uppercase_styles_part_not_duplicated() {
    std::printf("-- uppercase source word/Styles.xml part is not duplicated\n");
    auto entries = base_entries();
    entries.emplace_back("word/Styles.xml", minimal_styles_xml_upper());

    const auto archive = build_docx(entries);
    TEST_CHECK(!archive.empty());

    docxlite::Document doc;
    TEST_CHECK(doc.open_from_memory(archive));

    const auto out = save_to_u8(doc);
    TEST_CHECK(!out.empty());

    const auto out_entries = list_entries(out);
    TEST_CHECK(count_entries_ci(out_entries, "word/styles.xml") == 1);
    TEST_CHECK(!has_case_only_duplicates(out_entries));
}

} // namespace

int main() {
    run_sanitize_does_not_leak_uppercase_comments_part();
    run_api_comment_writes_single_part();
    run_uppercase_styles_part_not_duplicated();

    if (g_failures == 0) {
        std::printf("All tests passed.\n");
        return 0;
    }
    std::printf("%d check(s) failed.\n", g_failures);
    return 1;
}
