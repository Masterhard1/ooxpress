#include "xml_utils.hpp"

#include <atomic>
#include <cstring>
#include <utility>

namespace docxlite::detail {

namespace {
std::atomic<std::size_t> g_drawing_id{100};
std::atomic<int> g_bookmark_id{1};
} // namespace

std::size_t generate_unique_drawing_id() noexcept {
    return g_drawing_id.fetch_add(1, std::memory_order_relaxed) + 1;
}

void ensure_min_drawing_id(std::size_t min_id) noexcept {
    std::size_t cur = g_drawing_id.load(std::memory_order_relaxed);
    while (cur < min_id && !g_drawing_id.compare_exchange_weak(cur, min_id, std::memory_order_relaxed)) {
    }
}

int generate_unique_bookmark_id() noexcept {
    return g_bookmark_id.fetch_add(1, std::memory_order_relaxed);
}

void ensure_min_bookmark_id(int min_id) noexcept {
    int cur = g_bookmark_id.load(std::memory_order_relaxed);
    while (cur < min_id && !g_bookmark_id.compare_exchange_weak(cur, min_id, std::memory_order_relaxed)) {
    }
}

std::string_view clean_hex(std::string_view hex) noexcept {
    if (!hex.empty() && hex.front() == '#') {
        hex.remove_prefix(1);
    }
    return hex;
}

std::string escape_xml(std::string_view s) {
    std::string res;
    res.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '&':  res.append("&amp;"); break;
            case '<':  res.append("&lt;"); break;
            case '>':  res.append("&gt;"); break;
            case '"':  res.append("&quot;"); break;
            case '\'': res.append("&apos;"); break;
            default:   res.push_back(c); break;
        }
    }
    return res;
}

bool needs_xml_space_preserve(std::string_view s) noexcept {
    if (s.empty()) return false;
    if (s.front() == ' ' || s.back() == ' ' || s.front() == '\t' || s.back() == '\t') {
        return true;
    }
    return s.find("  ") != std::string_view::npos || s.find('\t') != std::string_view::npos;
}

std::string_view symbol_to_utf8(Symbol sym) noexcept {
    switch (sym) {
        case Symbol::Degree:            return "°";
        case Symbol::PlusMinus:         return "±";
        case Symbol::Micro:             return "µ";
        case Symbol::Multiplication:    return "×";
        case Symbol::Division:          return "÷";
        case Symbol::Infinity:          return "∞";
        case Symbol::SquareRoot:        return "√";
        case Symbol::AlmostEqual:       return "≈";
        case Symbol::NotEqual:          return "≠";
        case Symbol::LessOrEqual:       return "≤";
        case Symbol::GreaterOrEqual:    return "≥";
        case Symbol::ArrowRight:        return "→";
        case Symbol::ArrowLeft:         return "←";
        case Symbol::ArrowUpDown:       return "↕";
        case Symbol::Checkmark:         return "✓";
        case Symbol::BallotBoxCheck:    return "☑";
        case Symbol::BallotBoxCross:    return "☒";
        case Symbol::Copyright:         return "©";
        case Symbol::Registered:        return "®";
        case Symbol::Trademark:         return "™";
        case Symbol::Euro:              return "€";
        case Symbol::Pound:             return "£";
        case Symbol::Yen:               return "¥";
        case Symbol::Ruble:             return "₽";
        case Symbol::EmDash:            return "—";
        case Symbol::EnDash:            return "–";
        case Symbol::NonBreakingSpace:  return "\xC2\xA0";
        case Symbol::Pilcrow:           return "¶";
        case Symbol::Section:           return "§";
        case Symbol::Bullet:            return "•";
        case Symbol::GreekAlpha:        return "α";
        case Symbol::GreekBeta:         return "β";
        case Symbol::GreekPi:           return "π";
        case Symbol::GreekDelta:        return "Δ";
        case Symbol::GreekSigma:        return "Σ";
        case Symbol::GreekOmega:        return "Ω";
    }
    return "";
}

const char* border_style_to_string(BorderStyle style) noexcept {
    switch (style) {
        case BorderStyle::None:   return "none";
        case BorderStyle::Single: return "single";
        case BorderStyle::Double: return "double";
        case BorderStyle::Dotted: return "dotted";
        case BorderStyle::Dashed: return "dashed";
        case BorderStyle::Thick:  return "thick";
        case BorderStyle::Wave:   return "wave";
    }
    return "single";
}

BorderStyle string_to_border_style(std::string_view val) noexcept {
    if (val == "none" || val == "nil") return BorderStyle::None;
    if (val == "double") return BorderStyle::Double;
    if (val == "dotted") return BorderStyle::Dotted;
    if (val == "dashed") return BorderStyle::Dashed;
    if (val == "thick")  return BorderStyle::Thick;
    if (val == "wave")   return BorderStyle::Wave;
    return BorderStyle::Single;
}

const char* theme_color_to_string(ThemeColor color) noexcept {
    switch (color) {
        case ThemeColor::Dark1:             return "dark1";
        case ThemeColor::Light1:            return "light1";
        case ThemeColor::Dark2:             return "dark2";
        case ThemeColor::Light2:            return "light2";
        case ThemeColor::Accent1:           return "accent1";
        case ThemeColor::Accent2:           return "accent2";
        case ThemeColor::Accent3:           return "accent3";
        case ThemeColor::Accent4:           return "accent4";
        case ThemeColor::Accent5:           return "accent5";
        case ThemeColor::Accent6:           return "accent6";
        case ThemeColor::Hyperlink:         return "hyperlink";
        case ThemeColor::FollowedHyperlink: return "followedHyperlink";
        case ThemeColor::None:              return "";
    }
    return "";
}

ThemeColor string_to_theme_color(std::string_view val) noexcept {
    if (val == "dark1") return ThemeColor::Dark1;
    if (val == "light1") return ThemeColor::Light1;
    if (val == "dark2") return ThemeColor::Dark2;
    if (val == "light2") return ThemeColor::Light2;
    if (val == "accent1") return ThemeColor::Accent1;
    if (val == "accent2") return ThemeColor::Accent2;
    if (val == "accent3") return ThemeColor::Accent3;
    if (val == "accent4") return ThemeColor::Accent4;
    if (val == "accent5") return ThemeColor::Accent5;
    if (val == "accent6") return ThemeColor::Accent6;
    if (val == "hyperlink") return ThemeColor::Hyperlink;
    if (val == "followedHyperlink") return ThemeColor::FollowedHyperlink;
    return ThemeColor::None;
}

const char* section_break_to_string(SectionBreakType type) noexcept {
    switch (type) {
        case SectionBreakType::NextPage:   return "nextPage";
        case SectionBreakType::Continuous: return "continuous";
        case SectionBreakType::EvenPage:   return "evenPage";
        case SectionBreakType::OddPage:    return "oddPage";
    }
    return "nextPage";
}

const char* alignment_to_jc_val(Alignment align) noexcept {
    switch (align) {
        case Alignment::Left:    return "left";
        case Alignment::Center:  return "center";
        case Alignment::Right:   return "right";
        case Alignment::Justify: return "both";
    }
    return "left";
}

Alignment jc_val_to_alignment(std::string_view val) noexcept {
    if (val == "center") return Alignment::Center;
    if (val == "right" || val == "end") return Alignment::Right;
    if (val == "both" || val == "distribute") return Alignment::Justify;
    return Alignment::Left;
}

pugi::xml_node ensure_child(pugi::xml_node parent, const char* name) {
    pugi::xml_node c = parent.child(name);
    return c ? c : parent.append_child(name);
}

pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* name) {
    pugi::xml_attribute a = node.attribute(name);
    return a ? a : node.append_attribute(name);
}

pugi::xml_node ensure_pPr(pugi::xml_node p) {
    pugi::xml_node pPr = p.child("w:pPr");
    return pPr ? pPr : p.prepend_child("w:pPr");
}

pugi::xml_node ensure_rPr(pugi::xml_node r) {
    pugi::xml_node rPr = r.child("w:rPr");
    return rPr ? rPr : r.prepend_child("w:rPr");
}

pugi::xml_node ensure_tcPr(pugi::xml_node tc) {
    pugi::xml_node tcPr = tc.child("w:tcPr");
    return tcPr ? tcPr : tc.prepend_child("w:tcPr");
}

pugi::xml_node ensure_trPr(pugi::xml_node tr) {
    pugi::xml_node trPr = tr.child("w:trPr");
    return trPr ? trPr : tr.prepend_child("w:trPr");
}

pugi::xml_node ensure_tblPr(pugi::xml_node tbl) {
    pugi::xml_node tblPr = tbl.child("w:tblPr");
    return tblPr ? tblPr : tbl.prepend_child("w:tblPr");
}

pugi::xml_node ensure_tblGrid(pugi::xml_node tbl) {
    pugi::xml_node grid = tbl.child("w:tblGrid");
    if (grid) return grid;
    pugi::xml_node tblPr = tbl.child("w:tblPr");
    if (tblPr) {
        return tbl.insert_child_after("w:tblGrid", tblPr);
    }
    return tbl.prepend_child("w:tblGrid");
}

bool check_openxml_toggle(pugi::xml_node node) noexcept {
    if (!node) return false;
    pugi::xml_attribute attr = node.attribute("w:val");
    if (!attr) return true;
    std::string_view val = attr.as_string();
    return !(val == "0" || val == "false" || val == "off" || val == "none");
}

void write_border_node(pugi::xml_node b, const Border& border, bool include_space) {
    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(pt_to_eighth_pt(border.size_pt));
    if (include_space) {
        ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(border.space_pt)));
    } else {
        ensure_attr(b, "w:space").set_value(0);
    }
    auto clean = clean_hex(border.color_hex);
    if (clean.empty()) clean = "auto";
    ensure_attr(b, "w:color").set_value(clean.data(), clean.size());
}

void init_table_structure(pugi::xml_node t, std::size_t rows, std::size_t cols) {
    pugi::xml_node pr = ensure_tblPr(t);
    pugi::xml_node tblW = ensure_child(pr, "w:tblW");
    ensure_attr(tblW, "w:w") = "0";
    ensure_attr(tblW, "w:type") = "auto";

    pugi::xml_node b = ensure_child(pr, "w:tblBorders");
    const char* bds[] = {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"};
    for (const char* bd : bds) {
        pugi::xml_node node = ensure_child(b, bd);
        ensure_attr(node, "w:val") = "single";
        ensure_attr(node, "w:sz").set_value(4);
        ensure_attr(node, "w:space").set_value(0);
        ensure_attr(node, "w:color") = "D3D3D3";
    }
    sort_borders_node(b);
    sort_tblPr(pr);

    pugi::xml_node grid = ensure_tblGrid(t);
    while (pugi::xml_node gc = grid.first_child()) grid.remove_child(gc);
    long long default_col_w = (cols > 0) ? pt_to_twip(450.0 / static_cast<double>(cols)) : 2400;
    if (default_col_w < 720) default_col_w = 1440;
    for (std::size_t c = 0; c < cols; ++c) {
        pugi::xml_node gc = grid.append_child("w:gridCol");
        ensure_attr(gc, "w:w").set_value(default_col_w);
    }

    for (std::size_t r = 0; r < rows; ++r) {
        pugi::xml_node tr = t.append_child("w:tr");
        for (std::size_t c = 0; c < cols; ++c) {
            pugi::xml_node tc = tr.append_child("w:tc");
            pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
            pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
            ensure_attr(tcW, "w:w").set_value(default_col_w);
            ensure_attr(tcW, "w:type") = "dxa";
            tc.append_child("w:p");
        }
    }
}

// Полный XSD-сортировщик для <w:rPr> согласно схеме CT_RPr (ISO/IEC 29500-1 / ECMA-376)
void sort_rPr(pugi::xml_node rPr) {
    sort_children_by_rank(rPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:rStyle") == 0)          return 10;
        if (std::strcmp(name, "w:rFonts") == 0)          return 20;
        if (std::strcmp(name, "w:b") == 0)               return 30;
        if (std::strcmp(name, "w:bCs") == 0)             return 35;
        if (std::strcmp(name, "w:i") == 0)               return 40;
        if (std::strcmp(name, "w:iCs") == 0)             return 45;
        if (std::strcmp(name, "w:caps") == 0)            return 50;
        if (std::strcmp(name, "w:smallCaps") == 0)       return 55;
        if (std::strcmp(name, "w:strike") == 0)          return 60;
        if (std::strcmp(name, "w:dstrike") == 0)         return 65;
        if (std::strcmp(name, "w:outline") == 0)         return 70;
        if (std::strcmp(name, "w:shadow") == 0)          return 75;
        if (std::strcmp(name, "w:emboss") == 0)          return 80;
        if (std::strcmp(name, "w:imprint") == 0)         return 85;
        if (std::strcmp(name, "w:noProof") == 0)         return 90;
        if (std::strcmp(name, "w:snapToGrid") == 0)      return 95;
        if (std::strcmp(name, "w:vanish") == 0)          return 100;
        if (std::strcmp(name, "w:webHidden") == 0)       return 105;
        if (std::strcmp(name, "w:color") == 0)           return 110;
        if (std::strcmp(name, "w:spacing") == 0)         return 115;
        if (std::strcmp(name, "w:w") == 0)               return 120;
        if (std::strcmp(name, "w:kern") == 0)            return 125;
        if (std::strcmp(name, "w:position") == 0)        return 130;
        if (std::strcmp(name, "w:sz") == 0)              return 140;
        if (std::strcmp(name, "w:szCs") == 0)            return 145;
        if (std::strcmp(name, "w:highlight") == 0)       return 150;
        if (std::strcmp(name, "w:u") == 0)               return 160;
        if (std::strcmp(name, "w:effect") == 0)          return 165;
        if (std::strcmp(name, "w:bdr") == 0)             return 170;
        if (std::strcmp(name, "w:shd") == 0)             return 180;
        if (std::strcmp(name, "w:fitText") == 0)         return 185;
        if (std::strcmp(name, "w:vertAlign") == 0)       return 190;
        if (std::strcmp(name, "w:rtl") == 0)             return 195;
        if (std::strcmp(name, "w:cs") == 0)              return 200;
        if (std::strcmp(name, "w:em") == 0)              return 205;
        if (std::strcmp(name, "w:lang") == 0)            return 210;
        if (std::strcmp(name, "w:eastAsianLayout") == 0) return 215;
        if (std::strcmp(name, "w:specVanish") == 0)      return 220;
        if (std::strcmp(name, "w:oMath") == 0)           return 225;
        if (std::strcmp(name, "w:rPrChange") == 0)       return 230;
        return 999;
    });
}

void sort_pPr(pugi::xml_node pPr) {
    sort_children_by_rank(pPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:pStyle") == 0)              return 10;
        if (std::strcmp(name, "w:keepNext") == 0)            return 20;
        if (std::strcmp(name, "w:keepLines") == 0)           return 30;
        if (std::strcmp(name, "w:pageBreakBefore") == 0)     return 40;
        if (std::strcmp(name, "w:framePr") == 0)             return 50;
        if (std::strcmp(name, "w:widowControl") == 0)        return 60;
        if (std::strcmp(name, "w:numPr") == 0)               return 70;
        if (std::strcmp(name, "w:suppressLineNumbers") == 0) return 80;
        if (std::strcmp(name, "w:pBdr") == 0)                return 90;
        if (std::strcmp(name, "w:shd") == 0)                 return 100;
        if (std::strcmp(name, "w:tabs") == 0)                return 110;
        if (std::strcmp(name, "w:suppressAutoHyphens") == 0) return 120;
        if (std::strcmp(name, "w:kinsoku") == 0)             return 130;
        if (std::strcmp(name, "w:wordWrap") == 0)            return 140;
        if (std::strcmp(name, "w:overflowPunct") == 0)       return 150;
        if (std::strcmp(name, "w:topLinePunct") == 0)        return 160;
        if (std::strcmp(name, "w:autoSpaceDE") == 0)         return 170;
        if (std::strcmp(name, "w:autoSpaceDN") == 0)         return 180;
        if (std::strcmp(name, "w:bidi") == 0)                return 190;
        if (std::strcmp(name, "w:adjustRightInd") == 0)      return 200;
        if (std::strcmp(name, "w:snapToGrid") == 0)          return 210;
        if (std::strcmp(name, "w:spacing") == 0)             return 220;
        if (std::strcmp(name, "w:ind") == 0)                 return 230;
        if (std::strcmp(name, "w:contextualSpacing") == 0)   return 240;
        if (std::strcmp(name, "w:mirrorIndents") == 0)       return 250;
        if (std::strcmp(name, "w:suppressOverlap") == 0)     return 260;
        if (std::strcmp(name, "w:jc") == 0)                  return 270;
        if (std::strcmp(name, "w:textDirection") == 0)       return 280;
        if (std::strcmp(name, "w:textAlignment") == 0)       return 290;
        if (std::strcmp(name, "w:textboxTightWrap") == 0)    return 300;
        if (std::strcmp(name, "w:outlineLvl") == 0)          return 310;
        if (std::strcmp(name, "w:divId") == 0)               return 320;
        if (std::strcmp(name, "w:cnfStyle") == 0)            return 330;
        if (std::strcmp(name, "w:rPr") == 0)                 return 340;
        if (std::strcmp(name, "w:sectPr") == 0)              return 350;
        if (std::strcmp(name, "w:pPrChange") == 0)           return 360;
        return 999;
    });
}

void sort_borders_node(pugi::xml_node bdr) {
    sort_children_by_rank(bdr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)     return 1;
        if (std::strcmp(name, "w:start") == 0)   return 2;
        if (std::strcmp(name, "w:left") == 0)    return 3;
        if (std::strcmp(name, "w:bottom") == 0)  return 4;
        if (std::strcmp(name, "w:end") == 0)     return 5;
        if (std::strcmp(name, "w:right") == 0)   return 6;
        if (std::strcmp(name, "w:insideH") == 0) return 7;
        if (std::strcmp(name, "w:insideV") == 0) return 8;
        if (std::strcmp(name, "w:between") == 0) return 9;
        if (std::strcmp(name, "w:bar") == 0)     return 10;
        if (std::strcmp(name, "w:tl2br") == 0)   return 11;
        if (std::strcmp(name, "w:tr2bl") == 0)   return 12;
        return 20;
    });
}

void sort_cell_margins_node(pugi::xml_node mar) {
    sort_children_by_rank(mar, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:start") == 0)  return 2;
        if (std::strcmp(name, "w:left") == 0)   return 3;
        if (std::strcmp(name, "w:bottom") == 0) return 4;
        if (std::strcmp(name, "w:end") == 0)    return 5;
        if (std::strcmp(name, "w:right") == 0)  return 6;
        return 10;
    });
}

void sort_tcPr(pugi::xml_node tcPr) {
    sort_children_by_rank(tcPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:cnfStyle") == 0)      return 10;
        if (std::strcmp(name, "w:tcW") == 0)           return 20;
        if (std::strcmp(name, "w:gridSpan") == 0)      return 30;
        if (std::strcmp(name, "w:hMerge") == 0)        return 40;
        if (std::strcmp(name, "w:vMerge") == 0)        return 50;
        if (std::strcmp(name, "w:tcBorders") == 0)     return 60;
        if (std::strcmp(name, "w:shd") == 0)           return 70;
        if (std::strcmp(name, "w:noWrap") == 0)        return 80;
        if (std::strcmp(name, "w:tcMar") == 0)         return 90;
        if (std::strcmp(name, "w:textDirection") == 0) return 100;
        if (std::strcmp(name, "w:tcFitText") == 0)     return 110;
        if (std::strcmp(name, "w:vAlign") == 0)        return 120;
        if (std::strcmp(name, "w:hideMark") == 0)      return 130;
        if (std::strcmp(name, "w:headers") == 0)       return 140;
        if (std::strcmp(name, "w:cellIns") == 0)       return 150;
        if (std::strcmp(name, "w:cellDel") == 0)       return 160;
        if (std::strcmp(name, "w:cellMerge") == 0)     return 170;
        if (std::strcmp(name, "w:tcPrChange") == 0)    return 180;
        return 999;
    });
}

void sort_trPr(pugi::xml_node trPr) {
    sort_children_by_rank(trPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:cnfStyle") == 0)       return 10;
        if (std::strcmp(name, "w:divId") == 0)          return 20;
        if (std::strcmp(name, "w:gridBefore") == 0)     return 30;
        if (std::strcmp(name, "w:gridAfter") == 0)      return 40;
        if (std::strcmp(name, "w:wBefore") == 0)        return 50;
        if (std::strcmp(name, "w:wAfter") == 0)         return 60;
        if (std::strcmp(name, "w:cantSplit") == 0)      return 70;
        if (std::strcmp(name, "w:trHeight") == 0)       return 80;
        if (std::strcmp(name, "w:tblHeader") == 0)      return 90;
        if (std::strcmp(name, "w:tblCellSpacing") == 0) return 100;
        if (std::strcmp(name, "w:tblInd") == 0)         return 110;
        if (std::strcmp(name, "w:jc") == 0)             return 120;
        if (std::strcmp(name, "w:hidden") == 0)         return 130;
        if (std::strcmp(name, "w:ins") == 0)            return 140;
        if (std::strcmp(name, "w:del") == 0)            return 150;
        if (std::strcmp(name, "w:trPrChange") == 0)     return 160;
        return 999;
    });
}

void sort_tblPr(pugi::xml_node tblPr) {
    sort_children_by_rank(tblPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:tblStyle") == 0)            return 10;
        if (std::strcmp(name, "w:tblpPr") == 0)              return 20;
        if (std::strcmp(name, "w:tblOverlap") == 0)          return 30;
        if (std::strcmp(name, "w:bidiVisual") == 0)          return 40;
        if (std::strcmp(name, "w:tblStyleRowBandSize") == 0) return 50;
        if (std::strcmp(name, "w:tblStyleColBandSize") == 0) return 60;
        if (std::strcmp(name, "w:tblW") == 0)                return 70;
        if (std::strcmp(name, "w:jc") == 0)                  return 80;
        if (std::strcmp(name, "w:tblCellSpacing") == 0)      return 90;
        if (std::strcmp(name, "w:tblInd") == 0)              return 100;
        if (std::strcmp(name, "w:tblBorders") == 0)          return 110;
        if (std::strcmp(name, "w:shd") == 0)                 return 120;
        if (std::strcmp(name, "w:tblLayout") == 0)           return 130;
        if (std::strcmp(name, "w:tblCellMar") == 0)          return 140;
        if (std::strcmp(name, "w:tblLook") == 0)             return 150;
        if (std::strcmp(name, "w:tblCaption") == 0)          return 160;
        if (std::strcmp(name, "w:tblDescription") == 0)      return 170;
        if (std::strcmp(name, "w:tblPrChange") == 0)         return 180;
        return 999;
    });
}

void sort_sect_pr(pugi::xml_node sect) {
    sort_children_by_rank(sect, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:headerReference") == 0) return 10;
        if (std::strcmp(name, "w:footerReference") == 0) return 20;
        if (std::strcmp(name, "w:footnotePr") == 0)      return 30;
        if (std::strcmp(name, "w:endnotePr") == 0)       return 40;
        if (std::strcmp(name, "w:type") == 0)            return 50;
        if (std::strcmp(name, "w:pgSz") == 0)            return 60;
        if (std::strcmp(name, "w:pgMar") == 0)           return 70;
        if (std::strcmp(name, "w:paperSrc") == 0)        return 80;
        if (std::strcmp(name, "w:pgBorders") == 0)       return 90;
        if (std::strcmp(name, "w:lnNumType") == 0)       return 100;
        if (std::strcmp(name, "w:pgNumType") == 0)       return 110;
        if (std::strcmp(name, "w:cols") == 0)            return 120;
        if (std::strcmp(name, "w:formProt") == 0)        return 130;
        if (std::strcmp(name, "w:vAlign") == 0)          return 140;
        if (std::strcmp(name, "w:noEndnote") == 0)       return 150;
        if (std::strcmp(name, "w:titlePg") == 0)         return 160;
        if (std::strcmp(name, "w:textDirection") == 0)   return 170;
        if (std::strcmp(name, "w:bidi") == 0)            return 180;
        if (std::strcmp(name, "w:rtlGutter") == 0)       return 190;
        if (std::strcmp(name, "w:docGrid") == 0)         return 200;
        if (std::strcmp(name, "w:printerSettings") == 0) return 210;
        if (std::strcmp(name, "w:sectPrChange") == 0)    return 220;
        return 999;
    });
}

void sort_pg_borders(pugi::xml_node borders) {
    sort_children_by_rank(borders, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:left") == 0)   return 2;
        if (std::strcmp(name, "w:bottom") == 0) return 3;
        if (std::strcmp(name, "w:right") == 0)  return 4;
        return 10;
    });
}

std::string serialize_xml_doc(const pugi::xml_document& doc, std::size_t reserve_bytes) {
    StringXmlWriter writer;
    writer.xml.reserve(reserve_bytes);
    doc.save(writer, "  ", pugi::format_default);
    return std::move(writer.xml);
}

void collect_math_text(pugi::xml_node node, std::string& out) {
    if (std::strcmp(node.name(), "m:t") == 0) {
        out += node.child_value();
        return;
    }
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        collect_math_text(child, out);
    }
}

bool uses_list_numbering(const pugi::xml_document& doc) {
    return static_cast<bool>(doc.select_node(".//w:numPr"));
}

bool uses_dynamic_fields(const pugi::xml_document& doc) {
    return static_cast<bool>(doc.select_node(".//w:fldSimple")) ||
           static_cast<bool>(doc.select_node(".//w:fldChar")) ||
           static_cast<bool>(doc.select_node(".//w:instrText"));
}

} // namespace docxlite::detail