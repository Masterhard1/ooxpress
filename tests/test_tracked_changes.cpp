// Tests for tracked changes (revisions): authoring (w:ins, w:del, w:rPrChange, w:pPrChange,
// paragraph-mark revisions), inspection and accept/reject resolution.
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

std::size_t count_children_named(pugi::xml_node parent, const char* name) {
    std::size_t n = 0;
    for (pugi::xml_node c : parent.children(name)) {
        (void)c;
        ++n;
    }
    return n;
}

} // namespace

int main() {
    using namespace ooxpress;

    TrackedChangeOptions alice;
    alice.author = "Alice";
    alice.date_iso8601 = "2026-12-29T10:00:00Z";

    // =========================================================================
    // 1. Tracked insertion
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("Hello ");
        TextRun r = p.add_tracked_insertion("World", {.bold = true}, alice);
        TEST_CHECK(r.is_valid());
        TEST_CHECK(r.is_bold());
        TEST_CHECK(r.text() == "World");
        TEST_CHECK(p.text() == "Hello World");

        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::Insert);
        TEST_CHECK(revs[0].author == "Alice");
        TEST_CHECK(revs[0].date_iso8601 == "2026-12-29T10:00:00Z");
        TEST_CHECK(revs[0].text == "World");
        TEST_CHECK(!revs[0].paragraph_mark);
        TEST_CHECK(revs[0].id > 0);

        pugi::xml_node ins = p.raw_node().child("w:ins");
        TEST_CHECK(static_cast<bool>(ins));
        TEST_CHECK(ins.attribute("w:id").as_int() == revs[0].id);
        TEST_CHECK(std::string_view(ins.attribute("w:author").as_string()) == "Alice");
        TEST_CHECK(std::string_view(ins.attribute("w:date").as_string()) == "2026-12-29T10:00:00Z");
        TEST_CHECK(ins.child("w:r").child("w:rPr").child("w:b"));

        // Defaults: author "ooxpress", non-empty automatic date, unique ids
        Paragraph p2 = doc.add_paragraph("x");
        TextRun r2 = p2.add_tracked_insertion("y");
        TEST_CHECK(r2.is_valid());
        auto revs2 = p2.revisions();
        TEST_CHECK(revs2.size() == 1);
        TEST_CHECK(revs2[0].author == "ooxpress");
        TEST_CHECK(!revs2[0].date_iso8601.empty());
        TEST_CHECK(revs2[0].id > revs[0].id);
        // Paragraph::revisions is local to the paragraph
        TEST_CHECK(p.revisions().size() == 1);
        // Document::revisions sees both
        TEST_CHECK(doc.revisions().size() == 2);

        // Embedded NUL: rejected before any DOM mutation
        Paragraph pn = doc.add_paragraph("base");
        const std::size_t before = pn.revisions().size();
        TextRun bad = pn.add_tracked_insertion(std::string("a\0b", 3));
        TEST_CHECK(!bad.is_valid());
        TEST_CHECK(pn.text() == "base");
        TEST_CHECK(pn.revisions().size() == before);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
    }

    // =========================================================================
    // 2. Tracked deletion (appending deleted content) and reject/accept
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("Keep ");
        TextRun rd = p.add_tracked_deletion("deleted", {.italic = true}, alice);
        TEST_CHECK(rd.is_valid());
        TEST_CHECK(p.text() == "Keep "); // deleted content is not visible

        pugi::xml_node del = p.raw_node().child("w:del");
        TEST_CHECK(static_cast<bool>(del));
        pugi::xml_node dr = del.child("w:r");
        TEST_CHECK(static_cast<bool>(dr.child("w:delText")));
        TEST_CHECK(std::string_view(dr.child("w:delText").child_value()) == "deleted");
        TEST_CHECK(!dr.child("w:t"));
        TEST_CHECK(static_cast<bool>(dr.child("w:rPr").child("w:i")));

        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::Delete);
        TEST_CHECK(revs[0].text == "deleted");
        TEST_CHECK(revs[0].author == "Alice");

        // Reject restores visible text and removes the w:del wrapper; the run survives
        TEST_CHECK(doc.reject_revision(revs[0].id));
        TEST_CHECK(p.text() == "Keep deleted");
        TEST_CHECK(!p.raw_node().child("w:del"));
        TEST_CHECK(p.revisions().empty());
        TEST_CHECK(!doc.reject_revision(revs[0].id));
        TEST_CHECK(rd.is_valid());
        TEST_CHECK(rd.text() == "deleted");

        // Accept removes the deleted content permanently and invalidates its wrapper
        TextRun rd2 = p.add_tracked_deletion(" again", {}, alice);
        TEST_CHECK(rd2.is_valid());
        auto revs2 = p.revisions();
        TEST_CHECK(revs2.size() == 1);
        TEST_CHECK(doc.accept_revision(revs2[0].id));
        TEST_CHECK(p.text() == "Keep deleted");
        TEST_CHECK(!p.raw_node().child("w:del"));
        TEST_CHECK(p.revisions().empty());
        TEST_CHECK(!rd2.is_valid());
    }

    // =========================================================================
    // 3. Tracked replacement and tracked deletion of existing text
    // =========================================================================
    {
        // Simple replacement inside one run
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("The quick brown fox");
        TEST_CHECK(p.replace_text_tracked("quick", "slow", alice) == 1);
        TEST_CHECK(p.text() == "The slow brown fox");
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 2);
        bool has_del = false;
        bool has_ins = false;
        for (const auto& rv : revs) {
            if (rv.kind == RevisionKind::Delete && rv.text == "quick") has_del = true;
            if (rv.kind == RevisionKind::Insert && rv.text == "slow") has_ins = true;
        }
        TEST_CHECK(has_del && has_ins);
        TEST_CHECK(p.raw_node().child("w:del").child("w:r").child("w:delText"));
        TEST_CHECK(p.raw_node().child("w:ins").child("w:r").child("w:t"));
        // Rejecting all restores the original text
        doc.reject_all_revisions();
        TEST_CHECK(p.text() == "The quick brown fox");
        TEST_CHECK(p.revisions().empty());
        // Accepting all keeps the replacement
        TEST_CHECK(p.replace_text_tracked("quick", "slow", alice) == 1);
        doc.accept_all_revisions();
        TEST_CHECK(p.text() == "The slow brown fox");
        TEST_CHECK(p.revisions().empty());
    }
    {
        // Partial run split: prefix / del / ins / suffix
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("abcdef", {.bold = false});
        TextRun original_run = p.runs()[0];
        TEST_CHECK(original_run.is_valid());
        TEST_CHECK(p.replace_text_tracked("cd", "CD", alice) == 1);
        TEST_CHECK(p.text() == "abCDef");
        TEST_CHECK(!original_run.is_valid()); // matched runs are retired and recreated split
        pugi::xml_node node = p.raw_node();
        TEST_CHECK(std::string_view(node.child("w:r").child("w:t").child_value()) == "ab");
        TEST_CHECK(std::string_view(node.child("w:del").child("w:r").child("w:delText").child_value()) == "cd");
        TEST_CHECK(std::string_view(node.child("w:ins").child("w:r").child("w:t").child_value()) == "CD");
        const auto revs = p.revisions();
        TEST_CHECK(revs.size() == 2);
        // Rejecting only the deletion restores "cd" next to the inserted "CD"
        int del_id = 0;
        for (const auto& rv : revs) {
            if (rv.kind == RevisionKind::Delete) del_id = rv.id;
        }
        TEST_CHECK(del_id > 0);
        TEST_CHECK(doc.reject_revision(del_id));
        TEST_CHECK(p.text() == "abcdCDef");
    }
    {
        // Multiple occurrences and replacement with empty text (delete_text_tracked)
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("foo bar foo baz foo");
        TEST_CHECK(p.replace_text_tracked("foo", "X", alice) == 3);
        TEST_CHECK(p.text() == "X bar X baz X");
        TEST_CHECK(count_children_named(p.raw_node(), "w:del") == 3);
        TEST_CHECK(count_children_named(p.raw_node(), "w:ins") == 3);

        Paragraph pd = doc.add_paragraph("one two one");
        TEST_CHECK(pd.delete_text_tracked("one", alice) == 2);
        TEST_CHECK(pd.text() == " two ");
        TEST_CHECK(count_children_named(pd.raw_node(), "w:del") == 2);
        TEST_CHECK(count_children_named(pd.raw_node(), "w:ins") == 0);
        doc.reject_all_revisions();
        TEST_CHECK(pd.text() == "one two one");
        TEST_CHECK(p.text() == "foo bar foo baz foo");
    }
    {
        // Match spanning several runs with different formatting
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph();
        p.add_run("Hello ");
        p.add_run("big", {.bold = true});
        p.add_run(" world");
        TEST_CHECK(p.replace_text_tracked("Hello big world", "Hi", alice) == 1);
        TEST_CHECK(p.text() == "Hi");
        pugi::xml_node del = p.raw_node().child("w:del");
        TEST_CHECK(static_cast<bool>(del));
        TEST_CHECK(count_children_named(del, "w:r") == 3);
        bool bold_deleted = false;
        for (pugi::xml_node r : del.children("w:r")) {
            if (r.child("w:rPr").child("w:b")) bold_deleted = true;
        }
        TEST_CHECK(bold_deleted);
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 2);
        bool del_text_ok = false;
        bool ins_text_ok = false;
        for (const auto& rv : revs) {
            if (rv.kind == RevisionKind::Delete && rv.text == "Hello big world") del_text_ok = true;
            if (rv.kind == RevisionKind::Insert && rv.text == "Hi") ins_text_ok = true;
        }
        TEST_CHECK(del_text_ok && ins_text_ok);
    }
    {
        // Replacement inherits the first matched run's formatting unless replacement_style is set
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph();
        p.add_run("abc", {.bold = true});
        TEST_CHECK(p.replace_text_tracked("b", "B", alice) == 1);
        pugi::xml_node ins_run = p.raw_node().child("w:ins").child("w:r");
        TEST_CHECK(static_cast<bool>(ins_run.child("w:rPr").child("w:b")));
        TEST_CHECK(p.text() == "aBc");

        Paragraph p2 = doc.add_paragraph("abc");
        TEST_CHECK(p2.replace_text_tracked("b", "B", alice, {.italic = true}) == 1);
        pugi::xml_node ins_run2 = p2.raw_node().child("w:ins").child("w:r");
        TEST_CHECK(static_cast<bool>(ins_run2.child("w:rPr").child("w:i")));
        TEST_CHECK(!ins_run2.child("w:rPr").child("w:b"));
    }
    {
        // Not found / invalid arguments / no infinite loop when replacement contains the needle
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("hello");
        TEST_CHECK(p.replace_text_tracked("zzz", "x", alice) == 0);
        TEST_CHECK(p.revisions().empty());
        TEST_CHECK(p.text() == "hello");
        TEST_CHECK(p.replace_text_tracked("", "x", alice) == 0);

        TEST_CHECK(p.replace_text_tracked("h", std::string("x\0y", 3), alice) == 0);
        TEST_CHECK(p.text() == "hello");
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);

        Paragraph pl = doc.add_paragraph("a");
        TEST_CHECK(pl.replace_text_tracked("a", "aa", alice) == 1);
        TEST_CHECK(pl.text() == "aa");
        TEST_CHECK(pl.revisions().size() == 2);
    }
    {
        // Hyperlink content is opaque for tracked replacement and stays untouched
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("plain ");
        TEST_CHECK(static_cast<bool>(doc.add_hyperlink(p, "link", "https://example.com")));
        TEST_CHECK(p.text() == "plain link");
        TEST_CHECK(p.replace_text_tracked("plain", "PLAIN", alice) == 1);
        TEST_CHECK(p.text() == "PLAIN link");
        TEST_CHECK(p.replace_text_tracked("link", "LINK", alice) == 0);
        TEST_CHECK(p.replace_text_tracked("PLAIN link", "X", alice) == 0);
        TEST_CHECK(p.text() == "PLAIN link");
        TEST_CHECK(p.hyperlinks().size() == 1);
        TEST_CHECK(p.hyperlinks()[0].text == "link");
    }

    // =========================================================================
    // 4. Tracked formatting changes: rPrChange and pPrChange
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph();
        TextRun run = p.add_run("styled", {.bold = true});
        run.set_style_tracked({.bold = false, .italic = true}, alice);
        TEST_CHECK(run.is_italic());
        TEST_CHECK(!run.is_bold());
        pugi::xml_node rPr = run.raw_node().child("w:rPr");
        pugi::xml_node change = rPr.child("w:rPrChange");
        TEST_CHECK(static_cast<bool>(change));
        TEST_CHECK(static_cast<bool>(change.child("w:rPr").child("w:b")));
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::RunFormatChange);
        TEST_CHECK(revs[0].author == "Alice");
        TEST_CHECK(revs[0].text.empty());
        const int change_id = revs[0].id;
        TEST_CHECK(doc.reject_revision(change_id));
        TEST_CHECK(run.is_bold());
        TEST_CHECK(!run.is_italic());
        TEST_CHECK(!run.raw_node().child("w:rPr").child("w:rPrChange"));
        TEST_CHECK(p.revisions().empty());

        // Accept keeps the new formatting
        run.set_style_tracked({.underline = true}, alice);
        auto revs2 = p.revisions();
        TEST_CHECK(revs2.size() == 1);
        TEST_CHECK(doc.accept_revision(revs2[0].id));
        TEST_CHECK(run.is_underline());
        TEST_CHECK(!run.is_bold());
        TEST_CHECK(p.revisions().empty());
    }
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("para");
        p.set_alignment(Alignment::Left);
        p.set_alignment_tracked(Alignment::Center, alice);
        TEST_CHECK(p.alignment() == Alignment::Center);
        pugi::xml_node pPr = p.raw_node().child("w:pPr");
        TEST_CHECK(static_cast<bool>(pPr.child("w:pPrChange")));
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::ParagraphFormatChange);
        TEST_CHECK(doc.reject_revision(revs[0].id));
        TEST_CHECK(p.alignment() == Alignment::Left);
        TEST_CHECK(!p.raw_node().child("w:pPr").child("w:pPrChange"));
        TEST_CHECK(p.revisions().empty());

        p.set_alignment_tracked(Alignment::Right, alice);
        auto revs2 = p.revisions();
        TEST_CHECK(revs2.size() == 1);
        TEST_CHECK(doc.accept_revision(revs2[0].id));
        TEST_CHECK(p.alignment() == Alignment::Right);
        TEST_CHECK(p.revisions().empty());
    }
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("spaced");
        p.set_spacing(6.0, 6.0);
        p.set_spacing_tracked(12.0, 18.0, 1.5, alice);
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::ParagraphFormatChange);
        pugi::xml_node sp = p.raw_node().child("w:pPr").child("w:spacing");
        TEST_CHECK(std::string_view(sp.attribute("w:before").as_string()) == "240");
        TEST_CHECK(std::string_view(sp.attribute("w:after").as_string()) == "360");
        TEST_CHECK(doc.reject_revision(revs[0].id));
        sp = p.raw_node().child("w:pPr").child("w:spacing");
        TEST_CHECK(std::string_view(sp.attribute("w:before").as_string()) == "120");
        TEST_CHECK(std::string_view(sp.attribute("w:after").as_string()) == "120");
        TEST_CHECK(p.revisions().empty());
    }

    // =========================================================================
    // 5. Paragraph deletion (paragraph mark revision) and accept/reject
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p1 = doc.add_paragraph("First");
        Paragraph p2 = doc.add_paragraph("Second");
        TEST_CHECK(p1.delete_paragraph_tracked(alice));
        TEST_CHECK(p1.text().empty());
        TEST_CHECK(!p1.delete_paragraph_tracked(alice)); // already deleted
        pugi::xml_node mark = p1.raw_node().child("w:pPr").child("w:rPr").child("w:del");
        TEST_CHECK(static_cast<bool>(mark));
        TEST_CHECK(std::string_view(mark.attribute("w:author").as_string()) == "Alice");

        auto revs = doc.revisions();
        TEST_CHECK(revs.size() == 2);
        int mark_rev = 0;
        int text_rev = 0;
        for (const auto& rv : revs) {
            if (rv.paragraph_mark) {
                TEST_CHECK(rv.kind == RevisionKind::Delete);
                mark_rev = rv.id;
            } else {
                TEST_CHECK(rv.kind == RevisionKind::Delete);
                TEST_CHECK(rv.text == "First");
                text_rev = rv.id;
            }
        }
        TEST_CHECK(mark_rev > 0 && text_rev > 0 && mark_rev != text_rev);

        // Reject all: paragraph and its text are restored
        doc.reject_all_revisions();
        TEST_CHECK(doc.revisions().empty());
        TEST_CHECK(doc.paragraphs().size() == 2);
        TEST_CHECK(doc.paragraphs()[0].text() == "First");
        TEST_CHECK(doc.paragraphs()[1].text() == "Second");

        // Accept all: the paragraph mark and the deleted runs are removed; paragraphs merge
        Paragraph q1 = doc.paragraphs()[0];
        TEST_CHECK(q1.delete_paragraph_tracked(alice));
        doc.accept_all_revisions();
        TEST_CHECK(doc.revisions().empty());
        TEST_CHECK(doc.paragraphs().size() == 1);
        TEST_CHECK(doc.paragraphs()[0].text() == "Second");
    }
    {
        // Inserted paragraph mark parsed from a foreign document: reject merges paragraphs
        Document doc;
        doc.create_empty();
        Paragraph p1 = doc.add_paragraph("A");
        Paragraph p2 = doc.add_paragraph("B");
        (void)p2;
        pugi::xml_node p1_node = p1.raw_node();
        pugi::xml_node pPr = p1_node.prepend_child("w:pPr");
        pugi::xml_node rPr = pPr.append_child("w:rPr");
        pugi::xml_node ins = rPr.append_child("w:ins");
        ins.append_attribute("w:id") = 777;
        ins.append_attribute("w:author") = "Word";
        ins.append_attribute("w:date") = "2026-01-01T00:00:00Z";
        auto revs = doc.revisions();
        TEST_CHECK(revs.size() == 1);
        TEST_CHECK(revs[0].kind == RevisionKind::Insert);
        TEST_CHECK(revs[0].paragraph_mark);
        TEST_CHECK(revs[0].id == 777);
        TEST_CHECK(revs[0].text.empty());
        TEST_CHECK(doc.reject_revision(777));
        TEST_CHECK(doc.revisions().empty());
        TEST_CHECK(doc.paragraphs().size() == 1);
        TEST_CHECK(doc.paragraphs()[0].text() == "AB");

        // Accepting an inserted paragraph mark only removes the marker (no merge)
        Document doc2;
        doc2.create_empty();
        Paragraph a = doc2.add_paragraph("A");
        Paragraph b = doc2.add_paragraph("B");
        (void)b;
        pugi::xml_node a_node = a.raw_node();
        pugi::xml_node p2Pr = a_node.prepend_child("w:pPr");
        pugi::xml_node r2Pr = p2Pr.append_child("w:rPr");
        pugi::xml_node ins2 = r2Pr.append_child("w:ins");
        ins2.append_attribute("w:id") = 778;
        ins2.append_attribute("w:author") = "Word";
        ins2.append_attribute("w:date") = "2026-01-01T00:00:00Z";
        TEST_CHECK(doc2.accept_revision(778));
        TEST_CHECK(doc2.revisions().empty());
        TEST_CHECK(doc2.paragraphs().size() == 2);
        TEST_CHECK(doc2.paragraphs()[0].text() == "A");
        TEST_CHECK(doc2.paragraphs()[1].text() == "B");
    }

    // =========================================================================
    // 6. Document-wide traversal, headers, round-trip, id counter
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph body = doc.add_paragraph("body ");
        body.add_tracked_insertion("new");
        Header hdr = doc.header();
        Paragraph hp = hdr.add_paragraph("header ");
        hp.add_tracked_insertion("added", {.italic = true}, alice);
        Table tbl = doc.add_table(1, 2);
        tbl.cell(0, 0).set_text("cell ");
        Paragraph cp = tbl.cell(0, 0).paragraphs()[0];
        cp.add_tracked_deletion("gone", {}, alice);

        auto revs = doc.revisions();
        TEST_CHECK(revs.size() == 3);
        int header_rev = 0;
        for (const auto& rv : revs) {
            if (rv.text == "added") header_rev = rv.id;
        }
        TEST_CHECK(header_rev > 0);
        TEST_CHECK(doc.accept_revision(header_rev));
        TEST_CHECK(hdr.text().find("header added") != std::string::npos);
        TEST_CHECK(hdr.paragraphs()[0].revisions().empty());
        // Body and table revisions remain
        TEST_CHECK(doc.revisions().size() == 2);
        doc.accept_all_revisions();
        TEST_CHECK(doc.revisions().empty());
        TEST_CHECK(body.text() == "body new");
        TEST_CHECK(tbl.cell(0, 0).text() == "cell \n");

        // Invalid ids
        TEST_CHECK(!doc.accept_revision(999999));
        TEST_CHECK(!doc.reject_revision(-5));
    }
    {
        // Save / reopen preserves revisions and continues the id counter
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("base");
        TextRun ins = p.add_tracked_insertion(" one", {}, alice);
        TEST_CHECK(ins.is_valid());
        auto revs = p.revisions();
        TEST_CHECK(revs.size() == 1);
        const int first_id = revs[0].id;

        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        TEST_CHECK(!bytes.empty());
        const std::string xml = extract_part(bytes, "word/document.xml");
        TEST_CHECK(xml.find("w:ins w:id=") != std::string::npos);
        TEST_CHECK(xml.find("w:author=\"Alice\"") != std::string::npos);

        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        auto rrevs = reopened.revisions();
        TEST_CHECK(rrevs.size() == 1);
        TEST_CHECK(rrevs[0].id == first_id);
        TEST_CHECK(rrevs[0].text == " one");
        TEST_CHECK(reopened.paragraphs()[0].text() == "base one");
        Paragraph rp = reopened.paragraphs()[0];
        TextRun ins2 = rp.add_tracked_insertion(" two", {}, alice);
        TEST_CHECK(ins2.is_valid());
        auto rrevs2 = rp.revisions();
        TEST_CHECK(rrevs2.size() == 2);
        TEST_CHECK(rrevs2[1].id > first_id);
    }
    {
        // Round-trip of deleted content and a format change
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("alpha ");
        p.add_tracked_deletion("beta ", {}, alice);
        TextRun r = p.add_run("gamma", {.bold = true});
        r.set_style_tracked({.italic = true}, alice);
        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.paragraphs()[0].text() == "alpha gamma");
        auto revs = reopened.revisions();
        TEST_CHECK(revs.size() == 2);
        bool has_del = false;
        bool has_fmt = false;
        for (const auto& rv : revs) {
            if (rv.kind == RevisionKind::Delete && rv.text == "beta ") has_del = true;
            if (rv.kind == RevisionKind::RunFormatChange) has_fmt = true;
        }
        TEST_CHECK(has_del && has_fmt);
        // Reject all restores the deleted text and the old formatting
        reopened.reject_all_revisions();
        TEST_CHECK(reopened.paragraphs()[0].text() == "alpha beta gamma");
        bool gamma_found = false;
        for (const auto& run : reopened.paragraphs()[0].runs()) {
            if (run.text() == "gamma") {
                gamma_found = true;
                TEST_CHECK(run.is_bold());
                TEST_CHECK(!run.is_italic());
            }
        }
        TEST_CHECK(gamma_found);
    }
    {
        // Old accept_all_revisions_and_strip_comments still accepts tracked content and strips comments
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("x ");
        p.add_tracked_insertion("y");
        p.add_tracked_deletion("z");
        TEST_CHECK(doc.add_comment(p, "note") > 0);
        doc.accept_all_revisions_and_strip_comments();
        TEST_CHECK(doc.comments().empty());
        TEST_CHECK(doc.get_text().find("x y") != std::string::npos);
        TEST_CHECK(doc.get_text().find("z") == std::string::npos);
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_tracked_changes passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
