// Internal ooxpress header (not installed with the library).
// Full definition of Document::Impl (PIMPL) and shared helpers for the document_*.cpp TUs.
// Does not affect the public ABI: from the outside Document remains an opaque unique_ptr<Impl>,
// and the Impl definition never leaves src/ and never appears in public headers.
#pragma once

#include "ooxpress/document.hpp"
#include "detail/xml_utils.hpp"
#include "detail/table_cache.hpp"
#include "detail/zip_archive.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ooxpress::detail {

// ==== Shared constants and helpers (previously an anonymous namespace in document.cpp); needed by several TUs ====

inline constexpr std::string_view kMainDocPart = "word/document.xml";

inline const char* const kDefaultStylesXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
    "  <w:docDefaults>\n"
    "    <w:rPrDefault>\n"
    "      <w:rPr>\n"
    "        <w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:eastAsia=\"Calibri\" w:cs=\"Calibri\"/>\n"
    "        <w:sz w:val=\"22\"/>\n"
    "        <w:szCs w:val=\"22\"/>\n"
    "      </w:rPr>\n"
    "    </w:rPrDefault>\n"
    "    <w:pPrDefault/>\n"
    "  </w:docDefaults>\n"
    "  <w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\">\n"
    "    <w:name w:val=\"Normal\"/>\n"
    "    <w:qFormat/>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading1\">\n"
    "    <w:name w:val=\"heading 1\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"40\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading2\">\n"
    "    <w:name w:val=\"heading 2\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"160\" w:after=\"80\"/><w:outlineLvl w:val=\"1\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"32\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading3\">\n"
    "    <w:name w:val=\"heading 3\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"120\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"1F3763\"/><w:sz w:val=\"28\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading4\">\n"
    "    <w:name w:val=\"heading 4\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"100\" w:after=\"40\"/><w:outlineLvl w:val=\"3\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:i/><w:color w:val=\"2F5496\"/><w:sz w:val=\"24\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading5\">\n"
    "    <w:name w:val=\"heading 5\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"80\" w:after=\"40\"/><w:outlineLvl w:val=\"4\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:color w:val=\"2F5496\"/><w:sz w:val=\"22\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading6\">\n"
    "    <w:name w:val=\"heading 6\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"60\" w:after=\"40\"/><w:outlineLvl w:val=\"5\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:i/><w:color w:val=\"1F3763\"/><w:sz w:val=\"20\"/></w:rPr>\n"
    "  </w:style>\n"
    "</w:styles>";

// Service footnote/endnote entries (w:type="separator", "continuationSeparator",
// "continuationNotice") are referenced implicitly by Word/LibreOffice and may carry a positive
// w:id (LibreOffice writes continuationSeparator with w:id="1"). They must never be pruned as
// "orphan" notes and must not be exposed as real notes by footnotes()/endnotes()
[[nodiscard]] inline bool is_service_note_entry(pugi::xml_node note) noexcept {
    if (!note) return false;
    const std::string_view type = note.attribute("w:type").as_string();
    return type == "separator" || type == "continuationSeparator" || type == "continuationNotice";
}

[[nodiscard]] inline std::string make_scoped_rel_key(std::string_view part_path, std::string_view rel_id) {
    std::string key;
    key.reserve(part_path.size() + 1 + rel_id.size());
    key.append(part_path);
    key.push_back('|');
    key.append(rel_id);
    return key;
}

[[nodiscard]] inline std::size_t extract_max_numeric_id(std::string_view s) noexcept {
    std::size_t max_val = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        if (std::isdigit(static_cast<unsigned char>(s[i]))) {
            std::size_t j = i;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) {
                ++j;
            }
            std::size_t val = 0;
            auto [ptr, ec] = std::from_chars(s.data() + i, s.data() + j, val);
            if (ec == std::errc{} && val > max_val) {
                max_val = val;
            }
            i = j;
        } else {
            ++i;
        }
    }
    return max_val;
}

// Sane maxima for IDs accepted from a file (2^31 - 2):
// - signed counters (bookmarks, footnotes, endnotes, comments) are not driven to saturation
//   by a hostile w:id="2147483647", and when the range is exhausted a free ID is searched in the DOM;
// - the docPr/rId counter (ST_DrawingElementId = xsd:unsignedInt <= UINT32_MAX) is not driven
//   by a hostile id="18446744073709551615" and does not exceed unsignedInt
inline constexpr int kMaxAcceptedIntId = std::numeric_limits<int>::max() - 1;
inline constexpr std::size_t kMaxAcceptedDocPrId = static_cast<std::size_t>(kMaxAcceptedIntId);
inline constexpr std::size_t kMaxDocPrId = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());

// Parses chart XML (c:chartSpace) into ChartData: title, type, categories, and series.
// Iterative traversal without recursive XPath (Stack Overflow protection); invalid XML yields an empty ChartData
[[nodiscard]] inline ChartData parse_chart_xml(const std::string& xml) {
    ChartData cd;
    pugi::xml_document doc;
    if (!doc.load_string(xml.c_str())) return cd;

    if (pugi::xml_node title_node = find_descendant(doc, "c:title")) {
        std::string full_title;
        for_each_descendant(title_node, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "a:t") == 0) {
                full_title += cur.child_value();
            }
        });
        if (full_title.empty()) {
            if (pugi::xml_node v = find_descendant(title_node, "c:v")) {
                full_title = v.child_value();
            }
        }
        cd.title = std::move(full_title);
    }

    if (find_descendant(doc, "c:lineChart")) cd.type = ChartType::Line;
    else if (find_descendant(doc, "c:pieChart")) cd.type = ChartType::Pie;
    else cd.type = ChartType::Bar;

    bool cats_loaded = false;
    for_each_descendant(doc, [&](pugi::xml_node ser) {
        if (std::strcmp(ser.name(), "c:ser") != 0) return;

        if (!cats_loaded) {
            if (pugi::xml_node cat = ser.child("c:cat")) {
                for_each_descendant(cat, [&](pugi::xml_node v) {
                    if (std::strcmp(v.name(), "c:v") == 0) {
                        cd.categories.push_back(v.child_value());
                    }
                });
                cats_loaded = true;
            }
        }

        ChartSeries cs;
        if (pugi::xml_node tx = ser.child("c:tx")) {
            if (pugi::xml_node v = find_descendant(tx, "c:v")) {
                cs.name = v.child_value();
            }
        }
        if (pugi::xml_node val_node = ser.child("c:val")) {
            for_each_descendant(val_node, [&](pugi::xml_node v) {
                if (std::strcmp(v.name(), "c:v") == 0) {
                    cs.values.push_back(parse_double_invariant(v.child_value(), 0.0));
                }
            });
        }
        cd.series.push_back(std::move(cs));
    });
    return cd;
}

[[nodiscard]] inline std::string mime_type_for_extension(std::string_view ext) {
    if (ascii_iequals(ext, "png"))  return "image/png";
    if (ascii_iequals(ext, "bmp"))  return "image/bmp";
    if (ascii_iequals(ext, "gif"))  return "image/gif";
    if (ascii_iequals(ext, "svg"))  return "image/svg+xml";
    if (ascii_iequals(ext, "tif") || ascii_iequals(ext, "tiff")) return "image/tiff";
    if (ascii_iequals(ext, "emf"))  return "image/x-emf";
    if (ascii_iequals(ext, "wmf"))  return "image/x-wmf";
    if (ascii_iequals(ext, "webp")) return "image/webp";
    return "image/jpeg";
}

inline void ensure_part_root_namespaces(pugi::xml_node root) {
    if (!root) return;
    auto add_ns = [&](const char* name, const char* val) {
        if (!root.attribute(name)) root.append_attribute(name) = val;
    };
    add_ns("xmlns:w", "http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    add_ns("xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    add_ns("xmlns:m", "http://schemas.openxmlformats.org/officeDocument/2006/math");
    add_ns("xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    add_ns("xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    add_ns("xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    add_ns("xmlns:wps", "http://schemas.microsoft.com/office/word/2010/wordprocessingShape");
    add_ns("xmlns:v", "urn:schemas-microsoft-com:vml");
    add_ns("xmlns:o", "urn:schemas-microsoft-com:office:office");
    add_ns("xmlns:w10", "urn:schemas-microsoft-com:office:word");
    add_ns("xmlns:c", "http://schemas.openxmlformats.org/drawingml/2006/chart");
}

// Iterative collection of all <w:p> paragraphs inside the root node (replaces recursive XPath ".//w:p")
[[nodiscard]] inline std::vector<pugi::xml_node> collect_descendant_paragraphs(pugi::xml_node root) {
    std::vector<pugi::xml_node> paras;
    if (!root) return paras;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:p") == 0) {
            paras.push_back(cur);
        }
    });
    return paras;
}

// The internal style bridges resolve_style_heading_level/ensure_heading_style_id (defined in
// document_styling.cpp) are declared in the public document.hpp together with the friend
// declarations that grant them access to Document::m_impl: a qualified friend declaration
// requires a prior declaration visible in the same translation unit, and a public header cannot
// include the private implementation header (L-8)

} // namespace ooxpress::detail

namespace ooxpress {

using namespace detail;

// ==== Document::Impl — document PIMPL ====

struct Document::Impl {
    Document* m_self = nullptr;
    detail::DocumentAnchor m_active_anchor;

    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    // Cache of the trailing <w:sectPr> — a direct child of <w:body> (per CT_Body it is always the last child).
    // Without it, the linear search for sectPr on every paragraph insertion gives O(N^2) on large documents.
    // Populated only in non-const methods (const getters do not write anything); reset when the DOM
    // is reloaded and on any mutation of the body's direct child list.
    pugi::xml_node m_sect_pr;
    bool m_sect_pr_cached = false;
    // Table structure cache (list of <w:tr> + cell index) for Table::cell/insert_row/remove_row.
    // Holds pointers to DOM nodes: reset together with the sectPr cache on DOM reload
    // and on any mutation that removes or moves nodes outside Table::insert_row/remove_row
    // (invariants — see detail/table_cache.hpp)
    detail::TableStructureCache m_table_cache;
    std::filesystem::path m_source_path;
    std::vector<std::byte> m_source_memory_archive;
    SecurityLimits m_security_limits{};
    bool m_pretty_print_xml = false;
    mutable std::mutex m_error_mutex;
    mutable std::mutex m_io_mutex;
    mutable ErrorInfo m_last_error_info;
    // Duplicate atomic last-error code: last_error_code() is a noexcept getter
    // that reads the value without locking (including when m_error_mutex is held by a writing
    // thread). Reading the non-atomic m_last_error_info.code in that situation would be
    // a data race per [intro.races]
    mutable std::atomic<ErrorCode> m_last_error_code{ErrorCode::Success};

    pugi::xml_document m_rels_doc;
    bool m_has_rels_doc = false;

    pugi::xml_document m_content_types_doc;
    bool m_has_content_types_doc = false;

    pugi::xml_document m_settings_doc;
    bool m_has_settings_doc = false;

    pugi::xml_document m_styles_doc;
    bool m_has_styles_doc = false;
    // Lazy cache "styleId -> heading level (0 = not a heading)" built from word/styles.xml.
    // Invalidated whenever m_styles_doc is reloaded or modified
    mutable StringMap<int> m_style_heading_cache;
    mutable bool m_style_heading_cache_ready = false;

    pugi::xml_document m_footnotes_doc;
    bool m_has_footnotes_doc = false;
    std::shared_ptr<pugi::xml_document> m_footnotes_rels_doc;

    pugi::xml_document m_endnotes_doc;
    bool m_has_endnotes_doc = false;
    std::shared_ptr<pugi::xml_document> m_endnotes_rels_doc;

    pugi::xml_document m_comments_doc;
    bool m_has_comments_doc = false;
    std::shared_ptr<pugi::xml_document> m_comments_rels_doc;

    // Threaded comments metadata (word/commentsExtended.xml, w15:commentsEx):
    // w15:paraId references the last paragraph of a comment (w14:paraId), w15:paraIdParent
    // links a reply to its thread root, w15:done marks a resolved thread
    pugi::xml_document m_comments_extended_doc;
    bool m_has_comments_extended_doc = false;
    std::uint32_t m_next_para_id = 0x2A000000U;
    // Lowercase w14:paraId values known to the comments/commentsExtended parts: built once on
    // first use so ID generation is O(1) instead of rescanning both DOMs for every new ID
    mutable StringSet m_used_para_ids;
    mutable bool m_used_para_ids_ready = false;
    // Threading index of the comments parts (node handles + maps), built lazily once and kept
    // up to date incrementally by the comment APIs, so a reply/resolve/lookup does not rescan
    // all comments and the body (previously O(C) per reply -> O(C^2) for C threads)
    struct CommentCache {
        bool ready = false;
        std::unordered_map<std::string, int> para_to_comment;
        std::unordered_map<std::string, std::string> parent_of;
        std::unordered_map<std::string, bool> done_of;
        std::unordered_map<int, pugi::xml_node> comment_by_id;
        std::unordered_map<std::string, pugi::xml_node> ex_by_para;
        std::unordered_map<int, pugi::xml_node> ref_paragraph_by_comment;
    };
    mutable CommentCache m_comment_cache;
    void ensure_comment_cache() const;
    void invalidate_comment_cache() const noexcept { m_comment_cache = CommentCache{}; }

    pugi::xml_document m_core_props_doc;
    bool m_has_core_props_doc = false;

    pugi::xml_document m_app_props_doc;
    bool m_has_app_props_doc = false;

    DocProperties m_properties;
    bool m_update_fields_on_open = false;

    struct EmbeddedMedia {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string filename;
        std::string target_in_word;
        std::string archive_path;
        std::string content_type;
        std::string extension;
        std::vector<std::uint8_t> data;
        bool is_lazy_in_source = false;
        bool in_secondary_part = false;
    };

    struct EmbeddedChart {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string target_in_word;
        std::string archive_path;
        std::string xml_content;
        // Parsed chart data. xml_content is created on load / add_chart() and never
        // changes afterwards, so parsing is done once; charts() and extract_chart_data() are
        // pure reads without a repeated load_string and without writing to the cache from const methods
        ChartData parsed;
        double width_px = 480.0;
        double height_px = 280.0;
        bool in_secondary_part = false;
        // Embedded workbook (word/embeddings/*.xlsx) and the chart part relationship to it.
        // Empty for charts loaded from foreign files without embedded data (their parts are copied
        // verbatim from the source archive on save)
        std::string workbook_rel_id;
        std::string workbook_archive_path;
        std::string workbook_target;
        std::vector<std::uint8_t> workbook_data;
        // Original chart relationships part content loaded from the source package (kept on
        // in-place saves so additional chart relationships are not lost); empty for charts
        // created by add_chart() or imported into another package, where save() generates a
        // minimal .rels from the workbook fields above
        std::string rels_xml;
    };

    struct EmbeddedHyperlink {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string url;
        bool in_secondary_part = false;
    };

    struct PartRelationship {
        std::string rel_id;
        std::string type;
        std::string target;
        std::string target_mode;
    };

    struct HeaderFooterEntry {
        bool is_header = true;
        HeaderFooterType type = HeaderFooterType::Default;
        std::string rel_id;
        std::string filename;
        std::string archive_path;
        std::shared_ptr<pugi::xml_document> xml_doc;
        std::shared_ptr<pugi::xml_document> rels_doc;
        std::vector<PartRelationship> part_rels;
    };

    std::vector<EmbeddedMedia> m_media;
    std::vector<EmbeddedChart> m_charts;
    std::vector<EmbeddedHyperlink> m_hyperlinks;
    std::vector<HeaderFooterEntry> m_header_footers;
    std::vector<PartRelationship> m_footnotes_rels;
    std::vector<PartRelationship> m_endnotes_rels;
    std::vector<PartRelationship> m_comments_rels;
    // Parts of the source archive forbidden to copy on save. OPC names are case-insensitive
    // (ECMA-376 Part 2), so keys are stored and compared via ascii_lower_key(...)
    StringSet m_removed_archive_files;
    // Keys in m_known_rels: "part_path|rId" and (for fast lookup from the main doc) "rId"
    StringMap<std::string> m_known_rels;
    std::size_t m_next_docpr_id = 100;
    int m_next_bookmark_id = 1;
    int m_next_footnote_id = 1;
    int m_next_endnote_id = 1;
    int m_next_comment_id = 1;
    int m_next_revision_id = 1;
    // Hints for the linear search of a free ID when the counter is saturated
    mutable std::size_t m_sat_docpr_hint = 100;
    mutable int m_sat_bookmark_hint = 1;
    mutable int m_sat_footnote_hint = 1;
    mutable int m_sat_endnote_hint = 1;
    mutable int m_sat_comment_hint = 1;
    mutable int m_sat_revision_hint = 1;
    bool m_different_odd_even = false;

    // ==== Transactional save: lazy, copy-on-write snapshots ====
    // refresh_tables_of_contents() / purge_unused_resources() mutate the document before the
    // archive bytes are written. If the write fails (locked target file, full disk, rename
    // failure), rollback() restores the captured state instead of leaving the document
    // half-mutated: mutated parts are restored from the snapshot, the anchor is rotated, so
    // every outstanding wrapper handle becomes invalid (safe — same as on reload).
    // The snapshot is created by save()/save_to_memory() right before write_to_zip_writer() and
    // committed only after the archive is fully written.
    // Only the pieces that are actually about to be mutated are deep-copied, lazily on the first
    // mutation: a typical save (no TOC, no orphaned resources) pays O(1) instead of deep-copying
    // the whole DOM and media bytes on every save. Small metadata containers (part
    // lists, known relationships, removed archive entries) are copied eagerly. TOC refresh is
    // journaled separately (inserted service bookmarks + only the rebuilt sdtContent subtrees),
    // so documents with a TOC do not copy the entire body either.
    struct SaveSnapshot {
        Impl& impl;
        bool committed = false;

        // TOC refresh journal: refresh_tables_of_contents() only inserts service bookmarks into
        // heading paragraphs and rebuilds the contents of TOC w:sdt/w:sdtContent elements.
        // Instead of deep-copying the whole DOM on every save of a document with a TOC, the
        // snapshot records the inserted bookmark nodes and deep-copies only each mutated
        // sdtContent subtree. Rollback removes the inserted bookmarks, restores the copied TOC
        // contents and the bookmark id counter.
        bool toc_journal_active = false;
        int toc_next_bookmark_id_snap = 0;
        std::vector<pugi::xml_node> toc_inserted_bookmarks;
        struct TocContentSnapshot {
            pugi::xml_node sdt_content{};
            pugi::xml_document children;
        };
        std::vector<TocContentSnapshot> toc_content_snaps;
        bool rels_captured = false;
        pugi::xml_document rels_snap;
        bool content_types_captured = false;
        pugi::xml_document content_types_snap;
        bool footnotes_captured = false;
        pugi::xml_document footnotes_snap;
        bool endnotes_captured = false;
        pugi::xml_document endnotes_snap;
        bool comments_captured = false;
        pugi::xml_document comments_snap;
        bool comments_extended_captured = false;
        pugi::xml_document comments_extended_snap;
        // Shared documents (secondary part .rels, header/footer parts and their .rels) captured
        // on demand and keyed by the live document address
        std::vector<std::pair<std::shared_ptr<pugi::xml_document>, pugi::xml_document>> shared_doc_snaps;
        // Small metadata vectors/sets: safe to copy eagerly
        std::vector<HeaderFooterEntry> header_footers;
        std::vector<PartRelationship> footnotes_rels;
        std::vector<PartRelationship> endnotes_rels;
        std::vector<PartRelationship> comments_rels;
        StringSet removed_archive_files;
        StringMap<std::string> known_rels;
        // Vectors with potentially large payloads (media bytes, chart XML/workbooks) — lazy
        bool media_captured = false;
        std::vector<EmbeddedMedia> media;
        bool charts_captured = false;
        std::vector<EmbeddedChart> charts;
        bool hyperlinks_captured = false;
        std::vector<EmbeddedHyperlink> hyperlinks;

        // Replaces the contents of dst with a deep copy of src (whole root children: the
        // declaration node and the root element)
        static void copy_document(pugi::xml_document& dst, const pugi::xml_document& src) {
            dst.reset();
            for (pugi::xml_node c = src.first_child(); c; c = c.next_sibling()) {
                dst.append_copy(c);
            }
        }

        explicit SaveSnapshot(Impl& owner) : impl(owner) {
            header_footers = owner.m_header_footers;
            footnotes_rels = owner.m_footnotes_rels;
            endnotes_rels = owner.m_endnotes_rels;
            comments_rels = owner.m_comments_rels;
            removed_archive_files = owner.m_removed_archive_files;
            known_rels = owner.m_known_rels;
        }

        void begin_toc_journal() {
            if (toc_journal_active) return;
            toc_journal_active = true;
            toc_next_bookmark_id_snap = impl.m_next_bookmark_id;
        }
        void record_inserted_bookmark(pugi::xml_node node) {
            if (toc_journal_active && node) toc_inserted_bookmarks.push_back(node);
        }
        void capture_toc_content(pugi::xml_node sdt_content) {
            if (!toc_journal_active || !sdt_content) return;
            for (const auto& entry : toc_content_snaps) {
                if (entry.sdt_content.internal_object() == sdt_content.internal_object()) return;
            }
            pugi::xml_document snap_doc;
            for (pugi::xml_node c = sdt_content.first_child(); c; c = c.next_sibling()) {
                snap_doc.append_copy(c);
            }
            toc_content_snaps.push_back(TocContentSnapshot{sdt_content, std::move(snap_doc)});
        }
        // Called right before a mutation of the corresponding live state. All methods are
        // idempotent: the first call takes the copy, subsequent calls are cheap no-ops.
        void capture_rels() {
            if (rels_captured) return;
            copy_document(rels_snap, impl.m_rels_doc);
            rels_captured = true;
        }
        void capture_content_types() {
            if (content_types_captured) return;
            copy_document(content_types_snap, impl.m_content_types_doc);
            content_types_captured = true;
        }
        void capture_footnotes() {
            if (footnotes_captured) return;
            copy_document(footnotes_snap, impl.m_footnotes_doc);
            footnotes_captured = true;
        }
        void capture_endnotes() {
            if (endnotes_captured) return;
            copy_document(endnotes_snap, impl.m_endnotes_doc);
            endnotes_captured = true;
        }
        void capture_comments() {
            if (comments_captured) return;
            copy_document(comments_snap, impl.m_comments_doc);
            comments_captured = true;
        }
        void capture_comments_extended() {
            if (comments_extended_captured) return;
            copy_document(comments_extended_snap, impl.m_comments_extended_doc);
            comments_extended_captured = true;
        }
        void capture_shared_doc(const std::shared_ptr<pugi::xml_document>& doc) {
            if (!doc) return;
            for (const auto& entry : shared_doc_snaps) {
                if (entry.first.get() == doc.get()) return;
            }
            pugi::xml_document snap_doc;
            copy_document(snap_doc, *doc);
            shared_doc_snaps.emplace_back(doc, std::move(snap_doc));
        }
        void capture_media() {
            if (media_captured) return;
            media = impl.m_media;
            media_captured = true;
        }
        void capture_charts() {
            if (charts_captured) return;
            charts = impl.m_charts;
            charts_captured = true;
        }
        void capture_hyperlinks() {
            if (hyperlinks_captured) return;
            hyperlinks = impl.m_hyperlinks;
            hyperlinks_captured = true;
        }

        void commit() noexcept { committed = true; }

        // Defined in document_save.cpp (out-of-line: restores DOM caches invalidated on mutation,
        // which are declared later in Impl)
        void rollback() noexcept;

        ~SaveSnapshot() {
            rollback();
        }
    };

    // Iterative collection of all used positive int IDs by element/attribute across all document parts
    void collect_used_int_ids(const char* element_name,
                              const char* attr_name,
                              std::unordered_set<int>& out) const {
        auto scan_root = [&](pugi::xml_node root) {
            if (!root) return;
            for_each_descendant(root, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), element_name) == 0) {
                    const int id = cur.attribute(attr_name).as_int(0);
                    if (id > 0) out.insert(id);
                }
            });
        };
        scan_root(m_body);
        for (const auto& hf : m_header_footers) {
            if (hf.xml_doc) scan_root(*hf.xml_doc);
        }
        if (m_has_footnotes_doc) scan_root(m_footnotes_doc);
        if (m_has_endnotes_doc) scan_root(m_endnotes_doc);
        if (m_has_comments_doc) scan_root(m_comments_doc);
    }

    // Returns the smallest free positive int ID (< INT_MAX) without exceptions (for noexcept API)
    [[nodiscard]] int allocate_free_int_id(int& sat_hint,
                                           const char* element_name,
                                           const char* attr_name) const noexcept {
        try {
            std::unordered_set<int> used;
            collect_used_int_ids(element_name, attr_name, used);
            constexpr int kMaxInt = std::numeric_limits<int>::max();
            const int start = std::clamp(sat_hint, 1, kMaxInt - 1);
            for (int cand = start; cand < kMaxInt; ++cand) {
                if (!used.contains(cand)) {
                    sat_hint = (cand < kMaxInt - 1) ? cand + 1 : 1;
                    return cand;
                }
            }
            for (int cand = 1; cand < start; ++cand) {
                if (!used.contains(cand)) {
                    sat_hint = cand + 1;
                    return cand;
                }
            }
            return 1;
        } catch (...) {
            return 1;
        }
    }

    // Returns the smallest free docPr/rId ID in the range [100, UINT32_MAX] without exceptions
    [[nodiscard]] std::size_t allocate_free_docpr_id() const noexcept {
        try {
            std::unordered_set<std::size_t> used;
            auto scan_drawing_root = [&](pugi::xml_node root) {
                if (!root) return;
                for_each_descendant(root, [&](pugi::xml_node cur) {
                    const std::string_view name = cur.name();
                    if (name == "wp:docPr" || name == "pic:cNvPr") {
                        const std::size_t id = cur.attribute("id").as_ullong(0);
                        if (id > 0) used.insert(id);
                    }
                });
            };
            scan_drawing_root(m_body);
            for (const auto& hf : m_header_footers) {
                if (hf.xml_doc) scan_drawing_root(*hf.xml_doc);
            }
            if (m_has_footnotes_doc) scan_drawing_root(m_footnotes_doc);
            if (m_has_endnotes_doc) scan_drawing_root(m_endnotes_doc);
            if (m_has_comments_doc) scan_drawing_root(m_comments_doc);

            for (const auto& m : m_media) {
                used.insert(extract_max_numeric_id(m.rel_id));
                used.insert(extract_max_numeric_id(m.filename));
            }
            for (const auto& c : m_charts) {
                used.insert(extract_max_numeric_id(c.rel_id));
                used.insert(extract_max_numeric_id(c.archive_path));
            }
            for (const auto& hl : m_hyperlinks) {
                used.insert(extract_max_numeric_id(hl.rel_id));
            }
            for (const auto& hf : m_header_footers) {
                used.insert(extract_max_numeric_id(hf.rel_id));
                used.insert(extract_max_numeric_id(hf.filename));
            }

            const std::size_t start = std::clamp<std::size_t>(m_sat_docpr_hint, 100, kMaxDocPrId);
            for (std::size_t cand = start; cand <= kMaxDocPrId; ++cand) {
                if (!used.contains(cand)) {
                    m_sat_docpr_hint = (cand < kMaxDocPrId) ? cand + 1 : 100;
                    return cand;
                }
            }
            for (std::size_t cand = 100; cand < start; ++cand) {
                if (!used.contains(cand)) {
                    m_sat_docpr_hint = cand + 1;
                    return cand;
                }
            }
            return 100;
        } catch (...) {
            return 100;
        }
    }

    pugi::xml_document m_numbering_doc;
    bool m_has_numbering_doc = false;
    // Lazy cache of word/numbering.xml: numId -> definition type and the first numId of each kind.
    // Invalidated whenever m_numbering_doc is reloaded or modified
    struct NumberingInfo {
        bool numbered = false;
        bool multilevel = false;
    };
    mutable std::unordered_map<int, NumberingInfo> m_numbering_cache;
    mutable int m_first_bullet_num_id = 0;
    mutable int m_first_numbered_num_id = 0;
    mutable int m_first_multilevel_num_id = 0;
    mutable bool m_numbering_cache_ready = false;
    void invalidate_numbering_cache() const noexcept {
        m_numbering_cache_ready = false;
        m_numbering_cache.clear();
        m_first_bullet_num_id = 0;
        m_first_numbered_num_id = 0;
        m_first_multilevel_num_id = 0;
    }
    void build_numbering_cache() const noexcept;
    [[nodiscard]] bool lookup_numbering_info(int num_id, NumberingInfo& out) const noexcept;

    void rotate_anchor() noexcept {
        if (m_active_anchor.has_anchor()) {
            anchor_set_owner(m_active_anchor.raw_block(), nullptr);
        }
        m_active_anchor = create_document_anchor(m_self);
    }

    void update_anchor_owner(Document* new_owner) noexcept {
        m_self = new_owner;
        if (m_active_anchor.has_anchor()) {
            anchor_set_owner(m_active_anchor.raw_block(), new_owner);
        }
    }

    // Chart record by archive_path / target_in_word (global keys) or rel_id.
    // rel_id is only unique within a part: on a collision between a secondary part (header,
    // footnote, comment) and word/document.xml the main document chart wins (M-8)
    [[nodiscard]] const EmbeddedChart* find_chart(std::string_view key) const noexcept {
        for (const auto& c : m_charts) {
            if (c.archive_path == key || c.target_in_word == key) return &c;
        }
        for (const auto& c : m_charts) {
            if (c.owner_part == kMainDocPart && c.rel_id == key) return &c;
        }
        for (const auto& c : m_charts) {
            if (c.rel_id == key) return &c;
        }
        return nullptr;
    }

    // Chart record strictly by (owner_part, rel_id) — for callers that know where the reference lives
    [[nodiscard]] const EmbeddedChart* find_chart_for_part(std::string_view owner_part,
                                                           std::string_view rel_id) const noexcept {
        for (const auto& c : m_charts) {
            if (c.owner_part == owner_part && c.rel_id == rel_id) return &c;
        }
        return nullptr;
    }

    // Lookup of the trailing sectPr from the end of the body children list (O(1) on a typical document).
    // Does not write the cache — safe for const methods and noexcept getters
    [[nodiscard]] pugi::xml_node find_sect_pr() const noexcept {
        if (m_sect_pr_cached) return m_sect_pr;
        for (pugi::xml_node c = m_body.last_child(); c; c = c.previous_sibling()) {
            if (std::strcmp(c.name(), "w:sectPr") == 0) return c;
        }
        return pugi::xml_node{};
    }

    // Same with cache filling (including the "sectPr missing" result)
    [[nodiscard]] pugi::xml_node sect_pr() noexcept {
        if (!m_sect_pr_cached) {
            m_sect_pr = find_sect_pr();
            m_sect_pr_cached = true;
        }
        return m_sect_pr;
    }

    // Guarantees that the trailing sectPr exists: if absent, appends it to the end of body
    [[nodiscard]] pugi::xml_node ensure_sect_pr() {
        if (pugi::xml_node cached = sect_pr()) return cached;
        m_sect_pr = m_body.append_child("w:sectPr");
        m_sect_pr_cached = true;
        return m_sect_pr;
    }

    // Mandatory after any removal/reload of body nodes: otherwise the cache points to a destroyed node
    void invalidate_sect_pr_cache() noexcept {
        m_sect_pr = pugi::xml_node{};
        m_sect_pr_cached = false;
    }

    // Mandatory after any removal/move/reload of DOM nodes outside
    // Table::insert_row/remove_row (document body, headers/footers, Mail Merge): the table structure
    // cache holds pointers to <w:tbl>/<w:tr>/<w:tc> nodes. The tombstone registry of retired nodes
    // is maintained separately (anchor_retire_subtree) at the structural removal points
    void invalidate_dom_caches() noexcept {
        invalidate_sect_pr_cache();
        m_table_cache.clear();
        // Comment anchor paragraphs live in the body DOM: any structural body change may have
        // removed them, so cached pugi::xml_node handles must not survive it
        invalidate_comment_cache();
    }

    void reset_state();
    void ensure_namespaces();
    void ensure_body_initialized();
    void ensure_styles_initialized();
    void invalidate_style_heading_cache() const noexcept {
        m_style_heading_cache_ready = false;
        m_style_heading_cache.clear();
    }
    // Heading level of a paragraph style resolved via word/styles.xml (see detail::resolve_style_heading_level)
    [[nodiscard]] int resolve_style_heading_level_impl(std::string_view style_id) const noexcept;
    // Existing styleId of the requested heading level or a newly created "HeadingN" style
    [[nodiscard]] std::string ensure_heading_style_id_impl(int level);
    // Returns the numId of an existing (or new) list definition of the required type in word/numbering.xml
    int ensure_builtin_list_numid(bool numbered);
    // Same as ensure_builtin_list_numid, but allows requiring a hierarchical 1.1.1. decimal definition
    int ensure_list_definition_ex(bool numbered, bool multilevel);
    // Materializes word/numbering.xml with ooxpress's default definitions (bullet + decimal) when absent
    void ensure_numbering_doc_initialized();
    // Body, unique header/footer parts, footnotes, endnotes and comments roots in the order
    // used by revisions()/accept_revision()/reject_revision()/accept_all_revisions()
    [[nodiscard]] std::vector<pugi::xml_node> revision_roots() const;
    void ensure_footnotes_initialized();
    void ensure_endnotes_initialized();
    void ensure_comments_initialized();
    void ensure_comments_extended_initialized();
    // snapshot != nullptr only when called from write_to_zip_writer: mutations are captured
    // lazily so a failed save can roll them back (see SaveSnapshot)
    void refresh_tables_of_contents(SaveSnapshot* snapshot = nullptr);
    void purge_unused_resources(SaveSnapshot* snapshot = nullptr);
    HeaderFooterEntry* find_owner_header_footer(pugi::xml_node node) noexcept;
    std::string detect_owner_part(pugi::xml_node target_node) const;
    bool register_relationship_for_node(pugi::xml_node target_node,
                                        std::string_view rel_id,
                                        std::string_view type,
                                        std::string_view target,
                                        std::string_view target_mode,
                                        std::string& out_owner_part);
    Header get_or_create_header_for_sect(pugi::xml_node sect, HeaderFooterType type);
    Footer get_or_create_footer_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool has_header_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept;
    bool has_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept;
    bool remove_header_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool remove_footer_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool load_from_zip_reader(ZipReaderGuard& reader, std::string_view source_label);
    bool write_to_zip_writer(ZipWriterGuard& writer, std::string_view target_label, SaveSnapshot& snapshot);
    void set_error(ErrorCode code, std::string_view msg, std::string_view target = "", int sys_code = 0) const;
};

namespace detail {

// Shared state of one copy pass (document_assembly.cpp): bookmark name/id maps, relationship
// map and the sets of identifiers already used in the destination package. Kept per copy call
// (or per compare() pass) so identifiers stay unique and cross-block references (bookmark
// ranges, internal hyperlink anchors) are remapped consistently.
struct CopyState {
    StringSet used_bookmark_names;
    StringSet used_rel_ids;
    StringSet used_media_paths;
    StringSet used_chart_paths;
    StringSet used_workbook_paths;
    std::unordered_map<std::string, std::string> bookmark_name_map; // source name -> dst name
    std::unordered_map<std::string, int> bookmark_id_map;           // source id -> dst id
    std::unordered_map<std::string, std::string> rel_map;           // source rId -> dst rId
    std::unordered_map<int, int> num_remap;                         // source numId -> dst numId
    // Numbering definitions of the source indexed once and the next free ids of the destination
    // tracked incrementally: importing many unique lists (restart/multilevel per paragraph) no
    // longer rescans both word/numbering.xml trees for every copied block
    bool src_numbering_indexed = false;
    std::unordered_map<int, pugi::xml_node> src_abs_by_id;
    std::unordered_map<int, pugi::xml_node> src_num_by_id;
    bool dst_numbering_ready = false;
    int dst_max_abs_id = 0;
    int dst_max_num_id = 0;
    pugi::xml_node dst_first_num{};
    bool prepared = false;
};

// Internal assembly helpers (document_assembly.cpp). Friend of Document, so the static
// methods can reach Document::Impl. Not part of the public API.
struct DocumentToolkit {
    // Copies every body block of `src` (except the trailing w:sectPr) before `position` in
    // `dst` (a direct child of dst body; a null node appends before dst's trailing sectPr).
    // Styles, numbering, media, charts, and hyperlinks referenced by the copied blocks are
    // imported according to `options`. Returns the number of copied block elements.
    static std::size_t copy_body_into(Document& dst,
                                      const Document& src,
                                      pugi::xml_node position,
                                      const AppendOptions& options);
    // Same for an explicit list of block nodes of `src`
    static std::size_t copy_nodes_into(Document& dst,
                                       const Document& src,
                                       const std::vector<pugi::xml_node>& blocks,
                                       pugi::xml_node position,
                                       const AppendOptions& options);
    // Same as copy_body_into with default options; returns the number of copied blocks.
    static std::size_t insert_document_before(Document& dst, pugi::xml_node position, const Document& src);

    // Deep copy of the complete document state (body, headers/footers, footnotes/endnotes,
    // comments + commentsExtended, styles, numbering, media, charts, hyperlinks, rels,
    // content types, properties, settings and ID counters). Unlike clone() the auxiliary
    // parts are preserved; used by compare() so the result carries the package state of
    // `modified` (the copy has no bound source path; lazy media is materialized).
    [[nodiscard]] static Document full_clone(const Document& src);

    // Reusable copy session (used by compare(): many deleted blocks are copied into one
    // destination document without rescanning it for every block):
    //  - prepare_copy_state imports styles once and scans the destination identifiers once;
    //  - register_copy_bookmarks reserves unique destination names for the bookmarks of a block
    //    (called for all source blocks before copying so cross-block anchors are remapped);
    //  - copy_block_into copies one block using the shared state (numbering is imported on demand).
    static void prepare_copy_state(Document& dst, const Document& src, CopyState& state,
                                   const AppendOptions& options);
    static void register_copy_bookmarks(CopyState& state, pugi::xml_node block);
    static std::size_t copy_block_into(Document& dst, const Document& src, pugi::xml_node block,
                                       pugi::xml_node position, CopyState& state,
                                       const AppendOptions& options);

    // Assembly steps (public inside the internal helper so the compare implementation can reuse them)
    static void import_styles(Document& dst, const Document& src, CopyState& state,
                              const AppendOptions& options);
    static void import_numbering(Document& dst, const Document& src,
                                 const std::vector<pugi::xml_node>& blocks,
                                 CopyState& state);
};

} // namespace detail

} // namespace ooxpress
