// Tests for the document toolkit additions:
// - Template engine 2.0: inline {{#if}} conditions, nested same-name loops (flat and
//   hierarchical TemplateRecord data), Markdown/HTML fragments, DOCX sub-templates;
// - Assembly and export: append_document/clone/split_by_sections, Markdown/HTML/JSON export,
//   Markdown/HTML -> DOCX conversion;
// - Comments 2.0: threaded replies and resolved state (word/commentsExtended.xml);
// - Document::compare(): tracked-changes diff of two documents.
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
#include "ooxpress_miniz_prefix.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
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

bool archive_has_entry(const std::vector<std::uint8_t>& archive, const char* entry_name) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) return false;
    const int idx = mz_zip_reader_locate_file(&zip, entry_name, nullptr, 0);
    mz_zip_reader_end(&zip);
    return idx >= 0;
}

bool archive_has_entry_prefix(const std::vector<std::uint8_t>& archive, std::string_view prefix) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) return false;
    bool found = false;
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st{};
        if (mz_zip_reader_file_stat(&zip, i, &st) && std::string_view(st.m_filename).starts_with(prefix)) {
            found = true;
            break;
        }
    }
    mz_zip_reader_end(&zip);
    return found;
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

} // namespace

int main() {
    using namespace ooxpress;

    // =========================================================================
    // 1. Inline {{#if}}...{{else}}...{{/if}} inside a single paragraph
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph();
        p.add_run("Status: ", {.bold = true});
        p.add_run("{{#if ");
        p.add_run("vip}}VIP: ");
        p.add_run("{{vip_code}}{{else}}Standard{{/if}}");
        p.add_run(" / end");

        TemplateContext on;
        on.conditions["vip"] = true;
        on.replacements["vip_code"] = "GOLD";
        doc.render_document(on);
        TEST_CHECK(p.text() == "Status: VIP: GOLD / end");

        Document doc2;
        doc2.create_empty();
        Paragraph q = doc2.add_paragraph("A {{#if vip}}1{{else}}0{{/if}} B");
        TemplateContext off;
        off.conditions["vip"] = false;
        doc2.render_document(off);
        TEST_CHECK(q.text() == "A 0 B");

        // Nested inline conditionals and negation
        Document doc3;
        doc3.create_empty();
        Paragraph r = doc3.add_paragraph("A {{#if a}}1 {{#if b}}B{{else}}C{{/if}}{{/if}}{{#if !a}}X{{/if}} Z");
        TemplateContext nested;
        nested.conditions["a"] = true;
        nested.conditions["b"] = false;
        doc3.render_document(nested);
        TEST_CHECK(r.text() == "A 1 C Z");

        // Inline condition in a cloned table row evaluated against row fields
        Document doc4;
        doc4.create_empty();
        Table t = doc4.add_table(1, 2);
        t.cell(0, 0).set_text("{{#rows}}{{name}}");
        t.cell(0, 1).set_text("{{#if vip}}*{{/if}}{{#if !vip}}-{{/if}}{{/rows}}");
        TemplateContext tctx;
        tctx.table_blocks["rows"] = {
            {{"name", "Ann"}, {"vip", "1"}},
            {{"name", "Bob"}, {"vip", "0"}}
        };
        doc4.render_document(tctx);
        TEST_CHECK(t.row_count() == 2);
        TEST_CHECK(t.cell(0, 1).text().find('*') != std::string::npos);
        TEST_CHECK(t.cell(1, 1).text().find('-') != std::string::npos);
        TEST_CHECK(doc4.get_text().find("{{") == std::string::npos);
    }

    // =========================================================================
    // 2. Nested loops with the same collection name
    // =========================================================================
    {
        // Flat paragraph_blocks: inner loop re-iterates the same collection with proper scoping
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{#items}}");
        doc.add_paragraph("Outer={{name}}");
        doc.add_paragraph("{{#items}}");
        doc.add_paragraph("Inner={{name}}");
        doc.add_paragraph("{{/items}}");
        doc.add_paragraph("{{/items}}");
        TemplateContext ctx;
        ctx.paragraph_blocks["items"] = {{{"name", "A"}}, {{"name", "B"}}};
        doc.render_document(ctx);
        const std::string text = doc.get_text();
        TEST_CHECK(text.find("Outer=A") != std::string::npos);
        TEST_CHECK(text.find("Outer=B") != std::string::npos);
        int inner_count = 0;
        for (std::size_t pos = 0; (pos = text.find("Inner=", pos)) != std::string::npos; pos += 6) ++inner_count;
        TEST_CHECK(inner_count == 4); // 2 outer x 2 inner
        TEST_CHECK(text.find("{{") == std::string::npos);

        // Hierarchical TemplateRecord data: inner loop uses record.children["items"]
        Document tree_doc;
        tree_doc.create_empty();
        tree_doc.add_paragraph("{{#items}}");
        tree_doc.add_paragraph("Group={{title}}");
        tree_doc.add_paragraph("{{#items}}");
        tree_doc.add_paragraph("Item={{title}}");
        tree_doc.add_paragraph("{{/items}}");
        tree_doc.add_paragraph("{{/items}}");
        TemplateContext tree_ctx;
        TemplateRecord g1;
        g1.fields["title"] = "G1";
        g1.children["items"] = {{{{"title", "a"}}}, {{{"title", "b"}}}};
        TemplateRecord g2;
        g2.fields["title"] = "G2";
        g2.children["items"] = {{{{"title", "c"}}}};
        tree_ctx.nested_blocks["items"] = {g1, g2};
        tree_doc.render_document(tree_ctx);
        const std::string tree_text = tree_doc.get_text();
        TEST_CHECK(tree_text.find("Group=G1") != std::string::npos);
        TEST_CHECK(tree_text.find("Group=G2") != std::string::npos);
        TEST_CHECK(tree_text.find("Item=a") != std::string::npos);
        TEST_CHECK(tree_text.find("Item=b") != std::string::npos);
        TEST_CHECK(tree_text.find("Item=c") != std::string::npos);
        TEST_CHECK(tree_text.find("Item=G1") == std::string::npos);
        TEST_CHECK(tree_text.find("{{") == std::string::npos);
    }

    // =========================================================================
    // 3. Markdown / HTML -> styled DOCX
    // =========================================================================
    const std::string sample_md =
        "# Report Title\n\n"
        "Intro with **bold**, *italic*, `code`, ~~strike~~ and [link](https://example.com).\n\n"
        "## Section\n\n"
        "- item one\n"
        "  - nested item\n"
        "- item two\n\n"
        "1. first\n"
        "2. second\n\n"
        "| Name | Value |\n"
        "| --- | --- |\n"
        "| A | 1 |\n"
        "| B | 2 |\n\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n\n"
        "> quoted text\n\n"
        "---\n";
    {
        Document doc;
        doc.create_empty();
        doc.set_markdown(sample_md);
        auto paras = doc.paragraphs();
        TEST_CHECK(!paras.empty());
        TEST_CHECK(paras[0].text() == "Report Title");
        TEST_CHECK(paras[0].heading_level() == 1);

        bool found_intro = false;
        bool found_bold = false;
        bool found_italic = false;
        bool found_strike = false;
        bool found_code = false;
        bool found_quote = false;
        bool found_code_block = false;
        for (const Paragraph& p : paras) {
            const std::string txt = p.text();
            if (txt.find("Intro with") != std::string::npos) {
                found_intro = true;
                for (TextRun run : p.runs()) {
                    if (run.text() == "bold" && run.is_bold()) found_bold = true;
                    if (run.text() == "italic" && run.is_italic()) found_italic = true;
                    if (run.text() == "strike" && run.is_strikethrough()) found_strike = true;
                    if (run.text() == "code" && run.font_family() == "Consolas") found_code = true;
                }
            }
            if (txt.find("quoted text") != std::string::npos) found_quote = true;
            if (txt.find("int x = 1;") != std::string::npos) {
                for (TextRun run : p.runs()) {
                    if (run.font_family() == "Consolas") found_code_block = true;
                }
            }
        }
        TEST_CHECK(found_intro && found_bold && found_italic && found_strike && found_code);
        TEST_CHECK(found_quote);
        TEST_CHECK(found_code_block);

        auto links = doc.hyperlinks();
        TEST_CHECK(!links.empty());
        bool found_link = false;
        for (const auto& l : links) {
            if (l.url == "https://example.com" && l.text == "link") found_link = true;
        }
        TEST_CHECK(found_link);

        bool found_h2 = false;
        bool found_bullet0 = false;
        bool found_bullet1 = false;
        bool found_numbered = false;
        for (const Paragraph& p : paras) {
            if (p.text() == "Section" && p.heading_level() == 2) found_h2 = true;
            if (p.text() == "item one" && p.list_type() == ListType::Bulleted && p.list_level() == 0) found_bullet0 = true;
            if (p.text() == "nested item" && p.list_type() == ListType::Bulleted && p.list_level() == 1) found_bullet1 = true;
            if (p.text() == "first" && p.list_type() == ListType::Numbered) found_numbered = true;
        }
        TEST_CHECK(found_h2 && found_bullet0 && found_bullet1 && found_numbered);

        auto tables = doc.tables();
        TEST_CHECK(tables.size() == 1);
        if (!tables.empty()) {
            TEST_CHECK(tables[0].row_count() == 3 && tables[0].column_count() == 2);
            TEST_CHECK(tables[0].cell(0, 0).text().find("Name") != std::string::npos);
            TEST_CHECK(tables[0].cell(1, 0).text().find("A") != std::string::npos);
            TEST_CHECK(tables[0].cell(2, 1).text().find("2") != std::string::npos);
            TEST_CHECK(tables[0].header_row_count() >= 1);
            TEST_CHECK(!tables[0].cell(0, 0).background_color().empty());
        }
        // Round trip through save/open keeps the generated structure
        std::vector<std::uint8_t> bytes = save_to_u8(doc);
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.tables().size() == 1);
        TEST_CHECK(reopened.paragraphs()[0].heading_level() == 1);
    }
    {
        // HTML fragment
        Document doc;
        doc.create_empty();
        const std::size_t blocks = doc.append_html(
            "<h2>HTML Title</h2>"
            "<p>Text <strong>bold</strong> <a href=\"https://e.org\" title=\"site\">link</a></p>"
            "<ul><li>One</li><li>Two<ul><li>Sub</li></ul></li></ul>"
            "<table><tr><th>H1</th><th>H2</th></tr><tr><td>a</td><td>b</td></tr></table>"
            "<pre>code line</pre>");
        TEST_CHECK(blocks >= 6);
        bool html_title = false;
        bool bold = false;
        bool nested = false;
        bool code = false;
        for (const Paragraph& p : doc.paragraphs()) {
            if (p.text() == "HTML Title" && p.heading_level() == 2) html_title = true;
            if (p.text().find("Text") != std::string::npos) {
                for (TextRun run : p.runs()) {
                    if (run.text() == "bold" && run.is_bold()) bold = true;
                }
            }
            if (p.text() == "Sub" && p.list_level() == 1) nested = true;
            if (p.text().find("code line") != std::string::npos) {
                for (TextRun run : p.runs()) {
                    if (run.font_family() == "Consolas") code = true;
                }
            }
        }
        TEST_CHECK(html_title && bold && nested && code);
        auto links = doc.hyperlinks();
        TEST_CHECK(!links.empty() && links[0].url == "https://e.org");
        TEST_CHECK(doc.tables().size() == 1 && doc.tables()[0].cell(1, 1).text().find("b") != std::string::npos);
    }

    // =========================================================================
    // 4. Template fragments (Markdown/HTML) and DOCX sub-templates
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        doc.add_paragraph("{{markdown:note}}");
        doc.add_paragraph("{{html:box}}");
        TemplateContext ctx;
        ctx.markdown_fragments["note"] = "**Bold** paragraph\n\n- a\n- b";
        ctx.html_fragments["box"] = "<p>Hello <b>HTML</b> {{secret}}</p>";
        ctx.replacements["{{secret}}"] = "SHOULD_NOT_EXPAND";
        doc.render_document(ctx);
        const std::string all = doc.get_text();
        TEST_CHECK(all.find("Bold paragraph") != std::string::npos);
        TEST_CHECK(all.find("Hello HTML") != std::string::npos);
        TEST_CHECK(all.find("SHOULD_NOT_EXPAND") == std::string::npos);
        TEST_CHECK(all.find("{{secret}}") != std::string::npos); // fragment data is not re-expanded
        bool has_bold = false;
        bool has_list = false;
        for (const Paragraph& p : doc.paragraphs()) {
            if (p.text() == "Bold paragraph") {
                for (TextRun run : p.runs()) {
                    if (run.text() == "Bold" && run.is_bold()) has_bold = true;
                }
            }
            if ((p.text() == "a" || p.text() == "b") && p.list_type() == ListType::Bulleted) has_list = true;
        }
        TEST_CHECK(has_bold && has_list);

        // Sub-template rendered with the same context and inserted in place
        Document sub;
        sub.create_empty();
        sub.add_paragraph("Sub {{name}}");
        sub.add_paragraph("Sub body");
        std::vector<std::uint8_t> sub_bytes = save_to_u8(sub);

        Document main_doc;
        main_doc.create_empty();
        main_doc.add_paragraph("Before");
        main_doc.add_paragraph("{{include:sub}}");
        main_doc.add_paragraph("After");
        TemplateContext main_ctx;
        main_ctx.replacements["name"] = "World";
        main_ctx.sub_templates["sub"].data = sub_bytes;
        main_doc.render_document(main_ctx);
        const std::string main_text = main_doc.get_text();
        TEST_CHECK(main_text.find("Before") != std::string::npos);
        TEST_CHECK(main_text.find("Sub World") != std::string::npos);
        TEST_CHECK(main_text.find("Sub body") != std::string::npos);
        TEST_CHECK(main_text.find("After") != std::string::npos);
        TEST_CHECK(main_text.find("{{") == std::string::npos);
        const std::size_t before_pos = main_text.find("Before");
        const std::size_t sub_pos = main_text.find("Sub World");
        const std::size_t after_pos = main_text.find("After");
        TEST_CHECK(before_pos < sub_pos && sub_pos < after_pos);
    }

    // =========================================================================
    // 5. Document assembly: append_document, clone, split_by_sections
    // =========================================================================
    {
        Document a;
        a.create_empty();
        a.add_paragraph("A heading").set_heading_level(1);
        a.add_paragraph("A body");

        Document b;
        b.create_empty();
        b.add_paragraph("B bold", {.bold = true});
        b.add_paragraph("B link", {.color_hex = "0563C1"});
        Paragraph link_p = b.paragraphs().back();
        b.add_hyperlink(link_p, "site", "https://b.example", {});
        Paragraph img_p = b.add_paragraph("B image ");
        TEST_CHECK(b.add_image_from_memory(img_p, kTinyPng, sizeof(kTinyPng), "png", ImageOptions{16.0, 16.0}));
        b.add_paragraph("B list").set_list(ListType::Bulleted);

        TEST_CHECK(a.append_document(b));
        const std::string text = a.get_text();
        TEST_CHECK(text.find("A heading") != std::string::npos);
        TEST_CHECK(text.find("A body") != std::string::npos);
        TEST_CHECK(text.find("B bold") != std::string::npos);
        TEST_CHECK(text.find("B list") != std::string::npos);
        bool appended_list_ok = false;
        for (const Paragraph& p : a.paragraphs()) {
            if (p.text() == "B list" && p.list_type() == ListType::Bulleted) appended_list_ok = true;
        }
        TEST_CHECK(appended_list_ok);
        auto links = a.hyperlinks();
        bool found_link = false;
        for (const auto& l : links) {
            if (l.url == "https://b.example" && l.text == "site") found_link = true;
        }
        TEST_CHECK(found_link);
        // Image got imported and survives save/reopen
        std::vector<std::uint8_t> bytes = save_to_u8(a);
        TEST_CHECK(!bytes.empty());
        TEST_CHECK(archive_has_entry_prefix(bytes, "word/media/image_oo"));
        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        TEST_CHECK(reopened.get_text().find("B bold") != std::string::npos);
        TEST_CHECK(reopened.hyperlinks().size() >= 1);

        // Clone is a deep independent copy
        Document copy = a.clone();
        TEST_CHECK(copy.get_text() == a.get_text());
        std::vector<std::uint8_t> copy_bytes = save_to_u8(copy);
        TEST_CHECK(!copy_bytes.empty());
        Document copy_reopened;
        TEST_CHECK(copy_reopened.open_from_memory(copy_bytes));
        TEST_CHECK(copy_reopened.get_text() == a.get_text());

        // append_document(path)
        const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "ooxpress_append_src.docx";
        TEST_CHECK(b.save(tmp));
        Document via_path;
        via_path.create_empty();
        TEST_CHECK(via_path.append_document(tmp));
        TEST_CHECK(via_path.get_text().find("B bold") != std::string::npos);
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
    {
        Document doc;
        doc.create_empty();
        doc.add_paragraph("S1");
        doc.add_section_break(PageOrientation::Landscape);
        doc.add_paragraph("S2");
        doc.add_section_break(PageOrientation::Portrait);
        doc.add_paragraph("S3");
        std::vector<Document> parts = doc.split_by_sections();
        TEST_CHECK(parts.size() == 3);
        if (parts.size() == 3) {
            TEST_CHECK(parts[0].get_text().find("S1") != std::string::npos);
            TEST_CHECK(parts[0].get_text().find("S2") == std::string::npos);
            TEST_CHECK(parts[1].get_text().find("S2") != std::string::npos);
            TEST_CHECK(parts[1].get_text().find("S1") == std::string::npos);
            TEST_CHECK(parts[2].get_text().find("S3") != std::string::npos);
            TEST_CHECK(parts[0].section_count() == 1);
            TEST_CHECK(parts[1].section_count() == 1);
            TEST_CHECK(parts[2].section_count() == 1);
            TEST_CHECK(!parts[0].is_landscape());
            TEST_CHECK(parts[1].is_landscape());
            TEST_CHECK(!parts[2].is_landscape());
        }
    }

    // =========================================================================
    // 6. Export to Markdown / HTML / JSON
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        doc.set_markdown(sample_md);
        const std::string md = doc.to_markdown();
        TEST_CHECK(md.find("# Report Title") != std::string::npos);
        TEST_CHECK(md.find("**bold**") != std::string::npos);
        TEST_CHECK(md.find("*italic*") != std::string::npos);
        TEST_CHECK(md.find("[link](https://example.com)") != std::string::npos);
        TEST_CHECK(md.find("| Name | Value |") != std::string::npos);
        TEST_CHECK(md.find("- item one") != std::string::npos);
        TEST_CHECK(md.find("  - nested item") != std::string::npos);
        TEST_CHECK(md.find("1. first") != std::string::npos);

        const std::string html = doc.to_html();
        TEST_CHECK(html.find("<!DOCTYPE html>") != std::string::npos);
        TEST_CHECK(html.find("<h1>Report Title</h1>") != std::string::npos);
        TEST_CHECK(html.find("<strong>bold</strong>") != std::string::npos);
        TEST_CHECK(html.find("<em>italic</em>") != std::string::npos);
        TEST_CHECK(html.find("<a href=\"https://example.com\">link</a>") != std::string::npos);
        TEST_CHECK(html.find("<table") != std::string::npos);
        TEST_CHECK(html.find("<th>") != std::string::npos && html.find("Name") != std::string::npos);
        TEST_CHECK(html.find("<ul>") != std::string::npos);
        TEST_CHECK(html.find("<ol>") != std::string::npos);
        TEST_CHECK(html.find("<li>item one</li>") != std::string::npos);
        ExportOptions fragment_opts;
        fragment_opts.html_full_document = false;
        const std::string fragment = doc.to_html(fragment_opts);
        TEST_CHECK(fragment.find("<!DOCTYPE") == std::string::npos);
        TEST_CHECK(fragment.find("<h1>Report Title</h1>") != std::string::npos);

        const std::string json = doc.to_json();
        TEST_CHECK(!json.empty() && json.front() == '{' && json.back() == '}');
        TEST_CHECK(json.find("\"title\"") != std::string::npos);
        TEST_CHECK(json.find("\"type\":\"heading\"") != std::string::npos);
        TEST_CHECK(json.find("\"level\":1") != std::string::npos);
        TEST_CHECK(json.find("\"headings\"") != std::string::npos);
        TEST_CHECK(json.find("\"type\":\"table\"") != std::string::npos);
        TEST_CHECK(json.find("https://example.com") != std::string::npos);
        TEST_CHECK(json.find("\"runs\"") != std::string::npos);
        ExportOptions compact;
        compact.json_pretty = false;
        const std::string compact_json = doc.to_json(compact);
        TEST_CHECK(compact_json.find('\n') == std::string::npos);

        // Markdown -> DOCX -> Markdown -> DOCX round trip
        Document round;
        round.create_empty();
        round.set_markdown(md);
        TEST_CHECK(round.get_text().find("Report Title") != std::string::npos);
        TEST_CHECK(round.get_text().find("nested item") != std::string::npos);
        TEST_CHECK(round.tables().size() == 1);
    }

    // =========================================================================
    // 7. Comments 2.0: threads, resolved state, commentsExtended.xml
    // =========================================================================
    {
        Document doc;
        doc.create_empty();
        Paragraph p = doc.add_paragraph("Reviewed text");
        const int id1 = doc.add_comment(p, "Please check", "Alice", "AL", "2026-12-29T10:00:00Z");
        TEST_CHECK(id1 > 0);
        const int id2 = doc.add_comment_reply(id1, "Fixed in revision 2", "Bob", "BO", "2026-12-29T11:00:00Z");
        TEST_CHECK(id2 > 0 && id2 != id1);
        const int id3 = doc.add_comment_reply(id2, "Thanks!", "Alice", "AL", "2026-12-29T12:00:00Z");
        TEST_CHECK(id3 > 0);
        TEST_CHECK(doc.add_comment_reply(99999, "orphan") == -1);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);

        auto comments = doc.comments();
        TEST_CHECK(comments.size() == 3);
        if (comments.size() == 3) {
            TEST_CHECK(comments[0].parent_id == -1);
            TEST_CHECK(comments[1].parent_id == id1);
            TEST_CHECK(comments[2].parent_id == id1); // reply to a reply attaches to the thread root
            TEST_CHECK(!comments[0].resolved && !comments[1].resolved);
        }
        TEST_CHECK(doc.set_comment_resolved(id1, true));
        TEST_CHECK(doc.is_comment_resolved(id1));
        TEST_CHECK(doc.is_comment_resolved(id2));
        TEST_CHECK(doc.is_comment_resolved(id3));
        comments = doc.comments();
        TEST_CHECK(comments.size() == 3 && comments[1].resolved && comments[2].resolved);
        TEST_CHECK(!doc.set_comment_resolved(99999, true));

        std::vector<std::uint8_t> bytes = save_to_u8(doc);
        const std::string ext_xml = extract_part(bytes, "word/commentsExtended.xml");
        TEST_CHECK(!ext_xml.empty());
        TEST_CHECK(ext_xml.find("commentsEx") != std::string::npos);
        TEST_CHECK(ext_xml.find("paraIdParent") != std::string::npos);
        TEST_CHECK(ext_xml.find("done=\"1\"") != std::string::npos);
        const std::string rels = extract_part(bytes, "word/_rels/document.xml.rels");
        TEST_CHECK(rels.find("commentsExtended") != std::string::npos);
        const std::string types = extract_part(bytes, "[Content_Types].xml");
        TEST_CHECK(types.find("wordprocessingml.commentsExtended+xml") != std::string::npos);

        Document reopened;
        TEST_CHECK(reopened.open_from_memory(bytes));
        auto re_comments = reopened.comments();
        TEST_CHECK(re_comments.size() == 3);
        if (re_comments.size() == 3) {
            TEST_CHECK(re_comments[1].parent_id == re_comments[0].id);
            TEST_CHECK(re_comments[2].parent_id == re_comments[0].id);
            TEST_CHECK(re_comments[1].text == "Fixed in revision 2");
            TEST_CHECK(re_comments[0].resolved && re_comments[1].resolved);
        }
        TEST_CHECK(reopened.is_comment_resolved(re_comments.empty() ? 0 : re_comments[0].id));

        TEST_CHECK(reopened.set_comment_resolved(re_comments.empty() ? 0 : re_comments[0].id, false));
        TEST_CHECK(!reopened.is_comment_resolved(re_comments.empty() ? 0 : re_comments[0].id));

        // Stripping comments removes comments.xml and commentsExtended.xml from the package
        reopened.accept_all_revisions_and_strip_comments();
        TEST_CHECK(reopened.comments().empty());
        std::vector<std::uint8_t> stripped = save_to_u8(reopened);
        TEST_CHECK(!archive_has_entry(stripped, "word/comments.xml"));
        TEST_CHECK(!archive_has_entry(stripped, "word/commentsExtended.xml"));
    }

    // =========================================================================
    // 8. compare(): tracked-changes diff of two documents
    // =========================================================================
    {
        Document original;
        original.create_empty();
        original.add_paragraph("Hello world");
        original.add_paragraph("Second paragraph unchanged");
        original.add_paragraph("To be removed");
        Table orig_table = original.add_table(2, 2);
        orig_table.cell(0, 0).set_text("A");
        orig_table.cell(0, 1).set_text("B");
        orig_table.cell(1, 0).set_text("C");
        orig_table.cell(1, 1).set_text("D");

        Document modified;
        modified.create_empty();
        modified.add_paragraph("Hello brave world");
        modified.add_paragraph("Second paragraph unchanged");
        modified.add_paragraph("Brand new paragraph");
        Table mod_table = modified.add_table(2, 2);
        mod_table.cell(0, 0).set_text("A");
        mod_table.cell(0, 1).set_text("B2");
        mod_table.cell(1, 0).set_text("C");
        mod_table.cell(1, 1).set_text("D");

        CompareOptions opts;
        opts.tracked.author = "Diff Author";
        opts.tracked.date_iso8601 = "2026-12-29T13:00:00Z";
        Document diff = Document::compare(original, modified, opts);
        TEST_CHECK(!diff.paragraphs().empty());
        const auto revisions = diff.revisions();
        TEST_CHECK(!revisions.empty());
        bool has_author = false;
        for (const auto& r : revisions) {
            if (r.author == "Diff Author") has_author = true;
        }
        TEST_CHECK(has_author);
        const std::string diff_text = diff.get_text();
        TEST_CHECK(diff_text.find("Hello") != std::string::npos);
        TEST_CHECK(diff_text.find("brave") != std::string::npos);
        TEST_CHECK(diff_text.find("Brand new paragraph") != std::string::npos);
        TEST_CHECK(diff_text.find("To be removed") == std::string::npos);

        // Accepting all revisions yields the modified document
        Document accepted = diff.clone();
        accepted.accept_all_revisions();
        const std::string acc_text = accepted.get_text();
        TEST_CHECK(acc_text == modified.get_text());
        TEST_CHECK(accepted.tables().size() == 1);
        if (!accepted.tables().empty()) {
            TEST_CHECK(accepted.tables()[0].cell(0, 1).text().find("B2") != std::string::npos);
        }

        // Rejecting all revisions restores the original document
        Document rejected = diff.clone();
        rejected.reject_all_revisions();
        TEST_CHECK(rejected.get_text() == original.get_text());
        TEST_CHECK(rejected.tables().size() == 1);
        if (!rejected.tables().empty()) {
            TEST_CHECK(rejected.tables()[0].cell(0, 1).text().find("B") != std::string::npos);
        }

        // Equal documents produce no revisions
        Document same = Document::compare(original, original);
        TEST_CHECK(same.revisions().empty());
        TEST_CHECK(same.get_text() == original.get_text());
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_toolkit_v2 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
