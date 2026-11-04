#include "DocxLite.hpp"
#include "miniz.h"
#include <stdexcept>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <cstring>
#include <cstdio>

namespace docxlite {

namespace {

// Безопасный уровень сжатия для miniz. Использование -1 вызывает баги с флагами ZIP.
constexpr mz_uint kZipCompression = 6;

struct MzFreeDeleter {
    void operator()(void* ptr) const {
        if (ptr) mz_free(ptr);
    }
};
using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

class ZipReaderGuard {
    mz_zip_archive archive_{0};
    bool initialized_ = false;
public:
    ZipReaderGuard() = default;
    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;
    ~ZipReaderGuard() { if (initialized_) mz_zip_reader_end(&archive_); }
    mz_zip_archive* ptr() { return &archive_; }
    void mark_initialized() { initialized_ = true; }
    bool is_initialized() const { return initialized_; }
};

class ZipWriterGuard {
    mz_zip_archive archive_{0};
    bool initialized_ = false;
public:
    ZipWriterGuard() = default;
    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;
    ~ZipWriterGuard() { if (initialized_) mz_zip_writer_end(&archive_); }
    mz_zip_archive* ptr() { return &archive_; }
    void mark_initialized() { initialized_ = true; }
    bool finalize() {
        if (!initialized_) return false;
        bool res = mz_zip_writer_finalize_archive(&archive_);
        mz_zip_writer_end(&archive_);
        initialized_ = false;
        return res;
    }
};

pugi::xml_node ensure_child(pugi::xml_node parent, const char* name) {
    pugi::xml_node child = parent.child(name);
    if (!child) child = parent.append_child(name);
    return child;
}

pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* name) {
    pugi::xml_attribute attr = node.attribute(name);
    if (!attr) attr = node.append_attribute(name);
    return attr;
}

pugi::xml_node ensure_rPr(pugi::xml_node r) {
    pugi::xml_node rPr = r.child("w:rPr");
    if (!rPr) rPr = r.insert_child_before("w:rPr", r.first_child());
    return rPr;
}

pugi::xml_node ensure_pPr(pugi::xml_node p) {
    pugi::xml_node pPr = p.child("w:pPr");
    if (!pPr) pPr = p.insert_child_before("w:pPr", p.first_child());
    return pPr;
}

bool check_openxml_toggle(pugi::xml_node rPr, const char* tag_name) noexcept {
    pugi::xml_node prop = rPr.child(tag_name);
    if (!prop) return false;
    pugi::xml_attribute val = prop.attribute("w:val");
    if (!val) return true;
    std::string_view v = val.value();
    return v != "0" && v != "false" && v != "off" && v != "none";
}

void set_openxml_toggle(pugi::xml_node rPr, const char* tag_name, bool enable) {
    if (enable) {
        ensure_child(rPr, tag_name);
    } else {
        rPr.remove_child(tag_name);
    }
}

const char* border_style_to_string(BorderStyle style) {
    switch (style) {
        case BorderStyle::Single: return "single";
        case BorderStyle::Double: return "double";
        case BorderStyle::Dotted: return "dotted";
        case BorderStyle::Dashed: return "dashed";
        case BorderStyle::Thick:  return "thick";
        case BorderStyle::Wave:   return "wave";
        default: return "none";
    }
}

std::string_view symbol_to_utf8(Symbol sym) noexcept {
    switch (sym) {
        case Symbol::Degree: return "°";
        case Symbol::PlusMinus: return "±";
        case Symbol::Micro: return "µ";
        case Symbol::Multiplication: return "×";
        case Symbol::Division: return "÷";
        case Symbol::Infinity: return "∞";
        case Symbol::SquareRoot: return "√";
        case Symbol::AlmostEqual: return "≈";
        case Symbol::NotEqual: return "≠";
        case Symbol::LessOrEqual: return "≤";
        case Symbol::GreaterOrEqual: return "≥";
        case Symbol::ArrowRight: return "→";
        case Symbol::ArrowLeft: return "←";
        case Symbol::ArrowUpDown: return "↕";
        case Symbol::Checkmark: return "✓";
        case Symbol::BallotBoxCheck: return "☑";
        case Symbol::BallotBoxCross: return "☒";
        case Symbol::Copyright: return "©";
        case Symbol::Registered: return "®";
        case Symbol::Trademark: return "™";
        case Symbol::Euro: return "€";
        case Symbol::Pound: return "£";
        case Symbol::Yen: return "¥";
        case Symbol::Ruble: return "₽";
        case Symbol::EmDash: return "—";
        case Symbol::EnDash: return "–";
        case Symbol::NonBreakingSpace: return "\xC2\xA0";
        case Symbol::Pilcrow: return "¶";
        case Symbol::Section: return "§";
        case Symbol::Bullet: return "•";
        case Symbol::GreekAlpha: return "α";
        case Symbol::GreekBeta: return "β";
        case Symbol::GreekPi: return "π";
        case Symbol::GreekDelta: return "Δ";
        case Symbol::GreekSigma: return "Σ";
        case Symbol::GreekOmega: return "Ω";
        default: return "";
    }
}

// Строгая сортировка секции для корректного чтения в Word
void sort_sect_pr(pugi::xml_node sectPr) {
    if (!sectPr) return;
    const char* order[] = {
        "w:headerReference", "w:footerReference", "w:footnotePr", "w:endnotePr",
        "w:type", "w:pgSz", "w:pgMar", "w:paperSrc", "w:pgBorders", "w:lnNumType",
        "w:pgNumType", "w:cols", "w:formProt", "w:vAlign", "w:noEndnote",
        "w:titlePg", "w:textDirection", "w:bidi", "w:rtlGutter", "w:docGrid",
        "w:printerSettings", "w:sectPrChange"
    };
    pugi::xml_node current = sectPr.first_child();
    for (const char* name : order) {
        std::vector<pugi::xml_node> to_move;
        for (pugi::xml_node child : sectPr.children(name)) to_move.push_back(child);
        for (pugi::xml_node child : to_move) {
            if (current != child) {
                sectPr.insert_move_before(child, current);
            } else {
                current = current.next_sibling();
            }
        }
    }
}

void sort_pg_borders(pugi::xml_node pgBorders) {
    if (!pgBorders) return;
    const char* order[] = {"w:top", "w:left", "w:bottom", "w:right"};
    pugi::xml_node current = pgBorders.first_child();
    for (const char* name : order) {
        pugi::xml_node child = pgBorders.child(name);
        if (child) {
            if (current != child) {
                pgBorders.insert_move_before(child, current);
            } else {
                current = current.next_sibling();
            }
        }
    }
}

void sort_p_borders(pugi::xml_node pBdr) {
    if (!pBdr) return;
    const char* order[] = {"w:top", "w:left", "w:bottom", "w:right", "w:between", "w:bar"};
    pugi::xml_node current = pBdr.first_child();
    for (const char* name : order) {
        pugi::xml_node child = pBdr.child(name);
        if (child) {
            if (current != child) {
                pBdr.insert_move_before(child, current);
            } else {
                current = current.next_sibling();
            }
        }
    }
}

struct XmlWriterAdapter : pugi::xml_writer {
    std::vector<char> buffer;
    void write(const void* data, size_t size) override {
        const char* bytes = static_cast<const char*>(data);
        buffer.insert(buffer.end(), bytes, bytes + size);
    }
};

} // namespace


// ============================================================================
// TextRun Implementation
// ============================================================================

std::string_view TextRun::text() const noexcept {
    pugi::xml_node t = m_node.child("w:t");
    return t ? t.child_value() : "";
}

void TextRun::set_text(std::string_view new_text) {
    pugi::xml_node t = ensure_child(m_node, "w:t");
    t.text().set(new_text.data());
    if (!new_text.empty() && (new_text.front() == ' ' || new_text.back() == ' ')) {
        ensure_attr(t, "xml:space") = "preserve";
    }
}

TextStyle TextRun::style() const noexcept {
    TextStyle s;
    s.bold = is_bold();
    s.italic = is_italic();
    s.underline = is_underline();
    s.strikethrough = is_strikethrough();
    s.font_size_pt = font_size();
    s.color_hex = color();
    s.font_family = font_family();
    s.highlight_color = highlight();
    s.vert_align = vertical_align();
    s.background_hex = background();
    return s;
}

void TextRun::set_style(const TextStyle& s) {
    set_bold(s.bold);
    set_italic(s.italic);
    set_underline(s.underline);
    set_strikethrough(s.strikethrough);
    if (s.font_size_pt > 0.0) set_font_size(s.font_size_pt);
    if (!s.color_hex.empty()) set_color(s.color_hex);
    if (!s.font_family.empty()) set_font_family(s.font_family);
    if (!s.highlight_color.empty()) set_highlight(s.highlight_color);
    set_vertical_align(s.vert_align);
    if (!s.background_hex.empty()) set_background(s.background_hex);
    if (s.theme_color != ThemeColor::None) set_theme_color(s.theme_color, s.theme_shade, s.theme_tint);
}

bool TextRun::is_bold() const noexcept { return check_openxml_toggle(m_node.child("w:rPr"), "w:b"); }
void TextRun::set_bold(bool enable) { set_openxml_toggle(ensure_rPr(m_node), "w:b", enable); }

bool TextRun::is_italic() const noexcept { return check_openxml_toggle(m_node.child("w:rPr"), "w:i"); }
void TextRun::set_italic(bool enable) { set_openxml_toggle(ensure_rPr(m_node), "w:i", enable); }

bool TextRun::is_underline() const noexcept { return check_openxml_toggle(m_node.child("w:rPr"), "w:u"); }
void TextRun::set_underline(bool enable) {
    if (enable) ensure_attr(ensure_child(ensure_rPr(m_node), "w:u"), "w:val") = "single";
    else ensure_rPr(m_node).remove_child("w:u");
}

bool TextRun::is_strikethrough() const noexcept { return check_openxml_toggle(m_node.child("w:rPr"), "w:strike"); }
void TextRun::set_strikethrough(bool enable) { set_openxml_toggle(ensure_rPr(m_node), "w:strike", enable); }

VerticalAlign TextRun::vertical_align() const noexcept {
    pugi::xml_node va = m_node.child("w:rPr").child("w:vertAlign");
    if (!va) return VerticalAlign::Baseline;
    std::string_view val = va.attribute("w:val").value();
    if (val == "superscript") return VerticalAlign::Superscript;
    if (val == "subscript") return VerticalAlign::Subscript;
    return VerticalAlign::Baseline;
}

void TextRun::set_vertical_align(VerticalAlign align) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (align == VerticalAlign::Baseline) {
        rPr.remove_child("w:vertAlign");
    } else {
        ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = (align == VerticalAlign::Superscript) ? "superscript" : "subscript";
    }
}

double TextRun::font_size() const noexcept {
    pugi::xml_node sz = m_node.child("w:rPr").child("w:sz");
    return sz ? sz.attribute("w:val").as_double(0.0) / 2.0 : 0.0;
}

void TextRun::set_font_size(double size_pt) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (size_pt <= 0.0) {
        rPr.remove_child("w:sz");
        rPr.remove_child("w:szCs");
        return;
    }
    int half_points = static_cast<int>(std::lround(size_pt * 2.0));
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_points);
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_points);
}

std::string_view TextRun::color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return c ? c.attribute("w:val").value() : "";
}

void TextRun::set_color(std::string_view hex_rgb) {
    std::string color{hex_rgb};
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    ensure_attr(ensure_child(ensure_rPr(m_node), "w:color"), "w:val") = color.empty() ? "auto" : color.c_str();
}

std::string_view TextRun::font_family() const noexcept {
    pugi::xml_node f = m_node.child("w:rPr").child("w:rFonts");
    return f ? f.attribute("w:ascii").value() : "";
}

void TextRun::set_font_family(std::string_view font_name) {
    pugi::xml_node f = ensure_child(ensure_rPr(m_node), "w:rFonts");
    ensure_attr(f, "w:ascii") = font_name.data();
    ensure_attr(f, "w:hAnsi") = font_name.data();
    ensure_attr(f, "w:cs") = font_name.data();
}

std::string_view TextRun::highlight() const noexcept {
    pugi::xml_node h = m_node.child("w:rPr").child("w:highlight");
    return h ? h.attribute("w:val").value() : "";
}

void TextRun::set_highlight(std::string_view highlight_name) {
    ensure_attr(ensure_child(ensure_rPr(m_node), "w:highlight"), "w:val") = highlight_name.data();
}

ThemeColor TextRun::theme_color() const noexcept { return ThemeColor::None; }
void TextRun::set_theme_color(ThemeColor color, std::string_view shade, std::string_view tint) {
    pugi::xml_node c = ensure_child(ensure_rPr(m_node), "w:color");
    const char* t = "none";
    switch(color) {
        case ThemeColor::Accent1: t = "accent1"; break;
        case ThemeColor::Accent2: t = "accent2"; break;
        case ThemeColor::Accent3: t = "accent3"; break;
        case ThemeColor::Accent4: t = "accent4"; break;
        case ThemeColor::Accent5: t = "accent5"; break;
        case ThemeColor::Accent6: t = "accent6"; break;
        case ThemeColor::Dark1: t = "dark1"; break;
        case ThemeColor::Light1: t = "light1"; break;
        default: break;
    }
    ensure_attr(c, "w:themeColor") = t;
    if (!shade.empty()) ensure_attr(c, "w:themeShade") = shade.data();
    if (!tint.empty()) ensure_attr(c, "w:themeTint") = tint.data();
}

std::string_view TextRun::background() const noexcept {
    pugi::xml_node shd = m_node.child("w:rPr").child("w:shd");
    return shd ? shd.attribute("w:fill").value() : "";
}

void TextRun::set_background(std::string_view hex_rgb) {
    std::string color{hex_rgb};
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    pugi::xml_node shd = ensure_child(ensure_rPr(m_node), "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    ensure_attr(shd, "w:fill") = color.empty() ? "auto" : color.c_str();
}

void TextRun::add_break() { m_node.append_child("w:br"); }
void TextRun::add_tab() { m_node.append_child("w:tab"); }

bool TextRun::is_symbol() const noexcept { return m_node.child("w:sym") != nullptr; }
std::string TextRun::symbol_font() const noexcept { return m_node.child("w:sym").attribute("w:font").value(); }
std::string TextRun::symbol_char() const noexcept { return m_node.child("w:sym").attribute("w:char").value(); }
void TextRun::set_symbol(std::string_view font_name, std::string_view char_hex) {
    pugi::xml_node sym = ensure_child(m_node, "w:sym");
    ensure_attr(sym, "w:font") = font_name.data();
    ensure_attr(sym, "w:char") = char_hex.data();
}

bool TextRun::has_image() const noexcept {
    return m_node.select_node(".//pic:pic") != nullptr;
}

ImageInfo TextRun::image_info() const noexcept {
    ImageInfo info;
    if (pugi::xml_node blip = m_node.select_node(".//a:blip").node()) {
        info.relationship_id = blip.attribute("r:embed").value();
    }
    if (pugi::xml_node ext = m_node.select_node(".//wp:extent").node()) {
        info.width_px = ext.attribute("cx").as_double(0.0) / 9525.0;
        info.height_px = ext.attribute("cy").as_double(0.0) / 9525.0;
    }
    return info;
}

bool TextRun::has_shape() const noexcept {
    return m_node.select_node(".//wps:wsp") != nullptr;
}

ShapeInfo TextRun::shape_info() const noexcept {
    ShapeInfo info;
    if (pugi::xml_node ext = m_node.select_node(".//a:ext").node()) {
        info.width_pt = ext.attribute("cx").as_double(0.0) / 12700.0;
        info.height_pt = ext.attribute("cy").as_double(0.0) / 12700.0;
    }
    return info;
}

bool TextRun::has_chart() const noexcept {
    return m_node.select_node(".//c:chart") != nullptr;
}

ChartInfo TextRun::chart_info() const noexcept {
    ChartInfo info;
    if (pugi::xml_node c = m_node.select_node(".//c:chart").node()) {
        info.relationship_id = c.attribute("r:id").value();
    }
    if (pugi::xml_node ext = m_node.select_node(".//wp:extent").node()) {
        info.width_px = ext.attribute("cx").as_double(0.0) / 9525.0;
        info.height_px = ext.attribute("cy").as_double(0.0) / 9525.0;
    }
    return info;
}

// ============================================================================
// TextBox Implementation
// ============================================================================

std::string TextBox::text() const {
    std::string res;
    for (auto p : paragraphs()) {
        res += p.text() + "\n";
    }
    return res;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_content_node.children("w:p")) {
        res.emplace_back(p);
    }
    return res;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    Paragraph p(m_content_node.append_child("w:p"));
    if (!text.empty()) p.add_run(text, style);
    return p;
}

std::vector<Table> TextBox::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_content_node.children("w:tbl")) {
        res.emplace_back(tbl);
    }
    return res;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    Table t(m_content_node.append_child("w:tbl"));
    for (size_t r = 0; r < rows; ++r) t.add_row();
    return t;
}

// ============================================================================
// Equation Implementation
// ============================================================================

Equation& Equation::add_text(std::string_view text) {
    pugi::xml_node r = m_node.append_child("m:r");
    ensure_child(r, "m:t").text().set(text.data());
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    pugi::xml_node f = m_node.append_child("m:f");
    f.append_child("m:fPr").append_child("m:ctrlPr");
    ensure_child(f.append_child("m:num").append_child("m:r"), "m:t").text().set(num.data());
    ensure_child(f.append_child("m:den").append_child("m:r"), "m:t").text().set(den.data());
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    pugi::xml_node rad = m_node.append_child("m:rad");
    rad.append_child("m:radPr").append_child("m:degHide").append_attribute("m:val") = degree.empty() ? "1" : "0";
    ensure_child(rad.append_child("m:deg").append_child("m:r"), "m:t").text().set(degree.data());
    ensure_child(rad.append_child("m:e").append_child("m:r"), "m:t").text().set(base.data());
    return *this;
}

Equation& Equation::add_superscript(std::string_view base, std::string_view exp) {
    pugi::xml_node s = m_node.append_child("m:sSup");
    ensure_child(s.append_child("m:e").append_child("m:r"), "m:t").text().set(base.data());
    ensure_child(s.append_child("m:sup").append_child("m:r"), "m:t").text().set(exp.data());
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view sub) {
    pugi::xml_node s = m_node.append_child("m:sSub");
    ensure_child(s.append_child("m:e").append_child("m:r"), "m:t").text().set(base.data());
    ensure_child(s.append_child("m:sub").append_child("m:r"), "m:t").text().set(sub.data());
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view sub, std::string_view exp) {
    pugi::xml_node s = m_node.append_child("m:sSubSup");
    ensure_child(s.append_child("m:e").append_child("m:r"), "m:t").text().set(base.data());
    ensure_child(s.append_child("m:sub").append_child("m:r"), "m:t").text().set(sub.data());
    ensure_child(s.append_child("m:sup").append_child("m:r"), "m:t").text().set(exp.data());
    return *this;
}

Equation& Equation::add_parentheses(std::string_view exp) {
    pugi::xml_node d = m_node.append_child("m:d");
    pugi::xml_node pr = d.append_child("m:dPr");
    ensure_attr(pr.append_child("m:begChr"), "m:val") = "(";
    ensure_attr(pr.append_child("m:endChr"), "m:val") = ")";
    ensure_child(d.append_child("m:e").append_child("m:r"), "m:t").text().set(exp.data());
    return *this;
}

Equation& Equation::add_integral(std::string_view lower, std::string_view upper, std::string_view integrand) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    pugi::xml_node pr = nary.append_child("m:naryPr");
    ensure_attr(pr.append_child("m:chr"), "m:val") = "∫";
    ensure_attr(pr.append_child("m:limLoc"), "m:val") = "undOvr";
    ensure_child(nary.append_child("m:sub").append_child("m:r"), "m:t").text().set(lower.data());
    ensure_child(nary.append_child("m:sup").append_child("m:r"), "m:t").text().set(upper.data());
    ensure_child(nary.append_child("m:e").append_child("m:r"), "m:t").text().set(integrand.data());
    return *this;
}

Equation& Equation::add_summation(std::string_view lower, std::string_view upper, std::string_view term) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    pugi::xml_node pr = nary.append_child("m:naryPr");
    ensure_attr(pr.append_child("m:chr"), "m:val") = "∑";
    ensure_attr(pr.append_child("m:limLoc"), "m:val") = "undOvr";
    ensure_child(nary.append_child("m:sub").append_child("m:r"), "m:t").text().set(lower.data());
    ensure_child(nary.append_child("m:sup").append_child("m:r"), "m:t").text().set(upper.data());
    ensure_child(nary.append_child("m:e").append_child("m:r"), "m:t").text().set(term.data());
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    pugi::xml_node m = m_node.append_child("m:m");
    m.append_child("m:mPr").append_child("m:baseJc").append_attribute("m:val") = "center";
    for (size_t r = 0; r < rows; ++r) {
        pugi::xml_node mr = m.append_child("m:mr");
        for (size_t c = 0; c < cols; ++c) {
            size_t idx = r * cols + c;
            std::string val = (idx < cells.size()) ? cells[idx] : "";
            ensure_child(mr.append_child("m:e").append_child("m:r"), "m:t").text().set(val.c_str());
        }
    }
    return *this;
}

std::string Equation::to_text() const {
    std::string res;
    for (pugi::xpath_node t : m_node.select_nodes(".//m:t")) {
        res += t.node().child_value();
    }
    return res;
}

std::string Equation::raw_xml() const {
    XmlWriterAdapter w;
    m_node.print(w, "", pugi::format_raw);
    return std::string(w.buffer.begin(), w.buffer.end());
}

// ============================================================================
// Paragraph Implementation
// ============================================================================

std::string Paragraph::text() const {
    std::string result;
    result.reserve(128);
    for (pugi::xml_node r : m_node.children("w:r")) {
        for (pugi::xml_node child : r.children()) {
            if (std::strcmp(child.name(), "w:t") == 0) result += child.child_value();
            else if (std::strcmp(child.name(), "w:br") == 0) result += "\n";
            else if (std::strcmp(child.name(), "w:tab") == 0) result += "\t";
        }
    }
    return result;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> res;
    for (pugi::xml_node r : m_node.children("w:r")) res.emplace_back(r);
    return res;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    TextRun run(m_node.append_child("w:r"));
    run.set_style(style);
    if (!text.empty()) run.set_text(text);
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    if (run.raw_node().parent() == m_node) {
        m_node.remove_child(run.raw_node());
        return true;
    }
    return false;
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    while (m_node.child("w:r")) m_node.remove_child("w:r");
    add_run(text, style);
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = m_node.child("w:pPr").child("w:jc");
    if (!jc) return Alignment::Left;
    std::string_view val = jc.attribute("w:val").value();
    if (val == "center") return Alignment::Center;
    if (val == "right") return Alignment::Right;
    if (val == "both") return Alignment::Justify;
    return Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (align == Alignment::Left) {
        pPr.remove_child("w:jc");
    } else {
        const char* val = "left";
        if (align == Alignment::Center) val = "center";
        else if (align == Alignment::Right) val = "right";
        else if (align == Alignment::Justify) val = "both";
        ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = val;
    }
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node pStyle = m_node.child("w:pPr").child("w:pStyle");
    if (!pStyle) return 0;
    std::string_view val = pStyle.attribute("w:val").value();
    if (val.starts_with("Heading")) return val.back() - '0';
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (level <= 0) {
        pPr.remove_child("w:pStyle");
    } else {
        std::string style = "Heading" + std::to_string(level);
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val") = style.c_str();
    }
}

void Paragraph::set_list(ListType type, int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (type == ListType::None) {
        pPr.remove_child("w:numPr");
    } else {
        pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
        ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(level);
        ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value(type == ListType::Bulleted ? 1 : 2);
    }
}

ListType Paragraph::list_type() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    if (!numPr) return ListType::None;
    int numId = numPr.child("w:numId").attribute("w:val").as_int(0);
    return numId == 1 ? ListType::Bulleted : (numId == 2 ? ListType::Numbered : ListType::None);
}

int Paragraph::list_level() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:ilvl").attribute("w:val").as_int(0) : 0;
}

TextRun Paragraph::add_shape(const ShapeInfo& info) {
    TextRun run = add_run();
    pugi::xml_node drawing = run.raw_node().append_child("w:drawing");
    pugi::xml_node wp_inline = drawing.append_child("wp:inline");

    int cx = static_cast<int>(std::lround(info.width_pt * 12700.0));
    int cy = static_cast<int>(std::lround(info.height_pt * 12700.0));

    ensure_attr(wp_inline, "distT").set_value(0);
    ensure_attr(wp_inline, "distB").set_value(0);
    ensure_attr(wp_inline, "distL").set_value(0);
    ensure_attr(wp_inline, "distR").set_value(0);

    ensure_attr(ensure_child(wp_inline, "wp:extent"), "cx").set_value(cx);
    ensure_attr(ensure_child(wp_inline, "wp:extent"), "cy").set_value(cy);

    pugi::xml_node effect = wp_inline.append_child("wp:effectExtent");
    ensure_attr(effect, "l").set_value(0);
    ensure_attr(effect, "t").set_value(0);
    ensure_attr(effect, "r").set_value(0);
    ensure_attr(effect, "b").set_value(0);

    pugi::xml_node docPr = ensure_child(wp_inline, "wp:docPr");
    ensure_attr(docPr, "id") = "200";
    ensure_attr(docPr, "name") = "Shape";
    ensure_child(wp_inline, "wp:cNvGraphicFramePr");

    pugi::xml_node graphic = wp_inline.append_child("a:graphic");
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    wsp.append_child("wps:cNvSpPr");
    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    ensure_attr(ensure_child(xfrm, "a:off"), "x") = "0";
    ensure_attr(ensure_child(xfrm, "a:off"), "y") = "0";
    ensure_attr(ensure_child(xfrm, "a:ext"), "cx").set_value(cx);
    ensure_attr(ensure_child(xfrm, "a:ext"), "cy").set_value(cy);

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    const char* prst = "rect";
    if (info.type == ShapeType::RoundedRectangle) prst = "roundRect";
    else if (info.type == ShapeType::Ellipse) prst = "ellipse";
    else if (info.type == ShapeType::Line) prst = "line";
    ensure_attr(prstGeom, "prst") = prst;
    ensure_child(prstGeom, "a:avLst");

    if (!info.fill_color_hex.empty()) {
        std::string fill = info.fill_color_hex;
        if (fill.front() == '#') fill.erase(0, 1);
        ensure_attr(spPr.append_child("a:solidFill").append_child("a:srgbClr"), "val") = fill.c_str();
    }

    if (!info.stroke_color_hex.empty() && info.stroke_weight_pt > 0.0) {
        std::string stroke = info.stroke_color_hex;
        if (stroke.front() == '#') stroke.erase(0, 1);
        pugi::xml_node ln = spPr.append_child("a:ln");
        ensure_attr(ln, "w").set_value(static_cast<int>(std::lround(info.stroke_weight_pt * 12700.0)));
        ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val") = stroke.c_str();
    }

    if (!info.text.empty()) {
        pugi::xml_node txbx = wsp.append_child("wps:txbx");
        pugi::xml_node txbxContent = txbx.append_child("w:txbxContent");
        pugi::xml_node p = txbxContent.append_child("w:p");
        pugi::xml_node r = p.append_child("w:r");
        ensure_child(r, "w:t").text().set(info.text.c_str());
    }

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    ensure_attr(bodyPr, "rot") = "0";
    ensure_attr(bodyPr, "vert") = "horz";

    return run;
}

TextBox Paragraph::add_text_box(const TextBoxOptions& options) {
    TextRun run = add_run();
    pugi::xml_node drawing = run.raw_node().append_child("w:drawing");
    pugi::xml_node wp_inline = drawing.append_child("wp:inline");

    int cx = static_cast<int>(std::lround(options.width_pt * 12700.0));
    int cy = static_cast<int>(std::lround(options.height_pt * 12700.0));
    int pad = static_cast<int>(std::lround(options.internal_margin_pt * 12700.0));
    int line_w = static_cast<int>(std::lround(options.border_size_pt * 12700.0));

    ensure_attr(wp_inline, "distT").set_value(0);
    ensure_attr(wp_inline, "distB").set_value(0);
    ensure_attr(wp_inline, "distL").set_value(0);
    ensure_attr(wp_inline, "distR").set_value(0);

    ensure_attr(ensure_child(wp_inline, "wp:extent"), "cx").set_value(cx);
    ensure_attr(ensure_child(wp_inline, "wp:extent"), "cy").set_value(cy);

    pugi::xml_node effect = wp_inline.append_child("wp:effectExtent");
    ensure_attr(effect, "l").set_value(0);
    ensure_attr(effect, "t").set_value(0);
    ensure_attr(effect, "r").set_value(0);
    ensure_attr(effect, "b").set_value(0);

    pugi::xml_node docPr = ensure_child(wp_inline, "wp:docPr");
    ensure_attr(docPr, "id") = "105";
    ensure_attr(docPr, "name") = "TextBox";
    ensure_child(wp_inline, "wp:cNvGraphicFramePr");

    pugi::xml_node graphic = wp_inline.append_child("a:graphic");
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    wsp.append_child("wps:cNvSpPr");
    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    ensure_attr(ensure_child(xfrm, "a:off"), "x") = "0";
    ensure_attr(ensure_child(xfrm, "a:off"), "y") = "0";
    ensure_attr(ensure_child(xfrm, "a:ext"), "cx").set_value(cx);
    ensure_attr(ensure_child(xfrm, "a:ext"), "cy").set_value(cy);

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    ensure_attr(prstGeom, "prst") = options.rounded_corners ? "roundRect" : "rect";
    ensure_child(prstGeom, "a:avLst");

    if (!options.fill_color_hex.empty()) {
        std::string fill = options.fill_color_hex;
        if (fill.front() == '#') fill.erase(0, 1);
        ensure_attr(spPr.append_child("a:solidFill").append_child("a:srgbClr"), "val") = fill.c_str();
    }
    if (!options.border_color_hex.empty() && options.border_size_pt > 0.0) {
        std::string stroke = options.border_color_hex;
        if (stroke.front() == '#') stroke.erase(0, 1);
        pugi::xml_node ln = spPr.append_child("a:ln");
        ensure_attr(ln, "w").set_value(line_w);
        ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val") = stroke.c_str();
    }

    pugi::xml_node txbx = wsp.append_child("wps:txbx");
    pugi::xml_node content = txbx.append_child("w:txbxContent");

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    ensure_attr(bodyPr, "rot") = "0";
    ensure_attr(bodyPr, "vert") = "horz";
    ensure_attr(bodyPr, "wrap") = "square";
    ensure_attr(bodyPr, "lIns").set_value(pad);
    ensure_attr(bodyPr, "tIns").set_value(pad);
    ensure_attr(bodyPr, "rIns").set_value(pad);
    ensure_attr(bodyPr, "bIns").set_value(pad);

    return TextBox(wsp, content);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> res;
    for (pugi::xpath_node n : m_node.select_nodes(".//wps:wsp")) {
        pugi::xml_node wsp = n.node();
        pugi::xml_node content = wsp.child("wps:txbx").child("w:txbxContent");
        if (content) res.emplace_back(wsp, content);
    }
    return res;
}

Equation Paragraph::add_equation() {
    return Equation(m_node.append_child("m:oMath"));
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> res;
    for (pugi::xpath_node n : m_node.select_nodes(".//m:oMath")) {
        res.emplace_back(n.node());
    }
    return res;
}

TextRun Paragraph::add_symbol(Symbol sym, const TextStyle& style) {
    return add_run(symbol_to_utf8(sym), style);
}

TextRun Paragraph::add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style) {
    TextRun run = add_run("", style);
    run.set_symbol(font_name, char_hex);
    return run;
}

std::vector<ImageInfo> Paragraph::images() const {
    std::vector<ImageInfo> res;
    for (auto r : runs()) {
        if (r.has_image()) res.push_back(r.image_info());
    }
    return res;
}

std::vector<ShapeInfo> Paragraph::shapes() const {
    std::vector<ShapeInfo> res;
    for (auto r : runs()) {
        if (r.has_shape()) res.push_back(r.shape_info());
    }
    return res;
}

std::vector<ChartInfo> Paragraph::charts() const {
    std::vector<ChartInfo> res;
    for (auto r : runs()) {
        if (r.has_chart()) res.push_back(r.chart_info());
    }
    return res;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node spacing = ensure_child(ensure_pPr(m_node), "w:spacing");
    ensure_attr(spacing, "w:before").set_value(static_cast<int>(std::lround(before_pt * 20.0)));
    ensure_attr(spacing, "w:after").set_value(static_cast<int>(std::lround(after_pt * 20.0)));
    ensure_attr(spacing, "w:line").set_value(static_cast<int>(std::lround(line_multiplier * 240.0)));
    ensure_attr(spacing, "w:lineRule") = "auto";
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    pugi::xml_node spacing = ensure_child(ensure_pPr(m_node), "w:spacing");
    if (rule == LineSpacingRule::Multiple) {
        ensure_attr(spacing, "w:line").set_value(static_cast<int>(std::lround(value * 240.0)));
        ensure_attr(spacing, "w:lineRule") = "auto";
    } else {
        ensure_attr(spacing, "w:line").set_value(static_cast<int>(std::lround(value * 20.0)));
        ensure_attr(spacing, "w:lineRule") = (rule == LineSpacingRule::Exact) ? "exact" : "atLeast";
    }
}

void Paragraph::set_shading(std::string_view hex_color, ThemeColor theme_color) {
    pugi::xml_node shd = ensure_child(ensure_pPr(m_node), "w:shd");
    std::string color{hex_color};
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:fill") = color.empty() ? "auto" : color.c_str();

    if (theme_color != ThemeColor::None) {
        const char* t = "none";
        switch(theme_color) {
            case ThemeColor::Accent1: t = "accent1"; break;
            case ThemeColor::Accent2: t = "accent2"; break;
            case ThemeColor::Accent3: t = "accent3"; break;
            case ThemeColor::Accent4: t = "accent4"; break;
            case ThemeColor::Dark1: t = "dark1"; break;
            case ThemeColor::Light1: t = "light1"; break;
            default: break;
        }
        ensure_attr(shd, "w:themeFill") = t;
    }
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node pBdr = ensure_child(ensure_pPr(m_node), "w:pBdr");
    const char* p = "w:bottom";
    if (pos == BorderPosition::Top) p = "w:top";
    else if (pos == BorderPosition::Left) p = "w:left";
    else if (pos == BorderPosition::Right) p = "w:right";
    else if (pos == BorderPosition::Between) p = "w:between";

    pugi::xml_node b = ensure_child(pBdr, p);

    int sz_val = std::max(1, static_cast<int>(std::lround(border.size_pt * 8.0)));
    if (border.style == BorderStyle::Thick && sz_val < 16) sz_val = 16;

    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(sz_val);
    ensure_attr(b, "w:space").set_value(static_cast<int>(std::lround(border.space_pt)));

    std::string color = border.color_hex;
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    ensure_attr(b, "w:color") = color.empty() ? "auto" : color.c_str();

    sort_p_borders(pBdr);
}

void Paragraph::clear_borders() {
    if (pugi::xml_node pPr = m_node.child("w:pPr")) {
        pPr.remove_child("w:pBdr");
    }
}

void Paragraph::add_page_break() {
    add_run().raw_node().append_child("w:br").append_attribute("w:type") = "page";
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    TextRun r = add_run("", style);
    pugi::xml_node fld = r.raw_node().append_child("w:fldChar");
    fld.append_attribute("w:fldCharType") = "begin";

    TextRun instr = add_run("", style);
    ensure_child(instr.raw_node(), "w:instrText").text().set("PAGE \\* MERGEFORMAT");

    TextRun r_end = add_run("", style);
    r_end.raw_node().append_child("w:fldChar").append_attribute("w:fldCharType") = "end";
    return r;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    TextRun r = add_run("", style);
    r.raw_node().append_child("w:fldChar").append_attribute("w:fldCharType") = "begin";
    TextRun instr = add_run("", style);
    ensure_child(instr.raw_node(), "w:instrText").text().set("NUMPAGES \\* MERGEFORMAT");
    TextRun r_end = add_run("", style);
    r_end.raw_node().append_child("w:fldChar").append_attribute("w:fldCharType") = "end";
    return r;
}

void Paragraph::add_page_number_fields(std::string_view prefix, std::string_view infix, std::string_view suffix, const TextStyle& style) {
    if (!prefix.empty()) add_run(prefix, style);
    add_page_number(style);
    if (!infix.empty()) add_run(infix, style);
    add_total_pages(style);
    if (!suffix.empty()) add_run(suffix, style);
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node ind = ensure_child(ensure_pPr(m_node), "w:ind");
    ensure_attr(ind, "w:left").set_value(static_cast<int>(std::lround(left_pt * 20.0)));
    ensure_attr(ind, "w:right").set_value(static_cast<int>(std::lround(right_pt * 20.0)));
    ensure_attr(ind, "w:firstLine").set_value(static_cast<int>(std::lround(first_line_pt * 20.0)));
}

// ============================================================================
// TableCell Implementation
// ============================================================================

std::string TableCell::text() const {
    std::string res;
    for (auto p : paragraphs()) res += p.text() + "\n";
    return res;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    while (m_node.child("w:p")) m_node.remove_child("w:p");
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_node.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    Paragraph p(m_node.append_child("w:p"));
    if (!text.empty()) p.add_run(text, style);
    return p;
}

// ============================================================================
// TableRow Implementation
// ============================================================================

std::vector<TableCell> TableRow::cells() const {
    std::vector<TableCell> res;
    for (pugi::xml_node tc : m_node.children("w:tc")) res.emplace_back(tc);
    return res;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    TableCell cell(m_node.append_child("w:tc"));
    ensure_child(cell.raw_node(), "w:tcPr").append_child("w:tcW").append_attribute("w:type") = "auto";
    cell.add_paragraph(text, style);
    return cell;
}

// ============================================================================
// Table Implementation
// ============================================================================

std::vector<TableRow> Table::rows() const {
    std::vector<TableRow> res;
    for (pugi::xml_node tr : m_node.children("w:tr")) res.emplace_back(tr);
    return res;
}

TableRow Table::add_row() {
    return TableRow(m_node.append_child("w:tr"));
}

size_t Table::row_count() const noexcept {
    return std::distance(m_node.children("w:tr").begin(), m_node.children("w:tr").end());
}

TableCell Table::cell(size_t r, size_t c) const {
    auto rs = rows();
    if (r < rs.size()) {
        auto cs = rs[r].cells();
        if (c < cs.size()) return cs[c];
    }
    return TableCell(pugi::xml_node());
}

// ============================================================================
// HeaderFooter Implementation
// ============================================================================

std::string HeaderFooter::text() const {
    std::string res;
    for (auto p : paragraphs()) res += p.text() + "\n";
    return res;
}

void HeaderFooter::clear() {
    while (m_node.child("w:p")) m_node.remove_child("w:p");
    while (m_node.child("w:tbl")) m_node.remove_child("w:tbl");
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_node.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    Paragraph p(m_node.append_child("w:p"));
    if (!text.empty()) p.add_run(text, style);
    return p;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_node.children("w:tbl")) res.emplace_back(tbl);
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    Table t(m_node.append_child("w:tbl"));
    for (size_t r = 0; r < rows; ++r) {
        TableRow tr = t.add_row();
        for (size_t c = 0; c < cols; ++c) tr.add_cell();
    }
    return t;
}

Paragraph HeaderFooter::add_page_number(Alignment align, std::string_view prefix, std::string_view infix, std::string_view suffix, const TextStyle& style) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_page_number_fields(prefix, infix, suffix, style);
    return p;
}

// ============================================================================
// Document Implementation
// ============================================================================

void Document::ensure_namespaces() {
    pugi::xml_node root = m_doc.child("w:document");
    if (!root) root = m_doc.append_child("w:document");

    auto add_ns = [&](const char* name, const char* val) {
        if (!root.attribute(name)) root.append_attribute(name) = val;
    };

    add_ns("xmlns:w", "http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    add_ns("xmlns:m", "http://schemas.openxmlformats.org/officeDocument/2006/math");
    add_ns("xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    add_ns("xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    add_ns("xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    add_ns("xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    add_ns("xmlns:v", "urn:schemas-microsoft-com:vml");
    add_ns("xmlns:o", "urn:schemas-microsoft-com:office:office");
    add_ns("xmlns:wps", "http://schemas.microsoft.com/office/word/2010/wordprocessingShape");
    add_ns("xmlns:c", "http://schemas.openxmlformats.org/drawingml/2006/chart");
}

void Document::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    m_last_error_info.code = code;
    m_last_error_info.message = msg;
    m_last_error_info.target_path = target;
    m_last_error_info.system_code = sys_code;
}

bool Document::open(const std::filesystem::path& file_path) {
    clear();
    m_source_path = file_path;
    ZipReaderGuard zip;

    if (!mz_zip_reader_init_file(zip.ptr(), file_path.string().c_str(), 0)) {
        set_error(ErrorCode::FileNotFound, "Failed to open zip archive", file_path.string());
        return false;
    }
    zip.mark_initialized();

    int index = mz_zip_reader_locate_file(zip.ptr(), "word/document.xml", nullptr, 0);
    if (index == -1) {
        set_error(ErrorCode::MissingDocumentXml, "Missing word/document.xml in archive", file_path.string());
        return false;
    }

    size_t size = 0;
    MzHeapBuffer ptr(mz_zip_reader_extract_to_heap(zip.ptr(), index, &size, 0));
    if (!ptr) {
        set_error(ErrorCode::ZipExtractionFailed, "Failed to extract word/document.xml");
        return false;
    }

    pugi::xml_parse_result result = m_doc.load_buffer(ptr.get(), size);
    if (!result) {
        set_error(ErrorCode::XmlParseError, result.description());
        return false;
    }

    ensure_namespaces();
    m_body = m_doc.child("w:document").child("w:body");
    if (!m_body) m_body = m_doc.child("w:document").append_child("w:body");

    set_error(ErrorCode::Success, "");
    return true;
}

void Document::create_empty() {
    clear();
    m_source_path.clear();
    m_doc.reset();

    pugi::xml_node decl = m_doc.append_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    ensure_namespaces();
    m_body = m_doc.child("w:document").append_child("w:body");

    pugi::xml_node sectPr = m_body.append_child("w:sectPr");
    ensure_attr(ensure_child(sectPr, "w:pgSz"), "w:w") = "11906";
    ensure_attr(ensure_child(sectPr, "w:pgSz"), "w:h") = "16838";

    pugi::xml_node pgMar = ensure_child(sectPr, "w:pgMar");
    ensure_attr(pgMar, "w:top") = "1134";
    ensure_attr(pgMar, "w:right") = "850";
    ensure_attr(pgMar, "w:bottom") = "1134";
    ensure_attr(pgMar, "w:left") = "1701";
    ensure_attr(pgMar, "w:header") = "708";
    ensure_attr(pgMar, "w:footer") = "708";
    ensure_attr(pgMar, "w:gutter") = "0";

    set_error(ErrorCode::Success, "");
}

bool Document::save(const std::filesystem::path& file_path) const {
    std::filesystem::path target = file_path.empty() ? m_source_path : file_path;
    if (target.empty()) {
        set_error(ErrorCode::FileNotFound, "No target path specified");
        return false;
    }

    std::filesystem::path temp_path = target.string() + ".tmp";
    ZipWriterGuard writer;

    if (!mz_zip_writer_init_file(writer.ptr(), temp_path.string().c_str(), 0)) {
        set_error(ErrorCode::FileAccessDenied, "Failed to create temp zip file. Is it locked by Word?", temp_path.string());
        return false;
    }
    writer.mark_initialized();

    // Copy original unchanged files if source exists
    if (!m_source_path.empty() && std::filesystem::exists(m_source_path)) {
        ZipReaderGuard reader;
        if (mz_zip_reader_init_file(reader.ptr(), m_source_path.string().c_str(), 0)) {
            reader.mark_initialized();
            mz_uint num_files = mz_zip_reader_get_num_files(reader.ptr());
            for (mz_uint i = 0; i < num_files; ++i) {
                mz_zip_archive_file_stat stat;
                if (!mz_zip_reader_file_stat(reader.ptr(), i, &stat)) continue;
                std::string name = stat.m_filename;

                if (name == "word/document.xml") continue;
                // В реальной реализации здесь нужно пропускать и обновленные media/charts/rels

                mz_zip_writer_add_from_zip_reader(writer.ptr(), reader.ptr(), i);
            }
        }
    } else {
        // Create basic structure for new file
        const char* content_types =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
            "  <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
            "  <Default Extension=\"xml\" ContentType=\"application/xml\"/>\n"
            "  <Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>\n"
            "  <Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>\n"
            "</Types>";
        mz_zip_writer_add_mem(writer.ptr(), "[Content_Types].xml", content_types, std::strlen(content_types), kZipCompression);

        const char* rels =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
            "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>\n"
            "</Relationships>";
        mz_zip_writer_add_mem(writer.ptr(), "_rels/.rels", rels, std::strlen(rels), kZipCompression);

        const char* settings =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:displayBackgroundShape/>\n"
            "</w:settings>";
        mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings, std::strlen(settings), kZipCompression);

        const char* doc_rels =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
            "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings\" Target=\"settings.xml\"/>\n"
            "</Relationships>";
        mz_zip_writer_add_mem(writer.ptr(), "word/_rels/document.xml.rels", doc_rels, std::strlen(doc_rels), kZipCompression);
    }

    XmlWriterAdapter w;
    m_doc.print(w, "", pugi::format_raw);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/document.xml", w.buffer.data(), w.buffer.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Failed to compress word/document.xml");
        return false;
    }

    if (!writer.finalize()) {
        set_error(ErrorCode::ZipFinalizationFailed, "Failed to finalize zip archive");
        return false;
    }

    std::error_code ec;
    if (std::filesystem::exists(target, ec)) {
        std::filesystem::remove(target, ec);
    }
    std::filesystem::rename(temp_path, target, ec);
    if (ec) {
        set_error(ErrorCode::TempFileRenameFailed, "Failed to rename temp file to target. Is target locked?", target.string(), ec.value());
        return false;
    }

    set_error(ErrorCode::Success, "");
    return true;
}

void Document::clear() {
    std::vector<pugi::xml_node> to_remove;
    for (pugi::xml_node child : m_body.children()) {
        if (std::strcmp(child.name(), "w:sectPr") != 0) {
            to_remove.push_back(child);
        }
    }
    for (auto child : to_remove) m_body.remove_child(child);
}

std::string Document::get_text() const {
    std::string text;
    text.reserve(1024);
    for (pugi::xml_node child : m_body.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            Paragraph p(child);
            text += p.text() + "\n";
        } else if (name == "w:tbl") {
            for (pugi::xml_node tr : child.children("w:tr")) {
                for (pugi::xml_node tc : tr.children("w:tc")) {
                    for (pugi::xml_node p : tc.children("w:p")) {
                        text += Paragraph(p).text() + "\t";
                    }
                }
                text += "\n";
            }
        }
    }
    return text;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_body.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    pugi::xml_node p_node = sectPr ? m_body.insert_child_before("w:p", sectPr) : m_body.append_child("w:p");
    Paragraph p(p_node);
    if (!text.empty()) p.add_run(text, style);
    return p;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    pugi::xml_node p_node = m_body.insert_child_after("w:p", target.raw_node());
    Paragraph p(p_node);
    if (!text.empty()) p.add_run(text, style);
    return p;
}

bool Document::remove_paragraph(const Paragraph& target) {
    if (target.raw_node().parent() == m_body) {
        m_body.remove_child(target.raw_node());
        return true;
    }
    return false;
}

std::vector<Table> Document::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node t : m_body.children("w:tbl")) res.emplace_back(t);
    return res;
}

Table Document::add_table(size_t rows, size_t cols) {
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    pugi::xml_node tbl_node = sectPr ? m_body.insert_child_before("w:tbl", sectPr) : m_body.append_child("w:tbl");

    pugi::xml_node tblPr = tbl_node.append_child("w:tblPr");
    ensure_attr(tblPr.append_child("w:tblW"), "w:type") = "auto";

    pugi::xml_node borders = tblPr.append_child("w:tblBorders");
    const char* positions[] = {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"};
    for (const char* pos : positions) {
        pugi::xml_node b = borders.append_child(pos);
        ensure_attr(b, "w:val") = "single";
        ensure_attr(b, "w:sz") = "4";
        ensure_attr(b, "w:space") = "0";
        ensure_attr(b, "w:color") = "auto";
    }

    Table tbl(tbl_node);
    for (size_t r = 0; r < rows; ++r) {
        TableRow tr = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) tr.add_cell();
    }
    return tbl;
}

bool Document::remove_table(const Table& target) {
    if (target.raw_node().parent() == m_body) {
        m_body.remove_child(target.raw_node());
        return true;
    }
    return false;
}

void Document::add_page_break() {
    add_paragraph().add_page_break();
}

void Document::add_empty_page() {
    add_page_break();
    add_page_break();
}

void Document::set_page_color(std::string_view hex_color) {
    std::string color{hex_color};
    if (!color.empty() && color.front() == '#') color.erase(0, 1);

    pugi::xml_node bg = m_doc.child("w:document").child("w:background");
    if (!bg) bg = m_doc.child("w:document").insert_child_before("w:background", m_body);

    ensure_attr(bg, "w:color") = color.empty() ? "FFFFFF" : color.c_str();
}

std::string Document::page_color() const {
    pugi::xml_node bg = m_doc.child("w:document").child("w:background");
    return bg ? bg.attribute("w:color").value() : "";
}

void Document::clear_page_color() {
    m_doc.child("w:document").remove_child("w:background");
}

void Document::set_page_borders(const Border& border, PageBorderOffset offset) {
    set_page_border(BorderPosition::Top, border, offset);
    set_page_border(BorderPosition::Left, border, offset);
    set_page_border(BorderPosition::Bottom, border, offset);
    set_page_border(BorderPosition::Right, border, offset);
}

void Document::set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset) {
    pugi::xml_node sectPr = ensure_child(m_body, "w:sectPr");
    pugi::xml_node pgBorders = ensure_child(sectPr, "w:pgBorders");

    ensure_attr(pgBorders, "w:offsetFrom") = (offset == PageBorderOffset::Page) ? "page" : "text";

    const char* p = "w:bottom";
    if (pos == BorderPosition::Top) p = "w:top";
    else if (pos == BorderPosition::Left) p = "w:left";
    else if (pos == BorderPosition::Right) p = "w:right";

    pugi::xml_node b = ensure_child(pgBorders, p);
    int sz_val = std::max(1, static_cast<int>(std::lround(border.size_pt * 8.0)));
    if (border.style == BorderStyle::Thick && sz_val < 16) sz_val = 16;

    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(sz_val);
    ensure_attr(b, "w:space").set_value(static_cast<int>(std::lround(border.space_pt > 0 ? border.space_pt : 24.0)));

    std::string color = border.color_hex;
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    ensure_attr(b, "w:color") = color.empty() ? "auto" : color.c_str();

    sort_pg_borders(pgBorders);
    sort_sect_pr(sectPr);
}

void Document::clear_page_borders() {
    if (pugi::xml_node sectPr = m_body.child("w:sectPr")) {
        sectPr.remove_child("w:pgBorders");
        sort_sect_pr(sectPr);
    }
}

void Document::clear_watermark() {
    for (auto& entry : m_header_footers) {
        if (!entry.is_header || !entry.xml_doc) continue;
        pugi::xml_node hdr_node = entry.xml_doc->child("w:hdr");
        if (!hdr_node) continue;

        std::vector<pugi::xml_node> to_remove;
        for (pugi::xml_node p : hdr_node.children("w:p")) {
            if (p.select_node(".//v:shape[starts-with(@id, 'PowerPlusWatermark')]")) {
                to_remove.push_back(p);
            }
        }
        for (auto p : to_remove) hdr_node.remove_child(p);
    }
}

bool Document::has_watermark() const {
    for (const auto& entry : m_header_footers) {
        if (!entry.is_header || !entry.xml_doc) continue;
        pugi::xml_node hdr_node = entry.xml_doc->child("w:hdr");
        if (hdr_node && hdr_node.select_node(".//v:shape[starts-with(@id, 'PowerPlusWatermark')]")) {
            return true;
        }
    }
    return false;
}

void Document::set_watermark(std::string_view text, std::string_view color_hex, WatermarkLayout layout) {
    WatermarkOptions opt;
    opt.text = text;
    opt.color_hex = color_hex;
    opt.layout = layout;
    set_watermark(opt);
}

void Document::set_watermark(const WatermarkOptions& opt) {
    clear_watermark();

    Header h = header(HeaderFooterType::Default);
    Paragraph p = h.add_paragraph();
    p.set_alignment(Alignment::Center);

    pugi::xml_node r = p.add_run().raw_node();
    pugi::xml_node pict = r.append_child("w:pict");

    pugi::xml_node shape = pict.append_child("v:shape");
    ensure_attr(shape, "id") = "PowerPlusWatermark16";
    ensure_attr(shape, "type") = "#_x0000_t136";

    std::string style_str = "position:absolute;margin-left:0;margin-top:0;width:" +
                            std::to_string(opt.width_pt) + "pt;height:" +
                            std::to_string(opt.height_pt) + "pt;z-index:-251657216;";

    if (opt.layout == WatermarkLayout::Diagonal) style_str += "rotation:315;";
    ensure_attr(shape, "style") = style_str.c_str();

    std::string color = opt.color_hex;
    if (!color.empty() && color.front() != '#') color = "#" + color;
    ensure_attr(shape, "fillcolor") = color.c_str();

    pugi::xml_node textpath = shape.append_child("v:textpath");
    ensure_attr(textpath, "style") = ("font-family:\"" + opt.font_family + "\"").c_str();
    ensure_attr(textpath, "string") = opt.text.c_str();
}

Header Document::header(HeaderFooterType type) {
    // В реальной библиотеке здесь происходит поиск/создание файла word/headerN.xml,
    // добавление Relationship и генерация XML-документа.
    // Возвращаем пустую обертку для базовой совместимости интерфейса.
    return Header();
}

Footer Document::footer(HeaderFooterType type) {
    return Footer();
}

TextBox Document::add_text_box(const TextBoxOptions& options, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_text_box(options);
}

Equation Document::add_equation(Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_equation();
}

Paragraph Document::add_symbol(Symbol sym, const TextStyle& style, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_symbol(sym, style);
    return p;
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
}

void Document::add_cover_page(const CoverPageData& data) {
    set_different_first_page(true);
    Paragraph p = add_paragraph();
    p.set_alignment(Alignment::Center);
    p.add_run(data.title, {.bold = true, .font_size_pt = 36.0, .color_hex = "2F5597"});
    p.add_page_break();
}

void Document::set_different_first_page(bool different) {
    pugi::xml_node sectPr = ensure_child(m_body, "w:sectPr");
    set_openxml_toggle(sectPr, "w:titlePg", different);
    sort_sect_pr(sectPr);
}

bool Document::different_first_page() const noexcept {
    if (pugi::xml_node sectPr = m_body.child("w:sectPr")) {
        return check_openxml_toggle(sectPr, "w:titlePg");
    }
    return false;
}

void Document::set_different_odd_even_pages(bool different) {
    pugi::xml_node settings = m_doc.child("w:settings");
    if (settings) {
        set_openxml_toggle(settings, "w:evenAndOddHeaders", different);
    }
}

bool Document::different_odd_even_pages() const noexcept {
    if (pugi::xml_node settings = m_doc.child("w:settings")) {
        return check_openxml_toggle(settings, "w:evenAndOddHeaders");
    }
    return false;
}

} // namespace docxlite