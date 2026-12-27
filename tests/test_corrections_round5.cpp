// Regression tests for fixes of the 5th audit round (CORRECTIONS.md, items 9-11):
//   - Item 9: last_error_code() reads an atomic copy without locking — concurrent
//     writers/readers produce no data race (formally checked by TSan, here —
//     stress consistency of values and absence of failures);
//   - Item 10: text with an embedded '\0' is rejected BEFORE DOM mutations and ID allocation in all
//     methods: add_footnote/endnote/comment/hyperlink, add_bookmarked_run, add_shape,
//     TableRow::add_cell, Equation (all inputs), set_watermark; Table::set_style_id writes
//     the attribute via set_attr_utf8;
//   - Item 11: Threads::Threads/find_dependency and FULL paths of pkg-config — build-system
//     checks (install + find_package + absolute LIBDIR), outside this file.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <thread>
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

std::string_view nul_text() { return std::string_view("a\0b", 3); }

// ——— Item 9: concurrent last_error_code() and error recording ———

void run_last_error_code_concurrency() {
    std::printf("-- last_error_code: concurrent writers/readers stay consistent\n");
    ooxpress::Document doc;
    doc.create_empty();
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::Success);

    std::atomic<bool> stop{false};
    std::atomic<int> bad_reads{0};

    // Writers: generate errors via invalid arguments
    std::vector<std::thread> writers;
    for (int w = 0; w < 2; ++w) {
        writers.emplace_back([&doc] {
            ooxpress::Paragraph p = doc.add_paragraph("writer");
            for (int i = 0; i < 2000; ++i) {
                (void)doc.add_table(0, 0);   // InvalidArgument -> records an error
            }
            (void)p;
        });
    }
    // Readers: non-blocking read of the atomic code
    std::vector<std::thread> readers;
    for (int r = 0; r < 3; ++r) {
        readers.emplace_back([&doc, &stop, &bad_reads] {
            while (!stop.load(std::memory_order_relaxed)) {
                const ooxpress::ErrorCode code = doc.last_error_code();
                const int raw = static_cast<int>(code);
                if (raw < 0) ++bad_reads;  // must not be outside the enum
            }
        });
    }

    for (auto& t : writers) t.join();
    stop.store(true, std::memory_order_relaxed);
    for (auto& t : readers) t.join();

    TEST_CHECK(bad_reads.load() == 0);
    // After the writers finish, the reader sees the code of the last write (release/acquire)
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
    // Moved-from document (impl == nullptr) — diagnostic code InvalidArgument
    ooxpress::Document tmp_doc;
    ooxpress::Document moved_away = std::move(tmp_doc);
    TEST_CHECK(tmp_doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
}

// Helper: number of direct children of a paragraph node (to check "DOM did not change")
std::size_t child_count(const ooxpress::Paragraph& p) {
    pugi::xml_node node = pugi::xml_node{static_cast<pugi::xml_node_struct*>(p.raw_handle().internal_ptr)};
    std::size_t n = 0;
    for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) ++n;
    return n;
}

// ——— Item 10: NUL is rejected before DOM mutations and ID allocation ———

void run_nul_rejected_before_mutation() {
    std::printf("-- embedded NUL rejected before DOM mutation and id allocation\n");
    ooxpress::Document doc;
    ooxpress::Paragraph p = doc.add_paragraph("anchor");

    // Footnote/endnote/comment: -1, the paragraph DOM is not changed
    const std::size_t before = child_count(p);
    TEST_CHECK(doc.add_footnote(p, nul_text()) == -1);
    TEST_CHECK(doc.add_endnote(p, nul_text()) == -1);
    TEST_CHECK(doc.add_comment(p, nul_text()) == -1);
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
    TEST_CHECK(child_count(p) == before);

    // Hyperlink: invalid TextRun, the relationship is not registered
    TEST_CHECK(!doc.add_hyperlink(p, nul_text(), "https://example.com").is_valid());
    TEST_CHECK(!doc.add_hyperlink(p, "text", std::string_view("ht\0tp://x", 9)).is_valid());

    // Bookmark with text
    TEST_CHECK(!p.add_bookmarked_run("bm", nul_text()).is_valid());
    TEST_CHECK(child_count(p) == before);

    // Shape with text
    ooxpress::ShapeInfo shape;
    shape.text = std::string(nul_text());
    TEST_CHECK(!p.add_shape(shape).is_valid());
    TEST_CHECK(child_count(p) == before);

    // Row cell: invalid cell, the table is unchanged
    ooxpress::Table t = doc.add_table(1, 1);
    const std::size_t rows_before = t.rows().size();
    const std::size_t grid_before = [&t] {
        pugi::xml_node tbl = pugi::xml_node{static_cast<pugi::xml_node_struct*>(t.raw_handle().internal_ptr)};
        std::size_t n = 0;
        for (pugi::xml_node g = tbl.child("w:tblGrid").first_child(); g; g = g.next_sibling()) ++n;
        return n;
    }();
    TEST_CHECK(!t.rows().front().add_cell(nul_text()).is_valid());
    TEST_CHECK(t.rows().size() == rows_before);
    TEST_CHECK(([&t, grid_before] {
        pugi::xml_node tbl = pugi::xml_node{static_cast<pugi::xml_node_struct*>(t.raw_handle().internal_ptr)};
        std::size_t n = 0;
        for (pugi::xml_node g = tbl.child("w:tblGrid").first_child(); g; g = g.next_sibling()) ++n;
        return n == grid_before;
    }()));

    // Equations: no input adds nodes
    ooxpress::Paragraph pe = doc.add_paragraph();
    ooxpress::Equation eq = pe.add_equation();
    const std::size_t eq_children_before = child_count(pe);
    (void)eq.add_text(nul_text());
    (void)eq.add_fraction(nul_text(), "2");
    (void)eq.add_fraction("1", nul_text());
    (void)eq.add_radical(nul_text(), "3");
    (void)eq.add_superscript(nul_text(), "2");
    (void)eq.add_subscript(nul_text(), "i");
    (void)eq.add_sub_superscript(nul_text(), "i", "2");
    (void)eq.add_parentheses(nul_text());
    (void)eq.add_integral(nul_text(), "1", "x dx");
    (void)eq.add_summation("i=1", nul_text(), "i");
    (void)eq.add_matrix(1, 1, {std::string(nul_text())});
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
    TEST_CHECK(child_count(pe) == eq_children_before);
    TEST_CHECK(eq.to_text().find('\0') == std::string::npos);
    TEST_CHECK(eq.to_text().empty());

    // Watermark: not created for NUL text
    doc.set_watermark(nul_text());
    TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
    TEST_CHECK(!doc.has_watermark());

    // Table::set_style_id: the attribute is written via set_attr_utf8 — C0 characters are removed,
    // the serialized XML contains no NUL bytes
    t.set_style_id(std::string(nul_text()));
    std::vector<std::uint8_t> out;
    TEST_CHECK(doc.save_to_memory(out));
    // Check NUL bytes in word/document.xml itself (the ZIP container contains binary
    // headers by the format definition)
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    std::string xml;
    if (mz_zip_reader_init_mem(&zip, out.data(), out.size(), 0)) {
        const int idx = mz_zip_reader_locate_file(&zip, "word/document.xml", nullptr, 0);
        if (idx >= 0) {
            mz_zip_archive_file_stat st;
            if (mz_zip_reader_file_stat(&zip, static_cast<mz_uint>(idx), &st)) {
                xml.resize(static_cast<std::size_t>(st.m_uncomp_size));
                mz_zip_reader_extract_to_mem(&zip, static_cast<mz_uint>(idx), xml.data(), xml.size(), 0);
            }
        }
        mz_zip_reader_end(&zip);
    }
    TEST_CHECK(!xml.empty());
    TEST_CHECK(xml.find('\0') == std::string::npos);
    // "a\0b" -> C0 removed -> "ab"
    TEST_CHECK(xml.find("w:val=\"ab\"") != std::string::npos);
}

} // namespace

int main() {
    run_last_error_code_concurrency();
    run_nul_rejected_before_mutation();

    if (g_failures == 0) {
        std::printf("All tests passed.\n");
        return 0;
    }
    std::printf("%d check(s) failed.\n", g_failures);
    return 1;
}
