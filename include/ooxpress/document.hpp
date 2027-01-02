#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"
#include "ooxpress/text_run.hpp"
#include "ooxpress/objects.hpp"
#include "ooxpress/paragraph.hpp"
#include "ooxpress/table.hpp"
#include "ooxpress/header_footer.hpp"

namespace ooxpress {

using TemplateRowData = std::unordered_map<std::string, std::string>;

// Image substituted by a template placeholder {{image:key}}.
// The binary data is taken from data, or read from path when data is empty.
// options.width_px/options.height_px equal to 0 enable PNG/JPEG auto-sizing.
struct TemplateImage {
    std::vector<std::uint8_t> data;
    std::string path;
    std::string extension; // Empty — detected from PNG/JPEG signatures
    ImageOptions options{};
};

// Policy applied by render_document()/render_document_report() to a braced {{...}} placeholder
// that has no value in the row data, global replacements, or formatters
enum class MissingKeyPolicy {
    KeepLiteral, // default: the placeholder stays verbatim in the document
    Empty,       // the unresolved placeholder is replaced with an empty string
    Strict       // like KeepLiteral, but unresolved keys are reported as ErrorCode::MissingTemplateKey
};

// Detailed result of a template render pass (see Document::render_document_report)
struct TemplateRenderReport {
    std::size_t operations = 0;        // same value render_document() returns (clones, substitutions, marker removals)
    std::size_t replacements = 0;      // performed placeholder substitutions
    std::size_t missing_keys = 0;      // occurrences of unresolved {{...}} placeholders
    std::vector<std::string> missing_key_names; // unique unresolved keys in order of first appearance
    [[nodiscard]] bool ok() const noexcept { return missing_keys == 0; }
};

// Hierarchical record for nested paragraph loops. `fields` provide {{key}} values in the
// record scope; `children` maps a collection name to records iterated by a loop of that
// name opened inside this record — including a loop that repeats the enclosing collection
// name ({{#items}} ... {{#items}} ... {{/items}} ... {{/items}}).
struct TemplateRecord {
    std::unordered_map<std::string, std::string> fields;
    std::unordered_map<std::string, std::vector<TemplateRecord>> children;
};

// Sub-template descriptor for the {{include:key}} placeholder: either a .docx path or an
// in-memory package (`data` takes precedence when non-empty).
struct TemplateSubDocument {
    std::string path;
    std::vector<std::uint8_t> data;
};

// Full template render pass (in addition to the legacy render_template overload):
// - replacements: global {{key}} / $key / %key / @key substitution;
// - table_blocks: {{#block}}...{{/block}} row cloning inside tables;
// - paragraph_blocks: {{#block}}...{{/block}} block cloning of paragraphs outside tables;
// - nested_blocks: hierarchical collections for nested loops (including loops repeating the
//   same collection name; see TemplateRecord); records of a loop scope shadow outer scopes
//   and global replacements;
// - conditions: {{#if key}}...{{else}}...{{/if}} conditionals at paragraph level and inline
//   inside a paragraph ("Text {{#if vip}}...{{/if}} text", nestable); truthiness also falls
//   back to the nearest loop row and replacements; "!key" / "not key" negates;
// - images: {{image:key}} image placeholders;
// - markdown_fragments / html_fragments: paragraph-level {{markdown:key}} / {{html:key}}
//   placeholders replaced by the parsed fragment as native Word blocks (not re-expanded as
//   template text);
// - sub_templates: paragraph-level {{include:key}} replaced by the body of another DOCX
//   rendered with the same context (recursion depth and include cycles are bounded);
// - formatters inside braced placeholders: {{upper key}}, {{lower key}},
//   {{date key "dd.MM.yyyy"}}, {{money key "RUB"}}, {{default key "fallback"}}
//   (row fields are looked up first, then replacements by "key" or "{{key}}").
struct TemplateContext {
    std::unordered_map<std::string, std::string> replacements;
    std::unordered_map<std::string, std::vector<TemplateRowData>> table_blocks;
    std::unordered_map<std::string, std::vector<TemplateRowData>> paragraph_blocks;
    std::unordered_map<std::string, std::vector<TemplateRecord>> nested_blocks;
    std::unordered_map<std::string, bool> conditions;
    std::unordered_map<std::string, TemplateImage> images;
    std::unordered_map<std::string, std::string> markdown_fragments;
    std::unordered_map<std::string, std::string> html_fragments;
    std::unordered_map<std::string, TemplateSubDocument> sub_templates;
    MissingKeyPolicy missing_key_policy = MissingKeyPolicy::KeepLiteral;
};

// Detects image dimensions from PNG (IHDR) or JPEG (SOF) header bytes.
// Returns invalid dimensions for unsupported/corrupted data.
[[nodiscard]] OOXPRESS_API ImageDimensions detect_image_dimensions(std::span<const std::uint8_t> data) noexcept;

// Default table-of-contents heading style for add_table_of_contents:
// bold, 16 pt, Office brand blue. A separate function instead of a designated initializer
// in a default argument — clang-cl with -Werror requires explicit initialization of all fields
[[nodiscard]] inline TextStyle default_toc_title_style() {
    TextStyle style;
    style.bold = true;
    style.font_size_pt = 16.0;
    style.color_hex = "1F4E79";
    return style;
}

class Document;

namespace detail {
// Internal bridge to the table structure cache in Document::Impl (declaration for friend access;
// not part of the public API)
class TableStructureCache;
TableStructureCache* table_structure_cache(Document* doc) noexcept;
void invalidate_table_structure_cache(Document* doc) noexcept;
// Drops the cached comment anchor paragraph handles of `doc` after body/table DOM removals
// (not part of the public API)
void invalidate_comment_cache(Document* doc) noexcept;

// Internal helper used by document assembly (append/clone/split), template fragment
// insertion, and compare; not part of the public API
struct DocumentToolkit;

// INTERNAL — not part of the public API, do not call from user code (L-8). These style helpers
// exist only so Paragraph can resolve/create heading styles through word/styles.xml; they are
// NOT exported from the shared library (no OOXPRESS_API), so referencing them from outside the
// library fails to link in shared builds. They must stay declared here (before the Document
// class) because the friend declarations inside Document require a prior declaration, and the
// private implementation header cannot be included from a public header
int resolve_style_heading_level(Document* doc, std::string_view style_id) noexcept;
std::string ensure_heading_style_id(Document* doc, int level);
} // namespace detail

OOXPRESS_SUPPRESS_C4251_PUSH

// Full-featured document section (ECMA-376 §17.6 / §17.10), encapsulating <w:sectPr>
// with its own headers/footers, margins, orientation, page size, and columns
class OOXPRESS_API Section {
    detail::XmlNodeHandle m_sect_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

public:
    Section() noexcept = default;
    explicit Section(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_sect_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    Section(detail::XmlNodeHandle handle, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_sect_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_sect_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_sect_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_sect_handle.internal_ptr, m_dom_epoch));
    }
    explicit operator bool() const noexcept { return is_valid(); }

    void set_page_orientation(PageOrientation orientation);
    [[nodiscard]] PageOrientation page_orientation() const;
    [[nodiscard]] bool is_landscape() const { return page_orientation() == PageOrientation::Landscape; }
    [[nodiscard]] bool is_portrait() const { return page_orientation() == PageOrientation::Portrait; }

    // Page size (<w:pgSz>). Dimensions are clamped to [1 .. 100000] pt: negative, NaN, and
    // out-of-range values never reach the XML (Word treats such a file as corrupted); page_size()
    // returns the written values. For PageSizePreset::Custom the size is not changed
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Page margins (<w:pgMar>): top, bottom, left, right, header/footer margins, and gutter.
    // Values are clamped to [0 .. 100000] pt (zero margins are allowed); page_margins()
    // returns the written values. For PageMarginPreset::Custom the margins are not changed
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    void set_page_borders(const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void clear_page_borders();

    Header header(HeaderFooterType type = HeaderFooterType::Default);
    Footer footer(HeaderFooterType type = HeaderFooterType::Default);
    [[nodiscard]] bool has_header(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    [[nodiscard]] bool has_footer(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    bool remove_header(HeaderFooterType type = HeaderFooterType::Default);
    bool remove_footer(HeaderFooterType type = HeaderFooterType::Default);

    // Separate first-page header/footer of the section (<w:titlePg/>). different_first_page() accounts
    // for an explicit off setting w:val="0"/"false"/"off"; set_different_first_page(true) removes such an attribute
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
};

// Main .docx document class implementing the PIMPL idiom for full isolation of pugixml and miniz
class OOXPRESS_API Document {
    friend class Section;
    // Access to the table structure cache (see src/detail/table_cache.hpp): Table::cell/insert_row/remove_row
    // and cache invalidation on DOM mutations outside these methods
    friend detail::TableStructureCache* detail::table_structure_cache(Document*) noexcept;
    friend void detail::invalidate_table_structure_cache(Document*) noexcept;
    friend void detail::invalidate_comment_cache(Document*) noexcept;
    friend int detail::resolve_style_heading_level(Document*, std::string_view) noexcept;
    friend std::string detail::ensure_heading_style_id(Document*, int);
    friend struct detail::DocumentToolkit;
    struct Impl;
    std::unique_ptr<Impl> m_impl;

public:
    Document();
    ~Document();

    Document(Document&&) noexcept;
    Document& operator=(Document&&) noexcept;
    // A moved-from Document is in a safe empty state (m_impl == nullptr):
    // all public methods check that the implementation exists and do not cause a crash/UB — getters return
    // empty values or defaults, modifying operations and open*/save* return
    // false / an invalid handle / -1, and last_error_code() returns ErrorCode::InvalidArgument.
    // A moved-from object can be safely destroyed or reinitialized via move assignment

    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    // Stable ref-counted anchor of the Document owner (survives std::move,
    // is automatically reset when the document is reopened and in ~Document())
    [[nodiscard]] detail::DocumentAnchor self_anchor() const noexcept;

    // Generators of unique identifiers for graphic objects, bookmarks, footnotes, comments,
    // and tracked changes (w:id inside w:ins/w:del/w:rPrChange/w:pPrChange/...)
    [[nodiscard]] std::size_t next_docpr_id() noexcept;
    [[nodiscard]] int next_bookmark_id() noexcept;
    [[nodiscard]] int next_footnote_id() noexcept;
    [[nodiscard]] int next_endnote_id() noexcept;
    [[nodiscard]] int next_comment_id() noexcept;
    [[nodiscard]] int next_revision_id() noexcept;

    // Lists (word/numbering.xml): guarantees that a list definition of the required type exists
    // and returns a numId for w:numPr. Uses an existing definition of a suitable type
    // in the opened document, and if it is missing, adds a new one to word/numbering.xml
    // (it is saved with the document). Paragraph::set_list() calls this method itself.
    [[nodiscard]] int ensure_list_definition(ListType type);
    // Multilevel numbered list definition with 1., 1.1., 1.1.1. ... numbering (9 levels).
    // Returns a numId; Paragraph::set_multilevel_list() calls this method itself
    [[nodiscard]] int ensure_multilevel_list_definition();
    // Restarts numbering at target_paragraph: creates a new <w:num> referencing the same
    // abstractNum with <w:lvlOverride><w:startOverride w:val="1"/></w:lvlOverride> and assigns
    // the new numId to target_paragraph and the following contiguous paragraphs of the same list.
    // target_paragraph must belong to this document and be a list item; otherwise returns false
    bool restart_list_numbering(Paragraph target_paragraph);
    // Determines from word/numbering.xml whether numId is a numbered list (false — bulleted
    // or unknown numId). In a document without numbering.xml the ooxpress convention applies: 1 — bullet, 2 — decimal
    [[nodiscard]] bool list_numid_is_numbered(int num_id) const;

    // Parser security limits control (ZIP bomb and memory overflow protection)
    void set_security_limits(const SecurityLimits& limits) noexcept;
    [[nodiscard]] const SecurityLimits& security_limits() const noexcept;

    // Formatting control for serialized XML (false by default — compact format without extra indentation)
    void set_pretty_print_xml(bool enable) noexcept;
    [[nodiscard]] bool pretty_print_xml() const noexcept;

    // Records an error from child components (e.g. Table when the grid bounds are exceeded)
    void report_error(ErrorCode code, std::string_view msg) const;

    // Returns the description of the last open or save error (thread-safe)
    [[nodiscard]] std::string last_error() const;
    [[nodiscard]] ErrorCode last_error_code() const noexcept;
    [[nodiscard]] ErrorInfo last_error_info() const;

    // Opens an existing .docx from disk, from a memory buffer, or creates an empty document
    bool open(const std::filesystem::path& file_path);
    bool open_from_memory(std::span<const std::byte> buffer);
    bool open_from_memory(std::span<const std::uint8_t> buffer);
    bool open_from_memory(std::vector<std::byte>&& buffer);
    void create_empty();

    // Saves the document to a file on disk or directly to a RAM buffer.
    // Non-const: before writing, refreshes the table of contents and purges unused resources without const_cast/Data Race.
    // save() without an argument writes to the path previously opened by open(path): create_empty() and
    // open_from_memory() clear that default path (pass the path explicitly). save(new_path) does not change
    // the default path: after open("A") and save("B"), a subsequent save() overwrites A, not B.
    // Saving is transactional with respect to in-memory state: if the archive cannot be written
    // (locked target file, disk/flush/rename failure), the mutations performed by the failed save
    // (TOC refresh, resource purge) are rolled back to the state at the moment save() was called
    // (not to the last successful save). A failed save that has reached the write stage (after the
    // snapshot is taken) invalidates every existing wrapper handle (Paragraph, Table, HeaderFooter,
    // ...) — check is_valid() or re-acquire them after a failure. Earlier failures (empty target
    // path with no previously opened file, inability to open the temporary file) leave the document
    // and its wrappers untouched.
    bool save(const std::filesystem::path& file_path = {});
    bool save_to_memory(std::vector<std::byte>& out_buffer);
    bool save_to_memory(std::vector<std::uint8_t>& out_buffer);

    // Completely clears the document body contents (keeping the page settings)
    void clear();

    // Page break, column break, and insertion of a fully blank page
    void add_page_break();
    void add_break(BreakType type);
    // Inserts a page break, an empty paragraph and another page break, so that exactly one
    // empty page appears between the preceding and the following content
    void add_empty_page();

    // Insert a section break (allows changing orientation Portrait <-> Landscape or columns within the document)
    void add_section_break(SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);

    // Document sections (ECMA-376 Multi-Section)
    [[nodiscard]] std::vector<Section> sections();
    [[nodiscard]] std::vector<Section> sections() const;
    [[nodiscard]] std::size_t section_count() const noexcept;
    [[nodiscard]] Section section(std::size_t index);
    [[nodiscard]] Section last_section();
    [[nodiscard]] Section last_section() const;

    // Generate a built-in cover page with a selectable style
    void add_cover_page(const CoverPageData& data);

    // Automatic table of contents (TOC \o "1-N" \h \z \u; automatically enables <w:updateFields w:val="true"/>)
    void add_table_of_contents(std::string_view title = "Table of Contents",
                               int max_level = 3,
                               const TextStyle& title_style = default_toc_title_style());

    // Explicit rebuild of cached table-of-contents entries from the current document headings
    // (called automatically on save() / save_to_memory()). Page numbers take section breaks into account
    // by their type (Continuous does not start a new page); for the hyperlink, the _Toc* bookmark
    // of the heading is used, not the service _GoBack bookmark. If there are no headings, stale entries
    // are replaced with a placeholder, and the TOC field remains available for recalculation in Word.
    // Limitations: headings are recognized only among DIRECT children of <w:body> (headings inside
    // tables, text boxes, and SDT do not participate); the _Toc* bookmark is searched among the direct children
    // of the heading paragraph; page numbers are approximated by page/section breaks — the real
    // pagination is known only to Word when it recalculates the field
    void refresh_table_of_contents();

    // Controls forced field updates (TOC, PAGE, NUMPAGES) when the document is opened in Word.
    // add_table_of_contents() enables the flag automatically; for a document without TOC the flag is off by default
    void set_update_fields_on_open(bool enable = true) noexcept;
    [[nodiscard]] bool update_fields_on_open() const noexcept;

    // Document package metadata (docProps/core.xml and docProps/app.xml) with Round-Trip support:
    // after open(), fields missing from the file (title, author, company, etc.) are empty rather than filled
    // with default values; on save, relationships to docProps are added to _rels/.rels if they were missing.
    // The structure is named DocProperties (the old name DocumentProperties was removed due to a conflict
    // with the same-named macro in winspool.h / windows.h)
    void set_properties(const DocProperties& props);
    [[nodiscard]] const DocProperties& properties() const noexcept;

    // Style sheet control (word/styles.xml): global default font (<w:docDefaults>) and custom styles
    void set_default_font(std::string_view font_family, double font_size_pt = 11.0, std::string_view color_hex = "");
    [[nodiscard]] TextStyle default_font() const;
    void add_style(const StyleDefinition& style_def);
    [[nodiscard]] bool has_style(std::string_view style_id) const;

    // Default document language (BCP 47 tag, e.g. "en-US", "ru-RU"). Written to
    // word/styles.xml <w:docDefaults><w:rPrDefault><w:rPr><w:lang w:val=... w:eastAsia=... w:bidi=.../>
    // and mirrored in word/settings.xml <w:themeFontLang/>. An empty tag removes the language override.
    // A tag with invalid characters (allowed: ASCII letters, digits, hyphen; 1..64 chars) is rejected:
    // the document is unchanged and ErrorCode::InvalidArgument is recorded
    void set_language(std::string_view bcp47_tag);
    [[nodiscard]] std::string language() const;

    // Accessibility audit (does not modify the document): missing document title or language,
    // images/charts/shapes without alt text (and not marked decorative), skipped heading levels
    // (the first heading must be level 1, each next heading may increase by at most 1), heading
    // paragraphs with empty text, tables without a header row (w:tblHeader on the first row or
    // w:tblLook/@w:firstRow). Traverses the body, headers/footers, footnotes, endnotes, and comments
    [[nodiscard]] AccessibilityReport check_accessibility() const;

    // Footnotes (word/footnotes.xml) and endnotes (word/endnotes.xml).
    // target_paragraph — any paragraph of THIS document, including paragraphs inside table cells,
    // text boxes, and headers/footers: the reference is added to the paragraph itself, and the footnote text — to
    // word/footnotes.xml / word/endnotes.xml (document-level parts). Returns the footnote id,
    // which is then available via footnotes()/endnotes(). For an invalid paragraph returns -1
    int add_footnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    int add_endnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style = {});
    [[nodiscard]] std::vector<NoteInfo> footnotes() const;
    [[nodiscard]] std::vector<NoteInfo> endnotes() const;

    // Review comments (word/comments.xml). The anchor paragraph contract is the same as for add_footnote:
    // any paragraph of this document, including in tables, text boxes, and headers/footers.
    // For an invalid paragraph returns -1
    int add_comment(Paragraph target_paragraph,
                    std::string_view text,
                    std::string_view author = "ooxpress",
                    std::string_view initials = "DL",
                    std::string_view date_iso8601 = "");
    // Adds a reply to an existing comment thread. The reply is anchored next to the parent
    // comment reference and linked through word/commentsExtended.xml (w15:paraIdParent).
    // Returns the new comment id or -1 (unknown parent / invalid text / parent comment has no
    // live anchor paragraph in the document -> InvalidArgument)
    int add_comment_reply(int parent_comment_id,
                          std::string_view text,
                          std::string_view author = "ooxpress",
                          std::string_view initials = "DL",
                          std::string_view date_iso8601 = "");
    // Marks a comment thread as resolved/unresolved (w15:commentEx/@w15:done in
    // word/commentsExtended.xml). Returns false for an unknown comment id
    bool set_comment_resolved(int comment_id, bool resolved = true);
    [[nodiscard]] bool is_comment_resolved(int comment_id) const;
    [[nodiscard]] std::vector<CommentInfo> comments() const;
    // Accepts all revisions (<w:ins> is kept, <w:del> is removed) and completely deletes comments
    // (word/comments.xml, relationships, and references to them). Traverses the document body, headers/footers,
    // footnotes, and endnotes
    void accept_all_revisions_and_strip_comments();

    // ---- Tracked changes (revisions) ----
    // All tracked changes in the document: body, headers/footers, footnotes, endnotes, comments
    [[nodiscard]] std::vector<RevisionInfo> revisions() const;
    // Accepts one revision by w:id: w:ins/w:moveTo content is kept and unwrapped, w:del/w:moveFrom
    // content is removed, format changes keep the new formatting; accepting a deleted paragraph
    // mark merges the paragraph into the next one. Returns false if the id is not found
    bool accept_revision(int id);
    // Rejects one revision by w:id: w:ins/w:moveTo content is removed, w:del/w:moveFrom content is
    // restored (w:delText becomes w:t), format changes restore the previous formatting; rejecting an
    // inserted paragraph mark merges the paragraph into the next one. Returns false if not found
    bool reject_revision(int id);
    // Accepts/rejects every tracked change in the document (comments are not touched)
    void accept_all_revisions();
    void reject_all_revisions();

    // Page background color control
    void set_page_color(std::string_view hex_color);
    [[nodiscard]] std::string page_color() const;
    void clear_page_color();

    // Whole-page borders control (Page Borders)
    void set_page_borders(const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void clear_page_borders();

    // Page orientation control (Portrait, Landscape)
    void set_page_orientation(PageOrientation orientation);
    void set_portrait() { set_page_orientation(PageOrientation::Portrait); }
    void set_landscape() { set_page_orientation(PageOrientation::Landscape); }
    [[nodiscard]] PageOrientation page_orientation() const;
    [[nodiscard]] bool is_landscape() const { return page_orientation() == PageOrientation::Landscape; }
    [[nodiscard]] bool is_portrait() const { return page_orientation() == PageOrientation::Portrait; }

    // Page (canvas) size control for the last section. Dimensions are clamped to [1 .. 100000] pt
    // (negative, NaN, and out-of-range values never reach the XML) — see Section::set_page_size
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Page margins control for the last section. Values are clamped to [0 .. 100000] pt
    // (zero margins are allowed) — see Section::set_page_margins
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    // Multi-column layout (columns) control. When equal_width = false the attribute
    // w:equalWidth is removed; columns() correctly reads ST_OnOff ("1"/"true"/"on", "0"/"false"/"off").
    // count is clamped to [1, 45] (Word's real maximum) and negative/NaN spacing_pt to 0
    // (w:cols/@w:space is an unsigned twips measure, M-3)
    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    // Watermark. set_watermark() first removes the watermark from all sections,
    // then sets it in the headers/footers of EVERY section (Default, and if present — FirstPage and EvenPages)
    void set_watermark(const WatermarkOptions& options);
    void set_watermark(std::string_view text, std::string_view color_hex = "D9D9D9",
                       WatermarkLayout layout = WatermarkLayout::Diagonal);
    void clear_watermark();
    [[nodiscard]] bool has_watermark() const;

    // Header and footer support
    Header header(HeaderFooterType type = HeaderFooterType::Default);
    Footer footer(HeaderFooterType type = HeaderFooterType::Default);
    [[nodiscard]] bool has_header(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    [[nodiscard]] bool has_footer(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    bool remove_header(HeaderFooterType type = HeaderFooterType::Default);
    bool remove_footer(HeaderFooterType type = HeaderFooterType::Default);

    // Special header/footer for the first page (cover page) and even/odd pages.
    // different_first_page() accounts for an explicit off setting w:val="0"/"false"/"off"
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
    void set_different_odd_even_pages(bool different = true);
    [[nodiscard]] bool different_odd_even_pages() const noexcept;

    // Fast extraction of all raw document text (including tables, nested tables, SDT, and text boxes)
    [[nodiscard]] std::string get_text() const;

    // Template engine (Mail Merge): global placeholder replacement in all document containers
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);
    std::size_t replace_all(const std::unordered_map<std::string, std::string>& replacements);

    // Table Mail Merge: cloning rows <w:tr> containing block tags {{#block_name}} ... {{/block_name}}
    std::size_t merge_table_rows(std::string_view block_name, std::span<const TemplateRowData> rows_data);

    // Combined template engine pass: first clones block rows of tables, then performs global replacement.
    // In cloned rows: wp:docPr/@id, pic:cNvPr/@id, and w:bookmarkStart/End pairs are regenerated
    // (Word treats duplicate IDs as corruption); row data is substituted both into paragraph text
    // and into DrawingML/VML (a:t, v:textpath); {{key}} keys and fallback forms $key / %key / @key
    // are processed independently of each other. Global replacement does not touch cloned rows
    // (Second-Order Template Injection protection).
    std::size_t render_template(
        const std::unordered_map<std::string, std::string>& global_replacements,
        const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks = {});

    // Full template pass: table and paragraph block loops, {{#if}}/{{else}}/{{/if}} conditionals,
    // {{image:key}} image placeholders, formatter expressions ({{upper key}}, {{lower key}},
    // {{date key "dd.MM.yyyy"}}, {{money key "RUB"}}, {{default key "fallback"}}), then global
    // replacements. Template blocks are processed inside content controls (w:sdt/w:sdtContent)
    // as well, and an SDT is cloned/removed as a whole when it is part of a block. Cloned
    // rows/blocks receive fresh DrawingML, bookmark, and SDT IDs and are protected from
    // second-order expansion of global replacements.
    // Unresolved braced placeholders follow TemplateContext::missing_key_policy: KeepLiteral
    // (default — stay literal in the output), Empty (replaced with an empty string), or Strict
    // (stay literal, and the missing keys are recorded as ErrorCode::MissingTemplateKey).
    // Limitation: nested paragraph loops over the SAME collection name are not supported (the
    // inner loop re-iterates the same collection and outer-row substitution is not scoped);
    // use distinct collection names for nested loops.
    std::size_t render_document(const TemplateContext& context);

    // Same pass as render_document(), returning a detailed report: total operations, number of
    // substitutions, and unresolved placeholders (occurrence count and unique key names). The
    // document is still modified; use report.ok() (missing_keys == 0) for a strict CI check
    TemplateRenderReport render_document_report(const TemplateContext& context);

    // ---- Document assembly ----
    // Appends the body content of `other` to the end of this document. Copied blocks keep their
    // formatting: missing styles are imported, list definitions are copied with remapped
    // numId/abstractNumId, and images, charts, and external hyperlinks referenced by the
    // appended blocks get fresh relationships and part names. Footnotes, endnotes, comments,
    // and headers/footers of the source are not copied; their anchors are removed from the
    // copied content. References whose relationship is not imported (an AppendOptions flag is
    // disabled, or the source has no such relationship) are dropped from the copied content.
    // Bookmark ranges and internal hyperlink anchors are remapped consistently across blocks.
    // The source's trailing section properties are not copied.
    bool append_document(const Document& other, const AppendOptions& options = {});
    bool append_document(const std::filesystem::path& file_path, const AppendOptions& options = {});

    // Splits the document by sections (w:sectPr, including inline section breaks) and returns
    // one document per section. Each part contains the blocks of its section, the section
    // properties (page size, orientation, margins, columns), imported styles/numbering/media,
    // and the document properties. Header/footer references are not duplicated into the parts.
    [[nodiscard]] std::vector<Document> split_by_sections() const;

    // Deep, self-contained copy of the body content, styles, numbering, media, charts,
    // hyperlinks, section properties, and document properties (headers/footers, notes,
    // comments, and tracked-change/comment metadata are not cloned).
    [[nodiscard]] Document clone() const;

    // Compares original and modified documents and returns a new document built from
    // `modified` whose body carries tracked changes (w:ins / w:del / w:rPrChange / w:pPrChange
    // with author/date from CompareOptions::tracked) describing the differences. Accepting all
    // revisions in the result yields the content of `modified` (trailing removed paragraphs
    // and inserted or deleted tables are removed as well); rejecting all restores `original`.
    // Equal blocks are kept; formatting-only differences between equal blocks are tracked as
    // w:pPrChange (paragraph properties: alignment, spacing, style, list/numbering properties)
    // and, for plain-text paragraphs, w:rPrChange on the modified runs (character formatting);
    // equal tables are compared cell by cell for the same paragraph/run formatting changes.
    // Changed paragraphs are paired and diffed at word level when their paragraph layout
    // matches (property subtrees such as styles, alignment and run formatting are allowed;
    // hyperlinks, fields, drawings, bookmarks and comment anchors fall back to block
    // replacement); tables with the same row/cell structure are compared cell by cell,
    // structural table changes mark every row with a row-level revision. The result carries
    // the full package state of `modified` (headers/footers, footnotes/endnotes, comments,
    // styles, numbering, media, charts, properties); run formatting changes inside non-plain
    // paragraphs (hyperlinks, fields, drawings) and the paragraph-mark w:pPr/w:rPr are not
    // tracked.
    [[nodiscard]] static Document compare(const Document& original,
                                          const Document& modified,
                                          const CompareOptions& options = {});

    // ---- Markdown / HTML import and export ----
    // Converts a Markdown fragment (headings, paragraphs, bold/italic/strike/code,
    // links, bulleted/numbered nested lists, GFM tables, fenced code blocks,
    // blockquotes, horizontal rules) into native Word content appended to the body.
    // Returns the number of created block elements (paragraphs and tables).
    std::size_t append_markdown(std::string_view markdown, const MarkupOptions& options = {});
    // Same for an HTML fragment (h1..h6, p, strong/b, em/i, u, s/del, code, pre, a href,
    // ul/ol/li, table/tr/th/td, blockquote, hr, br, HTML entities).
    std::size_t append_html(std::string_view html, const MarkupOptions& options = {});
    // Clears the body and builds the document from Markdown (Markdown -> styled DOCX)
    void set_markdown(std::string_view markdown, const MarkupOptions& options = {});

    // Structured export of the document body (headings, lists, tables, links, inline
    // formatting). Markdown returns a GFM fragment, HTML a full document or a fragment
    // (ExportOptions::html_full_document), JSON a structure with title, blocks, headings,
    // links, and tables.
    [[nodiscard]] std::string to_markdown(const ExportOptions& options = {}) const;
    [[nodiscard]] std::string to_html(const ExportOptions& options = {}) const;
    [[nodiscard]] std::string to_json(const ExportOptions& options = {}) const;

    // Paragraph support (navigation, positional insertion before/after, and removal)
    [[nodiscard]] std::vector<Paragraph> paragraphs();
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    // Appends a paragraph to the end of the body (before the trailing <w:sectPr>). Text with an embedded '\0' —
    // an invalid argument: no paragraph is created, an invalid Paragraph is returned and
    // ErrorCode::InvalidArgument is set. Text write rules — see TextRun::set_text
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
    // target must be a direct child of <w:body> of the current document. For a paragraph from a table,
    // header/footer, or TextBox, an invalid Paragraph is returned and ErrorCode::InvalidArgument is set
    Paragraph insert_paragraph_before(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    Paragraph insert_paragraph_after(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    // Removes a DIRECT child of <w:body> of the current document. For a paragraph of a table cell,
    // header/footer, TextBox or another document false is returned, ErrorCode::InvalidArgument is
    // recorded and nothing is modified (the paragraph and its wrappers stay valid)
    bool remove_paragraph(const Paragraph& target);

    // External and internal hyperlinks and bookmarks (Bookmarks) support
    TextRun add_hyperlink(Paragraph target_paragraph,
                          std::string_view text,
                          std::string_view url,
                          const TextStyle& style = {},
                          std::string_view tooltip = "");
    Paragraph add_hyperlink(std::string_view text,
                            std::string_view url,
                            const TextStyle& style = {},
                            Alignment align = Alignment::Left,
                            std::string_view tooltip = "");

    // target_paragraph must belong to this document (same rule as add_hyperlink above): for a
    // paragraph of another document an invalid TextRun is returned and ErrorCode::InvalidArgument is set
    TextRun add_internal_hyperlink(Paragraph target_paragraph,
                                   std::string_view text,
                                   std::string_view anchor,
                                   const TextStyle& style = {},
                                   std::string_view tooltip = {});
    Paragraph add_internal_hyperlink(std::string_view text,
                                     std::string_view anchor,
                                     const TextStyle& style = {},
                                     Alignment align = Alignment::Left,
                                     std::string_view tooltip = "");

    int add_bookmark(Paragraph target_paragraph, std::string_view bookmark_name);
    [[nodiscard]] std::vector<BookmarkInfo> bookmarks() const;
    // Hyperlinks of the body and all secondary parts (headers, footers, footnotes, endnotes, comments)
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Table support (1 <= cols <= 63, 1 <= rows <= 100 000, rows * cols <= 1 000 000 are allowed
    // and the minimal XML skeleton must fit within SecurityLimits::max_single_part_bytes;
    // on violation returns an invalid table and records InvalidArgument)
    [[nodiscard]] std::vector<Table> tables();
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
    // Removes a DIRECT child of <w:body> of the current document; a nested or foreign table is
    // rejected with false and ErrorCode::InvalidArgument, nothing is modified (see remove_paragraph)
    bool remove_table(const Table& target);

    // Image support (PNG, JPEG, BMP, GIF, etc. are supported)
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px);
    // Inserts an image into a new paragraph. On a read error/empty file (ErrorCode::MediaReadFailed, etc.)
    // the created paragraph is removed from the document and an invalid Paragraph is returned; the error code is available via last_error_code()
    Paragraph add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align = Alignment::Center);

    // Insert an image from memory
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, double width_px, double height_px);

    // Image insertion with explicit options: zero width/height auto-detects PNG/JPEG dimensions
    // (one zero side is scaled proportionally), floating = true emits wp:anchor with the configured
    // wrap mode and position instead of wp:inline
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, const ImageOptions& options);
    Paragraph add_image(const std::filesystem::path& image_path, const ImageOptions& options, Alignment align = Alignment::Center);
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, const ImageOptions& options);

    // Extracts the image binary data from the document by archive_path ("word/media/image1.png"),
    // target_in_word ("media/image1.png"), or rel_id ("rId5"). rel_id is unique only within its OPC
    // part: when they collide (e.g. "rId1" in document.xml.rels and in footnotes.xml.rels)
    // the word/document.xml relationship takes priority. Not found — empty vector
    [[nodiscard]] std::vector<std::uint8_t> extract_image_data(std::string_view rel_id_or_archive_path) const;

    // Add a separate paragraph with a vector shape
    Paragraph add_shape(const ShapeInfo& shape, Alignment align = Alignment::Center);

    // Add a text box as a separate block
    TextBox add_text_box(const TextBoxOptions& options = {}, Alignment align = Alignment::Center);

    // Add a math equation in a separate paragraph
    Equation add_equation(Alignment align = Alignment::Center);

    // Quickly add a symbol into a new paragraph
    Paragraph add_symbol(Symbol sym, const TextStyle& style = {}, Alignment align = Alignment::Left);

    // Charts and graphs support. Width and height must be positive finite numbers; otherwise
    // add_chart() returns false / an invalid Paragraph and sets ErrorCode::InvalidArgument
    bool add_chart(Paragraph target_paragraph, const ChartData& chart);
    Paragraph add_chart(const ChartData& chart, Alignment align = Alignment::Center);
    // Charts of the body and all secondary parts (headers, footers, footnotes, endnotes, comments)
    [[nodiscard]] std::vector<ChartInfo> charts() const;
    [[nodiscard]] ChartData extract_chart_data(std::string_view rel_id_or_archive_path) const;
};

OOXPRESS_SUPPRESS_C4251_POP

} // namespace ooxpress