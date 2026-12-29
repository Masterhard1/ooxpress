// Regression tests for the defects fixed after the 0.1.1-alpha audit:
//   C-1  header/footer Use-After-Free after remove_header()/save()
//   C-2  LibreOffice separator/continuationSeparator notes with positive w:id
//   H-1  stale wrappers / Use-After-Free on node removal
//   H-2  second-order template injection (block data -> {{image:..}} / {{#if}})
//   H-3  unbounded Equation::add_matrix()
//   M-1  linear template block rendering and Paragraph::replace_all()
//   M-2  add_empty_page() creates an actually empty page
//   M-3  DOCX with default XML namespace
//   M-4  TOC instruction split across several <w:instrText>
//   M-5  replace_text()/replace_all() inside OMML formulas
//   M-6  signed overflow in the TOC tab position
//   M-7  add_internal_hyperlink() foreign paragraph ownership check
//   M-8  chart rel_id collision between secondary and main parts
//   M-9  linked images (r:link / external image relationships) in secondary parts
//   M-10 remove_paragraph()/remove_table() must not invalidate wrappers on failure
//   L-1  Application/AppVersion absent in docProps/app.xml
//   L-2  rIdStyles/rIdSettings collision with an existing relationship
//   L-4  TableRow::add_cell() documented ragged-grid behaviour
#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"
// the shim renames all miniz symbols to ooxpress_*
#include "ooxpress_miniz_prefix.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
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

std::vector<std::uint8_t> save_to_u8(ooxpress::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    if (!xml.empty()) doc.load_string(xml.c_str(), kParseFlags);
    return doc;
}

std::size_t count_substr(std::string_view haystack, std::string_view needle) {
    std::size_t count = 0;
    for (std::size_t pos = 0; (pos = haystack.find(needle, pos)) != std::string_view::npos; pos += needle.size()) {
        ++count;
    }
    return count;
}

std::string rel_type_for_id(const std::string& rels_xml, std::string_view id) {
    pugi::xml_document doc = parse_xml(rels_xml);
    pugi::xml_node rels = doc.child("Relationships");
    if (!rels) rels = doc.first_child();
    for (pugi::xml_node r : rels.children()) {
        if (r.attribute("Id").as_string() == id) return r.attribute("Type").as_string();
    }
    return {};
}

std::string rel_target_for_id(const std::string& rels_xml, std::string_view id) {
    pugi::xml_document doc = parse_xml(rels_xml);
    pugi::xml_node rels = doc.child("Relationships");
    if (!rels) rels = doc.first_child();
    for (pugi::xml_node r : rels.children()) {
        if (r.attribute("Id").as_string() == id) return r.attribute("Target").as_string();
    }
    return {};
}

// Wraps an arbitrary raw DOM node into a public wrapper bound to the document
template <typename Wrapper>
Wrapper wrap_node(pugi::xml_node node, ooxpress::Document& doc) {
    return Wrapper(ooxpress::detail::XmlNodeHandle{node.internal_object()}, &doc);
}

} // namespace

int main() {
    // =========================================================================
    // C-1: remove_header()/remove_footer() + save() must not leave dangling wrappers
    // =========================================================================
    {
        ooxpress::Document doc;
        ooxpress::Header h = doc.header();
        h.add_paragraph("Header text");
        ooxpress::Paragraph hp = h.paragraphs().front();
        ooxpress::TextRun hr = hp.runs().front();
        TEST_CHECK(h.is_valid() && hp.is_valid() && hr.is_valid());

        TEST_CHECK(doc.remove_header());
        // Wrappers on the removed part are invalid immediately (not only after save)
        TEST_CHECK(!h.is_valid());
        TEST_CHECK(!hp.is_valid());
        TEST_CHECK(!hr.is_valid());

        std::vector<std::uint8_t> buf;
        TEST_CHECK(doc.save_to_memory(buf));
        TEST_CHECK(!buf.empty());
        // Reading through the invalid wrappers is safe and returns empty values
        TEST_CHECK(h.text().empty());
        TEST_CHECK(hp.text().empty());
        TEST_CHECK(hr.text().empty());
        TEST_CHECK(!h.is_valid() && !hp.is_valid());
    }
    {
        ooxpress::Document doc;
        ooxpress::Footer f = doc.footer();
        f.add_paragraph("Footer text");
        ooxpress::Paragraph fp = f.paragraphs().front();
        TEST_CHECK(f.is_valid() && fp.is_valid());
        TEST_CHECK(doc.remove_footer());
        TEST_CHECK(!f.is_valid() && !fp.is_valid());
        TEST_CHECK(!save_to_u8(doc).empty());
        TEST_CHECK(fp.text().empty());
    }
    {
        // The purge path: the headerReference is removed directly in the DOM (without
        // Document::remove_header), so the part is destroyed only by purge_unused_resources() on save
        ooxpress::Document doc;
        ooxpress::Header h = doc.header();
        h.add_paragraph("Purged header text");
        ooxpress::Paragraph hp = h.paragraphs().front();
        ooxpress::TextRun hr = hp.runs().front();

        pugi::xml_node sect = static_cast<pugi::xml_node>(doc.sections()[0].raw_handle());
        for (pugi::xml_node ref = sect.child("w:headerReference"); ref;) {
            pugi::xml_node next = ref.next_sibling("w:headerReference");
            sect.remove_child(ref);
            ref = next;
        }
        TEST_CHECK(h.is_valid()); // the part is still alive before save
        std::vector<std::uint8_t> buf;
        TEST_CHECK(doc.save_to_memory(buf));
        TEST_CHECK(!h.is_valid());
        TEST_CHECK(!hp.is_valid());
        TEST_CHECK(!hr.is_valid());
        TEST_CHECK(h.text().empty());
        TEST_CHECK(hp.text().empty());
    }

    // =========================================================================
    // C-2: LibreOffice separator/continuationSeparator notes with positive w:id
    // =========================================================================
    {
        const std::string footnotes_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:footnotes {}>"
            "<w:footnote w:id=\"0\" w:type=\"separator\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
            "<w:footnote w:id=\"1\" w:type=\"continuationSeparator\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:footnote>"
            "<w:footnote w:id=\"2\"><w:p><w:r><w:t>Real footnote</w:t></w:r></w:p></w:footnote>"
            "<w:footnote w:id=\"3\" w:type=\"continuationNotice\"><w:p/></w:footnote>"
            "<w:footnote w:id=\"9\"><w:p><w:r><w:t>Orphan footnote</w:t></w:r></w:p></w:footnote>"
            "</w:footnotes>", kWordNs);
        const std::string endnotes_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:endnotes {}>"
            "<w:endnote w:id=\"0\" w:type=\"separator\"><w:p><w:r><w:separator/></w:r></w:p></w:endnote>"
            "<w:endnote w:id=\"1\" w:type=\"continuationSeparator\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:endnote>"
            "<w:endnote w:id=\"2\"><w:p><w:r><w:t>Real endnote</w:t></w:r></w:p></w:endnote>"
            "<w:endnote w:id=\"9\"><w:p><w:r><w:t>Orphan endnote</w:t></w:r></w:p></w:endnote>"
            "</w:endnotes>", kWordNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:r><w:t>Body</w:t></w:r>"
                "<w:r><w:footnoteReference w:id=\"2\"/></w:r>"
                "<w:r><w:endnoteReference w:id=\"2\"/></w:r></w:p>"
                "<w:sectPr/>")},
            {"word/footnotes.xml", footnotes_xml},
            {"word/endnotes.xml", endnotes_xml},
        });

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        // Service entries (even with positive ids) are not returned as real notes
        const std::vector<ooxpress::NoteInfo> fns = doc.footnotes();
        for (const auto& n : fns) TEST_CHECK(n.id != 0 && n.id != 1 && n.id != 3);
        TEST_CHECK(std::any_of(fns.begin(), fns.end(), [](const ooxpress::NoteInfo& n) {
            return n.id == 2 && n.text == "Real footnote";
        }));
        const std::vector<ooxpress::NoteInfo> ens = doc.endnotes();
        for (const auto& n : ens) TEST_CHECK(n.id != 0 && n.id != 1);
        TEST_CHECK(std::any_of(ens.begin(), ens.end(), [](const ooxpress::NoteInfo& n) {
            return n.id == 2 && n.text == "Real endnote";
        }));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_fn = extract_part(out, "word/footnotes.xml");
        const std::string saved_en = extract_part(out, "word/endnotes.xml");
        TEST_CHECK(saved_fn.find("w:type=\"separator\"") != std::string::npos);
        TEST_CHECK(saved_fn.find("w:type=\"continuationSeparator\"") != std::string::npos);
        TEST_CHECK(saved_fn.find("w:type=\"continuationNotice\"") != std::string::npos);
        TEST_CHECK(saved_fn.find("Real footnote") != std::string::npos);
        TEST_CHECK(saved_fn.find("Orphan footnote") == std::string::npos);
        TEST_CHECK(saved_en.find("w:type=\"separator\"") != std::string::npos);
        TEST_CHECK(saved_en.find("w:type=\"continuationSeparator\"") != std::string::npos);
        TEST_CHECK(saved_en.find("Real endnote") != std::string::npos);
        TEST_CHECK(saved_en.find("Orphan endnote") == std::string::npos);

        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.footnotes().size() == 1);
        TEST_CHECK(reopened.footnotes()[0].id == 2);
        TEST_CHECK(reopened.endnotes().size() == 1);
        TEST_CHECK(reopened.endnotes()[0].id == 2);
    }

    // =========================================================================
    // H-1: stale wrappers / Use-After-Free on node removal
    // =========================================================================
    {
        // coalesce_runs(): merged runs become invalid, the surviving run stays valid
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph();
        ooxpress::TextRun r1 = p.add_run("Hello ");
        ooxpress::TextRun r2 = p.add_run("World");
        p.coalesce_runs();
        TEST_CHECK(p.text() == "Hello World");
        TEST_CHECK(r1.is_valid());
        TEST_CHECK(!r2.is_valid());
        TEST_CHECK(r2.text().empty());
        TEST_CHECK(r1.text() == "Hello World");
    }
    {
        // replace_all() removes emptied runs and merged duplicated runs
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph();
        ooxpress::TextRun rA = p.add_run("{{x}}");
        ooxpress::TextRun rB = p.add_run("keep");
        TEST_CHECK(p.replace_text("{{x}}", "DONE") == 1);
        TEST_CHECK(p.text() == "DONEkeep");
        TEST_CHECK(rA.is_valid());
        TEST_CHECK(!rB.is_valid()); // absorbed by coalesce_runs() or removed

        ooxpress::Paragraph p2 = doc.add_paragraph();
        ooxpress::TextRun rEmpty = p2.add_run("{{gone}}", {.italic = true});
        ooxpress::TextRun rStay = p2.add_run("rest", {.bold = true});
        TEST_CHECK(p2.replace_text("{{gone}}", "") == 1);
        TEST_CHECK(p2.text() == "rest");
        TEST_CHECK(!rEmpty.is_valid());
        TEST_CHECK(rStay.is_valid());
    }
    {
        // remove_run(): stale and foreign runs are rejected without touching them
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph();
        p.add_run("first");
        ooxpress::Paragraph p2 = doc.add_paragraph();
        ooxpress::TextRun foreign = p2.add_run("keep me");

        TEST_CHECK(!p.remove_run(foreign));
        TEST_CHECK(foreign.is_valid());
        TEST_CHECK(p2.text() == "keep me");

        ooxpress::TextRun own = p.add_run("own");
        p.set_text("reset");
        TEST_CHECK(!own.is_valid());
        TEST_CHECK(!p.remove_run(own)); // stale handle: no crash, no mutation
        TEST_CHECK(p.text() == "reset");

        ooxpress::TextRun own2 = p.add_run(" second", {.bold = true});
        TEST_CHECK(p.remove_run(own2));
        TEST_CHECK(!own2.is_valid());
        TEST_CHECK(p.text() == "reset");
    }
    {
        // merge_cells_horizontal(): absorbed cells become invalid
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 3);
        tbl.cell(0, 0).set_text("A");
        tbl.cell(0, 1).set_text("B");
        tbl.cell(0, 2).set_text("C");
        ooxpress::TableCell c0 = tbl.cell(0, 0);
        ooxpress::TableCell c1 = tbl.cell(0, 1);
        TEST_CHECK(tbl.merge_cells_horizontal(0, 0, 2));
        TEST_CHECK(c0.is_valid());
        TEST_CHECK(!c1.is_valid());
        TEST_CHECK(c0.grid_span() == 2);
        TEST_CHECK(c1.text().empty());
    }
    {
        // HeaderFooter::clear() retires removed children
        ooxpress::Document doc;
        ooxpress::Header h = doc.header();
        h.add_paragraph("Header text");
        ooxpress::Paragraph hp = h.paragraphs().front();
        ooxpress::TextRun hr = hp.runs().front();
        h.clear();
        TEST_CHECK(h.is_valid());
        TEST_CHECK(!hp.is_valid());
        TEST_CHECK(!hr.is_valid());
        TEST_CHECK(h.paragraphs().empty());
        h.add_paragraph("New header");
        TEST_CHECK(h.text().find("New header") != std::string::npos);
    }
    {
        // clear_watermark() retires the removed shape/run/paragraph nodes
        ooxpress::Document doc;
        doc.add_paragraph("Body");
        doc.set_watermark("WM1");
        ooxpress::Header h = doc.header();
        auto find_watermark_shape = [&]() -> pugi::xml_node {
            pugi::xml_node root = static_cast<pugi::xml_node>(h.raw_handle());
            for (pugi::xml_node n = root.first_child(); n; n = n.next_sibling()) {
                for (pugi::xml_node c = n.first_child(); c; c = c.next_sibling()) {
                    for (pugi::xml_node d = c.first_child(); d; d = d.next_sibling()) {
                        if (std::strcmp(d.name(), "w:pict") == 0) {
                            for (pugi::xml_node e = d.first_child(); e; e = e.next_sibling()) {
                                if (std::strcmp(e.name(), "v:shape") == 0) return e;
                            }
                        }
                    }
                }
            }
            return {};
        };
        pugi::xml_node shape1_node = find_watermark_shape();
        TEST_CHECK(static_cast<bool>(shape1_node));
        ooxpress::Paragraph shape1 = wrap_node<ooxpress::Paragraph>(shape1_node, doc);
        TEST_CHECK(shape1.is_valid());
        doc.clear_watermark();
        TEST_CHECK(!shape1.is_valid());
        TEST_CHECK(!doc.has_watermark());

        // Second round: the watermark paragraph contains no shared shapetype anymore, so
        // clearing removes the shape, then the pict, the run and the paragraph
        doc.set_watermark("WM2");
        std::vector<ooxpress::Paragraph> wm_paras = h.paragraphs();
        ooxpress::Paragraph last_wm_para = wm_paras.back();
        ooxpress::TextRun last_wm_run = last_wm_para.runs().front();
        TEST_CHECK(last_wm_para.is_valid() && last_wm_run.is_valid());
        doc.clear_watermark();
        TEST_CHECK(!last_wm_run.is_valid());
        TEST_CHECK(!last_wm_para.is_valid());
    }
    {
        // accept_all_revisions_and_strip_comments(): removed w:del subtree is retired,
        // unwrapped w:ins children stay valid
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph();
        pugi::xml_node raw_p = static_cast<pugi::xml_node>(p.raw_handle());
        pugi::xml_node r_keep = raw_p.append_child("w:r");
        r_keep.append_child("w:t").text().set("Keep ");
        pugi::xml_node del = raw_p.append_child("w:del");
        del.append_attribute("w:id") = "1";
        pugi::xml_node r_del = del.append_child("w:r");
        r_del.append_child("w:delText").text().set("Deleted");
        pugi::xml_node ins = raw_p.append_child("w:ins");
        ins.append_attribute("w:id") = "2";
        pugi::xml_node r_ins = ins.append_child("w:r");
        r_ins.append_child("w:t").text().set("Inserted");

        ooxpress::TextRun w_del = wrap_node<ooxpress::TextRun>(r_del, doc);
        ooxpress::TextRun w_ins = wrap_node<ooxpress::TextRun>(r_ins, doc);
        TEST_CHECK(w_del.is_valid() && w_ins.is_valid());

        doc.accept_all_revisions_and_strip_comments();
        TEST_CHECK(p.is_valid());
        TEST_CHECK(!w_del.is_valid());
        TEST_CHECK(w_ins.is_valid()); // moved out of w:ins, not destroyed
        TEST_CHECK(w_ins.text() == "Inserted");
        TEST_CHECK(p.text() == "Keep Inserted");
    }
    {
        // Nodes deeper than the old kMaxDomDepth=256 limit must still be retired
        ooxpress::Document doc;
        ooxpress::Paragraph outer = doc.add_paragraph("root");
        pugi::xml_node cur = static_cast<pugi::xml_node>(outer.raw_handle());
        for (int i = 0; i < 400; ++i) cur = cur.append_child("w:ins");
        ooxpress::Paragraph deep = wrap_node<ooxpress::Paragraph>(cur, doc);
        TEST_CHECK(deep.is_valid());
        TEST_CHECK(doc.remove_paragraph(outer));
        TEST_CHECK(!deep.is_valid());
        TEST_CHECK(deep.text().empty());
    }
    {
        // process_template_images() (exact placeholder) retires the replaced runs
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph("{{image:logo}}");
        ooxpress::TextRun old_run = p.runs().front();
        ooxpress::TemplateContext ctx;
        ooxpress::TemplateImage img;
        img.data.assign(std::begin(kMinimalPng), std::end(kMinimalPng));
        img.extension = "png";
        ctx.images["logo"] = img;
        TEST_CHECK(doc.render_document(ctx) > 0);
        TEST_CHECK(!old_run.is_valid());
        TEST_CHECK(p.is_valid());
        TEST_CHECK(p.images().size() == 1);
    }

    // =========================================================================
    // H-2: second-order template injection through block data
    // =========================================================================
    {
        // Table block: row value equal to {{image:secret}} must stay literal
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 1);
        tbl.cell(0, 0).set_text("Header");
        tbl.cell(1, 0).set_text("{{#rows}}{{val}}{{/rows}}");
        ooxpress::TemplateContext ctx;
        ctx.table_blocks["rows"] = {{{"val", "{{image:secret}}"}}};
        ooxpress::TemplateImage img;
        img.data.assign(std::begin(kMinimalPng), std::end(kMinimalPng));
        img.extension = "png";
        ctx.images["secret"] = img;
        (void)doc.render_document(ctx);
        TEST_CHECK(tbl.cell(1, 0).text().find("{{image:secret}}") != std::string::npos);
        std::size_t img_count = 0;
        for (const auto& cp : tbl.cell(1, 0).paragraphs()) img_count += cp.images().size();
        TEST_CHECK(img_count == 0);
    }
    {
        // Paragraph loop: value equal to {{image:secret}} must stay literal
        ooxpress::Document doc;
        doc.add_paragraph("{{#loop}}");
        doc.add_paragraph("{{val}}");
        doc.add_paragraph("{{/loop}}");
        ooxpress::TemplateContext ctx;
        ctx.paragraph_blocks["loop"] = {{{"val", "{{image:secret}}"}}};
        ooxpress::TemplateImage img;
        img.data.assign(std::begin(kMinimalPng), std::end(kMinimalPng));
        img.extension = "png";
        ctx.images["secret"] = img;
        (void)doc.render_document(ctx);
        const std::string all = doc.get_text();
        TEST_CHECK(all.find("{{image:secret}}") != std::string::npos);
        TEST_CHECK(doc.paragraphs().size() == 1);
        TEST_CHECK(doc.paragraphs()[0].images().empty());
    }
    {
        // Table block: row value equal to {{#if flag}} must not become a control construct
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 2);
        tbl.cell(0, 0).set_text("H1");
        tbl.cell(0, 1).set_text("H2");
        tbl.cell(1, 0).set_text("{{#rows}}{{val}}");
        tbl.cell(1, 1).set_text("{{/rows}}");
        doc.add_paragraph("SECRET_CONTENT");
        doc.add_paragraph("{{/if}}");
        ooxpress::TemplateContext ctx;
        ctx.table_blocks["rows"] = {{{"val", "{{#if flag}}"}}};
        ctx.conditions["flag"] = false;
        (void)doc.render_document(ctx);
        TEST_CHECK(doc.get_text().find("SECRET_CONTENT") != std::string::npos);
        TEST_CHECK(tbl.cell(1, 0).text().find("{{#if flag}}") != std::string::npos);
    }
    {
        // Paragraph loop: value equal to {{#if flag}} must not delete template paragraphs
        ooxpress::Document doc;
        doc.add_paragraph("{{#loop}}");
        doc.add_paragraph("{{val}}");
        doc.add_paragraph("{{/loop}}");
        doc.add_paragraph("SECRET_CONTENT");
        doc.add_paragraph("{{/if}}");
        ooxpress::TemplateContext ctx;
        ctx.paragraph_blocks["loop"] = {{{"val", "{{#if flag}}"}}};
        ctx.conditions["flag"] = false;
        (void)doc.render_document(ctx);
        const std::string all = doc.get_text();
        TEST_CHECK(all.find("SECRET_CONTENT") != std::string::npos);
        TEST_CHECK(all.find("{{#if flag}}") != std::string::npos);
    }
    {
        // Legitimate image placeholder inside a cloned table row still works
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 1);
        tbl.cell(0, 0).set_text("Header");
        tbl.cell(1, 0).set_text("{{#rows}}{{val}} {{image:logo}}{{/rows}}");
        ooxpress::TemplateContext ctx;
        ctx.table_blocks["rows"] = {{{"val", "Row"}}};
        ooxpress::TemplateImage img;
        img.data.assign(std::begin(kMinimalPng), std::end(kMinimalPng));
        img.extension = "png";
        ctx.images["logo"] = img;
        (void)doc.render_document(ctx);
        TEST_CHECK(tbl.cell(1, 0).text().find("Row") != std::string::npos);
        TEST_CHECK(tbl.cell(1, 0).text().find("{{image:logo}}") == std::string::npos);
        std::size_t img_count = 0;
        for (const auto& cp : tbl.cell(1, 0).paragraphs()) img_count += cp.images().size();
        TEST_CHECK(img_count == 1);
    }

    // =========================================================================
    // H-3: Equation::add_matrix() dimensions are bounded
    // =========================================================================
    {
        ooxpress::Document doc;
        auto eq = doc.add_equation();
        constexpr std::size_t kHuge = std::numeric_limits<std::size_t>::max();
        eq.add_matrix(kHuge, kHuge, {});
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(eq.to_text().empty());
        TEST_CHECK(eq.raw_xml().find("<m:m>") == std::string::npos);

        eq.add_matrix(2000000, 1, {});
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        eq.add_matrix(1, 2000000, {});
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);

        ooxpress::SecurityLimits small_limits;
        small_limits.max_single_part_bytes = 1024;
        doc.set_security_limits(small_limits);
        eq.add_matrix(100, 100, {});
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);

        // Normal matrices still work
        doc.set_security_limits({});
        eq.add_matrix(2, 2, {"1", "0", "0", "1"});
        TEST_CHECK(eq.raw_xml().find("<m:m>") != std::string::npos);
        TEST_CHECK(eq.to_text().find('1') != std::string::npos);
    }

    // =========================================================================
    // M-1: linear scaling of template blocks and Paragraph::replace_all()
    // (generous limits: the old quadratic implementation was tens of times slower)
    // =========================================================================
    {
        using clock = std::chrono::steady_clock;
        // Absolute time thresholds are meaningful only in optimized non-instrumented builds:
        // Debug and AddressSanitizer builds are an order of magnitude slower
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
        constexpr double kTimingScale = 1.0;
#else
        constexpr double kTimingScale = 20.0;
#endif
        const auto ms_between = [](clock::time_point a) {
            return std::chrono::duration<double, std::milli>(clock::now() - a).count();
        };

        // 4000 flat conditional blocks
        ooxpress::Document doc;
        for (int i = 0; i < 4000; ++i) {
            doc.add_paragraph("{{#if flag}}");
            doc.add_paragraph(std::format("Body paragraph #{} with some text", i));
            doc.add_paragraph("{{/if}}");
        }
        ooxpress::TemplateContext ctx;
        ctx.conditions["flag"] = true;
        auto t0 = clock::now();
        const std::size_t ops = doc.render_document(ctx);
        const double cond_ms = ms_between(t0);
        TEST_CHECK(ops == 4000);
        TEST_CHECK(doc.paragraphs().size() == 4000);
        TEST_CHECK(doc.get_text().find("Body paragraph #3999") != std::string::npos);
        TEST_CHECK(cond_ms < 1000.0 * kTimingScale); // old O(B^2): ~2.5 s; linear: ~10 ms

        // 4000 flat paragraph loops
        ooxpress::Document loops_doc;
        for (int i = 0; i < 4000; ++i) {
            loops_doc.add_paragraph("{{#loop}}");
            loops_doc.add_paragraph("Item {{name}}");
            loops_doc.add_paragraph("{{/loop}}");
        }
        ooxpress::TemplateContext loops_ctx;
        loops_ctx.paragraph_blocks["loop"] = {{{"name", "X"}}};
        t0 = clock::now();
        const std::size_t loop_ops = loops_doc.render_document(loops_ctx);
        const double loops_ms = ms_between(t0);
        TEST_CHECK(loop_ops == 8000);
        TEST_CHECK(loops_doc.paragraphs().size() == 4000);
        TEST_CHECK(loops_doc.get_text().find("Item X") != std::string::npos);
        TEST_CHECK(loops_ms < 1000.0 * kTimingScale);

        // replace_text on 64000 differently-styled runs
        ooxpress::Document runs_doc;
        ooxpress::Paragraph p = runs_doc.add_paragraph();
        for (int i = 0; i < 64000; ++i) {
            ooxpress::TextStyle st;
            st.bold = (i % 2) == 0;
            p.add_run("{{x}}", st);
        }
        t0 = clock::now();
        const std::size_t replaced = p.replace_text("{{x}}", "VALUE");
        const double replace_ms = ms_between(t0);
        TEST_CHECK(replaced == 64000);
        TEST_CHECK(p.text().size() == 64000 * 5);
        TEST_CHECK(replace_ms < 1000.0 * kTimingScale); // old O(N^2): ~3 s; linear: ~40 ms

        // Correctness of the cursor-based segment scan: multiple matches, separators, styles
        ooxpress::Document mixed_doc;
        ooxpress::Paragraph mp = mixed_doc.add_paragraph();
        mp.add_run("A ", {.bold = true});
        mp.add_run("{{x}}", {.italic = true});
        mp.add_run(" B\n", {.underline = true});
        mp.add_run("{{x}}", {.bold = true});
        mp.add_run(" and {{x}} end", {.italic = true});
        const std::size_t mixed = mp.replace_text("{{x}}", "ZZ");
        TEST_CHECK(mixed == 3);
        TEST_CHECK(mp.text() == "A ZZ B\nZZ and ZZ end");
    }

    // =========================================================================
    // M-2: add_empty_page() creates an empty page (two breaks around an empty paragraph)
    // =========================================================================
    {
        ooxpress::Document doc;
        doc.add_paragraph("PAGE ONE");
        doc.add_empty_page();
        doc.add_paragraph("AFTER EMPTY PAGE");
        // PAGE ONE, break paragraph, empty paragraph, break paragraph, AFTER EMPTY PAGE
        const std::vector<ooxpress::Paragraph> paras = doc.paragraphs();
        TEST_CHECK(paras.size() == 5);
        if (paras.size() == 5) {
            TEST_CHECK(paras[0].text() == "PAGE ONE");
            TEST_CHECK(paras[1].has_page_break());
            TEST_CHECK(paras[2].text().empty() && !paras[2].has_page_break());
            TEST_CHECK(paras[3].has_page_break());
            TEST_CHECK(paras[4].text() == "AFTER EMPTY PAGE");
        }

        pugi::xml_document raw = parse_xml(extract_part(save_to_u8(doc), "word/document.xml"));
        std::size_t page_breaks = 0;
        for (const pugi::xpath_node& xp : raw.select_nodes("//*[local-name()='br']")) {
            if (xp.node().attribute("w:type").as_string() == std::string_view("page")) ++page_breaks;
        }
        TEST_CHECK(page_breaks == 2);
    }

    // =========================================================================
    // M-3: DOCX whose root uses the default WordprocessingML namespace
    // =========================================================================
    {
        const std::string default_ns_doc =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<document xmlns=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<body><p><r><t>Hello default namespace</t></r></p>"
            "<tbl><tblGrid><gridCol w=\"3000\"/></tblGrid>"
            "<tr><tc><p><r><t>Cell text</t></r></p></tc></tr></tbl>"
            "<sectPr><pgSz w=\"11906\" h=\"16838\"/></sectPr></body></document>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", default_ns_doc},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.paragraphs().size() == 1);
        TEST_CHECK(doc.tables().size() == 1);
        TEST_CHECK(doc.get_text().find("Hello default namespace") != std::string::npos);
        TEST_CHECK(doc.tables()[0].cell(0, 0).text() == "Cell text\n");

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        ooxpress::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.get_text().find("Hello default namespace") != std::string::npos);
        TEST_CHECK(reopened.tables().size() == 1);
    }

    // =========================================================================
    // M-4: TOC field instruction split across several <w:instrText> runs
    // =========================================================================
    {
        auto heading = [](int level, const std::string& text) {
            return std::format(
                "<w:p><w:pPr><w:pStyle w:val=\"Heading{}\"/></w:pPr><w:r><w:t>{}</w:t></w:r></w:p>",
                level, text);
        };
        const std::string toc_xml =
            "<w:sdt><w:sdtPr><w:docPartObj>"
            "<w:docPartGallery w:val=\"Table of Contents\"/><w:docPartUnique/>"
            "</w:docPartObj></w:sdtPr><w:sdtContent>"
            "<w:p>"
            "<w:r><w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r><w:instrText xml:space=\"preserve\"> TOC \\o \"1-</w:instrText></w:r>"
            "<w:r><w:instrText xml:space=\"preserve\">4\" \\h \\z \\u </w:instrText></w:r>"
            "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r><w:t>stale toc</w:t></w:r>"
            "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
            "</w:p></w:sdtContent></w:sdt>";
        const std::string body = toc_xml + heading(1, "H1") + heading(2, "H2") +
                                 heading(3, "H3") + heading(4, "H4") + "<w:sectPr/>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(body)},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(saved_xml.find("1-4") != std::string::npos);
        TEST_CHECK(count_substr(saved_xml, "PAGEREF") == 4); // level 4 heading no longer drops out
        TEST_CHECK(saved_xml.find("H4") != std::string::npos);
        TEST_CHECK(saved_xml.find("stale toc") == std::string::npos);
    }

    // =========================================================================
    // M-5: replace_text()/replace_all() also replace text inside OMML formulas
    // =========================================================================
    {
        ooxpress::Document doc;
        ooxpress::Paragraph p = doc.add_paragraph("Before ");
        ooxpress::Equation eq = p.add_equation();
        eq.add_text("{{x}}");
        p.add_run(" After {{x}}");
        TEST_CHECK(p.text() == "Before {{x}} After {{x}}");
        TEST_CHECK(p.replace_text("{{x}}", "42") == 2);
        TEST_CHECK(p.text() == "Before 42 After 42");
        TEST_CHECK(eq.to_text() == "42");

        // Formula-only replacement
        ooxpress::Document doc2;
        auto eq2 = doc2.add_equation();
        eq2.add_text("{{y}} + 1");
        TEST_CHECK(doc2.replace_text("{{y}}", "z") == 1);
        TEST_CHECK(eq2.to_text() == "z + 1");

        // No match: no formula mutation and zero count
        ooxpress::Document doc3;
        auto eq3 = doc3.add_equation();
        eq3.add_text("{{a}}");
        TEST_CHECK(doc3.replace_text("{{missing}}", "v") == 0);
        TEST_CHECK(eq3.to_text() == "{{a}}");
    }

    // =========================================================================
    // M-6: hostile pgSz/pgMar values must not overflow the TOC tab position
    // =========================================================================
    {
        const std::string toc_xml =
            "<w:sdt><w:sdtPr><w:docPartObj>"
            "<w:docPartGallery w:val=\"Table of Contents\"/><w:docPartUnique/>"
            "</w:docPartObj></w:sdtPr><w:sdtContent>"
            "<w:p><w:r><w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r><w:instrText xml:space=\"preserve\"> TOC \\o \"1-3\" \\h \\z \\u </w:instrText></w:r>"
            "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r></w:p>"
            "</w:sdtContent></w:sdt>";
        const std::string body = toc_xml +
            "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:r><w:t>Heading</w:t></w:r></w:p>"
            "<w:sectPr>"
            "<w:pgSz w:w=\"9223372036854775807\" w:h=\"16838\"/>"
            "<w:pgMar w:top=\"1440\" w:right=\"9223372036854775807\" w:bottom=\"1440\" "
            "w:left=\"-9223372036854775808\" w:header=\"720\" w:footer=\"720\" w:gutter=\"0\"/>"
            "</w:sectPr>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(body)},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_xml = extract_part(out, "word/document.xml");
        pugi::xml_document parsed = parse_xml(saved_xml);
        bool found_tab = false;
        for (const pugi::xpath_node& xp : parsed.select_nodes("//*[local-name()='tab']")) {
            pugi::xml_node tab = xp.node();
            const std::string_view val = tab.attribute("w:val").as_string();
            if (val != "right") continue;
            found_tab = true;
            const long long pos = tab.attribute("w:pos").as_llong(-1);
            TEST_CHECK(pos >= 2880 && pos <= 2000000);
        }
        TEST_CHECK(found_tab);
        TEST_CHECK(saved_xml.find("w:pos=\"2000000\"") != std::string::npos);
    }

    // =========================================================================
    // M-7: add_internal_hyperlink() rejects a paragraph of another document
    // =========================================================================
    {
        ooxpress::Document a, b;
        ooxpress::Paragraph pb = b.add_paragraph("B paragraph");
        ooxpress::TextRun link = a.add_internal_hyperlink(pb, "link", "anchor");
        TEST_CHECK(!link.is_valid());
        TEST_CHECK(a.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(b.hyperlinks().empty());
        TEST_CHECK(b.get_text() == "B paragraph\n");
        // Same-document internal hyperlink still works
        ooxpress::Paragraph pa = a.add_paragraph("A paragraph");
        ooxpress::TextRun ok_link = a.add_internal_hyperlink(pa, "link", "anchor");
        TEST_CHECK(ok_link.is_valid());
        TEST_CHECK(a.hyperlinks().size() == 1);
    }

    // =========================================================================
    // M-8: charts with the same rel_id in a header and in word/document.xml
    // =========================================================================
    {
        auto chart_xml = [](const std::string& title) {
            return std::format(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
                "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
                "<c:chart><c:title><c:tx><c:rich><a:p><a:r><a:t>{}</a:t></a:r></a:p></c:rich></c:tx></c:title>"
                "<c:plotArea><c:barChart/></c:plotArea></c:chart></c:chartSpace>", title);
        };
        auto chart_paragraph = [](const std::string& rid) {
            return std::format(
                "<w:p><w:r><w:drawing><wp:inline>"
                "<wp:extent cx=\"952500\" cy=\"952500\"/>"
                "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\">"
                "<c:chart r:id=\"{}\"/>"
                "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>", rid);
        };
        const std::string doc_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdHdr\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" "
            "Target=\"header1.xml\"/>"
            "<Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart\" "
            "Target=\"charts/chartBody.xml\"/>"
            "</Relationships>", kRelNs);
        const std::string hdr_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart\" "
            "Target=\"charts/chartHeader.xml\"/>"
            "</Relationships>", kRelNs);
        const std::string header_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:hdr {}>{}</w:hdr>", kWordNs, chart_paragraph("rId1"));
        const std::string document_xml = minimal_document_xml(
            chart_paragraph("rId1") +
            "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rIdHdr\"/></w:sectPr>");
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", document_xml},
            {"word/_rels/document.xml.rels", doc_rels},
            {"word/header1.xml", header_xml},
            {"word/_rels/header1.xml.rels", hdr_rels},
            {"word/charts/chartHeader.xml", chart_xml("HeaderChart")},
            {"word/charts/chartBody.xml", chart_xml("BodyChart")},
        });

        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        // Document::charts() traverses all parts: the body chart and the header chart are returned,
        // each resolved against its own part (body rel_id="rId1" must not pick the header chart)
        const std::vector<ooxpress::ChartInfo> charts = doc.charts();
        TEST_CHECK(charts.size() == 2);
        if (charts.size() == 2) {
            TEST_CHECK(charts[0].relationship_id == "rId1");
            TEST_CHECK(charts[0].title == "BodyChart");
            TEST_CHECK(charts[0].archive_path == "word/charts/chartBody.xml");
            TEST_CHECK(charts[1].relationship_id == "rId1");
            TEST_CHECK(charts[1].title == "HeaderChart");
            TEST_CHECK(charts[1].archive_path == "word/charts/chartHeader.xml");
        }
        TEST_CHECK(doc.extract_chart_data("rId1").title == "BodyChart");
        // Archive path lookup remains unambiguous
        TEST_CHECK(doc.extract_chart_data("word/charts/chartHeader.xml").title == "HeaderChart");
    }

    // =========================================================================
    // M-9: linked images (r:link) in header/footer relationships survive save
    // =========================================================================
    {
        const std::string header_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:hdr {}><w:p><w:r><w:drawing><wp:inline>"
            "<wp:extent cx=\"1000\" cy=\"1000\"/>"
            "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
            "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"1\" name=\"linked\"/><pic:cNvPicPr/></pic:nvPicPr>"
            "<pic:blipFill><a:blip r:link=\"rIdLink\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
            "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"1000\" cy=\"1000\"/></a:xfrm>"
            "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>"
            "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p></w:hdr>", kWordNs);
        const std::string doc_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdHdr\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" "
            "Target=\"header1.xml\"/>"
            "</Relationships>", kRelNs);
        const std::string hdr_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdLink\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
            "Target=\"https://example.com/logo.png\" TargetMode=\"External\"/>"
            "</Relationships>", kRelNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:r><w:t>Body</w:t></w:r></w:p>"
                "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rIdHdr\"/></w:sectPr>")},
            {"word/_rels/document.xml.rels", doc_rels},
            {"word/header1.xml", header_xml},
            {"word/_rels/header1.xml.rels", hdr_rels},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_hdr_rels = extract_part(out, "word/_rels/header1.xml.rels");
        TEST_CHECK(rel_type_for_id(saved_hdr_rels, "rIdLink").ends_with("/image"));
        TEST_CHECK(rel_target_for_id(saved_hdr_rels, "rIdLink") == "https://example.com/logo.png");
        TEST_CHECK(saved_hdr_rels.find("External") != std::string::npos);
        const std::string saved_hdr = extract_part(out, "word/header1.xml");
        TEST_CHECK(saved_hdr.find("r:link=\"rIdLink\"") != std::string::npos);
    }

    // =========================================================================
    // M-10: failed remove_paragraph()/remove_table() must not invalidate wrappers
    // =========================================================================
    {
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 2);
        ooxpress::TableCell cell = tbl.cell(0, 0);
        ooxpress::Paragraph cp = cell.paragraphs().front();
        TEST_CHECK(cp.is_valid() && cell.is_valid());

        TEST_CHECK(!doc.remove_paragraph(cp)); // the paragraph is inside a table cell
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(cp.is_valid());
        TEST_CHECK(cell.is_valid());
        TEST_CHECK(cell.text() == "\n");
        TEST_CHECK(doc.paragraphs().empty());

        ooxpress::Table nested = cell.add_table(1, 1);
        ooxpress::TableCell nested_cell = nested.cell(0, 0);
        TEST_CHECK(nested.is_valid() && nested_cell.is_valid());
        TEST_CHECK(!doc.remove_table(nested)); // not a direct child of body
        TEST_CHECK(doc.last_error_code() == ooxpress::ErrorCode::InvalidArgument);
        TEST_CHECK(nested.is_valid());
        TEST_CHECK(nested_cell.is_valid());
        TEST_CHECK(doc.tables().size() == 1);

        ooxpress::Document other;
        ooxpress::Table other_tbl = other.add_table(1, 1);
        TEST_CHECK(!doc.remove_table(other_tbl));
        TEST_CHECK(other_tbl.is_valid());
        TEST_CHECK(other.tables().size() == 1);
    }

    // =========================================================================
    // L-1: Application/AppVersion absent in docProps/app.xml stay empty
    // =========================================================================
    {
        const std::string app_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
            "<Company>OnlyCompany</Company></Properties>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml(
                "<Override PartName=\"/docProps/app.xml\" "
                "ContentType=\"application/vnd.openxmlformats-officedocument.extended-properties+xml\"/>")},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>Body</w:t></w:r></w:p>")},
            {"docProps/app.xml", app_xml},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.properties().company == "OnlyCompany");
        TEST_CHECK(doc.properties().application.empty());
        TEST_CHECK(doc.properties().app_version.empty());

        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_app = extract_part(out, "docProps/app.xml");
        TEST_CHECK(saved_app.find("OnlyCompany") != std::string::npos);
        TEST_CHECK(saved_app.find("<Application>") == std::string::npos);
        TEST_CHECK(saved_app.find("<AppVersion>") == std::string::npos);
    }

    // =========================================================================
    // L-2: rIdStyles/rIdSettings already taken by another relationship type
    // =========================================================================
    {
        const std::string doc_rels = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"{}\">"
            "<Relationship Id=\"rIdStyles\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" "
            "Target=\"https://example.com/styles\" TargetMode=\"External\"/>"
            "<Relationship Id=\"rIdSettings\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" "
            "Target=\"https://example.com/settings\" TargetMode=\"External\"/>"
            "</Relationships>", kRelNs);
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:hyperlink r:id=\"rIdStyles\"><w:r><w:t>link1</w:t></w:r></w:hyperlink>"
                "<w:hyperlink r:id=\"rIdSettings\"><w:r><w:t>link2</w:t></w:r></w:hyperlink></w:p>")},
            {"word/_rels/document.xml.rels", doc_rels},
        });
        ooxpress::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string saved_rels = extract_part(out, "word/_rels/document.xml.rels");
        // The original hyperlink relationships keep their IDs and types
        TEST_CHECK(rel_type_for_id(saved_rels, "rIdStyles").ends_with("/hyperlink"));
        TEST_CHECK(rel_target_for_id(saved_rels, "rIdStyles") == "https://example.com/styles");
        TEST_CHECK(rel_type_for_id(saved_rels, "rIdSettings").ends_with("/hyperlink"));
        TEST_CHECK(rel_target_for_id(saved_rels, "rIdSettings") == "https://example.com/settings");
        // Styles/settings got free IDs and point to the parts
        pugi::xml_document parsed = parse_xml(saved_rels);
        pugi::xml_node rels_root = parsed.child("Relationships");
        if (!rels_root) rels_root = parsed.first_child();
        bool found_styles = false;
        bool found_settings = false;
        for (pugi::xml_node r : rels_root.children()) {
            const std::string type = r.attribute("Type").as_string();
            const std::string id = r.attribute("Id").as_string();
            if (type.ends_with("/styles")) {
                found_styles = true;
                TEST_CHECK(id != "rIdStyles");
                TEST_CHECK(r.attribute("Target").as_string() == std::string_view("styles.xml"));
            } else if (type.ends_with("/settings")) {
                found_settings = true;
                TEST_CHECK(id != "rIdSettings");
                TEST_CHECK(r.attribute("Target").as_string() == std::string_view("settings.xml"));
            }
        }
        TEST_CHECK(found_styles);
        TEST_CHECK(found_settings);
        TEST_CHECK(!extract_part(out, "word/styles.xml").empty());
    }

    // =========================================================================
    // TableRow::add_cell() extends the grid and pads the other rows to keep it consistent
    // =========================================================================
    {
        ooxpress::Document doc;
        ooxpress::Table tbl = doc.add_table(2, 2);
        TEST_CHECK(tbl.rows()[0].add_cell("extra").is_valid());
        TEST_CHECK(tbl.rows()[0].cells().size() == 3);
        TEST_CHECK(tbl.rows()[1].cells().size() == 3);
        TEST_CHECK(tbl.cell(1, 2).text() == "\n");
        TEST_CHECK(tbl.column_count() == 3);
        pugi::xml_document raw = parse_xml(extract_part(save_to_u8(doc), "word/document.xml"));
        std::size_t grid_cols = 0;
        for (const pugi::xpath_node& xp : raw.select_nodes("//*[local-name()='tblGrid']/*[local-name()='gridCol']")) {
            (void)xp;
            ++grid_cols;
        }
        TEST_CHECK(grid_cols == 3);
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_regressions_7 passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_regressions_7: %d failures\n", g_failures);
    return 1;
}
