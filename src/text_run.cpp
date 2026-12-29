#include "ooxpress/text_run.hpp"
#include "ooxpress/document.hpp"
#include "detail/xml_utils.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ooxpress {

using namespace detail;

TextRun::TextRun(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

std::string TextRun::text() const {
    std::string res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node c : node.children()) {
        std::string_view name = c.name();
        if (name == "w:t") {
            res += c.child_value();
        } else if (name == "w:br") {
            std::string_view br_type = c.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") {
                res += '\n';
            }
        } else if (name == "w:cr") {
            res += '\n';
        } else if (name == "w:tab") {
            res += '\t';
        }
    }
    return res;
}

void TextRun::set_text(std::string_view new_text) {
    if (!is_valid()) return;
    // An embedded NUL is legal for std::string, but pugixml nodes store C strings: writing it would
    // silently truncate the text at the first '\0'. Such a string is a caller error (binary data
    // instead of text), so the call is rejected and the previous run content is left untouched
    if (report_embedded_nul(new_text, m_doc_anchor)) return;
    pugi::xml_node node = to_node(m_handle);

    for (pugi::xml_node c = node.first_child(); c;) {
        pugi::xml_node next = c.next_sibling();
        std::string_view name = c.name();
        if (name == "w:t" || name == "w:tab" || name == "w:cr" || name == "w:sym") {
            node.remove_child(c);
        } else if (name == "w:br") {
            std::string_view br_type = c.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") {
                node.remove_child(c);
            }
        }
        c = next;
    }

    if (new_text.empty()) return;

    // Split the input text into segments by '\n' and '\t', dropping '\r' (CRLF normalization),
    // control characters not allowed in XML 1.0, and replacing broken UTF-8 sequences with U+FFFD
    // (otherwise Word/MSXML refuse to open the file).
    std::string utf8_storage;
    std::string_view clean_text = new_text;
    if (!is_valid_utf8_xml(new_text)) {
        utf8_storage = sanitize_utf8_xml(new_text);
        clean_text = utf8_storage;
    }

    std::string buf;
    buf.reserve(clean_text.size());

    auto flush_buf = [&]() {
        if (buf.empty()) return;
        pugi::xml_node t = node.append_child("w:t");
        t.text().set(buf.data(), buf.size());
        if (needs_xml_space_preserve(buf)) {
            ensure_attr(t, "xml:space") = "preserve";
        }
        buf.clear();
    };

    for (char c : clean_text) {
        if (c == '\r' || is_invalid_xml_char(c)) {
            continue;
        }
        if (c == '\n') {
            flush_buf();
            node.append_child("w:br");
        } else if (c == '\t') {
            flush_buf();
            node.append_child("w:tab");
        } else {
            buf.push_back(c);
        }
    }
    flush_buf();
}

TextStyle TextRun::style() const {
    TextStyle s;
    if (!is_valid()) return s;
    pugi::xml_node rPr = to_node(m_handle).child("w:rPr");
    if (!rPr) return s;

    if (pugi::xml_node rs = rPr.child("w:rStyle")) {
        s.style_id = rs.attribute("w:val").as_string();
    }

    s.bold = check_openxml_toggle(rPr.child("w:b"));
    s.italic = check_openxml_toggle(rPr.child("w:i"));
    s.underline = check_openxml_toggle(rPr.child("w:u"));
    s.strikethrough = check_openxml_toggle(rPr.child("w:strike"));

    if (pugi::xml_node va = rPr.child("w:vertAlign")) {
        std::string_view val = va.attribute("w:val").as_string();
        if (val == "superscript") s.vert_align = VerticalAlign::Superscript;
        else if (val == "subscript") s.vert_align = VerticalAlign::Subscript;
    }
    if (pugi::xml_node sz = rPr.child("w:sz")) {
        s.font_size_pt = parse_double_invariant(sz.attribute("w:val").as_string(), 0.0) / 2.0;
    }
    if (pugi::xml_node col = rPr.child("w:color")) {
        s.color_hex = col.attribute("w:val").as_string();
        s.theme_color = string_to_theme_color(col.attribute("w:themeColor").as_string());
        s.theme_shade = col.attribute("w:themeShade").as_string();
        s.theme_tint = col.attribute("w:themeTint").as_string();
    }
    if (pugi::xml_node f = rPr.child("w:rFonts")) {
        std::string_view ff = f.attribute("w:ascii").as_string();
        if (ff.empty()) ff = f.attribute("w:hAnsi").as_string();
        if (ff.empty()) ff = f.attribute("w:cs").as_string();
        if (ff.empty()) ff = f.attribute("w:eastAsia").as_string();
        s.font_family = std::string(ff);
    }
    if (pugi::xml_node h = rPr.child("w:highlight")) {
        s.highlight_color = h.attribute("w:val").as_string();
    }
    if (pugi::xml_node shd = rPr.child("w:shd")) {
        s.background_hex = shd.attribute("w:fill").as_string();
    }
    return s;
}

void TextRun::set_style(const TextStyle& s) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);

    const bool is_empty_style = !s.bold && !s.italic && !s.underline && !s.strikethrough &&
                                s.vert_align == VerticalAlign::Baseline && s.font_size_pt <= 0.0 &&
                                s.color_hex.empty() && s.theme_color == ThemeColor::None &&
                                s.theme_shade.empty() && s.theme_tint.empty() &&
                                s.font_family.empty() && s.highlight_color.empty() &&
                                s.background_hex.empty() && s.style_id.empty();

    pugi::xml_node rPr = node.child("w:rPr");
    if (is_empty_style && !rPr) {
        return;
    }

    if (!rPr) {
        rPr = node.prepend_child("w:rPr");
    }

    if (!s.style_id.empty()) {
        set_attr_utf8(ensure_child(rPr, "w:rStyle"), "w:val", s.style_id);
    } else {
        rPr.remove_child("w:rStyle");
    }

    if (s.bold) {
        set_toggle_child(rPr, "w:b", true);
        set_toggle_child(rPr, "w:bCs", true);
    } else {
        rPr.remove_child("w:b");
        rPr.remove_child("w:bCs");
    }

    if (s.italic) {
        set_toggle_child(rPr, "w:i", true);
        set_toggle_child(rPr, "w:iCs", true);
    } else {
        rPr.remove_child("w:i");
        rPr.remove_child("w:iCs");
    }

    if (s.underline) {
        ensure_attr(ensure_child(rPr, "w:u"), "w:val") = "single";
    } else {
        rPr.remove_child("w:u");
    }

    if (s.strikethrough) {
        set_toggle_child(rPr, "w:strike", true);
    } else {
        rPr.remove_child("w:strike");
    }

    if (s.vert_align == VerticalAlign::Baseline) {
        rPr.remove_child("w:vertAlign");
    } else {
        ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") =
            (s.vert_align == VerticalAlign::Superscript) ? "superscript" : "subscript";
    }

    if (s.font_size_pt > 0.0) {
        const long long half_pts = safe_scale_round(s.font_size_pt, 2.0, 1LL, 3276LL);
        ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_pts);
        ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_pts);
    } else {
        rPr.remove_child("w:sz");
        rPr.remove_child("w:szCs");
    }

    if (s.theme_color != ThemeColor::None) {
        pugi::xml_node col = ensure_child(rPr, "w:color");
        if (!s.color_hex.empty()) {
            const std::string clean = sanitize_hex_color(s.color_hex, "auto");
            ensure_attr(col, "w:val").set_value(clean.c_str());
        } else {
            ensure_attr(col, "w:val") = "auto";
        }
        ensure_attr(col, "w:themeColor") = theme_color_to_string(s.theme_color);
        if (!s.theme_shade.empty()) {
            set_attr_utf8(col, "w:themeShade", clean_hex(s.theme_shade));
        } else {
            col.remove_attribute("w:themeShade");
        }
        if (!s.theme_tint.empty()) {
            set_attr_utf8(col, "w:themeTint", clean_hex(s.theme_tint));
        } else {
            col.remove_attribute("w:themeTint");
        }
    } else if (!s.color_hex.empty()) {
        pugi::xml_node col = ensure_child(rPr, "w:color");
        const std::string clean = sanitize_hex_color(s.color_hex, "auto");
        ensure_attr(col, "w:val").set_value(clean.c_str());
        col.remove_attribute("w:themeColor");
        col.remove_attribute("w:themeShade");
        col.remove_attribute("w:themeTint");
    } else {
        rPr.remove_child("w:color");
    }

    if (!s.font_family.empty()) {
        pugi::xml_node f = ensure_child(rPr, "w:rFonts");
        set_attr_utf8(f, "w:ascii", s.font_family);
        set_attr_utf8(f, "w:hAnsi", s.font_family);
        set_attr_utf8(f, "w:eastAsia", s.font_family);
        set_attr_utf8(f, "w:cs", s.font_family);
    } else {
        rPr.remove_child("w:rFonts");
    }

    if (!s.highlight_color.empty() && s.highlight_color != "none" && is_valid_highlight_color(s.highlight_color)) {
        ensure_attr(ensure_child(rPr, "w:highlight"), "w:val")
            .set_value(s.highlight_color.data(), s.highlight_color.size());
    } else {
        rPr.remove_child("w:highlight");
    }

    if (!s.background_hex.empty()) {
        pugi::xml_node shd = ensure_child(rPr, "w:shd");
        ensure_attr(shd, "w:val") = "clear";
        ensure_attr(shd, "w:color") = "auto";
        const std::string clean = sanitize_hex_color(s.background_hex, "auto");
        ensure_attr(shd, "w:fill").set_value(clean.c_str());
    } else {
        rPr.remove_child("w:shd");
    }

    if (!rPr.first_child()) {
        node.remove_child(rPr);
    } else {
        sort_rPr(rPr);
    }
}

std::string TextRun::style_id() const {
    if (!is_valid()) return {};
    pugi::xml_node rs = to_node(m_handle).child("w:rPr").child("w:rStyle");
    return rs ? rs.attribute("w:val").as_string() : "";
}

void TextRun::set_style_id(std::string_view id) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    if (id.empty()) {
        rPr.remove_child("w:rStyle");
    } else {
        set_attr_utf8(ensure_child(rPr, "w:rStyle"), "w:val", id);
    }
    sort_rPr(rPr);
}

bool TextRun::is_bold() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:b"));
}

void TextRun::set_bold(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    set_toggle_child(rPr, "w:b", enable);
    set_toggle_child(rPr, "w:bCs", enable);
    sort_rPr(rPr);
}

bool TextRun::is_italic() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:i"));
}

void TextRun::set_italic(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    set_toggle_child(rPr, "w:i", enable);
    set_toggle_child(rPr, "w:iCs", enable);
    sort_rPr(rPr);
}

bool TextRun::is_underline() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:u"));
}

void TextRun::set_underline(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    if (enable) ensure_attr(ensure_child(rPr, "w:u"), "w:val") = "single";
    else rPr.remove_child("w:u");
    sort_rPr(rPr);
}

bool TextRun::is_strikethrough() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:strike"));
}

void TextRun::set_strikethrough(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    set_toggle_child(rPr, "w:strike", enable);
    sort_rPr(rPr);
}

VerticalAlign TextRun::vertical_align() const noexcept {
    if (!is_valid()) return VerticalAlign::Baseline;
    pugi::xml_node va = to_node(m_handle).child("w:rPr").child("w:vertAlign");
    if (!va) return VerticalAlign::Baseline;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "superscript") return VerticalAlign::Superscript;
    if (val == "subscript") return VerticalAlign::Subscript;
    return VerticalAlign::Baseline;
}

void TextRun::set_vertical_align(VerticalAlign align) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    if (align == VerticalAlign::Baseline) {
        rPr.remove_child("w:vertAlign");
    } else {
        ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") =
            (align == VerticalAlign::Superscript) ? "superscript" : "subscript";
    }
    sort_rPr(rPr);
}

double TextRun::font_size() const noexcept {
    if (!is_valid()) return 0.0;
    pugi::xml_node sz = to_node(m_handle).child("w:rPr").child("w:sz");
    return sz ? (parse_double_invariant(sz.attribute("w:val").as_string(), 0.0) / 2.0) : 0.0;
}

void TextRun::set_font_size(double size_pt) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    const long long half_pts = safe_scale_round(size_pt, 2.0, 1LL, 3276LL);
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_pts);
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_pts);
    sort_rPr(rPr);
}

std::string TextRun::color() const {
    if (!is_valid()) return {};
    pugi::xml_node c = to_node(m_handle).child("w:rPr").child("w:color");
    return c ? c.attribute("w:val").as_string() : "";
}

void TextRun::set_color(std::string_view hex_rgb) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    const std::string clean = sanitize_hex_color(hex_rgb, "auto");
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node col = ensure_child(rPr, "w:color");
    ensure_attr(col, "w:val").set_value(clean.c_str());
    col.remove_attribute("w:themeColor");
    col.remove_attribute("w:themeShade");
    col.remove_attribute("w:themeTint");
    sort_rPr(rPr);
}

std::string TextRun::font_family() const {
    if (!is_valid()) return {};
    pugi::xml_node f = to_node(m_handle).child("w:rPr").child("w:rFonts");
    if (!f) return "";
    std::string_view ff = f.attribute("w:ascii").as_string();
    if (ff.empty()) ff = f.attribute("w:hAnsi").as_string();
    if (ff.empty()) ff = f.attribute("w:cs").as_string();
    if (ff.empty()) ff = f.attribute("w:eastAsia").as_string();
    return std::string(ff);
}

void TextRun::set_font_family(std::string_view font_name) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node f = ensure_child(rPr, "w:rFonts");
    set_attr_utf8(f, "w:ascii", font_name);
    set_attr_utf8(f, "w:hAnsi", font_name);
    set_attr_utf8(f, "w:eastAsia", font_name);
    set_attr_utf8(f, "w:cs", font_name);
    sort_rPr(rPr);
}

std::string TextRun::highlight() const {
    if (!is_valid()) return {};
    pugi::xml_node h = to_node(m_handle).child("w:rPr").child("w:highlight");
    return h ? h.attribute("w:val").as_string() : "";
}

void TextRun::set_highlight(std::string_view highlight_name) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    if (highlight_name.empty() || highlight_name == "none" || !is_valid_highlight_color(highlight_name)) {
        rPr.remove_child("w:highlight");
    } else {
        ensure_attr(ensure_child(rPr, "w:highlight"), "w:val")
            .set_value(highlight_name.data(), highlight_name.size());
    }
    sort_rPr(rPr);
}

ThemeColor TextRun::theme_color() const noexcept {
    if (!is_valid()) return ThemeColor::None;
    pugi::xml_node c = to_node(m_handle).child("w:rPr").child("w:color");
    return c ? string_to_theme_color(c.attribute("w:themeColor").as_string()) : ThemeColor::None;
}

void TextRun::set_theme_color(ThemeColor color, std::string_view shade, std::string_view tint) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    if (color == ThemeColor::None) {
        if (pugi::xml_node col = rPr.child("w:color")) {
            col.remove_attribute("w:themeColor");
            col.remove_attribute("w:themeShade");
            col.remove_attribute("w:themeTint");
            if (col.attribute("w:val").as_string() == std::string_view("auto")) {
                rPr.remove_child(col);
            }
        }
        sort_rPr(rPr);
        return;
    }

    pugi::xml_node col = ensure_child(rPr, "w:color");
    ensure_attr(col, "w:val") = "auto";
    ensure_attr(col, "w:themeColor") = theme_color_to_string(color);
    if (!shade.empty()) {
        set_attr_utf8(col, "w:themeShade", clean_hex(shade));
    } else {
        col.remove_attribute("w:themeShade");
    }
    if (!tint.empty()) {
        set_attr_utf8(col, "w:themeTint", clean_hex(tint));
    } else {
        col.remove_attribute("w:themeTint");
    }
    sort_rPr(rPr);
}

std::string TextRun::background() const {
    if (!is_valid()) return {};
    pugi::xml_node shd = to_node(m_handle).child("w:rPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TextRun::set_background(std::string_view hex_rgb) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node shd = ensure_child(rPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    const std::string clean = sanitize_hex_color(hex_rgb, "auto");
    ensure_attr(shd, "w:fill").set_value(clean.c_str());
    sort_rPr(rPr);
}

std::string TextRun::language() const {
    if (!is_valid()) return {};
    pugi::xml_node lang = to_node(m_handle).child("w:rPr").child("w:lang");
    return lang ? lang.attribute("w:val").as_string() : "";
}

void TextRun::set_language(std::string_view bcp47_tag) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    const std::string_view tag = trim_ascii_whitespace(bcp47_tag);
    if (tag.empty()) {
        pugi::xml_node rPr = node.child("w:rPr");
        if (!rPr) return;
        rPr.remove_child("w:lang");
        if (!rPr.first_child()) {
            node.remove_child(rPr);
        } else {
            sort_rPr(rPr);
        }
        return;
    }
    if (!is_valid_language_tag(tag)) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidArgument,
                              "invalid BCP 47 language tag (allowed: ASCII letters, digits, hyphen; 1..64 chars)");
        }
        return;
    }
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node lang = ensure_child(rPr, "w:lang");
    set_attr_utf8(lang, "w:val", tag);
    set_attr_utf8(lang, "w:eastAsia", tag);
    set_attr_utf8(lang, "w:bidi", tag);
    sort_rPr(rPr);
}

void TextRun::add_break() {
    if (is_valid()) to_node(m_handle).append_child("w:br");
}

void TextRun::add_tab() {
    if (is_valid()) to_node(m_handle).append_child("w:tab");
}

bool TextRun::is_symbol() const noexcept {
    if (!is_valid()) return false;
    return static_cast<bool>(to_node(m_handle).child("w:sym"));
}

std::string TextRun::symbol_font() const {
    if (!is_valid()) return {};
    pugi::xml_node s = to_node(m_handle).child("w:sym");
    return s ? s.attribute("w:font").as_string() : "";
}

std::string TextRun::symbol_char() const {
    if (!is_valid()) return {};
    pugi::xml_node s = to_node(m_handle).child("w:sym");
    return s ? s.attribute("w:char").as_string() : "";
}

void TextRun::set_symbol(std::string_view font_name, std::string_view char_hex) {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    while (pugi::xml_node t = node.child("w:t")) node.remove_child(t);
    pugi::xml_node s = ensure_child(node, "w:sym");
    set_attr_utf8(s, "w:font", font_name);
    // w:char — ST_ShortHexNumber (1..4 hex digits): non-hex input characters
    // are dropped, the length is limited to four, and case is normalized to upper
    std::string ch;
    ch.reserve(4);
    for (const char c : clean_hex(char_hex)) {
        if (ch.size() >= 4) break;
        const auto uc = static_cast<unsigned char>(c);
        if (!std::isxdigit(uc)) continue;
        ch.push_back(static_cast<char>(std::toupper(uc)));
    }
    if (ch.empty()) ch = "0020"; // w:char is required by the schema; empty input yields a space
    ensure_attr(s, "w:char").set_value(ch.c_str());
}

namespace {

// Word marks decorative images with the adec:decorative extension inside wp:docPr/a:extLst
[[nodiscard]] bool docpr_has_decorative_extension(pugi::xml_node docPr) {
    if (!docPr) return false;
    bool decorative = false;
    for_each_descendant(docPr, [&](pugi::xml_node cur) -> bool {
        if (local_name(cur.name()) == "decorative") {
            const std::string_view val = cur.attribute("val").as_string();
            decorative = !(val == "0" || val == "false" || val == "off");
            if (decorative) return false;
        }
        return true;
    });
    return decorative;
}

} // namespace

bool TextRun::has_image() const noexcept {
    if (!is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);
    return static_cast<bool>(find_descendant(node, "a:blip")) ||
           static_cast<bool>(find_descendant(node, "v:imagedata"));
}

ImageInfo TextRun::image_info() const {
    ImageInfo info;
    if (!is_valid()) return info;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node blip = find_descendant(node, "a:blip");
    if (blip) {
        info.relationship_id = blip.attribute("r:embed").as_string();
        // Linked images reference the relationship through r:link instead of r:embed
        if (info.relationship_id.empty()) {
            info.relationship_id = blip.attribute("r:link").as_string();
        }
        if (info.relationship_id.empty()) return info;
        if (pugi::xml_node docPr = find_descendant(node, "wp:docPr")) {
            info.alt_text = docPr.attribute("descr").as_string();
            info.decorative = docpr_has_decorative_extension(docPr);
        }
        if (info.alt_text.empty()) {
            if (pugi::xml_node nv = find_descendant(node, "pic:cNvPr")) {
                info.alt_text = nv.attribute("descr").as_string();
            }
        }
        if (pugi::xml_node ext = find_descendant(node, "wp:extent")) {
            info.width_px = emu_to_px(ext.attribute("cx").as_llong(0));
            info.height_px = emu_to_px(ext.attribute("cy").as_llong(0));
        }
        if (pugi::xml_node anchor = find_descendant(node, "wp:anchor")) {
            info.floating = true;
            info.wrap = ImageWrapMode::Square;
            for (pugi::xml_node c : anchor.children()) {
                const std::string_view name = c.name();
                if (name == "wp:wrapSquare") { info.wrap = ImageWrapMode::Square; break; }
                if (name == "wp:wrapTight") { info.wrap = ImageWrapMode::Tight; break; }
                if (name == "wp:wrapThrough") { info.wrap = ImageWrapMode::Through; break; }
                if (name == "wp:wrapTopAndBottom") { info.wrap = ImageWrapMode::TopAndBottom; break; }
                if (name == "wp:wrapNone") {
                    info.wrap = anchor.attribute("behindDoc").as_int(0) != 0
                        ? ImageWrapMode::BehindText
                        : ImageWrapMode::InFrontOfText;
                    break;
                }
            }
        }
        return info;
    }
    // Legacy VML images: <v:shape style="width:..;height:.."><v:imagedata r:id="..."/></v:shape>
    pugi::xml_node imagedata = find_descendant(node, "v:imagedata");
    if (imagedata) {
        info.relationship_id = imagedata.attribute("r:id").as_string();
        if (info.relationship_id.empty()) info.relationship_id = imagedata.attribute("o:relid").as_string();
        if (info.relationship_id.empty()) return info;
        pugi::xml_node shape;
        for (pugi::xml_node cur = imagedata.parent(); cur && cur != node.parent(); cur = cur.parent()) {
            if (cur.attribute("style")) {
                shape = cur;
                break;
            }
        }
        if (shape) {
            info.alt_text = shape.attribute("alt").as_string();
            if (info.alt_text.empty()) info.alt_text = shape.attribute("o:title").as_string();
            const std::string_view style = shape.attribute("style").as_string();
            auto style_length_px = [&](std::string_view key) -> double {
                std::size_t pos = 0;
                while (pos < style.size()) {
                    std::size_t end = style.find(';', pos);
                    if (end == std::string_view::npos) end = style.size();
                    const std::string_view part = style.substr(pos, end - pos);
                    const std::size_t colon = part.find(':');
                    if (colon != std::string_view::npos) {
                        std::string_view k = part.substr(0, colon);
                        while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.remove_prefix(1);
                        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.remove_suffix(1);
                        if (k == key) {
                            std::string_view v = part.substr(colon + 1);
                            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
                            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
                            double factor = 1.0;
                            if (v.ends_with("pt")) v.remove_suffix(2);
                            else if (v.ends_with("in")) { v.remove_suffix(2); factor = 72.0; }
                            else if (v.ends_with("cm")) { v.remove_suffix(2); factor = 72.0 / 2.54; }
                            else if (v.ends_with("mm")) { v.remove_suffix(2); factor = 72.0 / 25.4; }
                            else if (v.ends_with("px")) { v.remove_suffix(2); factor = 0.75; }
                            const std::string buf(v);
                            char* end_ptr = nullptr;
                            const double number = std::strtod(buf.c_str(), &end_ptr);
                            if (end_ptr == buf.c_str() || !std::isfinite(number) || number < 0.0) return 0.0;
                            return number * factor * (96.0 / 72.0); // points -> pixels
                        }
                    }
                    pos = end + 1;
                }
                return 0.0;
            };
            info.width_px = style_length_px("width");
            info.height_px = style_length_px("height");
        }
    }
    return info;
}

namespace {

[[nodiscard]] bool is_vml_shape_tag(std::string_view name) noexcept {
    return name == "v:shape" || name == "v:rect" || name == "v:roundrect" ||
           name == "v:oval" || name == "v:line";
}

[[nodiscard]] bool is_watermark_vml_shape(pugi::xml_node node) noexcept {
    if (std::strcmp(node.name(), "v:shape") != 0) return false;
    return std::string_view(node.attribute("id").as_string()).starts_with("PowerPlusWatermark");
}

[[nodiscard]] pugi::xml_node find_vml_shape(pugi::xml_node root) {
    pugi::xml_node found;
    for_each_descendant(root, [&](pugi::xml_node cur) -> bool {
        if (is_vml_shape_tag(cur.name()) && !is_watermark_vml_shape(cur)) {
            found = cur;
            return false;
        }
        return true;
    });
    return found;
}

[[nodiscard]] std::string_view trim_ascii(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

[[nodiscard]] std::string_view vml_style_value(std::string_view style, std::string_view key) noexcept {
    std::size_t pos = 0;
    while (pos < style.size()) {
        std::size_t end = style.find(';', pos);
        if (end == std::string_view::npos) end = style.size();
        const std::string_view part = style.substr(pos, end - pos);
        const std::size_t colon = part.find(':');
        if (colon != std::string_view::npos && trim_ascii(part.substr(0, colon)) == key) {
            return trim_ascii(part.substr(colon + 1));
        }
        pos = end + 1;
    }
    return {};
}

[[nodiscard]] double parse_vml_length_pt(std::string_view value) noexcept {
    value = trim_ascii(value);
    if (value.empty()) return 0.0;
    double factor = 1.0;
    if (value.ends_with("pt")) value.remove_suffix(2);
    else if (value.ends_with("in")) { value.remove_suffix(2); factor = 72.0; }
    else if (value.ends_with("cm")) { value.remove_suffix(2); factor = 72.0 / 2.54; }
    else if (value.ends_with("mm")) { value.remove_suffix(2); factor = 72.0 / 25.4; }
    else if (value.ends_with("px")) { value.remove_suffix(2); factor = 0.75; }
    const std::string buf(value);
    char* end_ptr = nullptr;
    const double number = std::strtod(buf.c_str(), &end_ptr);
    if (end_ptr == buf.c_str() || !std::isfinite(number) || number < 0.0) return 0.0;
    return number * factor;
}

[[nodiscard]] std::string strip_hex_prefix(std::string_view value) {
    if (!value.empty() && value.front() == '#') value.remove_prefix(1);
    return std::string(value);
}

} // namespace

bool TextRun::has_shape() const noexcept {
    if (!is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);
    if (find_descendant(node, "wps:wsp")) return true;
    return static_cast<bool>(find_vml_shape(node));
}

ShapeInfo TextRun::shape_info() const {
    ShapeInfo s;
    if (!is_valid()) return s;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node wsp = find_descendant(node, "wps:wsp");
    const pugi::xml_node vml_shape = wsp ? pugi::xml_node{} : find_vml_shape(node);
    if (!wsp && !vml_shape) return s;
    if (!wsp) {
        const std::string_view name = vml_shape.name();
        if (name == "v:roundrect") s.type = ShapeType::RoundedRectangle;
        else if (name == "v:oval") s.type = ShapeType::Ellipse;
        else if (name == "v:line") s.type = ShapeType::Line;
        else s.type = ShapeType::Rectangle;

        const std::string_view style = vml_shape.attribute("style").as_string();
        s.width_pt = parse_vml_length_pt(vml_style_value(style, "width"));
        s.height_pt = parse_vml_length_pt(vml_style_value(style, "height"));

        const std::string fill = strip_hex_prefix(vml_shape.attribute("fillcolor").as_string());
        if (!fill.empty()) s.fill_color_hex = fill;
        const std::string stroke = strip_hex_prefix(vml_shape.attribute("strokecolor").as_string());
        if (!stroke.empty()) s.stroke_color_hex = stroke;
        const std::string_view stroke_weight = trim_ascii(vml_shape.attribute("strokeweight").as_string());
        if (!stroke_weight.empty()) s.stroke_weight_pt = parse_vml_length_pt(stroke_weight);
        s.alt_text = vml_shape.attribute("alt").as_string();
        if (s.alt_text.empty()) s.alt_text = vml_shape.attribute("o:title").as_string();

        if (pugi::xml_node txbx = vml_shape.child("v:textbox").child("w:txbxContent")) {
            for_each_descendant(txbx, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), "w:t") == 0) s.text += cur.child_value();
            });
        }
        return s;
    }

    if (pugi::xml_node ext = find_descendant(node, "wp:extent")) {
        s.width_pt = emu_to_pt(ext.attribute("cx").as_llong(0));
        s.height_pt = emu_to_pt(ext.attribute("cy").as_llong(0));
    }

    if (pugi::xml_node spPr = wsp.child("wps:spPr")) {
        if (pugi::xml_node prst = spPr.child("a:prstGeom")) {
            std::string_view geom = prst.attribute("prst").as_string();
            if (geom == "roundRect") s.type = ShapeType::RoundedRectangle;
            else if (geom == "ellipse") s.type = ShapeType::Ellipse;
            else if (geom == "line") s.type = ShapeType::Line;
            else s.type = ShapeType::Rectangle;
        }
        if (pugi::xml_node fill_clr = spPr.child("a:solidFill").child("a:srgbClr")) {
            s.fill_color_hex = fill_clr.attribute("val").as_string();
        }
        if (pugi::xml_node ln = spPr.child("a:ln")) {
            if (pugi::xml_attribute w_attr = ln.attribute("w")) {
                s.stroke_weight_pt = emu_to_pt(w_attr.as_llong(0));
            }
            if (pugi::xml_node stroke_clr = ln.child("a:solidFill").child("a:srgbClr")) {
                s.stroke_color_hex = stroke_clr.attribute("val").as_string();
            }
        }
    }

    if (pugi::xml_node txbx = wsp.child("wps:txbx").child("w:txbxContent")) {
        for (pugi::xml_node p : txbx.children("w:p")) {
            for (pugi::xml_node r : p.children("w:r")) {
                for (pugi::xml_node t : r.children("w:t")) {
                    s.text += t.child_value();
                }
            }
        }
    }
    return s;
}

bool TextRun::has_chart() const noexcept {
    if (!is_valid()) return false;
    return static_cast<bool>(find_descendant(to_node(m_handle), "c:chart"));
}

ChartInfo TextRun::chart_info() const {
    ChartInfo info;
    if (!is_valid()) return info;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node ch = find_descendant(node, "c:chart");
    if (!ch) return info;
    info.relationship_id = ch.attribute("r:id").as_string();
    if (pugi::xml_node docPr = find_descendant(node, "wp:docPr")) {
        info.alt_text = docPr.attribute("descr").as_string();
    }
    if (pugi::xml_node ext = find_descendant(node, "wp:extent")) {
        info.width_px = emu_to_px(ext.attribute("cx").as_llong(0));
        info.height_px = emu_to_px(ext.attribute("cy").as_llong(0));
    }
    return info;
}

} // namespace ooxpress