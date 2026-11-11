#include "docxlite/text_run.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

#include <cmath>
#include <cstring>

namespace docxlite {

using namespace detail;

std::string TextRun::text() const {
    std::string res;
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node c : node.children()) {
        std::string_view name = c.name();
        if (name == "w:t") {
            res += c.child_value();
        } else if (name == "w:br") {
            res += '\n';
        } else if (name == "w:tab") {
            res += '\t';
        }
    }
    return res;
}

void TextRun::set_text(std::string_view new_text) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    while (pugi::xml_node n = node.child("w:t")) node.remove_child(n);
    while (pugi::xml_node n = node.child("w:br")) node.remove_child(n);
    if (new_text.empty()) return;

    std::size_t start = 0;
    while (start <= new_text.size()) {
        std::size_t pos = new_text.find('\n', start);
        std::string_view part = (pos == std::string_view::npos)
            ? new_text.substr(start)
            : new_text.substr(start, pos - start);

        pugi::xml_node t = node.append_child("w:t");
        t.text().set(part.data(), part.size());
        if (needs_xml_space_preserve(part)) {
            ensure_attr(t, "xml:space") = "preserve";
        }
        if (pos != std::string_view::npos) {
            node.append_child("w:br");
            start = pos + 1;
        } else {
            break;
        }
    }
}

TextStyle TextRun::style() const noexcept {
    TextStyle s;
    pugi::xml_node rPr = to_node(m_handle).child("w:rPr");
    if (!rPr) return s;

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
        s.font_size_pt = sz.attribute("w:val").as_double() / 2.0;
    }
    if (pugi::xml_node col = rPr.child("w:color")) {
        s.color_hex = col.attribute("w:val").as_string();
        s.theme_color = string_to_theme_color(col.attribute("w:themeColor").as_string());
        s.theme_shade = col.attribute("w:themeShade").as_string();
        s.theme_tint = col.attribute("w:themeTint").as_string();
    }
    if (pugi::xml_node f = rPr.child("w:rFonts")) {
        s.font_family = f.attribute("w:ascii").as_string();
    }
    if (pugi::xml_node h = rPr.child("w:highlight")) {
        s.highlight_color = h.attribute("w:val").as_string();
    }
    if (pugi::xml_node shd = rPr.child("w:shd")) {
        s.background_hex = shd.attribute("w:fill").as_string();
    }
    return s;
}

// Оптимизация (пункт 4.2): пакетная запись стиля без создания пустых <w:rPr/>
// и с вызовом sort_rPr строго один раз вместо 12 повторных запусков
void TextRun::set_style(const TextStyle& s) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;

    // Быстрая проверка: если передан пустой TextStyle по умолчанию и в узле нет rPr, ничего не создаем
    const bool is_empty_style = !s.bold && !s.italic && !s.underline && !s.strikethrough &&
                                s.vert_align == VerticalAlign::Baseline && s.font_size_pt <= 0.0 &&
                                s.color_hex.empty() && s.theme_color == ThemeColor::None &&
                                s.font_family.empty() && s.highlight_color.empty() && s.background_hex.empty();

    pugi::xml_node rPr = node.child("w:rPr");
    if (is_empty_style) {
        return;
    }

    if (!rPr) {
        rPr = node.prepend_child("w:rPr");
    }

    if (s.bold) {
        ensure_child(rPr, "w:b");
        ensure_child(rPr, "w:bCs");
    } else {
        rPr.remove_child("w:b");
        rPr.remove_child("w:bCs");
    }

    if (s.italic) {
        ensure_child(rPr, "w:i");
        ensure_child(rPr, "w:iCs");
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
        ensure_child(rPr, "w:strike");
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
    }

    if (!s.color_hex.empty()) {
        auto clean = clean_hex(s.color_hex);
        ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(clean.data(), clean.size());
    }

    if (s.theme_color != ThemeColor::None) {
        pugi::xml_node col = ensure_child(rPr, "w:color");
        ensure_attr(col, "w:val") = "auto";
        ensure_attr(col, "w:themeColor") = theme_color_to_string(s.theme_color);
        if (!s.theme_shade.empty()) {
            auto sh = clean_hex(s.theme_shade);
            ensure_attr(col, "w:themeShade").set_value(sh.data(), sh.size());
        }
        if (!s.theme_tint.empty()) {
            auto ti = clean_hex(s.theme_tint);
            ensure_attr(col, "w:themeTint").set_value(ti.data(), ti.size());
        }
    }

    if (!s.font_family.empty()) {
        pugi::xml_node f = ensure_child(rPr, "w:rFonts");
        ensure_attr(f, "w:ascii").set_value(s.font_family.data(), s.font_family.size());
        ensure_attr(f, "w:hAnsi").set_value(s.font_family.data(), s.font_family.size());
        ensure_attr(f, "w:cs").set_value(s.font_family.data(), s.font_family.size());
    }

    if (!s.highlight_color.empty() && s.highlight_color != "none") {
        ensure_attr(ensure_child(rPr, "w:highlight"), "w:val")
            .set_value(s.highlight_color.data(), s.highlight_color.size());
    } else {
        rPr.remove_child("w:highlight");
    }

    if (!s.background_hex.empty()) {
        pugi::xml_node shd = ensure_child(rPr, "w:shd");
        ensure_attr(shd, "w:val") = "clear";
        ensure_attr(shd, "w:color") = "auto";
        auto clean = clean_hex(s.background_hex);
        ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
    }

    sort_rPr(rPr);
}

bool TextRun::is_bold() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:b"));
}

void TextRun::set_bold(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    if (enable) {
        ensure_child(rPr, "w:b");
        ensure_child(rPr, "w:bCs");
    } else {
        rPr.remove_child("w:b");
        rPr.remove_child("w:bCs");
    }
    sort_rPr(rPr);
}

bool TextRun::is_italic() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:i"));
}

void TextRun::set_italic(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    if (enable) {
        ensure_child(rPr, "w:i");
        ensure_child(rPr, "w:iCs");
    } else {
        rPr.remove_child("w:i");
        rPr.remove_child("w:iCs");
    }
    sort_rPr(rPr);
}

bool TextRun::is_underline() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:u"));
}

void TextRun::set_underline(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    if (enable) ensure_attr(ensure_child(rPr, "w:u"), "w:val") = "single";
    else rPr.remove_child("w:u");
    sort_rPr(rPr);
}

bool TextRun::is_strikethrough() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:rPr").child("w:strike"));
}

void TextRun::set_strikethrough(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    if (enable) ensure_child(rPr, "w:strike");
    else rPr.remove_child("w:strike");
    sort_rPr(rPr);
}

VerticalAlign TextRun::vertical_align() const noexcept {
    pugi::xml_node va = to_node(m_handle).child("w:rPr").child("w:vertAlign");
    if (!va) return VerticalAlign::Baseline;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "superscript") return VerticalAlign::Superscript;
    if (val == "subscript") return VerticalAlign::Subscript;
    return VerticalAlign::Baseline;
}

void TextRun::set_vertical_align(VerticalAlign align) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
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
    pugi::xml_node sz = to_node(m_handle).child("w:rPr").child("w:sz");
    return sz ? (sz.attribute("w:val").as_double() / 2.0) : 0.0;
}

void TextRun::set_font_size(double size_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    const long long half_pts = safe_scale_round(size_pt, 2.0, 1LL, 3276LL);
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_pts);
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_pts);
    sort_rPr(rPr);
}

std::string TextRun::color() const {
    pugi::xml_node c = to_node(m_handle).child("w:rPr").child("w:color");
    return c ? c.attribute("w:val").as_string() : "";
}

void TextRun::set_color(std::string_view hex_rgb) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    hex_rgb = clean_hex(hex_rgb);
    pugi::xml_node rPr = ensure_rPr(node);
    ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(hex_rgb.data(), hex_rgb.size());
    sort_rPr(rPr);
}

std::string TextRun::font_family() const {
    pugi::xml_node f = to_node(m_handle).child("w:rPr").child("w:rFonts");
    return f ? f.attribute("w:ascii").as_string() : "";
}

void TextRun::set_font_family(std::string_view font_name) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node f = ensure_child(rPr, "w:rFonts");
    ensure_attr(f, "w:ascii").set_value(font_name.data(), font_name.size());
    ensure_attr(f, "w:hAnsi").set_value(font_name.data(), font_name.size());
    ensure_attr(f, "w:cs").set_value(font_name.data(), font_name.size());
    sort_rPr(rPr);
}

std::string TextRun::highlight() const {
    pugi::xml_node h = to_node(m_handle).child("w:rPr").child("w:highlight");
    return h ? h.attribute("w:val").as_string() : "";
}

void TextRun::set_highlight(std::string_view highlight_name) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    if (highlight_name.empty() || highlight_name == "none") {
        rPr.remove_child("w:highlight");
    } else {
        ensure_attr(ensure_child(rPr, "w:highlight"), "w:val")
            .set_value(highlight_name.data(), highlight_name.size());
    }
    sort_rPr(rPr);
}

ThemeColor TextRun::theme_color() const noexcept {
    pugi::xml_node c = to_node(m_handle).child("w:rPr").child("w:color");
    return c ? string_to_theme_color(c.attribute("w:themeColor").as_string()) : ThemeColor::None;
}

void TextRun::set_theme_color(ThemeColor color, std::string_view shade, std::string_view tint) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node col = ensure_child(rPr, "w:color");
    ensure_attr(col, "w:val") = "auto";
    ensure_attr(col, "w:themeColor") = theme_color_to_string(color);
    if (!shade.empty()) {
        auto s = clean_hex(shade);
        ensure_attr(col, "w:themeShade").set_value(s.data(), s.size());
    }
    if (!tint.empty()) {
        auto t = clean_hex(tint);
        ensure_attr(col, "w:themeTint").set_value(t.data(), t.size());
    }
    sort_rPr(rPr);
}

std::string TextRun::background() const {
    pugi::xml_node shd = to_node(m_handle).child("w:rPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TextRun::set_background(std::string_view hex_rgb) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node rPr = ensure_rPr(node);
    pugi::xml_node shd = ensure_child(rPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    auto clean = clean_hex(hex_rgb);
    ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
    sort_rPr(rPr);
}

void TextRun::add_break() {
    if (pugi::xml_node node = to_node(m_handle)) node.append_child("w:br");
}

void TextRun::add_tab() {
    if (pugi::xml_node node = to_node(m_handle)) node.append_child("w:tab");
}

bool TextRun::is_symbol() const noexcept {
    return static_cast<bool>(to_node(m_handle).child("w:sym"));
}

std::string TextRun::symbol_font() const noexcept {
    pugi::xml_node s = to_node(m_handle).child("w:sym");
    return s ? s.attribute("w:font").as_string() : "";
}

std::string TextRun::symbol_char() const noexcept {
    pugi::xml_node s = to_node(m_handle).child("w:sym");
    return s ? s.attribute("w:char").as_string() : "";
}

void TextRun::set_symbol(std::string_view font_name, std::string_view char_hex) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    while (pugi::xml_node t = node.child("w:t")) node.remove_child(t);
    pugi::xml_node s = ensure_child(node, "w:sym");
    ensure_attr(s, "w:font").set_value(font_name.data(), font_name.size());
    auto ch = clean_hex(char_hex);
    ensure_attr(s, "w:char").set_value(ch.data(), ch.size());
}

bool TextRun::has_image() const noexcept {
    return static_cast<bool>(to_node(m_handle).select_node(".//a:blip"));
}

ImageInfo TextRun::image_info() const noexcept {
    ImageInfo info;
    pugi::xml_node node = to_node(m_handle);
    pugi::xpath_node blip = node.select_node(".//a:blip");
    if (!blip) return info;
    info.relationship_id = blip.node().attribute("r:embed").as_string();
    pugi::xpath_node ext = node.select_node(".//wp:extent");
    if (ext) {
        info.width_px = emu_to_px(ext.node().attribute("cx").as_llong(0));
        info.height_px = emu_to_px(ext.node().attribute("cy").as_llong(0));
    }
    return info;
}

bool TextRun::has_shape() const noexcept {
    return static_cast<bool>(to_node(m_handle).select_node(".//wps:wsp"));
}

ShapeInfo TextRun::shape_info() const noexcept {
    ShapeInfo s;
    pugi::xml_node node = to_node(m_handle);
    pugi::xpath_node wsp = node.select_node(".//wps:wsp");
    if (!wsp) return s;
    pugi::xpath_node ext = node.select_node(".//wp:extent");
    if (ext) {
        s.width_pt = emu_to_pt(ext.node().attribute("cx").as_llong(0));
        s.height_pt = emu_to_pt(ext.node().attribute("cy").as_llong(0));
    }
    return s;
}

bool TextRun::has_chart() const noexcept {
    return static_cast<bool>(to_node(m_handle).select_node(".//c:chart"));
}

ChartInfo TextRun::chart_info() const noexcept {
    ChartInfo info;
    pugi::xml_node node = to_node(m_handle);
    pugi::xpath_node ch = node.select_node(".//c:chart");
    if (!ch) return info;
    info.relationship_id = ch.node().attribute("r:id").as_string();
    pugi::xpath_node ext = node.select_node(".//wp:extent");
    if (ext) {
        info.width_px = emu_to_px(ext.node().attribute("cx").as_llong(0));
        info.height_px = emu_to_px(ext.node().attribute("cy").as_llong(0));
    }
    return info;
}

} // namespace docxlite