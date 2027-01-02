// Regression tests for the document toolkit audit fixes:
// - copy pass state shared across blocks: bookmark ranges, internal hyperlink anchors,
//   relationship cleanup and revision id uniqueness in clone/append/split/compare;
// - compare(): word-level diff for styled paragraphs, formatting preservation, clean
//   accept/reject for inserted/deleted tables and trailing paragraphs;
// - template engine: data-injected {{include:...}} / {{markdown:...}} placeholders are never executed;
// - HTML import: deep nesting does not lose content or overflow the stack, list items with
//   nested tables are not duplicated;
// - Markdown export/import round trip escaping; HTML list balance; heading offset clamping.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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

bool archive_has_prefix(const std::vector<std::uint8_t>& archive, std::string_view prefix) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) return false;
    bool found = false;
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count && !found; ++i) {
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&zip, i, &stat) && std::string_view(stat.m_filename).starts_with(prefix)) {
            found = true;
        }
    }
    mz_zip_reader_end(&zip);
    return found;
}

bool contains(const std::string& haystack, std::string_view needle) {
    return haystack.find(needle) != std::string::npos;
}

// Builds a minimal valid DOCX package from a raw word/document.xml body
std::vector<std::uint8_t> build_minimal_docx(const std::string& document_xml) {
    static constexpr char kContentTypes[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "</Types>";
    static constexpr char kRootRels[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "</Relationships>";
    mz_zip_archive zip{};
    std::memset(&zip, 0, sizeof(zip));
    std::vector<std::uint8_t> out;
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) return out;
    mz_zip_writer_add_mem(&zip, "[Content_Types].xml", kContentTypes, std::strlen(kContentTypes), 6);
    mz_zip_writer_add_mem(&zip, "_rels/.rels", kRootRels, std::strlen(kRootRels), 6);
    mz_zip_writer_add_mem(&zip, "word/document.xml", document_xml.data(), document_xml.size(), 6);
    void* buf = nullptr;
    std::size_t size = 0;
    if (mz_zip_writer_finalize_heap_archive(&zip, &buf, &size) && buf) {
        out.assign(static_cast<const std::uint8_t*>(buf), static_cast<const std::uint8_t*>(buf) + size);
        mz_free(buf);
    }
    mz_zip_writer_end(&zip);
    return out;
}

// Absolute wall-clock thresholds are meaningful only in optimized non-instrumented builds
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
constexpr double kTimingScale = 1.0;
#else
constexpr double kTimingScale = 20.0;
#endif

// A minimal package whose OPC part names use a different ASCII case than the canonical ones:
// OPC compares part names case-insensitively, so open() must find them.
std::vector<std::uint8_t> build_upper_case_docx() {
    static constexpr char kContentTypes[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "</Types>";
    static constexpr char kRootRels[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "</Relationships>";
    static constexpr char kDocRels[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" "
        "Target=\"styles.xml\"/>"
        "</Relationships>";
    static constexpr char kDocumentXml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
        "<w:p><w:r><w:t>CaseInsensitive</w:t></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
        "</w:body></w:document>";
    static constexpr char kStylesXml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:style w:type=\"paragraph\" w:styleId=\"CaseStyle\"><w:name w:val=\"Case Style\"/></w:style>"
        "</w:styles>";
    mz_zip_archive zip{};
    std::memset(&zip, 0, sizeof(zip));
    std::vector<std::uint8_t> out;
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) return out;
    mz_zip_writer_add_mem(&zip, "[CONTENT_TYPES].XML", kContentTypes, std::strlen(kContentTypes), 6);
    mz_zip_writer_add_mem(&zip, "_RELS/.RELS", kRootRels, std::strlen(kRootRels), 6);
    mz_zip_writer_add_mem(&zip, "WORD/DOCUMENT.XML", kDocumentXml, std::strlen(kDocumentXml), 6);
    mz_zip_writer_add_mem(&zip, "WORD/STYLES.XML", kStylesXml, std::strlen(kStylesXml), 6);
    mz_zip_writer_add_mem(&zip, "WORD/_RELS/DOCUMENT.XML.RELS", kDocRels, std::strlen(kDocRels), 6);
    void* buf = nullptr;
    std::size_t size = 0;
    if (mz_zip_writer_finalize_heap_archive(&zip, &buf, &size) && buf) {
        out.assign(static_cast<const std::uint8_t*>(buf), static_cast<const std::uint8_t*>(buf) + size);
        mz_free(buf);
    }
    mz_zip_writer_end(&zip);
    return out;
}

std::string make_bookmark_span_docx() {
    return
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
        "<w:p><w:bookmarkStart w:id=\"5\" w:name=\"BM_span\"/><w:r><w:t>first paragraph</w:t></w:r></w:p>"
        "<w:p><w:r><w:t>second paragraph</w:t></w:r><w:bookmarkEnd w:id=\"5\"/></w:p>"
        "<w:p><w:r><w:t>third paragraph</w:t></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
        "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\" "
        "w:header=\"720\" w:footer=\"720\" w:gutter=\"0\"/></w:sectPr>"
        "</w:body></w:document>";
}

} // namespace

int main() {
    using namespace ooxpress;

    // =========================================================================
    // 1. Bookmark spanning paragraphs survives clone/append/split; internal links keep targets
    // =========================================================================
    {
        const std::vector<std::uint8_t> src_bytes = build_minimal_docx(make_bookmark_span_docx());
        TEST_CHECK(!src_bytes.empty());

        Document src;
        TEST_CHECK(src.open_from_memory(src_bytes));

        auto check_span_xml = [&](const std::vector<std::uint8_t>& bytes) {
            const std::string xml = extract_part(bytes, "word/document.xml");
            TEST_CHECK(contains(xml, "<w:bookmarkStart w:id=\"1\" w:name=\"BM_span\"/>"));
            TEST_CHECK(contains(xml, "<w:bookmarkEnd w:id=\"1\"/>"));
            TEST_CHECK(!contains(xml, "BM_span_2"));
        };

        Document cloned = src.clone();
        check_span_xml(save_to_u8(cloned));

        Document appended;
        appended.create_empty();
        TEST_CHECK(appended.append_document(src));
        check_span_xml(save_to_u8(appended));

        std::vector<Document> parts = src.split_by_sections();
        TEST_CHECK(parts.size() == 1);
        if (parts.size() == 1) check_span_xml(save_to_u8(parts[0]));
    }
    {
        // Internal hyperlink anchor pointing to a bookmark in another paragraph
        Document src;
        src.create_empty();
        Paragraph p1 = src.add_paragraph("Go to ");
        (void)p1.add_internal_hyperlink("target", "target", {});
        Paragraph p2 = src.add_paragraph("Destination ");
        TEST_CHECK(src.add_bookmark(p2, "target") > 0);

        Document cloned = src.clone();
        const std::string clone_xml = extract_part(save_to_u8(cloned), "word/document.xml");
        TEST_CHECK(contains(clone_xml, "w:name=\"target\""));
        TEST_CHECK(contains(clone_xml, "w:anchor=\"target\""));
        TEST_CHECK(!contains(clone_xml, "target_2"));

        // Collision with a bookmark already present in the destination: both the copied
        // bookmark and the anchor that references it must be renamed together
        Document dst;
        dst.create_empty();
        Paragraph dst_p = dst.add_paragraph("Existing ");
        TEST_CHECK(dst.add_bookmark(dst_p, "target") > 0);
        TEST_CHECK(dst.append_document(src));
        const std::string dst_xml = extract_part(save_to_u8(dst), "word/document.xml");
        TEST_CHECK(contains(dst_xml, "w:name=\"target\""));
        TEST_CHECK(contains(dst_xml, "w:name=\"target_2\""));
        TEST_CHECK(contains(dst_xml, "w:anchor=\"target_2\""));
    }

    // =========================================================================
    // 2. Revision ids stay unique across clone/append
    // =========================================================================
    {
        Document d;
        d.create_empty();
        Paragraph p = d.add_paragraph("base ");
        (void)p.add_tracked_insertion("first", {}, {});

        Document cloned = d.clone();
        Paragraph cp = cloned.paragraphs().front();
        (void)cp.add_tracked_insertion("second", {}, {});
        std::unordered_set<int> ids;
        bool unique = true;
        for (const auto& r : cloned.revisions()) {
            if (!ids.insert(r.id).second) unique = false;
        }
        TEST_CHECK(unique);
        TEST_CHECK(ids.size() == 2);

        Document dst;
        dst.create_empty();
        Paragraph dp = dst.add_paragraph("x ");
        (void)dp.add_tracked_insertion("dst", {}, {});
        TEST_CHECK(dst.append_document(d));
        Paragraph dp2 = dst.paragraphs().back();
        (void)dp2.add_tracked_insertion("post", {}, {});
        ids.clear();
        unique = true;
        for (const auto& r : dst.revisions()) {
            if (!ids.insert(r.id).second) unique = false;
        }
        TEST_CHECK(unique);
        TEST_CHECK(ids.size() == 3);
    }

    // =========================================================================
    // 3. append_document with disabled options leaves no empty r:id / r:embed attributes
    // =========================================================================
    {
        static const std::uint8_t kPng[] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
            0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
            0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
            0x42, 0x60, 0x82};
        Document src;
        src.create_empty();
        Paragraph link_p = src.add_paragraph("Visit ");
        (void)src.add_hyperlink(link_p, "site", "https://example.com", {});
        Paragraph img_p = src.add_paragraph("Pic ");
        TEST_CHECK(src.add_image_from_memory(img_p, kPng, sizeof(kPng), "png", ImageOptions{16.0, 16.0}));

        Document dst;
        dst.create_empty();
        AppendOptions opts;
        opts.hyperlinks = false;
        opts.media = false;
        opts.charts = false;
        TEST_CHECK(dst.append_document(src, opts));
        const std::string xml = extract_part(save_to_u8(dst), "word/document.xml");
        TEST_CHECK(!contains(xml, "r:id=\"\""));
        TEST_CHECK(!contains(xml, "r:embed=\"\""));
        TEST_CHECK(!contains(xml, "r:link=\"\""));

        // With options enabled the link and the image are imported normally
        Document dst2;
        dst2.create_empty();
        TEST_CHECK(dst2.append_document(src));
        const std::string xml2 = extract_part(save_to_u8(dst2), "word/document.xml");
        TEST_CHECK(!contains(xml2, "r:id=\"\""));
        TEST_CHECK(!contains(xml2, "r:embed=\"\""));
        TEST_CHECK(contains(xml2, "https://example.com") ||
                   contains(extract_part(save_to_u8(dst2), "word/_rels/document.xml.rels"), "https://example.com"));
    }

    // =========================================================================
    // 4. compare(): styled headings get a word-level diff; formatting of equal tokens preserved
    // =========================================================================
    {
        Document original;
        original.create_empty();
        Paragraph oh = original.add_paragraph("Introduction one");
        oh.set_heading_level(1);

        Document modified;
        modified.create_empty();
        Paragraph mh = modified.add_paragraph("Introduction two");
        mh.set_heading_level(1);

        Document diff = Document::compare(original, modified);
        const auto revs = diff.revisions();
        TEST_CHECK(revs.size() == 2);
        bool has_del = false, has_ins = false;
        for (const auto& r : revs) {
            if (r.kind == RevisionKind::Delete && r.text == "one" && !r.paragraph_mark) has_del = true;
            if (r.kind == RevisionKind::Insert && r.text == "two" && !r.paragraph_mark) has_ins = true;
        }
        TEST_CHECK(has_del && has_ins);
        TEST_CHECK(diff.paragraphs().size() == 1);
        if (!diff.paragraphs().empty()) {
            TEST_CHECK(diff.paragraphs().front().heading_level() == 1);
        }
        Document accepted = diff.clone();
        accepted.accept_all_revisions();
        TEST_CHECK(accepted.get_text() == modified.get_text());
        TEST_CHECK(accepted.paragraphs().size() == 1);
        Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(rejected.get_text() == original.get_text());
        TEST_CHECK(rejected.paragraphs().size() == 1);
    }
    {
        // Equal text spanning a normal run and a bold run keeps the bold formatting
        Document original;
        original.create_empty();
        original.add_paragraph("alpha beta delta");

        Document modified;
        modified.create_empty();
        Paragraph mp = modified.add_paragraph();
        mp.add_run("alpha ", {});
        mp.add_run("beta", TextStyle{.bold = true});
        mp.add_run(" gamma", {});

        Document diff = Document::compare(original, modified);
        const std::string xml = extract_part(save_to_u8(diff), "word/document.xml");
        TEST_CHECK(contains(xml, "<w:b/>"));
        // "beta" must be inside the run that keeps the bold <w:rPr> (the run also records
        // the original non-bold properties in <w:rPrChange>)
        const std::size_t bpos = xml.find("<w:b/>");
        TEST_CHECK(bpos != std::string::npos);
        if (bpos != std::string::npos) {
            const std::size_t run_end = xml.find("</w:r>", bpos);
            const std::size_t beta_pos = xml.find(">beta<", bpos);
            TEST_CHECK(run_end != std::string::npos && beta_pos != std::string::npos && beta_pos < run_end);
        }
        Document accepted = diff.clone();
        accepted.accept_all_revisions();
        TEST_CHECK(accepted.get_text() == modified.get_text());
        Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(rejected.get_text() == original.get_text());
    }

    // =========================================================================
    // 5. compare(): accept/reject of tables and trailing paragraphs leaves no shells
    // =========================================================================
    {
        Document a;
        a.create_empty();
        a.add_paragraph("first");
        a.add_paragraph("last");

        Document b;
        b.create_empty();
        b.add_paragraph("first");
        Table t = b.add_table(2, 2);
        t.cell(0, 0).set_text("A");
        t.cell(0, 1).set_text("B");
        t.cell(1, 0).set_text("C");
        t.cell(1, 1).set_text("D");
        b.add_paragraph("last");

        Document rej = Document::compare(a, b);
        rej.reject_all_revisions();
        TEST_CHECK(rej.get_text() == a.get_text());
        TEST_CHECK(rej.tables().empty());

        Document acc = Document::compare(a, b);
        acc.accept_all_revisions();
        TEST_CHECK(acc.get_text() == b.get_text());
        TEST_CHECK(acc.tables().size() == 1);
    }
    {
        // Original has a table, modified does not: accepting the deletion removes the table
        Document a;
        a.create_empty();
        a.add_paragraph("first");
        {
            Table t = a.add_table(1, 2);
            t.cell(0, 0).set_text("X");
            t.cell(0, 1).set_text("Y");
        }
        a.add_paragraph("last");
        Document b;
        b.create_empty();
        b.add_paragraph("first");
        b.add_paragraph("last");

        Document acc = Document::compare(a, b);
        acc.accept_all_revisions();
        TEST_CHECK(acc.get_text() == b.get_text());
        TEST_CHECK(acc.tables().empty());

        Document rej = Document::compare(a, b);
        rej.reject_all_revisions();
        TEST_CHECK(rej.get_text() == a.get_text());
        TEST_CHECK(rej.tables().size() == 1);
    }
    {
        // Trailing paragraph removed / added
        Document a;
        a.create_empty();
        a.add_paragraph("keep");
        a.add_paragraph("extra last");
        Document b;
        b.create_empty();
        b.add_paragraph("keep");

        Document acc = Document::compare(a, b);
        acc.accept_all_revisions();
        TEST_CHECK(acc.get_text() == b.get_text());
        TEST_CHECK(acc.paragraphs().size() == 1);

        Document rej = Document::compare(b, a);
        rej.reject_all_revisions();
        TEST_CHECK(rej.get_text() == b.get_text());
        TEST_CHECK(rej.paragraphs().size() == 1);
    }

    // =========================================================================
    // 6. Template engine: placeholders injected by data are never executed
    // =========================================================================
    {
        Document secret;
        secret.create_empty();
        secret.add_paragraph("SECRET-TOKEN");
        const std::vector<std::uint8_t> secret_bytes = save_to_u8(secret);
        TEST_CHECK(!secret_bytes.empty());

        auto make_sub = [&]() {
            TemplateSubDocument sub;
            sub.data = secret_bytes;
            return sub;
        };

        // Via global replacement
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{x}}");
        TemplateContext ctx;
        ctx.replacements["x"] = "{{include:sub}}";
        ctx.sub_templates["sub"] = make_sub();
        doc.render_document(ctx);
        TEST_CHECK(contains(doc.get_text(), "{{include:sub}}"));
        TEST_CHECK(!contains(doc.get_text(), "SECRET-TOKEN"));

        // Via global replacement -> markdown fragment
        Document doc2;
        doc2.create_empty();
        doc2.add_paragraph("{{y}}");
        TemplateContext ctx2;
        ctx2.replacements["y"] = "{{markdown:md}}";
        ctx2.markdown_fragments["md"] = "# Injected heading";
        doc2.render_document(ctx2);
        TEST_CHECK(contains(doc2.get_text(), "{{markdown:md}}"));
        TEST_CHECK(!contains(doc2.get_text(), "Injected heading"));
        TEST_CHECK(!doc2.paragraphs().empty() && doc2.paragraphs().front().heading_level() == 0);

        // Via loop row data
        Document doc3;
        doc3.create_empty();
        doc3.add_paragraph("{{#items}}");
        doc3.add_paragraph("{{title}}");
        doc3.add_paragraph("{{/items}}");
        TemplateContext ctx3;
        ctx3.paragraph_blocks["items"] = {{{"title", "{{include:sub}}"}}};
        ctx3.sub_templates["sub"] = make_sub();
        doc3.render_document(ctx3);
        TEST_CHECK(contains(doc3.get_text(), "{{include:sub}}"));
        TEST_CHECK(!contains(doc3.get_text(), "SECRET-TOKEN"));

        // A placeholder that exists in the template text is still expanded (direct and in a loop)
        Document doc4;
        doc4.create_empty();
        doc4.add_paragraph("{{include:sub}}");
        TemplateContext ctx4;
        ctx4.sub_templates["sub"] = make_sub();
        doc4.render_document(ctx4);
        TEST_CHECK(contains(doc4.get_text(), "SECRET-TOKEN"));
        TEST_CHECK(!contains(doc4.get_text(), "{{include:sub}}"));

        Document doc5;
        doc5.create_empty();
        doc5.add_paragraph("{{#items}}");
        doc5.add_paragraph("{{include:sub}}");
        doc5.add_paragraph("{{/items}}");
        TemplateContext ctx5;
        ctx5.paragraph_blocks["items"] = {{{"k", "v"}}, {{"k", "w"}}};
        ctx5.sub_templates["sub"] = make_sub();
        doc5.render_document(ctx5);
        const std::string text5 = doc5.get_text();
        const std::size_t first = text5.find("SECRET-TOKEN");
        TEST_CHECK(first != std::string::npos);
        TEST_CHECK(first != std::string::npos && text5.find("SECRET-TOKEN", first + 1) != std::string::npos);
    }

    // =========================================================================
    // 7. HTML import: deep nesting keeps content, no stack overflow, no li duplication
    // =========================================================================
    {
        auto nested_html = [](int depth) {
            std::string html;
            html.reserve(static_cast<std::size_t>(depth) * 11 + 16);
            for (int i = 0; i < depth; ++i) html += "<div>";
            html += "deep";
            for (int i = 0; i < depth; ++i) html += "</div>";
            return html;
        };
        for (int depth : {100, 200, 50000}) {
            Document doc;
            doc.create_empty();
            const std::size_t blocks = doc.append_html(nested_html(depth));
            TEST_CHECK(blocks == 1);
            TEST_CHECK(doc.get_text().find("deep") != std::string::npos);
        }

        Document doc;
        doc.create_empty();
        (void)doc.append_html("<ul><li>Item<table><tr><td>Cell</td></tr></table></li></ul>");
        const std::string text = doc.get_text();
        const std::size_t item_count = [&]() {
            std::size_t count = 0;
            for (std::size_t pos = 0; (pos = text.find("Item", pos)) != std::string::npos; pos += 4) ++count;
            return count;
        }();
        TEST_CHECK(item_count == 1);
        TEST_CHECK(text.find("Cell") != std::string::npos);
    }

    // =========================================================================
    // 8. Markdown export/import round trip escaping and heading/list parsing
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        doc.add_paragraph("# not a heading");
        doc.add_paragraph("1. not a list");
        doc.add_paragraph("~~not strike~~");
        const std::string md = doc.to_markdown();

        Document back;
        back.create_empty();
        back.set_markdown(md);
        const auto paras = back.paragraphs();
        TEST_CHECK(paras.size() == 3);
        if (paras.size() == 3) {
            TEST_CHECK(paras[0].text() == "# not a heading" && paras[0].heading_level() == 0);
            TEST_CHECK(paras[1].text() == "1. not a list" && paras[1].list_type() == ListType::None);
            TEST_CHECK(paras[2].text() == "~~not strike~~");
            const auto runs = paras[2].runs();
            TEST_CHECK(runs.empty() || !runs.front().is_strikethrough());
        }

        // '#' inside a heading is part of the text; a closing sequence after whitespace is stripped
        Document h;
        h.create_empty();
        h.set_markdown("# C#\n\n## Title ##");
        const auto hparas = h.paragraphs();
        TEST_CHECK(hparas.size() == 2);
        if (hparas.size() == 2) {
            TEST_CHECK(hparas[0].text() == "C#" && hparas[0].heading_level() == 1);
            TEST_CHECK(hparas[1].text() == "Title" && hparas[1].heading_level() == 2);
        }
    }
    {
        // HTML export keeps list tags balanced even when the first list item is nested
        Document doc;
        doc.create_empty();
        doc.add_paragraph("nested first").set_list(ListType::Bulleted, 1);
        doc.add_paragraph("top level").set_list(ListType::Bulleted, 0);
        ExportOptions opts;
        opts.html_full_document = false;
        const std::string html = doc.to_html(opts);
        auto count_occurrences = [&](std::string_view needle) {
            std::size_t count = 0;
            for (std::size_t pos = 0; (pos = html.find(needle, pos)) != std::string::npos; pos += needle.size()) ++count;
            return count;
        };
        TEST_CHECK(count_occurrences("<ul>") == count_occurrences("</ul>"));
    }
    {
        // heading_offset is always clamped to 1..6 (per ExportOptions documentation)
        Document doc;
        doc.create_empty();
        Paragraph h = doc.add_paragraph("Title");
        h.set_heading_level(1);
        ExportOptions opts;
        opts.heading_offset = -10;
        const std::string md = doc.to_markdown(opts);
        TEST_CHECK(md.rfind("# Title", 0) == 0);
    }

    // =========================================================================
    // 9. Comment thread index stays consistent across mutations, save and reopen
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("review");
        const int c1 = doc.add_comment(p, "first");
        const int r1 = doc.add_comment_reply(c1, "reply");
        TEST_CHECK(c1 > 0 && r1 > 0);
        TEST_CHECK(doc.set_comment_resolved(c1, true));
        // New comment after the index was built is reflected incrementally
        const int c2 = doc.add_comment(p, "second");
        const int r2 = doc.add_comment_reply(c2, "reply2");
        TEST_CHECK(c2 > 0 && r2 > 0);
        TEST_CHECK(!doc.is_comment_resolved(c2));
        auto cs = doc.comments();
        TEST_CHECK(cs.size() == 4);
        if (cs.size() == 4) {
            TEST_CHECK(cs[0].parent_id == -1 && cs[1].parent_id == c1);
            TEST_CHECK(cs[2].parent_id == -1 && cs[3].parent_id == c2);
            TEST_CHECK(cs[0].resolved && cs[1].resolved && !cs[2].resolved && !cs[3].resolved);
        }

        // Save runs resource purging; reopen rebuilds the index from the parts
        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        auto rcs = reopened.comments();
        TEST_CHECK(rcs.size() == 4);
        if (rcs.size() == 4) {
            TEST_CHECK(rcs[0].resolved && rcs[1].resolved && !rcs[2].resolved);
            TEST_CHECK(rcs[1].parent_id == rcs[0].id && rcs[3].parent_id == rcs[2].id);
        }
        // Reply to a reply attaches to the thread root and inherits its resolved state
        const int r3 = rcs.size() == 4 ? reopened.add_comment_reply(rcs[1].id, "nested") : -1;
        TEST_CHECK(r3 > 0);
        auto rcs2 = reopened.comments();
        TEST_CHECK(rcs2.size() == 5);
        if (rcs2.size() == 5 && rcs.size() == 4) {
            TEST_CHECK(rcs2[4].parent_id == rcs[0].id && rcs2[4].resolved);
        }
    }

    // =========================================================================
    // 9b. Comment index is invalidated when save prunes orphaned comments
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("temporary");
        (void)doc.add_comment(p, "orphan after removal");
        (void)doc.comments(); // builds the thread index
        TEST_CHECK(doc.remove_paragraph(p));
        const std::vector<std::uint8_t> bytes = save_to_u8(doc); // purge removes the orphaned comment part
        TEST_CHECK(!bytes.empty());
        TEST_CHECK(doc.comments().empty());
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.comments().empty());
    }

    // =========================================================================
    // 10. compare(): many deleted list blocks (shared copy session, numbering imported once)
    // =========================================================================
    {
        Document a;
        a.create_empty();
        for (int i = 0; i < 30; ++i) {
            Paragraph p = a.add_paragraph("item " + std::to_string(i));
            p.set_list(ListType::Bulleted, 0);
        }
        Document b;
        b.create_empty();
        b.add_paragraph("keep");

        Document diff = Document::compare(a, b);
        Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(rejected.get_text() == a.get_text());
        TEST_CHECK(rejected.paragraphs().size() == 30);
        bool lists_ok = true;
        for (const auto& p : rejected.paragraphs()) {
            if (p.list_type() != ListType::Bulleted) lists_ok = false;
        }
        TEST_CHECK(lists_ok);

        Document accepted = diff.clone();
        accepted.accept_all_revisions();
        TEST_CHECK(accepted.get_text() == b.get_text());
        TEST_CHECK(accepted.paragraphs().size() == 1);
    }

    // =========================================================================
    // 11. accept_all_revisions / reject_all_revisions: one pass, nested revisions, linear time
    // =========================================================================
    {
        const std::string nested_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
            "<w:p><w:ins w:id=\"1\" w:author=\"A\" w:date=\"2026-01-01T00:00:00Z\">"
            "<w:r><w:t>outer</w:t></w:r>"
            "<w:del w:id=\"2\" w:author=\"A\" w:date=\"2026-01-01T00:00:00Z\">"
            "<w:r><w:delText>inner</w:delText></w:r></w:del></w:ins></w:p>"
            "<w:p><w:del w:id=\"3\" w:author=\"A\" w:date=\"2026-01-01T00:00:00Z\">"
            "<w:r><w:delText>lost</w:delText></w:r></w:del>"
            "<w:ins w:id=\"4\" w:author=\"A\" w:date=\"2026-01-01T00:00:00Z\">"
            "<w:r><w:t>new</w:t></w:r></w:ins></w:p>"
            "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
            "</w:body></w:document>";
        const std::vector<std::uint8_t> nested_bytes = build_minimal_docx(nested_xml);

        Document acc;
        TEST_CHECK(acc.open_from_memory(nested_bytes));
        acc.accept_all_revisions();
        TEST_CHECK(acc.revisions().empty());
        const std::string acc_text = acc.get_text();
        TEST_CHECK(contains(acc_text, "outer") && !contains(acc_text, "inner"));
        TEST_CHECK(!contains(acc_text, "lost") && contains(acc_text, "new"));

        Document rej;
        TEST_CHECK(rej.open_from_memory(nested_bytes));
        rej.reject_all_revisions();
        TEST_CHECK(rej.revisions().empty());
        const std::string rej_text = rej.get_text();
        TEST_CHECK(!contains(rej_text, "outer") && !contains(rej_text, "new") && contains(rej_text, "lost"));
    }
    {
        constexpr int kParagraphs = 1200;
        Document d;
        d.create_empty();
        for (int i = 0; i < kParagraphs; ++i) {
            Paragraph p = d.add_paragraph("base " + std::to_string(i));
            (void)p.add_tracked_insertion(" +", {}, {});
            (void)p.add_tracked_deletion(" -", {}, {});
        }
        TEST_CHECK(d.revisions().size() == static_cast<std::size_t>(kParagraphs) * 2);

        Document acc = d.clone();
        const auto t0 = std::chrono::steady_clock::now();
        acc.accept_all_revisions();
        const double accept_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        TEST_CHECK(acc.revisions().empty());
        TEST_CHECK(contains(acc.get_text(), "base 5 +"));
        TEST_CHECK(!contains(acc.get_text(), "base 5 -"));
        TEST_CHECK(accept_ms < 1000.0 * kTimingScale);

        Document rej = d.clone();
        const auto t1 = std::chrono::steady_clock::now();
        rej.reject_all_revisions();
        const double reject_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        TEST_CHECK(rej.revisions().empty());
        TEST_CHECK(contains(rej.get_text(), "base 5 -"));
        TEST_CHECK(!contains(rej.get_text(), "base 5 +"));
        TEST_CHECK(reject_ms < 1000.0 * kTimingScale);
    }

    // =========================================================================
    // 12. Markdown inline parser: pathological delimiter chains stay linear and keep the text
    // =========================================================================
    {
        const std::string brackets(40000, '[');
        const auto t0 = std::chrono::steady_clock::now();
        Document d;
        d.create_empty();
        (void)d.append_markdown(brackets);
        const double brackets_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        TEST_CHECK(brackets_ms < 1500.0 * kTimingScale);
        TEST_CHECK(d.get_text().find(brackets) != std::string::npos);

        std::string html;
        for (int i = 0; i < 12000; ++i) html += "<b>";
        const auto t1 = std::chrono::steady_clock::now();
        Document d2;
        d2.create_empty();
        (void)d2.append_markdown(html);
        const double html_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        TEST_CHECK(html_ms < 1500.0 * kTimingScale);
        TEST_CHECK(d2.get_text().find("<b><b>") != std::string::npos);
    }

    // =========================================================================
    // 13. open() finds OPC parts case-insensitively (ASCII case folding)
    // =========================================================================
    {
        const std::vector<std::uint8_t> bytes = build_upper_case_docx();
        TEST_CHECK(!bytes.empty());
        Document d;
        TEST_CHECK(d.open_from_memory(bytes));
        TEST_CHECK(contains(d.get_text(), "CaseInsensitive"));
        TEST_CHECK(d.has_style("CaseStyle"));

        const std::vector<std::uint8_t> saved = save_to_u8(d);
        TEST_CHECK(!saved.empty());
        TEST_CHECK(contains(extract_part(saved, "word/document.xml"), "CaseInsensitive"));
        TEST_CHECK(contains(extract_part(saved, "word/styles.xml"), "CaseStyle"));
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(saved));
        TEST_CHECK(contains(reopened.get_text(), "CaseInsensitive"));
        TEST_CHECK(reopened.has_style("CaseStyle"));
    }

    // =========================================================================
    // 14. compare(): formatting-only changes are tracked (w:rPrChange / w:pPrChange)
    // =========================================================================
    {
        // Bold applied to a word: one run-format revision; accept keeps bold, reject restores
        Document orig;
        orig.create_empty();
        orig.add_paragraph("Hello world");
        Document mod;
        mod.create_empty();
        Paragraph mp = mod.add_paragraph("Hello ");
        mp.add_run("world", TextStyle{.bold = true});

        Document diff = Document::compare(orig, mod);
        const auto revs = diff.revisions();
        TEST_CHECK(revs.size() == 1);
        if (!revs.empty()) {
            TEST_CHECK(revs[0].kind == RevisionKind::RunFormatChange && !revs[0].paragraph_mark);
        }
        TEST_CHECK(diff.get_text() == mod.get_text());

        auto run_bold = [](const Document& d) -> bool {
            auto paras = d.paragraphs();
            if (paras.empty()) return false;
            for (const TextRun& r : paras[0].runs()) {
                if (r.text() == "world") return r.is_bold();
            }
            return false;
        };
        Document acc = diff.clone();
        acc.accept_all_revisions();
        TEST_CHECK(acc.revisions().empty());
        TEST_CHECK(run_bold(acc));
        TEST_CHECK(acc.get_text() == mod.get_text());

        Document rej = diff.clone();
        rej.reject_all_revisions();
        TEST_CHECK(rej.revisions().empty());
        TEST_CHECK(!run_bold(rej));
        TEST_CHECK(rej.get_text() == orig.get_text());
    }
    {
        // Alignment-only change: paragraph-format revision
        Document orig;
        orig.create_empty();
        Paragraph op = orig.add_paragraph("Centered?");
        (void)op;
        Document mod;
        mod.create_empty();
        Paragraph mp = mod.add_paragraph("Centered?");
        mp.set_alignment(Alignment::Center);

        Document diff = Document::compare(orig, mod);
        const auto revs = diff.revisions();
        TEST_CHECK(revs.size() == 1);
        if (!revs.empty()) {
            TEST_CHECK(revs[0].kind == RevisionKind::ParagraphFormatChange && !revs[0].paragraph_mark);
        }
        Document acc = diff.clone();
        acc.accept_all_revisions();
        TEST_CHECK(acc.revisions().empty());
        TEST_CHECK(acc.paragraphs().size() == 1 && acc.paragraphs()[0].alignment() == Alignment::Center);
        Document rej = diff.clone();
        rej.reject_all_revisions();
        TEST_CHECK(rej.revisions().empty());
        TEST_CHECK(rej.paragraphs().size() == 1 && rej.paragraphs()[0].alignment() == Alignment::Left);
        TEST_CHECK(diff.get_text() == mod.get_text());
    }
    {
        // Text change combined with a formatting change on the equal part
        Document orig;
        orig.create_empty();
        orig.add_paragraph("alpha beta delta");
        Document mod;
        mod.create_empty();
        Paragraph mp = mod.add_paragraph();
        mp.add_run("alpha ", {});
        mp.add_run("beta", TextStyle{.italic = true});
        mp.add_run(" gamma", {});

        Document diff = Document::compare(orig, mod);
        const auto revs = diff.revisions();
        bool has_fmt = false, has_del = false, has_ins = false;
        for (const auto& r : revs) {
            if (r.kind == RevisionKind::RunFormatChange) has_fmt = true;
            if (r.kind == RevisionKind::Delete && r.text == "delta") has_del = true;
            if (r.kind == RevisionKind::Insert && r.text == "gamma") has_ins = true;
        }
        TEST_CHECK(has_fmt && has_del && has_ins);
        auto run_italic = [](const Document& d) -> bool {
            auto paras = d.paragraphs();
            if (paras.empty()) return false;
            for (const TextRun& r : paras[0].runs()) {
                if (r.text() == "beta") return r.is_italic();
            }
            return false;
        };
        Document acc = diff.clone();
        acc.accept_all_revisions();
        TEST_CHECK(acc.revisions().empty());
        TEST_CHECK(acc.get_text() == mod.get_text());
        TEST_CHECK(run_italic(acc));
        Document rej = diff.clone();
        rej.reject_all_revisions();
        TEST_CHECK(rej.revisions().empty());
        TEST_CHECK(rej.get_text() == orig.get_text());
        TEST_CHECK(!run_italic(rej));
    }
    {
        // Equal table with a formatted cell: cell paragraph formatting is tracked
        Document orig;
        orig.create_empty();
        Table t1 = orig.add_table(1, 2);
        t1.cell(0, 0).set_text("A");
        t1.cell(0, 1).set_text("B");
        Document mod;
        mod.create_empty();
        Table t2 = mod.add_table(1, 2);
        t2.cell(0, 0).set_text("A", TextStyle{.bold = true});
        t2.cell(0, 1).set_text("B");

        Document diff = Document::compare(orig, mod);
        const auto revs = diff.revisions();
        TEST_CHECK(revs.size() == 1 && revs[0].kind == RevisionKind::RunFormatChange);
        auto cell_bold = [](const Document& d) -> bool {
            auto tables = d.tables();
            if (tables.empty()) return false;
            const Table& t = tables[0];
            auto paras = t.cell(0, 0).paragraphs();
            if (paras.empty()) return false;
            auto runs = paras[0].runs();
            return !runs.empty() && runs.front().is_bold();
        };
        Document acc = diff.clone();
        acc.accept_all_revisions();
        TEST_CHECK(cell_bold(acc));
        Document rej = diff.clone();
        rej.reject_all_revisions();
        TEST_CHECK(!cell_bold(rej));
    }
    {
        // Paragraph-level change on a non-plain paragraph (hyperlink): pPrChange only
        Document orig;
        orig.create_empty();
        Paragraph op = orig.add_paragraph("see ");
        (void)orig.add_hyperlink(op, "link", "https://example.com", {});
        Document mod;
        mod.create_empty();
        Paragraph mp = mod.add_paragraph("see ");
        (void)mod.add_hyperlink(mp, "link", "https://example.com", {});
        mp.set_alignment(Alignment::Right);
        Document diff = Document::compare(orig, mod);
        const auto revs = diff.revisions();
        TEST_CHECK(revs.size() == 1 && revs[0].kind == RevisionKind::ParagraphFormatChange);
        Document acc = diff.clone();
        acc.accept_all_revisions();
        TEST_CHECK(acc.paragraphs().size() == 1 && acc.paragraphs()[0].alignment() == Alignment::Right);
        TEST_CHECK(acc.hyperlinks().size() == 1);
        Document rej = diff.clone();
        rej.reject_all_revisions();
        TEST_CHECK(rej.paragraphs().size() == 1 && rej.paragraphs()[0].alignment() == Alignment::Left);
        TEST_CHECK(rej.hyperlinks().size() == 1);
    }

    // =========================================================================
    // 15. compare() carries headers/footers, notes and comments of `modified`
    // =========================================================================
    {
        static const std::uint8_t kPng[] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
            0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
            0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
            0x42, 0x60, 0x82};
        Document modified;
        modified.create_empty();
        modified.set_properties({.title = "CompareMeta"});
        Paragraph bp = modified.add_paragraph("Body text");
        Header hdr = modified.header();
        Paragraph hp = hdr.add_paragraph("Header text ");
        TEST_CHECK(modified.add_image_from_memory(hp, kPng, sizeof(kPng), "png", ImageOptions{8.0, 8.0}));
        TEST_CHECK(modified.add_footnote(bp, "Footnote text") > 0);
        const int cid = modified.add_comment(bp, "Comment text", "A", "A");
        TEST_CHECK(cid > 0);
        TEST_CHECK(modified.add_comment_reply(cid, "Reply text", "B", "B") > 0);

        // Load through memory so the header image becomes a lazy source-archive entry
        const std::vector<std::uint8_t> modified_bytes = save_to_u8(modified);
        TEST_CHECK(!modified_bytes.empty());
        Document loaded;
        TEST_CHECK(loaded.open_from_memory(modified_bytes));

        Document orig;
        orig.create_empty();
        orig.add_paragraph("Body text");

        Document diff = Document::compare(orig, loaded);
        TEST_CHECK(diff.has_header());
        TEST_CHECK(contains(diff.header().text(), "Header text"));
        TEST_CHECK(diff.footnotes().size() == 1);
        const auto comments = diff.comments();
        TEST_CHECK(comments.size() == 2);
        if (comments.size() == 2) {
            TEST_CHECK(comments[0].text == "Comment text" && comments[1].parent_id == comments[0].id);
        }

        // The result saves (lazy header media materialized) and keeps the parts on reopen
        const std::vector<std::uint8_t> result_bytes = save_to_u8(diff);
        TEST_CHECK(!result_bytes.empty());
        TEST_CHECK(archive_has_prefix(result_bytes, "word/media/"));
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(result_bytes));
        TEST_CHECK(reopened.has_header());
        TEST_CHECK(contains(reopened.header().text(), "Header text"));
        TEST_CHECK(reopened.footnotes().size() == 1);
        TEST_CHECK(reopened.comments().size() == 2);
        TEST_CHECK(reopened.get_text().find("Body text") != std::string::npos);
    }

    // =========================================================================
    // 16. Exports descend into top-level content controls (w:sdt)
    // =========================================================================
    {
        const std::string sdt_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
            "<w:p><w:r><w:t>Before</w:t></w:r></w:p>"
            "<w:sdt><w:sdtPr><w:id w:val=\"123\"/></w:sdtPr><w:sdtContent>"
            "<w:p><w:r><w:t>Inside</w:t></w:r></w:p>"
            "<w:tbl><w:tblGrid><w:gridCol w:w=\"2000\"/><w:gridCol w:w=\"2000\"/></w:tblGrid>"
            "<w:tr><w:tc><w:p><w:r><w:t>CellA</w:t></w:r></w:p></w:tc>"
            "<w:tc><w:p><w:r><w:t>CellB</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
            "</w:sdtContent></w:sdt>"
            "<w:p><w:r><w:t>After</w:t></w:r></w:p>"
            "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
            "</w:body></w:document>";
        Document doc;
        TEST_CHECK(doc.open_from_memory(build_minimal_docx(sdt_xml)));
        const std::string md = doc.to_markdown();
        TEST_CHECK(contains(md, "Before") && contains(md, "Inside") && contains(md, "After"));
        TEST_CHECK(contains(md, "| CellA | CellB |"));
        const std::string html = doc.to_html();
        TEST_CHECK(contains(html, "<p>Inside</p>") && contains(html, "<td>CellA</td>"));
        const std::string json = doc.to_json();
        TEST_CHECK(contains(json, "\"text\":\"Inside\"") && contains(json, "\"type\":\"table\""));
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_9 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_9: %d failures\n", g_failures);
    return 1;
}
