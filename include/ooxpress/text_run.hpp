#pragma once

#include <string>
#include <string_view>
#include <utility>
#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"

namespace ooxpress {

class Document;

OOXPRESS_SUPPRESS_C4251_PUSH

// Lightweight wrapper over a <w:r> node (Run — a piece of text with uniform styling).
// Stores an opaque detail::XmlNodeHandle and a ref-counted detail::DocumentAnchor
// of the owner to protect against Use-After-Free after ~Document() or reopening.
class OOXPRESS_API TextRun {
    detail::XmlNodeHandle m_handle;
    detail::DocumentAnchor m_doc_anchor;
    std::uint64_t m_dom_epoch = 0; // DOM epoch at creation time (see DocumentAnchor::dom_epoch)

public:
    TextRun() noexcept = default;
    explicit TextRun(detail::XmlNodeHandle handle, detail::DocumentAnchor anchor = {}) noexcept
        : m_handle(handle), m_doc_anchor(std::move(anchor)), m_dom_epoch(m_doc_anchor.dom_epoch()) {}
    TextRun(detail::XmlNodeHandle handle, Document* doc) noexcept;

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

    // Returns the full text of the run, including line breaks <w:br/> ('\n') and tabs <w:tab/> ('\t')
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string get_text() const { return text(); }
    // Replaces the run contents: '\n' -> <w:br/>, '\t' -> <w:tab/>, '\r' is dropped (CRLF normalization).
    // Control characters not allowed in XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F) are removed;
    // invalid UTF-8 sequences (surrogates, truncated bytes, U+FFFE/U+FFFF) are replaced
    // with U+FFFD — otherwise Word and LibreOffice refuse to open the file. Text with an embedded '\0'
    // is not written: the run is not modified and document()->last_error_code() receives ErrorCode::InvalidArgument
    void set_text(std::string_view new_text);

    [[nodiscard]] TextStyle style() const;
    [[nodiscard]] TextStyle get_style() const { return style(); }
    void set_style(const TextStyle& style);

    // Tracked formatting change: records the current run properties in <w:rPrChange> (with
    // w:author / w:date / unique w:id) and applies `style`. Accepting the revision keeps the new
    // formatting, rejecting restores the recorded properties
    void set_style_tracked(const TextStyle& style, const TrackedChangeOptions& options = {});

    // Named character style from word/styles.xml (<w:rStyle w:val="..."/>)
    [[nodiscard]] std::string style_id() const;
    void set_style_id(std::string_view id);

    // Boolean formatting attributes (OpenXML toggle flags). Setters with value true clear
    // the explicit off setting w:val="0"/"false"/"off" left over from the original Word file, so
    // set_bold(true) is guaranteed to enable the property even on opened documents
    [[nodiscard]] bool is_bold() const noexcept;
    void set_bold(bool enable);

    [[nodiscard]] bool is_italic() const noexcept;
    void set_italic(bool enable);

    [[nodiscard]] bool is_underline() const noexcept;
    void set_underline(bool enable);

    [[nodiscard]] bool is_strikethrough() const noexcept;
    void set_strikethrough(bool enable);

    // Superscript and subscript
    [[nodiscard]] VerticalAlign vertical_align() const noexcept;
    void set_vertical_align(VerticalAlign align);

    [[nodiscard]] double font_size() const noexcept;
    void set_font_size(double size_pt);

    [[nodiscard]] std::string color() const;
    void set_color(std::string_view hex_rgb);

    [[nodiscard]] std::string font_family() const;
    void set_font_family(std::string_view font_name);

    [[nodiscard]] std::string highlight() const;
    void set_highlight(std::string_view highlight_name);

    // Theme color and background shading of a text fragment
    [[nodiscard]] ThemeColor theme_color() const noexcept;
    void set_theme_color(ThemeColor color, std::string_view shade = "", std::string_view tint = "");

    [[nodiscard]] std::string background() const;
    void set_background(std::string_view hex_rgb);

    // Proofing/accessibility language of the run (<w:rPr><w:lang w:val="..." w:eastAsia="..." w:bidi="..."/>).
    // The tag is validated like Document::set_language(): ASCII letters, digits, hyphen, 1..64 chars;
    // an invalid tag leaves the run unchanged and records ErrorCode::InvalidArgument. Empty removes the element
    [[nodiscard]] std::string language() const;
    void set_language(std::string_view bcp47_tag);

    void add_break();
    void add_tab();

    // Special OpenXML font symbol support (<w:sym>)
    [[nodiscard]] bool is_symbol() const noexcept;
    [[nodiscard]] std::string symbol_font() const;
    [[nodiscard]] std::string symbol_char() const;
    void set_symbol(std::string_view font_name, std::string_view char_hex);

    // Check and read an image inside this <w:r> run: DrawingML pictures (r:embed and linked r:link)
    // and legacy VML images (v:imagedata)
    [[nodiscard]] bool has_image() const noexcept;
    [[nodiscard]] ImageInfo image_info() const;

    [[nodiscard]] bool has_shape() const noexcept;
    [[nodiscard]] ShapeInfo shape_info() const;

    // Check and read chart metadata inside the run
    [[nodiscard]] bool has_chart() const noexcept;
    [[nodiscard]] ChartInfo chart_info() const;
};

OOXPRESS_SUPPRESS_C4251_POP

} // namespace ooxpress