#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "ooxpress/export.hpp"

namespace ooxpress {

// Detailed error codes for precise diagnostics
enum class ErrorCode {
    Success = 0,
    FileNotFound,               // File not found at the specified path
    FileAccessDenied,           // Access denied (file is open in Word or permissions are missing)
    InvalidZipArchive,          // File is corrupted or is not a ZIP container
    MissingDocumentXml,         // Required word/document.xml is missing from the archive
    XmlParseError,              // pugixml XML syntax parse error
    InvalidDocumentStructure,   // Missing w:document/w:body node
    ZipExtractionFailed,        // Failed to extract a miniz data stream into memory
    ZipCompressionFailed,       // Failed to compress data with miniz on write
    ZipFinalizationFailed,      // Failed to finalize the ZIP central directory
    TempFileRenameFailed,       // Failed to rename the temporary .tmp file to the target file
    RelationshipNotFound,       // rId relationship not found in word/_rels/document.xml.rels
    MediaReadFailed,            // Failed to read an external image file
    DecompressionLimitExceeded, // Decompression limit exceeded or ZIP bomb detected (abnormal compression ratio)
    SecurityViolation,          // Path Traversal attempt (archive escape) detected in OPC relationships
    InvalidTableCoordinates,    // Table grid bounds exceeded or corrupted <w:tblGrid> structure
    InvalidArgument,            // Invalid parameters passed (e.g. a 0x0 table or a 0x0 matrix)
    UnknownError,               // Unexpected internal error
    NotAFile,                   // The specified path is a directory, not a document file
    MissingTemplateKey          // Strict template rendering met an unresolved placeholder
};

// Extended information about an occurred error
struct ErrorInfo {
    ErrorCode code = ErrorCode::Success;
    std::string message{};
    std::string target_path{};
    int system_code = 0; // Operating system error code (errno / GetLastError)
};

// Configurable security limits when reading external archives (ZIP bomb and DoS protection)
struct SecurityLimits {
    std::size_t max_single_part_bytes = 64ULL * 1024ULL * 1024ULL;  // Max size of a single decompressed XML part (64 MB)
    // Total decompression limit in RAM. Note: the quota is consumed by ALL archive parts,
    // including media files (word/media/*), despite the name max_total_xml_bytes
    std::size_t max_total_xml_bytes = 256ULL * 1024ULL * 1024ULL;
    // Early rejection for a suspicious compression ratio of a single part (fast-exit heuristic).
    // Hard memory bounds are set by max_single_part_bytes / max_total_xml_bytes: exceeding either
    // stops decompression regardless of this limit. The value 1050 is above the physical
    // DEFLATE ceiling (~1032:1), so the library's own output always reopens with default
    // settings: valid XML parts with large amounts of repeated text legitimately reach ~1000:1,
    // and a bomb with a ratio above 1032:1 is impossible
    // (such an entry could only be produced by metadata forgery, which the streaming check rejects)
    double max_compression_ratio = 1050.0;
    std::size_t max_archive_entries = 10000;                        // Max number of entries inside the ZIP container
};

// Footnote or endnote information (word/footnotes.xml, word/endnotes.xml)
struct NoteInfo {
    int id = 0;
    std::string text;
    bool is_endnote = false;
};

// Review comment information (word/comments.xml and word/commentsExtended.xml)
struct CommentInfo {
    int id = 0;
    std::string author;
    std::string initials;
    std::string date_iso8601;
    std::string text;
    int parent_id = -1;    // id of the thread root for a reply; -1 for a top-level comment
    bool resolved = false; // the comment thread is marked resolved (w15:commentEx/@w15:done)
};

enum class Alignment {
    Left,
    Center,
    Right,
    Justify
};

// Vertical text positioning (baseline, superscript, subscript)
enum class VerticalAlign {
    Baseline,
    Superscript, // Superscript (small text above the baseline)
    Subscript    // Subscript (small text below the baseline)
};

// Office/Word system theme colors
enum class ThemeColor {
    None,
    Dark1,
    Light1,
    Dark2,
    Light2,
    Accent1,
    Accent2,
    Accent3,
    Accent4,
    Accent5,
    Accent6,
    Hyperlink,
    FollowedHyperlink
};

// Text formatting options (field order is fixed for C++20 Designated Initializers)
struct TextStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    VerticalAlign vert_align = VerticalAlign::Baseline;
    double font_size_pt = 0.0;                 // Size in points (e.g. 14.0 -> <w:sz w:val="28"/> in XML)
    std::string color_hex{};                   // Text color in HEX without '#', e.g. "FF0000"
    ThemeColor theme_color = ThemeColor::None; // Color from the Office theme
    std::string theme_shade{};                 // Theme shade in HEX (e.g. "BF")
    std::string theme_tint{};                  // Theme tint in HEX (e.g. "80")
    std::string font_family{};                 // Font name, e.g. "Times New Roman" or "Calibri"
    std::string highlight_color{};             // Word highlight color: "yellow", "green", "cyan", "magenta", etc.
    std::string background_hex{};              // Character background shading in HEX
    std::string style_id{};                    // Named character style (<w:rStyle w:val="..."/>)
};

// Custom named paragraph or character style definition for word/styles.xml.
// Calling Document::add_style() again with the same style_id fully rebuilds the <w:style> contents:
// previous w:pPr / w:rPr are replaced (an empty text_style removes w:rPr), and children are written
// in the order of the CT_Style XSD schema.
struct StyleDefinition {
    std::string style_id;
    std::string name;
    std::string based_on = "Normal";           // Base style; for is_character_style = true the value "Normal"
                                               // is not written (ECMA-376 §17.7.4.3: a character style can only
                                               // inherit from another character style)
    bool is_character_style = false;
    Alignment alignment = Alignment::Left;
    double space_before_pt = 0.0;
    double space_after_pt = 0.0;
    double line_spacing_multiplier = 1.15;
    TextStyle text_style{};
};

// Set of common symbols for math, typesetting, and typography
enum class Symbol {
    Degree,             // °
    PlusMinus,          // ±
    Micro,              // µ
    Multiplication,     // ×
    Division,           // ÷
    Infinity,           // ∞
    SquareRoot,         // √
    AlmostEqual,        // ≈
    NotEqual,           // ≠
    LessOrEqual,        // ≤
    GreaterOrEqual,     // ≥
    ArrowRight,         // →
    ArrowLeft,          // ←
    ArrowUpDown,        // ↕
    Checkmark,          // ✓
    BallotBoxCheck,     // ☑
    BallotBoxCross,     // ☒
    Copyright,          // ©
    Registered,         // ®
    Trademark,          // ™
    Euro,               // €
    Pound,              // £
    Yen,                // ¥
    Ruble,              // ₽
    EmDash,             // —
    EnDash,             // –
    NonBreakingSpace,   // Non-breaking space
    Pilcrow,            // ¶
    Section,            // §
    Bullet,             // •
    GreekAlpha,         // α
    GreekBeta,          // β
    GreekPi,            // π
    GreekDelta,         // Δ
    GreekSigma,         // Σ
    GreekOmega          // Ω
};

// Text box appearance options
struct TextBoxOptions {
    double width_pt = 220.0;                 // Width in points
    double height_pt = 90.0;                 // Height in points
    std::string fill_color_hex = "F2F4F8";   // Background fill
    std::string border_color_hex = "1F4E79"; // Border color
    double border_size_pt = 1.0;             // Border thickness in points
    bool rounded_corners = false;            // Rounded corners
    double internal_margin_pt = 7.2;         // Internal padding between text and borders (pt)
};

// Watermark orientation
enum class WatermarkLayout {
    Diagonal,   // Diagonally (at -45° / rotation 315)
    Horizontal  // Horizontally centered on the page
};

// Watermark options
struct WatermarkOptions {
    std::string text = "DRAFT";
    std::string font_family = "Calibri";
    std::string color_hex = "D9D9D9"; // Watermark color in HEX
    double opacity = 0.5;             // Opacity (0.0 .. 1.0)
    WatermarkLayout layout = WatermarkLayout::Diagonal;
    double width_pt = 480.0;          // Watermark width in points
    double height_pt = 120.0;         // Watermark height in points
    double font_size_pt = 1.0;        // Font size for VML textpath (1.0 = auto-scale along the path length)
};

// Break types inside a paragraph/run (<w:br w:type="..."/>)
enum class BreakType {
    Page,         // Forced page break
    Column,       // Move to the next column of multi-column text
    TextWrapping  // Line wrap (like Shift+Enter)
};

// Section break types (<w:sectPr><w:type w:val="..."/></w:sectPr>)
enum class SectionBreakType {
    NextPage,     // New section on the next page (allows switching portrait/landscape orientation)
    Continuous,   // New section on the same page (allows changing the column count mid-page)
    EvenPage,     // New section on the next even page
    OddPage       // New section on the next odd page
};

// Reference origin for page border offsets
enum class PageBorderOffset {
    Page, // From the page edge
    Text  // From the text
};

// Page orientation
enum class PageOrientation {
    Portrait,  // Portrait
    Landscape  // Landscape
};

// Preset paper sizes
enum class PageSizePreset {
    A4,        // 210 x 297 mm (595.3 x 841.9 pt)
    A3,        // 297 x 420 mm (841.9 x 1190.5 pt)
    A5,        // 148 x 210 mm (419.5 x 595.3 pt)
    Letter,    // 8.5 x 11 in (612.0 x 792.0 pt)
    Legal,     // 8.5 x 14 in (612.0 x 1008.0 pt)
    Executive, // 7.25 x 10.5 in (522.0 x 756.0 pt)
    Custom     // Custom size
};

// Page dimensions
struct PageSize {
    double width_pt = 595.3;
    double height_pt = 841.9;
    PageOrientation orientation = PageOrientation::Portrait;
};

// Preset page margins
enum class PageMarginPreset {
    Normal,   // Normal: 25.4 mm (72 pt) on all sides
    Narrow,   // Narrow: 12.7 mm (36 pt)
    Moderate, // Moderate: top/bottom 25.4 mm (72 pt), left/right 19.05 mm (54 pt)
    Wide,     // Wide: top/bottom 25.4 mm (72 pt), left/right 50.8 mm (144 pt)
    Custom
};

// Document margins in points
struct PageMargins {
    double top_pt = 72.0;
    double bottom_pt = 72.0;
    double left_pt = 72.0;
    double right_pt = 72.0;
    double header_pt = 36.0;
    double footer_pt = 36.0;
    double gutter_pt = 0.0;
};

// Multi-column layout configuration
struct ColumnsConfig {
    int count = 1;               // Number of columns (1, 2, 3, etc.)
    double spacing_pt = 36.0;    // Distance between columns (pt)
    bool separator_line = false; // Vertical separator line between columns
    bool equal_width = true;     // Columns of equal width
};

// Line spacing calculation rules
enum class LineSpacingRule {
    Multiple, // Multiple (1.0, 1.15, 1.5, 2.0 lines)
    Exact,    // Exact in points (e.g. exactly 18 pt)
    AtLeast   // At least the specified number of points
};

// Border display style
enum class BorderStyle {
    None,
    Single,
    Double,
    Dotted,
    Dashed,
    Thick,
    Wave
};

// Position of a paragraph, cell, or table border
enum class BorderPosition {
    Top,
    Bottom,
    Left,
    Right,
    Between
};

// Border line options
struct Border {
    BorderStyle style = BorderStyle::Single;
    double size_pt = 0.5;        // Thickness in points (0.5, 1.0, 1.5, 2.0, etc.)
    std::string color_hex = "auto";
    double space_pt = 1.0;       // Distance from the line to the text in points
};

// ============================================================================
// Types and structures for Tables Pro (ECMA-376 §17.4)
// ============================================================================

// Vertical cell merge type (<w:vMerge>)
enum class VerticalMergeType {
    None,     // No vertical merge
    Restart,  // Start of a vertically merged range (<w:vMerge w:val="restart"/>)
    Continue  // Continuation of a merged range (<w:vMerge/>)
};

// Table row height rule (<w:trHeight w:hRule="..."/>)
enum class RowHeightRule {
    Auto,     // Automatic based on content height
    Exact,    // Exact fixed height in points ("exact")
    AtLeast   // At-least height in points ("atLeast")
};

// Vertical alignment of content inside a table cell (<w:vAlign>)
enum class CellVerticalAlign {
    Top,
    Center,
    Bottom
};

// Units for table or cell width (<w:tblW> / <w:tcW>)
enum class TableWidthType {
    Auto,     // Auto width ("auto")
    Exact,    // Exact width in points / twips ("dxa")
    Percent   // Width as a percentage 0.0..100.0 of the print area ("pct")
};

// Table cell margins (padding) in points (<w:tcMar> / <w:tblCellMar>)
struct CellMargins {
    double top_pt = 0.0;
    double bottom_pt = 0.0;
    double left_pt = 5.4;
    double right_pt = 5.4;
};

// Built-in cover page styles
enum class CoverPageStyle {
    Modern,      // Modern with a geometric accent and a contrasting title
    Minimalist,  // Minimalist with generous whitespace and light fonts
    Corporate,   // Corporate with a details summary table and a status row
    Elegant,     // Academic classic with serifs and double lines
    Technical    // Technical style for specifications with an abstract banner
};

// Data for automatic cover page generation
struct CoverPageData {
    std::string title;
    std::string subtitle;
    std::string author;
    std::string organization;
    std::string date;
    std::string abstract_text;
    CoverPageStyle style = CoverPageStyle::Modern;
};

// Document package metadata (docProps/core.xml and docProps/app.xml).
// The values below are the defaults for a NEW document. After Document::open(), fields
// that were not present in the file remain empty (defaults are not substituted),
// so set_properties(properties()) does not "restore" foreign metadata.
//
// Renamed from DocumentProperties: winspool.h (included by windows.h) defines the macro
// DocumentProperties -> DocumentPropertiesA, so using the old name in any translation
// unit that includes windows.h failed to link. The old name was removed
// (no compatibility alias — the macro would break it too)
struct DocProperties {
    std::string title = "ooxpress Document";
    std::string subject;
    std::string author = "ooxpress";
    std::string keywords;
    std::string description;
    std::string last_modified_by = "ooxpress";
    int revision = 1;
    std::string category;
    std::string company = "ooxpress";
    std::string application = "ooxpress";
    // Desktop Word requires the "NN.NNNN" format for AppVersion (MS-OI29500);
    // a value like "0.1.0" makes Word refuse to open the saved document
    std::string app_version = "1.0000";
    std::string created_iso8601;
    std::string modified_iso8601;
};

// Information about a found hyperlink (external r:id or internal w:anchor)
struct HyperlinkInfo {
    std::string text;
    std::string url;
    std::string relationship_id;
    std::string anchor;
    std::string tooltip;
};

// Information about a bookmark inside the document (<w:bookmarkStart w:id="..." w:name="..."/>)
struct BookmarkInfo {
    int id = 0;
    std::string name;
};

// Author and date metadata for authoring tracked changes (revisions)
struct TrackedChangeOptions {
    std::string author = "ooxpress"; // w:author; empty falls back to "ooxpress"
    std::string date_iso8601;        // w:date; empty — current UTC time (ISO 8601)
};

// Kind of a tracked change (revision)
enum class RevisionKind {
    Insert,               // <w:ins>: inserted runs / paragraph mark
    Delete,               // <w:del>: deleted runs with <w:delText> / deleted paragraph mark
    MoveFrom,             // <w:moveFrom>
    MoveTo,               // <w:moveTo>
    RunFormatChange,      // <w:rPrChange>
    ParagraphFormatChange // <w:pPrChange>
};

// Description of a tracked change found by Paragraph::revisions() / Document::revisions()
struct RevisionInfo {
    int id = 0;                    // w:id used to accept or reject this revision
    RevisionKind kind = RevisionKind::Insert;
    std::string author;            // w:author
    std::string date_iso8601;      // w:date
    std::string text;              // affected text (w:t / w:delText); empty for format changes and marks
    bool paragraph_mark = false;   // true for w:ins/w:del/w:moveFrom/w:moveTo inside w:pPr/w:rPr
};

// Header and footer types
enum class HeaderFooterType {
    Default,   // Default header/footer for all pages
    FirstPage, // Special header/footer for the first page (cover page)
    EvenPages  // Header/footer for even pages (in duplex printing)
};

// Paragraph list type
enum class ListType {
    None = 0,
    Bulleted = 1, // Bulleted list (•)
    Numbered = 2  // Numbered list (1., 2., 3.)
};

// Vector shape type
enum class ShapeType {
    Rectangle,
    RoundedRectangle,
    Ellipse,
    Line
};

// Chart type
enum class ChartType {
    Bar,  // Bar chart (column)
    Line, // Line chart
    Pie   // Pie chart
};

// Chart data series (e.g. "Year 2025" with values per category)
struct ChartSeries {
    std::string name;
    std::vector<double> values;
};

// Options for creating a new chart
struct ChartData {
    std::string title;
    ChartType type = ChartType::Bar;
    std::vector<std::string> categories; // X-axis labels: {"Q1", "Q2", "Q3", "Q4"}
    std::vector<ChartSeries> series;     // Numeric data series
    double width_px = 480.0;
    double height_px = 280.0;
    std::string alt_text;                // Alternative text (wp:docPr/@descr and @title)
};

// Metadata about a chart found in the document
struct ChartInfo {
    std::string relationship_id;
    std::string archive_path;
    std::string title;
    ChartType type = ChartType::Bar;
    double width_px = 0.0;
    double height_px = 0.0;
    std::string alt_text;                // wp:docPr/@descr of the drawing frame
};

// Image dimensions in pixels (detected from the PNG/JPEG header or read from wp:extent)
struct ImageDimensions {
    double width_px = 0.0;
    double height_px = 0.0;
    [[nodiscard]] bool valid() const noexcept { return width_px > 0.0 && height_px > 0.0; }
};

// Text wrapping mode of a floating image (wp:anchor). Inline keeps the legacy wp:inline layout
enum class ImageWrapMode {
    Inline,        // Inline image in the text line (wp:inline)
    Square,        // Floating image, text wraps around a rectangle (wp:wrapSquare)
    Tight,         // Floating image, tight wrap (wp:wrapTight)
    Through,       // Floating image, text flows through the object area (wp:wrapThrough)
    TopAndBottom,  // Floating image, text above and below only (wp:wrapTopAndBottom)
    BehindText,    // Floating image behind the text (wrapNone, behindDoc=1)
    InFrontOfText  // Floating image in front of the text (wrapNone, behindDoc=0)
};

// Reference base for the horizontal/vertical position of a floating image
enum class ImageHorizontalAnchor {
    Page,    // relativeFrom="page"
    Column,  // relativeFrom="column"
    Margin   // relativeFrom="margin"
};

enum class ImageVerticalAnchor {
    Page,      // relativeFrom="page"
    Paragraph, // relativeFrom="paragraph"
    Margin     // relativeFrom="margin"
};

// Layout of a floating image (wp:anchor)
struct FloatingImageOptions {
    ImageWrapMode wrap = ImageWrapMode::Square;
    ImageHorizontalAnchor horizontal_anchor = ImageHorizontalAnchor::Column;
    ImageVerticalAnchor vertical_anchor = ImageVerticalAnchor::Paragraph;
    double offset_x_pt = 0.0;          // Horizontal offset from the anchor (pt, may be negative)
    double offset_y_pt = 0.0;          // Vertical offset from the anchor (pt, may be negative)
    int z_order = 0;                   // relativeHeight (z-order among floating objects)
    double distance_top_pt = 0.0;      // distT
    double distance_bottom_pt = 0.0;   // distB
    double distance_left_pt = 9.0;     // distL
    double distance_right_pt = 9.0;    // distR
    bool allow_overlap = true;         // allowOverlap
    bool layout_in_cell = true;        // layoutInCell
};

// Options for inserting an image. Zero width/height means auto-detection:
// both zero — native PNG/JPEG size; one zero — proportional scaling by the detected aspect ratio.
// floating = true produces wp:anchor instead of wp:inline.
// alt_text is written to wp:docPr/@descr and @title and pic:cNvPr/@descr (accessibility);
// decorative = true marks the image as decorative (adec:decorative extension in wp:docPr) and
// suppresses the alt-text requirement of Document::check_accessibility()
struct ImageOptions {
    double width_px = 0.0;
    double height_px = 0.0;
    bool floating = false;
    FloatingImageOptions floating_options{};
    std::string alt_text;
    bool decorative = false;
};

// Description of an image embedded in the document
struct ImageInfo {
    std::string relationship_id; // For example, "rId10"
    std::string archive_path;    // For example, "word/media/image1.png"
    double width_px = 0.0;
    double height_px = 0.0;
    bool floating = false;       // true for wp:anchor
    ImageWrapMode wrap = ImageWrapMode::Inline;
    std::string alt_text;        // wp:docPr/@descr (or pic:cNvPr/@descr)
    bool decorative = false;     // wp:docPr carries the adec:decorative extension
};

// Vector shape description
struct ShapeInfo {
    ShapeType type = ShapeType::Rectangle;
    double width_pt = 120.0;
    double height_pt = 60.0;
    std::string fill_color_hex = "D9E1F2";   // Fill color in HEX
    std::string stroke_color_hex = "2F5597"; // Stroke color in HEX
    double stroke_weight_pt = 1.5;
    std::string text;                        // Text inside the shape
    std::string alt_text;                    // VML alt / o:title attribute (accessibility)
};

// Options for converting Markdown/HTML fragments into native Word content
// (Document::append_markdown / append_html / set_markdown)
struct MarkupOptions {
    bool headings = true;          // # .. ###### (Markdown) / h1..h6 (HTML) -> Heading 1..6
    bool inline_formatting = true; // bold, italic, strikethrough, inline code, links
    bool lists = true;             // bulleted and numbered lists (with nesting)
    bool tables = true;            // GFM pipe tables / HTML tables
    bool links = true;             // links -> w:hyperlink
    bool code_blocks = true;       // fenced code blocks / <pre> -> monospace shaded paragraphs
    bool blockquotes = true;       // > quotes / <blockquote> -> indented italic paragraphs
    bool horizontal_rules = true;  // --- / <hr> -> paragraph with a bottom border
    std::string monospace_font = "Consolas";
    double code_font_size_pt = 9.5;
    std::string code_background_hex = "F2F2F2";
    std::string link_color_hex = "0563C1";
    std::string quote_color_hex = "595959";
    std::string table_header_background_hex = "D9E2F3";
};

// Options for Document::to_markdown / to_html / to_json
struct ExportOptions {
    bool tables = true;
    bool lists = true;
    bool links = true;
    bool inline_formatting = true;
    int heading_offset = 0;          // added to heading levels (clamped to 1..6)
    bool html_full_document = true;  // false: HTML body fragment only
    bool json_pretty = true;         // pretty-printed JSON with 2-space indentation
};

// Options for Document::compare
struct CompareOptions {
    TrackedChangeOptions tracked{}; // author/date metadata for generated w:ins / w:del revisions
};

// Options for Document::append_document / clone
struct AppendOptions {
    bool styles = true;      // copy missing style definitions into the target stylesheet
    bool numbering = true;   // copy list definitions (numId/abstractNumId remapped)
    bool media = true;       // copy images referenced by the appended blocks
    bool charts = true;      // copy charts referenced by the appended blocks
    bool hyperlinks = true;  // copy external hyperlink relationships
};

// Result of Document::check_accessibility(): one detected accessibility problem
enum class AccessibilityIssueKind {
    MissingTitle,          // docProps title is empty or still the factory placeholder
    MissingLanguage,       // Document::language() is empty
    MissingAltText,        // image, chart, or shape is neither described nor marked decorative
    HeadingLevelSkipped,   // heading level jumps by more than one (including a first heading below level 1)
    EmptyHeading,          // heading paragraph has no text (empty TOC entry / bookmark)
    TableWithoutHeaderRow  // table has no header row (w:tblHeader or w:tblLook/@w:firstRow)
};

struct AccessibilityIssue {
    AccessibilityIssueKind kind = AccessibilityIssueKind::MissingTitle;
    std::string location; // "docProps", "body", "header", "footer", "footnote", "endnote", "comment"
    std::string detail;   // human-readable description (object name, heading text, table index)
};

struct AccessibilityReport {
    std::vector<AccessibilityIssue> issues;
    [[nodiscard]] bool ok() const noexcept { return issues.empty(); }
    [[nodiscard]] std::size_t count(AccessibilityIssueKind kind) const noexcept {
        std::size_t n = 0;
        for (const auto& issue : issues) {
            if (issue.kind == kind) ++n;
        }
        return n;
    }
};


} // namespace ooxpress