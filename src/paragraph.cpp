#include "docxlite/paragraph.hpp"
#include "detail/xml_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace docxlite {

using namespace detail;

std::string Paragraph::text() const {
    std::string res;
    for (pugi::xml_node c : m_node.children()) {
        std::string_view name = c.name();
        if (name == "w:r") {
            for (pugi::xml_node rc : c.children()) {
                std::string_view rcname = rc.name();
                if (rcname == "w:t") res += rc.child_value();
                else if (rcname == "w:br") res += '\n';
                else if (rcname == "w:tab") res += '\t';
            }
        } else if (name == "w:hyperlink") {
            for (const pugi::xpath_node& t : c.select_nodes(".//w:t")) {
                res += t.node().child_value();
            }
        } else if (name == "m:oMath") {
            collect_math_text(c, res);
        }
    }
    return res;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> res;
    for (pugi::xml_node r : m_node.children("w:r")) {
        res.emplace_back(r);
    }
    return res;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    pugi::xml_node r = m_node.append_child("w:r");
    TextRun run(r);
    if (!text.empty()) run.set_text(text);
    run.set_style(style);
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    return m_node.remove_child(run.raw_node());
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    pugi::xml_node pPr = m_node.child("w:pPr");
    if (pPr) {
        for (pugi::xml_node c = m_node.first_child(); c;) {
            pugi::xml_node next = c.next_sibling();
            if (c != pPr) m_node.remove_child(c);
            c = next;
        }
    } else {
        while (pugi::xml_node c = m_node.first_child()) {
            m_node.remove_child(c);
        }
    }
    add_run(text, style);
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = m_node.child("w:pPr").child("w:jc");
    return jc ? jc_val_to_alignment(jc.attribute("w:val").as_string()) : Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = alignment_to_jc_val(align);
    sort_pPr(pPr);
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node style = m_node.child("w:pPr").child("w:pStyle");
    if (!style) return 0;
    std::string_view val = style.attribute("w:val").as_string();
    if (val.starts_with("Heading") && val.size() > 7) {
        return val[7] - '0';
    }
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (level <= 0) {
        pPr.remove_child("w:pStyle");
        pPr.remove_child("w:outlineLvl");
    } else {
        const int clamped = std::clamp(level, 1, 6);
        const std::string heading_id = std::format("Heading{}", clamped);
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val") = heading_id.c_str();
        ensure_attr(ensure_child(pPr, "w:outlineLvl"), "w:val").set_value(clamped - 1);
    }
    sort_pPr(pPr);
}

ListType Paragraph::list_type() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    if (!numPr) return ListType::None;
    return (numPr.child("w:numId").attribute("w:val").as_int() == 2)
        ? ListType::Numbered
        : ListType::Bulleted;
}

int Paragraph::list_level() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:ilvl").attribute("w:val").as_int(0) : 0;
}

void Paragraph::set_list(ListType type, int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (type == ListType::None) {
        pPr.remove_child("w:numPr");
        return;
    }
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::clamp(level, 0, 8));
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value((type == ListType::Numbered) ? 2 : 1);
    sort_pPr(pPr);
}

TextRun Paragraph::add_shape(const ShapeInfo& shape) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(shape.height_pt));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(generate_unique_drawing_id()));
    ensure_attr(docPr, "name") = "Vector Shape";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    ensure_child(wsp, "wps:cNvSpPr");

    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    ensure_attr(off, "x") = "0";
    ensure_attr(off, "y") = "0";
    pugi::xml_node ext = xfrm.append_child("a:ext");
    ensure_attr(ext, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(ext, "cy").set_value(pt_to_emu(shape.height_pt));

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    const char* geom = "rect";
    if (shape.type == ShapeType::RoundedRectangle) geom = "roundRect";
    else if (shape.type == ShapeType::Ellipse) geom = "ellipse";
    else if (shape.type == ShapeType::Line) geom = "line";
    ensure_attr(prstGeom, "prst") = geom;
    prstGeom.append_child("a:avLst");

    auto fill_hex = clean_hex(shape.fill_color_hex);
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.data(), fill_hex.size());

    auto stroke_hex = clean_hex(shape.stroke_color_hex);
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(shape.stroke_weight_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(stroke_hex.data(), stroke_hex.size());

    if (!shape.text.empty()) {
        pugi::xml_node txbx = wsp.append_child("wps:txbx");
        txbx.append_child("w:txbxContent")
            .append_child("w:p")
            .append_child("w:r")
            .append_child("w:t")
            .text()
            .set(shape.text.data(), shape.text.size());
    }

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns") = "91440";
    bodyPr.append_attribute("tIns") = "45720";
    bodyPr.append_attribute("rIns") = "91440";
    bodyPr.append_attribute("bIns") = "45720";
    bodyPr.append_attribute("anchor") = "t";

    return TextRun(r);
}

TextBox Paragraph::add_text_box(const TextBoxOptions& opt) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(opt.height_pt));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(generate_unique_drawing_id()));
    ensure_attr(docPr, "name") = "Text Box";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    pugi::xml_node cNvSpPr = ensure_child(wsp, "wps:cNvSpPr");
    cNvSpPr.append_attribute("txBox") = "1";

    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    ensure_attr(off, "x") = "0";
    ensure_attr(off, "y") = "0";
    pugi::xml_node ext = xfrm.append_child("a:ext");
    ensure_attr(ext, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(ext, "cy").set_value(pt_to_emu(opt.height_pt));

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    ensure_attr(prstGeom, "prst") = opt.rounded_corners ? "roundRect" : "rect";
    prstGeom.append_child("a:avLst");

    auto fill_hex = clean_hex(opt.fill_color_hex);
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.data(), fill_hex.size());

    auto border_hex = clean_hex(opt.border_color_hex);
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(opt.border_size_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(border_hex.data(), border_hex.size());

    pugi::xml_node content = wsp.append_child("wps:txbx").append_child("w:txbxContent");

    const long long ins_emu = pt_to_emu(opt.internal_margin_pt);
    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns").set_value(ins_emu);
    bodyPr.append_attribute("tIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("rIns").set_value(ins_emu);
    bodyPr.append_attribute("bIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("anchor") = "t";

    return TextBox(wsp, content);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> res;
    for (const pugi::xpath_node& xp : m_node.select_nodes(".//wps:wsp")) {
        pugi::xml_node shape = xp.node();
        pugi::xml_node content = shape.child("wps:txbx").child("w:txbxContent");
        if (content) res.emplace_back(shape, content);
    }
    return res;
}

Equation Paragraph::add_equation() {
    pugi::xml_node oMath = m_node.append_child("m:oMath");
    return Equation(oMath);
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> res;
    for (pugi::xml_node eq : m_node.children("m:oMath")) {
        res.emplace_back(eq);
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
    for (const auto& r : runs()) {
        if (r.has_image()) res.push_back(r.image_info());
    }
    return res;
}

std::vector<ShapeInfo> Paragraph::shapes() const {
    std::vector<ShapeInfo> res;
    for (const auto& r : runs()) {
        if (r.has_shape()) res.push_back(r.shape_info());
    }
    return res;
}

std::vector<ChartInfo> Paragraph::charts() const {
    std::vector<ChartInfo> res;
    for (const auto& r : runs()) {
        if (r.has_chart()) res.push_back(r.chart_info());
    }
    return res;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    ensure_attr(sp, "w:before").set_value(pt_to_twip(before_pt));
    ensure_attr(sp, "w:after").set_value(pt_to_twip(after_pt));
    ensure_attr(sp, "w:line").set_value(static_cast<long long>(std::round(line_multiplier * 240.0)));
    ensure_attr(sp, "w:lineRule") = "auto";
    sort_pPr(pPr);
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    switch (rule) {
        case LineSpacingRule::Multiple:
            ensure_attr(sp, "w:line").set_value(static_cast<long long>(std::round(value * 240.0)));
            ensure_attr(sp, "w:lineRule") = "auto";
            break;
        case LineSpacingRule::Exact:
            ensure_attr(sp, "w:line").set_value(pt_to_twip(value));
            ensure_attr(sp, "w:lineRule") = "exact";
            break;
        case LineSpacingRule::AtLeast:
            ensure_attr(sp, "w:line").set_value(pt_to_twip(value));
            ensure_attr(sp, "w:lineRule") = "atLeast";
            break;
    }
    sort_pPr(pPr);
}

void Paragraph::set_shading(std::string_view hex_color, ThemeColor theme_color) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node shd = ensure_child(pPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    auto clean = clean_hex(hex_color);
    ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
    if (theme_color != ThemeColor::None) {
        ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme_color);
    }
    sort_pPr(pPr);
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node pbdr = ensure_child(pPr, "w:pBdr");
    const char* tag = "w:bottom";
    switch (pos) {
        case BorderPosition::Top:     tag = "w:top"; break;
        case BorderPosition::Bottom:  tag = "w:bottom"; break;
        case BorderPosition::Left:    tag = "w:left"; break;
        case BorderPosition::Right:   tag = "w:right"; break;
        case BorderPosition::Between: tag = "w:between"; break;
    }
    pugi::xml_node b = ensure_child(pbdr, tag);
    write_border_node(b, border, /*include_space=*/true);
    sort_borders_node(pbdr);
    sort_pPr(pPr);
}

void Paragraph::clear_borders() {
    pugi::xml_node pPr = m_node.child("w:pPr");
    if (pPr) pPr.remove_child("w:pBdr");
}

void Paragraph::add_page_break() {
    add_break(BreakType::Page);
}

void Paragraph::add_break(BreakType type) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node br = r.append_child("w:br");
    switch (type) {
        case BreakType::Page:         ensure_attr(br, "w:type") = "page"; break;
        case BreakType::Column:       ensure_attr(br, "w:type") = "column"; break;
        case BreakType::TextWrapping: ensure_attr(br, "w:type") = "textWrapping"; break;
    }
}

bool Paragraph::has_page_break() const noexcept {
    if (check_openxml_toggle(m_node.child("w:pPr").child("w:pageBreakBefore"))) return true;
    for (pugi::xml_node r : m_node.children("w:r")) {
        for (pugi::xml_node br : r.children("w:br")) {
            if (std::strcmp(br.attribute("w:type").as_string(), "page") == 0) return true;
        }
    }
    return false;
}

void Paragraph::set_page_break_before(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:pageBreakBefore");
    else pPr.remove_child("w:pageBreakBefore");
    sort_pPr(pPr);
}

bool Paragraph::page_break_before() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:pageBreakBefore"));
}

void Paragraph::set_keep_with_next(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:keepNext");
    else pPr.remove_child("w:keepNext");
    sort_pPr(pPr);
}

bool Paragraph::keep_with_next() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:keepNext"));
}

void Paragraph::set_keep_lines_together(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:keepLines");
    else pPr.remove_child("w:keepLines");
    sort_pPr(pPr);
}

bool Paragraph::keep_lines_together() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:keepLines"));
}

std::vector<HyperlinkInfo> Paragraph::hyperlinks() const {
    std::vector<HyperlinkInfo> res;
    for (pugi::xml_node hl : m_node.children("w:hyperlink")) {
        HyperlinkInfo info;
        info.relationship_id = hl.attribute("r:id").as_string();
        for (const pugi::xpath_node& t : hl.select_nodes(".//w:t")) {
            info.text += t.node().child_value();
        }
        res.push_back(std::move(info));
    }
    return res;
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "PAGE";
    TextRun run(fld.append_child("w:r"));
    run.set_text("1");
    run.set_style(style);
    return run;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "NUMPAGES";
    TextRun run(fld.append_child("w:r"));
    run.set_text("1");
    run.set_style(style);
    return run;
}

void Paragraph::add_page_number_fields(std::string_view prefix,
                                        std::string_view infix,
                                        std::string_view suffix,
                                        const TextStyle& style) {
    if (!prefix.empty()) add_run(prefix, style);
    add_page_number(style);
    if (!infix.empty()) add_run(infix, style);
    add_total_pages(style);
    if (!suffix.empty()) add_run(suffix, style);
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node ind = ensure_child(pPr, "w:ind");
    if (left_pt > 0.0) ensure_attr(ind, "w:left").set_value(pt_to_twip(left_pt));
    else ind.remove_attribute("w:left");

    if (right_pt > 0.0) ensure_attr(ind, "w:right").set_value(pt_to_twip(right_pt));
    else ind.remove_attribute("w:right");

    if (first_line_pt > 0.0) {
        ensure_attr(ind, "w:firstLine").set_value(pt_to_twip(first_line_pt));
        ind.remove_attribute("w:hanging");
    } else if (first_line_pt < 0.0) {
        ensure_attr(ind, "w:hanging").set_value(pt_to_twip(-first_line_pt));
        ind.remove_attribute("w:firstLine");
    } else {
        ind.remove_attribute("w:firstLine");
        ind.remove_attribute("w:hanging");
    }
    sort_pPr(pPr);
}

} // namespace docxlite