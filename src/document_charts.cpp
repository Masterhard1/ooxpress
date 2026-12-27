// Charts and simple objects: add_chart/charts/extract_chart_data,
// add_text_box/add_equation/add_symbol/add_shape.
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace docxlite {

using namespace detail;

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    if (!m_impl || !target_paragraph) return false;
    // The chart and its relationship live in this document: a foreign anchor paragraph would insert
    // a reference to a nonexistent part into another document's DOM
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return false;
    }
    const std::size_t uid = next_docpr_id();
    Impl::EmbeddedChart c;
    c.rel_id = std::format("rIdChart{}", uid);
    std::string fname = std::format("chart{}.xml", uid);
    c.target_in_word = std::format("charts/{}", fname);
    c.archive_path = std::format("word/{}", c.target_in_word);
    c.width_px = chart.width_px;
    c.height_px = chart.height_px;

    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">\n"
        "  <c:chart>\n";

    if (!chart.title.empty()) {
        xml += std::format(
            "    <c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>{}</a:t></a:r></a:p></c:rich></c:tx>"
            "<c:layout/><c:overlay val=\"0\"/></c:title>\n"
            "    <c:autoTitleDeleted val=\"0\"/>\n",
            escape_xml(chart.title)
        );
    } else {
        xml += "    <c:autoTitleDeleted val=\"1\"/>\n";
    }

    xml += "    <c:plotArea>\n      <c:layout/>\n";

    if (chart.type == ChartType::Bar) {
        xml += "      <c:barChart>\n        <c:barDir val=\"col\"/><c:grouping val=\"clustered\"/><c:varyColors val=\"0\"/>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "      <c:lineChart>\n        <c:grouping val=\"standard\"/><c:varyColors val=\"0\"/>\n";
    } else {
        // Per dml-chart.xsd (CT_PieChart): c:varyColors goes BEFORE c:ser, and c:firstSliceAng goes strictly AFTER all c:ser
        xml += "      <c:pieChart>\n        <c:varyColors val=\"1\"/>\n";
    }

    for (size_t s_idx = 0; s_idx < chart.series.size(); ++s_idx) {
        const auto& s = chart.series[s_idx];
        xml += std::format(
            "        <c:ser>\n"
            "          <c:idx val=\"{}\"/><c:order val=\"{}\"/>\n"
            "          <c:tx><c:v>{}</c:v></c:tx>\n"
            "          <c:cat><c:strLit><c:ptCount val=\"{}\"/>\n",
            s_idx, s_idx, escape_xml(s.name), chart.categories.size()
        );
        for (size_t i = 0; i < chart.categories.size(); ++i) {
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, escape_xml(chart.categories[i]));
        }
        xml += std::format(
            "          </c:strLit></c:cat>\n"
            "          <c:val><c:numLit><c:ptCount val=\"{}\"/>\n",
            s.values.size()
        );
        for (size_t i = 0; i < s.values.size(); ++i) {
            const double val = std::isfinite(s.values[i]) ? s.values[i] : 0.0;
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, val);
        }
        xml += "          </c:numLit></c:val>\n        </c:ser>\n";
    }

    if (chart.type == ChartType::Bar) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:barChart>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:lineChart>\n";
    } else {
        xml += "        <c:firstSliceAng val=\"0\"/>\n      </c:pieChart>\n";
    }

    if (chart.type != ChartType::Pie) {
        xml +=
            "      <c:catAx><c:axId val=\"1\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling>"
            "<c:delete val=\"0\"/><c:axPos val=\"b\"/><c:tickLblPos val=\"nextTo\"/>"
            "<c:crossAx val=\"2\"/><c:crosses val=\"autoZero\"/><c:auto val=\"1\"/><c:lblAlgn val=\"ctr\"/><c:lblOffset val=\"100\"/></c:catAx>\n"
            "      <c:valAx><c:axId val=\"2\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling>"
            "<c:delete val=\"0\"/><c:axPos val=\"l\"/><c:tickLblPos val=\"nextTo\"/>"
            "<c:crossAx val=\"1\"/><c:crosses val=\"autoZero\"/><c:crossBetween val=\"between\"/></c:valAx>\n";
    }

    xml +=
        "    </c:plotArea>\n"
        "    <c:legend><c:legendPos val=\"r\"/><c:layout/><c:overlay val=\"0\"/></c:legend>\n"
        "    <c:plotVisOnly val=\"1\"/>\n"
        "    <c:dispBlanksAs val=\"gap\"/>\n"
        "  </c:chart>\n"
        "</c:chartSpace>\n";

    if (is_valid_utf8_xml(xml)) {
        c.xml_content = std::move(xml);
    } else {
        c.xml_content = sanitize_utf8_xml(xml);
    }
    c.parsed = parse_chart_xml(c.xml_content);
    c.parsed.width_px = c.width_px;
    c.parsed.height_px = c.height_px;

    m_impl->m_removed_archive_files.erase(ascii_lower_key(c.archive_path));

    pugi::xml_node target_p = to_node(target_paragraph.raw_handle());
    c.in_secondary_part = m_impl->register_relationship_for_node(
        target_p,
        c.rel_id,
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart",
        c.target_in_word,
        "",
        c.owner_part
    );

    pugi::xml_node r = target_p.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(chart.width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(chart.height_px));

    pugi::xml_node eff_ext = inline_node.append_child("wp:effectExtent");
    ensure_attr(eff_ext, "l") = "0";
    ensure_attr(eff_ext, "t") = "0";
    ensure_attr(eff_ext, "r") = "0";
    ensure_attr(eff_ext, "b") = "0";

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(docPr, "name") = "Chart";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    pugi::xml_node locks = cNv.append_child("a:graphicFrameLocks");
    ensure_attr(locks, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    ensure_attr(locks, "noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/chart";

    pugi::xml_node chartNode = graphicData.append_child("c:chart");
    ensure_attr(chartNode, "xmlns:c") = "http://schemas.openxmlformats.org/drawingml/2006/chart";
    ensure_attr(chartNode, "xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ensure_attr(chartNode, "r:id") = c.rel_id.c_str();

    m_impl->m_charts.push_back(std::move(c));
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

Paragraph Document::add_chart(const ChartData& chart, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_chart(p, chart);
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> all;
    if (!m_impl || !m_impl->m_body) return all;

    for (pugi::xml_node p_node : collect_descendant_paragraphs(m_impl->m_body)) {
        auto cs = Paragraph(to_handle(p_node), self_anchor()).charts();
        for (auto& info : cs) {
            for (const auto& emb : m_impl->m_charts) {
                if (emb.owner_part == kMainDocPart && emb.rel_id == info.relationship_id) {
                    info.archive_path = emb.archive_path;
                    break;
                }
            }
            if (const Impl::EmbeddedChart* emb = m_impl->find_chart(info.relationship_id)) {
                info.title = emb->parsed.title;
                info.type = emb->parsed.type;
            }
            all.push_back(std::move(info));
        }
    }
    return all;
}

ChartData Document::extract_chart_data(std::string_view rel_id_or_archive_path) const {
    if (!m_impl) return ChartData{};
    // Data was parsed once when the record was created (load_from_zip_reader / add_chart) —
    // here there is only the record lookup and copying of the ready result
    if (const Impl::EmbeddedChart* c = m_impl->find_chart(rel_id_or_archive_path)) {
        ChartData cd = c->parsed;
        cd.width_px = c->width_px;
        cd.height_px = c->height_px;
        return cd;
    }
    return ChartData{};
}

TextBox Document::add_text_box(const TextBoxOptions& options, Alignment align) {
    if (!m_impl) return TextBox{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_text_box(options);
}

Equation Document::add_equation(Alignment align) {
    if (!m_impl) return Equation{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_equation();
}

Paragraph Document::add_symbol(Symbol sym, const TextStyle& style, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_symbol(sym, style);
    return p;
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
}

} // namespace docxlite
