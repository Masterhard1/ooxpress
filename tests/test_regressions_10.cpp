// Regression tests for the document toolkit round-6 audit fixes:
// - charts loaded from a file/memory keep their .rels and embedded workbook through
//   clone/append/compare/split;
// - the comment thread cache is dropped on body/table mutations and a reply to a comment
//   whose anchor was removed fails instead of writing into a detached paragraph;
// - compare() keeps numbering.xml of `modified`, detects inline structure differences with
//   the same visible text, and wraps hyperlink content inside valid revision elements;
// - append/clone/split import numbering referenced by imported styles;
// - Markdown hard breaks and literal HTML entities survive a round trip;
// - entity decoding and lone '<' handling in HTML are linear;
// - replace_text_tracked() and append_document() with many unique lists scale linearly;
// - nested revisions are reported by revisions() and resolvable by id.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <unordered_set>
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

std::vector<std::uint8_t> build_zip(const std::vector<std::pair<std::string, std::string>>& parts) {
    mz_zip_archive zip{};
    std::memset(&zip, 0, sizeof(zip));
    std::vector<std::uint8_t> out;
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) return out;
    for (const auto& [name, data] : parts) {
        mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(), 6);
    }
    void* buf = nullptr;
    std::size_t size = 0;
    if (mz_zip_writer_finalize_heap_archive(&zip, &buf, &size) && buf) {
        out.assign(static_cast<const std::uint8_t*>(buf), static_cast<const std::uint8_t*>(buf) + size);
        mz_free(buf);
    }
    mz_zip_writer_end(&zip);
    return out;
}

pugi::xml_node find_desc(pugi::xml_node root, std::string_view name) {
    for (pugi::xml_node c : root.children()) {
        if (c.type() != pugi::node_element) continue;
        if (std::string_view(c.name()) == name) return c;
        if (pugi::xml_node found = find_desc(c, name)) return found;
    }
    return {};
}

bool has_desc(pugi::xml_node root, std::string_view name) {
    return static_cast<bool>(find_desc(root, name));
}

std::vector<pugi::xml_node> all_desc(pugi::xml_node root, std::string_view name) {
    std::vector<pugi::xml_node> out;
    std::vector<pugi::xml_node> stack{root};
    while (!stack.empty()) {
        pugi::xml_node cur = stack.back();
        stack.pop_back();
        for (pugi::xml_node c : cur.children()) {
            if (c.type() != pugi::node_element) continue;
            if (std::string_view(c.name()) == name) out.push_back(c);
            stack.push_back(c);
        }
    }
    return out;
}

// Package with a paragraph style carrying its own w:numPr/w:numId reference and a numbering
// definition for that numId.
std::vector<std::uint8_t> build_style_numbering_docx() {
    static constexpr char kContentTypes[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/numbering.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>"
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
        "<Relationship Id=\"rId2\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" "
        "Target=\"numbering.xml\"/>"
        "</Relationships>";
    static constexpr char kDocumentXml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
        "<w:p><w:pPr><w:pStyle w:val=\"MyList\"/></w:pPr><w:r><w:t>Item</w:t></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
        "</w:body></w:document>";
    static constexpr char kStylesXml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"MyList\"><w:name w:val=\"My List\"/>"
        "<w:basedOn w:val=\"Normal\"/>"
        "<w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"5\"/></w:numPr></w:pPr>"
        "</w:style>"
        "</w:styles>";
    static constexpr char kNumberingXml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:abstractNum w:abstractNumId=\"0\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"
        "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
        "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/>"
        "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
        "</w:abstractNum>"
        "<w:num w:numId=\"5\"><w:abstractNumId w:val=\"0\"/></w:num>"
        "</w:numbering>";
    return build_zip({
        {"[Content_Types].xml", kContentTypes},
        {"_rels/.rels", kRootRels},
        {"word/_rels/document.xml.rels", kDocRels},
        {"word/document.xml", kDocumentXml},
        {"word/styles.xml", kStylesXml},
        {"word/numbering.xml", kNumberingXml},
    });
}

bool style_list_reference_is_defined(const std::vector<std::uint8_t>& bytes) {
    const std::string styles_xml = extract_part(bytes, "word/styles.xml");
    const std::string numbering_xml = extract_part(bytes, "word/numbering.xml");
    if (styles_xml.empty() || numbering_xml.empty()) return false;
    pugi::xml_document styles;
    pugi::xml_document numbering;
    if (!styles.load_string(styles_xml.c_str()) || !numbering.load_string(numbering_xml.c_str())) return false;
    int style_num_id = -1;
    // locate the MyList style anywhere in the tree
    std::vector<pugi::xml_node> stack{styles.root()};
    while (!stack.empty() && style_num_id < 0) {
        pugi::xml_node cur = stack.back();
        stack.pop_back();
        for (pugi::xml_node c : cur.children()) {
            if (c.type() != pugi::node_element) continue;
            if (std::string_view(c.name()) == "w:style" &&
                std::string_view(c.attribute("w:styleId").as_string()) == "MyList") {
                pugi::xml_node num_id = find_desc(c, "w:numId");
                if (num_id) style_num_id = num_id.attribute("w:val").as_int(-1);
                break;
            }
            stack.push_back(c);
        }
    }
    if (style_num_id <= 0) return false;
    for (pugi::xml_node n : all_desc(numbering.root(), "w:num")) {
        if (n.attribute("w:numId").as_int(-1) == style_num_id) {
            pugi::xml_node abs = n.child("w:abstractNumId");
            const int abs_id = abs ? abs.attribute("w:val").as_int(-1) : -1;
            if (abs_id < 0) return false;
            for (pugi::xml_node a : all_desc(numbering.root(), "w:abstractNum")) {
                if (a.attribute("w:abstractNumId").as_int(-1) == abs_id) return true;
            }
            return false;
        }
    }
    return false;
}

// Absolute wall-clock thresholds are meaningful only in optimized non-instrumented builds
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
constexpr double kTimingScale = 1.0;
#else
constexpr double kTimingScale = 20.0;
#endif

} // namespace

int main() {
    using Clock = std::chrono::steady_clock;
    const auto ms_since = [](Clock::time_point a) {
        return std::chrono::duration<double, std::milli>(Clock::now() - a).count();
    };

    // =========================================================================
    // 1. Loaded charts keep their relationships and embedded workbook on copy
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::ChartData chart;
        chart.title = "Loaded chart";
        chart.categories = {"Q1", "Q2", "Q3"};
        chart.series.push_back({.name = "Plan", .values = {10.0, 20.0, 30.0}});
        TEST_CHECK(doc.add_chart(chart).is_valid());
        const std::vector<std::uint8_t> base = save_to_u8(doc);
        TEST_CHECK(!base.empty());

        ooxpress::Document loaded;
        TEST_CHECK(loaded.open_from_memory(base));
        TEST_CHECK(loaded.charts().size() == 1);

        auto has_chart_parts = [](const std::vector<std::uint8_t>& bytes) {
            return archive_has_prefix(bytes, "word/charts/_rels/") &&
                   archive_has_prefix(bytes, "word/embeddings/");
        };
        TEST_CHECK(has_chart_parts(base));

        ooxpress::Document cloned = loaded.clone();
        const std::vector<std::uint8_t> cloned_bytes = save_to_u8(cloned);
        TEST_CHECK(has_chart_parts(cloned_bytes));

        ooxpress::Document appended;
        appended.create_empty();
        appended.add_paragraph("prefix");
        TEST_CHECK(appended.append_document(loaded));
        const std::vector<std::uint8_t> appended_bytes = save_to_u8(appended);
        TEST_CHECK(has_chart_parts(appended_bytes));

        ooxpress::Document empty;
        empty.create_empty();
        empty.add_paragraph("base");
        ooxpress::Document compared = ooxpress::Document::compare(empty, loaded);
        const std::vector<std::uint8_t> compared_bytes = save_to_u8(compared);
        TEST_CHECK(has_chart_parts(compared_bytes));

        const std::vector<ooxpress::Document> parts = loaded.split_by_sections();
        TEST_CHECK(!parts.empty());
        if (!parts.empty()) {
            ooxpress::Document part_copy = parts.front().clone();
            const std::vector<std::uint8_t> part_bytes = save_to_u8(part_copy);
            TEST_CHECK(has_chart_parts(part_bytes));
        }
    }

    // =========================================================================
    // 2. Comment cache is invalidated by body/table mutations; a detached anchor
    //    is rejected instead of attaching a reply that vanishes on save
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph("review");
        const int c1 = doc.add_comment(p, "first");
        TEST_CHECK(c1 > 0);
        TEST_CHECK(doc.comments().size() == 1); // builds the thread cache
        TEST_CHECK(doc.remove_paragraph(p));
        const int reply = doc.add_comment_reply(c1, "reply after delete");
        TEST_CHECK(reply == -1);
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(doc.comments().size() == 1);
        const std::vector<std::uint8_t> bytes = save_to_u8(doc);
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        const auto comments = reopened.comments();
        // The orphaned comment has no anchor left and is pruned on save
        TEST_CHECK(comments.empty());
    }
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Table table = doc.add_table(2, 1);
        ooxpress::Paragraph cell_para = table.cell(1, 0).paragraphs().front();
        const int cid = doc.add_comment(cell_para, "cell comment");
        TEST_CHECK(cid > 0);
        TEST_CHECK(doc.comments().size() == 1);
        TEST_CHECK(table.remove_row(1));
        TEST_CHECK(doc.add_comment_reply(cid, "reply after row removal") == -1);
        TEST_CHECK(doc.comments().size() == 1);
    }
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph("to be cleared");
        const int cid = doc.add_comment(p, "root");
        TEST_CHECK(cid > 0);
        TEST_CHECK(doc.comments().size() == 1);
        doc.clear();
        TEST_CHECK(doc.add_comment_reply(cid, "reply after clear") == -1);
    }
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph("original text");
        const int cid = doc.add_comment(p, "root");
        TEST_CHECK(cid > 0);
        TEST_CHECK(doc.comments().size() == 1);
        p.set_text("replaced text"); // removes the comment reference markers of the paragraph
        TEST_CHECK(doc.add_comment_reply(cid, "reply after set_text") == -1);
    }

    // =========================================================================
    // 3. compare() keeps word/numbering.xml of modified (custom/multilevel/restart)
    // =========================================================================
    {
        ooxpress::Document modified;
        modified.create_empty();
        ooxpress::Paragraph h1 = modified.add_paragraph("Heading 1");
        h1.set_multilevel_list(0);
        ooxpress::Paragraph h2 = modified.add_paragraph("Heading 2");
        h2.set_multilevel_list(1);
        ooxpress::Paragraph n1 = modified.add_paragraph("Numbered 1");
        n1.set_list(ooxpress::ListType::Numbered, 0);
        ooxpress::Paragraph n2 = modified.add_paragraph("Numbered 2");
        n2.set_list(ooxpress::ListType::Numbered, 0);
        TEST_CHECK(modified.restart_list_numbering(n2));
        TEST_CHECK(n2.list_num_id() > 0 && n2.list_num_id() != n1.list_num_id());

        ooxpress::Document original;
        original.create_empty();
        original.add_paragraph("Original");

        ooxpress::Document diff = ooxpress::Document::compare(original, modified);
        diff.accept_all_revisions();
        const std::vector<std::uint8_t> bytes = save_to_u8(diff);
        TEST_CHECK(!bytes.empty());

        const std::string doc_xml = extract_part(bytes, "word/document.xml");
        const std::string num_xml = extract_part(bytes, "word/numbering.xml");
        TEST_CHECK(!doc_xml.empty() && !num_xml.empty());
        pugi::xml_document dx;
        pugi::xml_document nx;
        TEST_CHECK(dx.load_string(doc_xml.c_str()) && nx.load_string(num_xml.c_str()));

        std::unordered_set<int> used;
        std::vector<pugi::xml_node> stack{dx.root()};
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            for (pugi::xml_node c : cur.children()) {
                if (c.type() != pugi::node_element) continue;
                if (std::string_view(c.name()) == "w:numId") {
                    const int id = c.attribute("w:val").as_int(0);
                    if (id > 0) used.insert(id);
                }
                stack.push_back(c);
            }
        }
        TEST_CHECK(!used.empty());
        std::unordered_set<int> defined;
        for (pugi::xml_node n : all_desc(nx.root(), "w:num")) {
            defined.insert(n.attribute("w:numId").as_int(-1));
        }
        TEST_CHECK(defined.size() >= 3);
        for (int id : used) TEST_CHECK(defined.contains(id));
    }

    // =========================================================================
    // 4. compare() detects inline structure differences with the same visible text
    // =========================================================================
    {
        ooxpress::Document plain;
        plain.create_empty();
        plain.add_paragraph("click here");

        ooxpress::Document linked;
        linked.create_empty();
        ooxpress::Paragraph lp = linked.add_paragraph("click ");
        linked.add_hyperlink(lp, "here", "https://example.com");

        ooxpress::Document diff = ooxpress::Document::compare(plain, linked);
        TEST_CHECK(!diff.revisions().empty());
        ooxpress::Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(rejected.hyperlinks().empty());
        TEST_CHECK(contains(rejected.get_text(), "click here"));
        ooxpress::Document accepted = diff.clone();
        accepted.accept_all_revisions();
        TEST_CHECK(accepted.hyperlinks().size() == 1);

        ooxpress::Document reverse = ooxpress::Document::compare(linked, plain);
        TEST_CHECK(!reverse.revisions().empty());
        ooxpress::Document reverse_rejected = reverse.clone();
        reverse_rejected.reject_all_revisions();
        TEST_CHECK(reverse_rejected.hyperlinks().size() == 1);

        // Same text, different URL
        ooxpress::Document url1;
        url1.create_empty();
        ooxpress::Paragraph p1 = url1.add_paragraph("go ");
        url1.add_hyperlink(p1, "site", "https://one.example");
        ooxpress::Document url2;
        url2.create_empty();
        ooxpress::Paragraph p2 = url2.add_paragraph("go ");
        url2.add_hyperlink(p2, "site", "https://two.example");
        ooxpress::Document url_diff = ooxpress::Document::compare(url1, url2);
        TEST_CHECK(!url_diff.revisions().empty());
        ooxpress::Document url_rejected = url_diff.clone();
        url_rejected.reject_all_revisions();
        const auto hls = url_rejected.hyperlinks();
        TEST_CHECK(hls.size() == 1);
        if (hls.size() == 1) TEST_CHECK(hls[0].url == "https://one.example");
    }

    // =========================================================================
    // 5. compare() never nests w:hyperlink inside w:ins / w:del
    // =========================================================================
    {
        ooxpress::Document a;
        a.create_empty();
        ooxpress::Paragraph pa = a.add_paragraph("one ");
        a.add_hyperlink(pa, "link", "https://example.com");

        ooxpress::Document b;
        b.create_empty();
        ooxpress::Paragraph pb = b.add_paragraph("two ");
        b.add_hyperlink(pb, "link", "https://example.com");

        ooxpress::Document diff = ooxpress::Document::compare(a, b);
        const std::vector<std::uint8_t> bytes = save_to_u8(diff);
        const std::string doc_xml = extract_part(bytes, "word/document.xml");
        TEST_CHECK(!doc_xml.empty());
        pugi::xml_document dx;
        TEST_CHECK(dx.load_string(doc_xml.c_str()));

        bool bad_nesting = false;
        bool link_wraps_revision = false;
        std::vector<pugi::xml_node> nodes{dx.root()};
        while (!nodes.empty()) {
            pugi::xml_node cur = nodes.back();
            nodes.pop_back();
            for (pugi::xml_node c : cur.children()) {
                if (c.type() != pugi::node_element) continue;
                const std::string_view name = c.name();
                if (name == "w:ins" || name == "w:del") {
                    if (has_desc(c, "w:hyperlink")) bad_nesting = true;
                }
                if (name == "w:hyperlink" && (has_desc(c, "w:ins") || has_desc(c, "w:del"))) {
                    link_wraps_revision = true;
                }
                nodes.push_back(c);
            }
        }
        TEST_CHECK(!bad_nesting);
        TEST_CHECK(link_wraps_revision);
        ooxpress::Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(contains(rejected.get_text(), "one"));
        ooxpress::Document accepted = diff.clone();
        accepted.accept_all_revisions();
        TEST_CHECK(contains(accepted.get_text(), "two link"));
        TEST_CHECK(!contains(accepted.get_text(), "one"));

        // Tables with hyperlink paragraphs: structural delete/insert path
        ooxpress::Document ta;
        ta.create_empty();
        ooxpress::Table t1 = ta.add_table(1, 1);
        ta.add_hyperlink(t1.cell(0, 0).paragraphs().front(), "table link", "https://example.com");
        ooxpress::Document tb;
        tb.create_empty();
        ooxpress::Table t2 = tb.add_table(2, 1);
        tb.add_hyperlink(t2.cell(0, 0).paragraphs().front(), "table link", "https://example.com");
        ooxpress::Document tdiff = ooxpress::Document::compare(ta, tb);
        const std::string txml = extract_part(save_to_u8(tdiff), "word/document.xml");
        pugi::xml_document tx;
        TEST_CHECK(!txml.empty() && tx.load_string(txml.c_str()));
        std::vector<pugi::xml_node> tnodes{tx.root()};
        while (!tnodes.empty()) {
            pugi::xml_node cur = tnodes.back();
            tnodes.pop_back();
            for (pugi::xml_node c : cur.children()) {
                if (c.type() != pugi::node_element) continue;
                const std::string_view name = c.name();
                if ((name == "w:ins" || name == "w:del") && has_desc(c, "w:hyperlink")) {
                    bad_nesting = true;
                }
                tnodes.push_back(c);
            }
        }
        TEST_CHECK(!bad_nesting);
    }

    // =========================================================================
    // 6. Numbering referenced by styles is imported by append/clone/split
    // =========================================================================
    {
        ooxpress::Document src;
        TEST_CHECK(src.open_from_memory(build_style_numbering_docx()));
        const std::vector<std::uint8_t> base = save_to_u8(src);
        TEST_CHECK(style_list_reference_is_defined(base));

        ooxpress::Document cloned = src.clone();
        TEST_CHECK(style_list_reference_is_defined(save_to_u8(cloned)));

        ooxpress::Document target;
        target.create_empty();
        target.add_paragraph("Before");
        TEST_CHECK(target.append_document(src));
        TEST_CHECK(style_list_reference_is_defined(save_to_u8(target)));

        const std::vector<ooxpress::Document> parts = src.split_by_sections();
        TEST_CHECK(!parts.empty());
        if (!parts.empty()) {
            ooxpress::Document part_copy = parts.front().clone();
            TEST_CHECK(style_list_reference_is_defined(save_to_u8(part_copy)));
        }
    }

    // =========================================================================
    // 7. Markdown hard breaks survive import and round trip
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.set_markdown("Line one  \nLine two");
        TEST_CHECK(doc.get_text() == "Line one\nLine two\n");

        ooxpress::Document doc2;
        doc2.set_markdown("Alpha\\\nBeta");
        TEST_CHECK(doc2.get_text() == "Alpha\nBeta\n");

        ooxpress::Document source;
        source.create_empty();
        source.add_paragraph("Line one\nLine two");
        const std::string md = source.to_markdown();
        TEST_CHECK(contains(md, "Line one  \nLine two"));
        ooxpress::Document back;
        back.set_markdown(md);
        TEST_CHECK(back.get_text() == "Line one\nLine two\n");
    }

    // =========================================================================
    // 8. Markdown export/import round trip keeps literal HTML entities
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        doc.add_paragraph("A &amp; B &lt;tag&gt; &#169; **not bold** [not](link)");
        const std::string md = doc.to_markdown();
        TEST_CHECK(contains(md, "\\&amp;"));
        ooxpress::Document back;
        back.set_markdown(md);
        TEST_CHECK(back.get_text() == doc.get_text());
    }

    // =========================================================================
    // 9. Entity decoding and stray '<' parsing stay linear on pathological input
    // =========================================================================
    {
        {
            ooxpress::Document doc;
            doc.create_empty();
            const std::string html(128000, '&');
            const auto t0 = Clock::now();
            (void)doc.append_html(html);
            const double ms = ms_since(t0);
            TEST_CHECK(ms < 300.0 * kTimingScale);
        }
        {
            ooxpress::Document doc;
            doc.create_empty();
            const std::string html(128000, '<');
            const auto t0 = Clock::now();
            (void)doc.append_html(html);
            const double ms = ms_since(t0);
            TEST_CHECK(ms < 300.0 * kTimingScale);
        }
        {
            ooxpress::Document doc;
            doc.create_empty();
            const std::string md = "`" + std::string(128000, '&') + "`";
            const auto t0 = Clock::now();
            (void)doc.append_markdown(md);
            const double ms = ms_since(t0);
            TEST_CHECK(ms < 300.0 * kTimingScale);
        }
    }

    // =========================================================================
    // 10. replace_text_tracked() scales linearly with the number of matches
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        constexpr int kTokens = 3000;
        std::string text;
        text.reserve(static_cast<std::size_t>(kTokens) * 2);
        for (int i = 0; i < kTokens; ++i) text += "x ";
        ooxpress::Paragraph p = doc.add_paragraph(text);
        ooxpress::TrackedChangeOptions options;
        options.author = "Tester";
        options.date_iso8601 = "2026-01-01T00:00:00Z";
        const auto t0 = Clock::now();
        const std::size_t replaced = p.replace_text_tracked("x", "y", options);
        const double ms = ms_since(t0);
        TEST_CHECK(replaced == static_cast<std::size_t>(kTokens));
        TEST_CHECK(ms < 400.0 * kTimingScale);
        doc.accept_all_revisions();
        const std::string result = p.text();
        TEST_CHECK(result.find('x') == std::string::npos);
        TEST_CHECK(std::count(result.begin(), result.end(), 'y') == static_cast<std::ptrdiff_t>(kTokens));
    }

    // =========================================================================
    // 11. append_document() with many unique restarted lists is linear
    // =========================================================================
    {
        constexpr int kParagraphs = 3600;
        ooxpress::Document src;
        src.create_empty();
        for (int i = 0; i < kParagraphs; ++i) {
            ooxpress::Paragraph p = src.add_paragraph("item");
            p.set_list(ooxpress::ListType::Numbered, 0);
            if ((i % 2) == 0) (void)src.restart_list_numbering(p);
        }
        ooxpress::Document dst;
        dst.create_empty();
        dst.add_paragraph("before");
        const auto t0 = Clock::now();
        TEST_CHECK(dst.append_document(src));
        const double ms = ms_since(t0);
        TEST_CHECK(ms < 150.0 * kTimingScale);
    }

    // =========================================================================
    // 12. Nested revisions are visible and resolvable by id
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.create_empty();
        ooxpress::Paragraph p = doc.add_paragraph();
        p.add_tracked_insertion("new");
        TEST_CHECK(p.delete_paragraph_tracked());
        pugi::xml_node pn = p.raw_node();
        pugi::xml_node ins = pn.child("w:ins");
        TEST_CHECK(static_cast<bool>(ins));
        pugi::xml_node nested_del = find_desc(ins, "w:del");
        TEST_CHECK(static_cast<bool>(nested_del));
        const int nested_id = nested_del ? nested_del.attribute("w:id").as_int(-1) : -1;
        TEST_CHECK(nested_id > 0);
        bool listed = false;
        for (const auto& r : doc.revisions()) {
            if (r.id == nested_id) listed = true;
        }
        TEST_CHECK(listed);
        TEST_CHECK(doc.accept_revision(nested_id));
        TEST_CHECK(!has_desc(ins, "w:del"));

        ooxpress::Document doc2;
        doc2.create_empty();
        ooxpress::Paragraph p2 = doc2.add_paragraph();
        p2.add_tracked_insertion("new");
        TEST_CHECK(p2.delete_paragraph_tracked());
        for (int guard = 0; guard < 50 && !doc2.revisions().empty(); ++guard) {
            bool progressed = false;
            const auto revisions = doc2.revisions();
            for (const auto& r : revisions) {
                if (doc2.accept_revision(r.id)) progressed = true;
            }
            if (!progressed) break;
        }
        TEST_CHECK(doc2.revisions().empty());
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_10 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_10: %d failures\n", g_failures);
    return 1;
}
