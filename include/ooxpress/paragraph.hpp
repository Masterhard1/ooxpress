#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"
#include "ooxpress/text_run.hpp"
#include "ooxpress/objects.hpp"

namespace ooxpress {

class Document;

OOXPRESS_SUPPRESS_C4251_PUSH

// Lightweight wrapper over a <w:p> node (Paragraph — a document paragraph)
class OOXPRESS_API Paragraph {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

public:
    Paragraph() noexcept = default;
    explicit Paragraph(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    Paragraph(detail::XmlNodeHandle handle, Document* doc) noexcept;

    [[nodiscard]] detail::XmlNodeHandle raw_handle() const noexcept { return m_handle; }
    [[nodiscard]] detail::XmlNodeHandle raw_node() const noexcept { return m_handle; }
    [[nodiscard]] Document* document() const noexcept { return m_doc_anchor.owner(); }
    [[nodiscard]] const detail::DocumentAnchor& doc_anchor() const noexcept { return m_doc_anchor; }
    [[nodiscard]] bool is_valid() const noexcept {
        return m_handle.is_valid() && m_doc_anchor.is_alive_or_unbound() &&
               (!m_doc_anchor.has_anchor() ||
                !detail::anchor_node_retired_since(m_doc_anchor.raw_block(), m_handle.internal_ptr, m_dom_epoch));
    }
    explicit operator bool() const noexcept { return is_valid(); }

    // Concatenates all text of the paragraph (including line breaks and tabs)
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }

    // Returns all formatted fragments inside the paragraph: direct <w:r> runs and runs inside inline
    // containers (w:hyperlink, w:ins, w:sdt, w:fldSimple, w:smartTag, w:customXml). Runs of nested
    // paragraphs (text boxes, shapes) are not part of this paragraph and are not returned
    [[nodiscard]] std::vector<TextRun> runs() const;

    // Appends a new text fragment to the end of the paragraph. Text with an embedded '\0' is not written:
    // no run is created, an invalid TextRun is returned and document()->last_error_code()
    // receives ErrorCode::InvalidArgument (for the rules on '\n', '\t', '\r' and control characters —
    // see TextRun::set_text)
    TextRun add_run(std::string_view text = "", const TextStyle& style = {});

    // Removes the specified fragment from the paragraph (a direct run or a run inside an inline
    // container such as w:hyperlink/w:ins/w:sdt). A run of another paragraph/document or a stale
    // wrapper is rejected without touching the document
    bool remove_run(const TextRun& run);

    // Clears the paragraph contents completely and writes new text (write rules — see add_run)
    void set_text(std::string_view text, const TextStyle& style = {});

    // Cleans Word noise markers (<w:proofErr>, empty runs) and merges adjacent <w:r> with identical <w:rPr>.
    // Wrappers (TextRun) of the runs that were merged into their neighbour become invalid (is_valid() == false)
    void coalesce_runs();

    // Replaces all occurrences of the placeholder inside the paragraph (including those split across several <w:r>/<w:t>,
    // with support for '\n' -> <w:br/> and preserving the <w:rPr> of the first run). Text inside OMML formulas
    // (m:t) is replaced as well. The paragraph is normalized first (see coalesce_runs): wrappers of runs
    // that were merged or emptied by the replacement become invalid
    std::size_t replace_text(std::string_view placeholder, std::string_view replacement);

    // Batch replacement of a set of placeholders in a single DOM normalization and buffer assembly pass.
    // Pairs whose replacement value contains an embedded '\0' are skipped (the placeholder stays in place),
    // and document()->last_error_code() receives ErrorCode::InvalidArgument — otherwise the replacement would silently
    // be truncated at the first '\0'
    std::size_t replace_all(std::span<const std::pair<std::string_view, std::string_view>> replacements);

    // Paragraph alignment (Left, Center, Right, Justify)
    [[nodiscard]] Alignment alignment() const noexcept;
    [[nodiscard]] Alignment get_alignment() const noexcept { return alignment(); }
    void set_alignment(Alignment align);

    // Heading level (0 = normal text, 1..9 = Heading 1..9). Resolved from the direct paragraph
    // w:outlineLvl, then from the paragraph style through word/styles.xml: built-in styleId
    // "HeadingN", style name "heading N" (case-insensitive, including localized/integer Word
    // styleIds such as "1"), style w:outlineLvl and the w:basedOn chain
    [[nodiscard]] int heading_level() const noexcept;
    [[nodiscard]] int get_heading_level() const noexcept { return heading_level(); }
    // Sets heading level 1..9 (level <= 0 removes the heading style and outline level), matching
    // the 1..9 range of heading_level(). Reuses the existing styleId of the requested level from
    // word/styles.xml (e.g. "1" in a Word document), or creates/updates the canonical "HeadingN"
    // style when the stylesheet has no style of that level
    void set_heading_level(int level);

    // Named paragraph style from word/styles.xml (<w:pStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Bulleted and numbered lists (level: 0..8 — list nesting level).
    // set_list() takes numId from word/numbering.xml of the opened document (adding a definition of the
    // required type if it is missing), so it also works correctly in files not created by ooxpress;
    // list_type() determines the type from the numFmt of this numId
    [[nodiscard]] ListType list_type() const noexcept;
    [[nodiscard]] int list_level() const noexcept;
    [[nodiscard]] int list_num_id() const noexcept;
    void set_list(ListType type, int level = 0);
    // Multilevel decimal list: level 0 — 1., level 1 — 1.1., level 2 — 1.1.1., etc.
    void set_multilevel_list(int level = 0);

    // Footnotes, Endnotes, and review comments (Comments)
    int add_footnote(std::string_view text, const TextStyle& style = {});
    int add_endnote(std::string_view text, const TextStyle& style = {});
    int add_comment(std::string_view text,
                    std::string_view author = "ooxpress",
                    std::string_view initials = "DL",
                    std::string_view date_iso8601 = "");

    // Insert a vector shape into the paragraph
    TextRun add_shape(const ShapeInfo& shape);

    // Insert an independent text box into the paragraph
    TextBox add_text_box(const TextBoxOptions& options = {});
    [[nodiscard]] std::vector<TextBox> text_boxes() const;

    // Insert an Office Math ML equation
    Equation add_equation();
    [[nodiscard]] std::vector<Equation> equations() const;

    // Insert a special typographic or math symbol
    TextRun add_symbol(Symbol sym, const TextStyle& style = {});

    // Insert a symbol from a specific OpenXML font (Wingdings, Symbol, Webdings)
    TextRun add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style = {});

    // Returns all shapes, images, and charts inside the paragraph
    [[nodiscard]] std::vector<ImageInfo> images() const;
    [[nodiscard]] std::vector<ShapeInfo> shapes() const;
    [[nodiscard]] std::vector<ChartInfo> charts() const;

    // Spacing before and after the paragraph (in points) and the line spacing multiplier (e.g. 1.15 or 1.5).
    // Negative and NaN before_pt / after_pt are clamped to 0 (w:before / w:after are unsigned twips, M-3)
    void set_spacing(double before_pt, double after_pt, double line_multiplier = 1.15);

    // Line spacing control (multiple, exact in points, or at-least)
    void set_line_spacing(double value, LineSpacingRule rule = LineSpacingRule::Multiple);

    // Background shading of the whole paragraph
    void set_shading(std::string_view hex_color, ThemeColor theme_color = ThemeColor::None);

    // Paragraph border control (top, bottom, left, right, between)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Page breaks, column breaks, and paragraph flow control
    void add_page_break();
    void add_break(BreakType type);
    [[nodiscard]] bool has_page_break() const noexcept;

    // Force this paragraph to start on a new page (<w:pageBreakBefore/>)
    void set_page_break_before(bool enable = true);
    [[nodiscard]] bool page_break_before() const noexcept;

    // Keep this paragraph with the next one (useful for headings before tables/text)
    void set_keep_with_next(bool enable = true);
    [[nodiscard]] bool keep_with_next() const noexcept;

    // Do not break lines inside the paragraph itself across pages
    void set_keep_lines_together(bool enable = true);
    [[nodiscard]] bool keep_lines_together() const noexcept;

    // Internal bookmarks (Bookmarks: <w:bookmarkStart w:id="..." w:name="..."/> and <w:bookmarkEnd w:id="..."/>)
    int add_bookmark(std::string_view name, int bookmark_id = -1);
    TextRun add_bookmarked_run(std::string_view bookmark_name,
                               std::string_view text,
                               const TextStyle& style = {},
                               int bookmark_id = -1);
    [[nodiscard]] std::vector<BookmarkInfo> bookmarks() const;

    // Internal and external hyperlinks inside the paragraph (<w:hyperlink w:anchor="..."/> and <w:hyperlink r:id="..."/>)
    TextRun add_internal_hyperlink(std::string_view anchor,
                                   std::string_view text,
                                   const TextStyle& style = {},
                                   std::string_view tooltip = "");
    TextRun add_external_hyperlink_with_rel(std::string_view rel_id,
                                            std::string_view text,
                                            const TextStyle& style = {},
                                            std::string_view tooltip = "");
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Dynamic page numbering (OpenXML PAGE and NUMPAGES fields)
    TextRun add_page_number(const TextStyle& style = {});
    TextRun add_total_pages(const TextStyle& style = {});
    // Adds prefix + PAGE [+ infix + NUMPAGES] + suffix. The NUMPAGES field and the infix separator
    // are added only when infix is non-empty, so with default parameters only
    // the current page number is printed (without gluing "11" from PAGE and NUMPAGES)
    void add_page_number_fields(std::string_view prefix = "",
                                std::string_view infix = "",
                                std::string_view suffix = "",
                                const TextStyle& style = {});

    // Left, right, and first-line indents (in points)
    void set_indent(double left_pt, double right_pt = 0.0, double first_line_pt = 0.0);

    // ---- Tracked changes (revisions) ----
    // Append a tracked insertion: <w:ins w:id w:author w:date><w:r>...</w:r></w:ins>.
    // The returned TextRun wraps the inserted run. Text rules are the same as for add_run()
    // (an embedded '\0' rejects the call without creating nodes)
    TextRun add_tracked_insertion(std::string_view text,
                                  const TextStyle& style = {},
                                  const TrackedChangeOptions& options = {});
    // Append a tracked deletion: <w:del ...><w:r><w:delText>...</w:delText></w:r></w:del>.
    // Deleted content is not part of Paragraph::text() (same as deleted content from Word)
    TextRun add_tracked_deletion(std::string_view text,
                                 const TextStyle& style = {},
                                 const TrackedChangeOptions& options = {});

    // Marks every exact occurrence of `text` in the paragraph's visible text as a tracked
    // replacement: the matched content (plain text runs; matches touching hyperlinks, drawings,
    // OMML formulas, or fields are left unchanged) moves into <w:del> with <w:delText>, followed
    // by <w:ins> with `replacement` (no w:ins is created when replacement is empty). Matched runs
    // are split at match boundaries; the replacement inherits the first matched run's formatting
    // unless replacement_style is non-empty. Returns the number of replacements performed.
    // A replacement containing '\0' is rejected with ErrorCode::InvalidArgument (returns 0)
    std::size_t replace_text_tracked(std::string_view text,
                                     std::string_view replacement,
                                     const TrackedChangeOptions& options = {},
                                     const TextStyle& replacement_style = {});
    // Tracked deletion of every exact occurrence of `text` (replace_text_tracked(text, ""))
    std::size_t delete_text_tracked(std::string_view text,
                                    const TrackedChangeOptions& options = {});

    // Tracked paragraph formatting changes: the previous properties are stored in <w:pPrChange>
    void set_alignment_tracked(Alignment align, const TrackedChangeOptions& options = {});
    void set_spacing_tracked(double before_pt, double after_pt, double line_multiplier = 1.15,
                             const TrackedChangeOptions& options = {});

    // Marks the whole paragraph as tracked-deleted: all content runs are wrapped into <w:del>
    // with <w:delText>, and the paragraph mark receives <w:pPr><w:rPr><w:del .../></w:rPr></w:pPr>.
    // Returns false for an invalid paragraph or when the paragraph mark is already deleted
    bool delete_paragraph_tracked(const TrackedChangeOptions& options = {});

    // Tracked changes inside this paragraph: w:ins/w:del/w:moveFrom/w:moveTo (runs and the
    // paragraph mark in w:pPr/w:rPr), w:rPrChange and w:pPrChange
    [[nodiscard]] std::vector<RevisionInfo> revisions() const;
};

OOXPRESS_SUPPRESS_C4251_POP

} // namespace ooxpress