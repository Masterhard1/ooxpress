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

namespace ooxpress {

using namespace detail;

namespace {

[[nodiscard]] std::string xlsx_column_letter(std::size_t col) {
    std::string s;
    while (col > 0) {
        const std::size_t rem = (col - 1) % 26;
        s.insert(s.begin(), static_cast<char>('A' + rem));
        col = (col - 1) / 26;
    }
    return s;
}

[[nodiscard]] std::string xlsx_inline_string_cell(const std::string& ref, std::string_view text) {
    std::string cell = std::format("<c r=\"{}\" t=\"inlineStr\"><is><t", ref);
    if (needs_xml_space_preserve(text)) cell += " xml:space=\"preserve\"";
    cell += ">";
    cell += escape_xml(text);
    cell += "</t></is></c>";
    return cell;
}

[[nodiscard]] std::string xlsx_number_cell(const std::string& ref, double value) {
    const double safe = std::isfinite(value) ? value : 0.0;
    return std::format("<c r=\"{}\"><v>{}</v></c>", ref, safe);
}

// Builds a minimal OOXML workbook (xlsx) with the chart data: categories in column A,
// series names in row 1, series values in columns B, C, ...
[[nodiscard]] std::vector<std::uint8_t> build_embedded_xlsx(const ChartData& chart) {
    std::size_t row_count = chart.categories.size();
    for (const auto& s : chart.series) {
        row_count = std::max(row_count, s.values.size());
    }

    std::string sheet =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<sheetData>";
    sheet += "<row r=\"1\">";
    sheet += xlsx_inline_string_cell("A1", "Category");
    for (std::size_t j = 0; j < chart.series.size(); ++j) {
        sheet += xlsx_inline_string_cell(xlsx_column_letter(j + 2) + "1", chart.series[j].name);
    }
    sheet += "</row>";
    for (std::size_t i = 0; i < row_count; ++i) {
        const std::string row_num = std::to_string(i + 2);
        sheet += std::format("<row r=\"{}\">", row_num);
        if (i < chart.categories.size()) {
            sheet += xlsx_inline_string_cell("A" + row_num, chart.categories[i]);
        }
        for (std::size_t j = 0; j < chart.series.size(); ++j) {
            if (i < chart.series[j].values.size()) {
                sheet += xlsx_number_cell(xlsx_column_letter(j + 2) + row_num, chart.series[j].values[i]);
            }
        }
        sheet += "</row>";
    }
    sheet += "</sheetData></worksheet>";

    const std::string content_types =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet1.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
        "</Types>";
    const std::string root_rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"xl/workbook.xml\"/>"
        "</Relationships>";
    const std::string workbook =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<sheets><sheet name=\"Sheet1\" sheetId=\"1\" r:id=\"rId1\"/></sheets>"
        "</workbook>";
    const std::string workbook_rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" "
        "Target=\"worksheets/sheet1.xml\"/>"
        "</Relationships>";

    std::vector<std::uint8_t> out;
    ZipWriterGuard writer;
    if (!writer.open_vector(out, 4096)) return {};
    auto add_part = [&](const char* name, const std::string& data) -> bool {
        return mz_zip_writer_add_mem(writer.ptr(), name, data.data(), data.size(), kZipCompression) != 0;
    };
    if (!add_part("[Content_Types].xml", content_types) ||
        !add_part("_rels/.rels", root_rels) ||
        !add_part("xl/workbook.xml", workbook) ||
        !add_part("xl/_rels/workbook.xml.rels", workbook_rels) ||
        !add_part("xl/worksheets/sheet1.xml", sheet)) {
        return {};
    }
    if (!writer.finalize() || !writer.close()) return {};
    return out;
}

} // namespace

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    if (!m_impl || !target_paragraph) return false;
    // The chart and its relationship live in this document: a foreign anchor paragraph would insert
    // a reference to a nonexistent part into another document's DOM
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return false;
    }
    // Negative / NaN / infinite sizes used to produce a zero-size invisible chart silently
    if (!std::isfinite(chart.width_px) || !std::isfinite(chart.height_px) ||
        chart.width_px <= 0.0 || chart.height_px <= 0.0) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "chart width and height must be positive finite numbers");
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

    const std::string workbook_name = std::format("Microsoft_Excel_Worksheet{}.xlsx", uid);
    c.workbook_rel_id = "rId1";
    c.workbook_archive_path = std::format("word/embeddings/{}", workbook_name);
    c.workbook_target = std::format("../embeddings/{}", workbook_name);
    c.workbook_data = build_embedded_xlsx(chart);
    const bool embed = !c.workbook_data.empty();
    if (!embed) {
        c.workbook_rel_id.clear();
        c.workbook_archive_path.clear();
        c.workbook_target.clear();
    }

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
        const std::string col = xlsx_column_letter(s_idx + 2);
        xml += std::format(
            "        <c:ser>\n"
            "          <c:idx val=\"{}\"/><c:order val=\"{}\"/>\n",
            s_idx, s_idx
        );
        if (embed) {
            xml += std::format(
                "          <c:tx><c:strRef><c:f>Sheet1!${}$1</c:f>"
                "<c:strCache><c:ptCount val=\"1\"/><c:pt idx=\"0\"><c:v>{}</c:v></c:pt></c:strCache>"
                "</c:strRef></c:tx>\n",
                col, escape_xml(s.name)
            );
        } else {
            xml += std::format("          <c:tx><c:v>{}</c:v></c:tx>\n", escape_xml(s.name));
        }

        if (embed && !chart.categories.empty()) {
            xml += std::format(
                "          <c:cat><c:strRef><c:f>Sheet1!$A$2:$A${}</c:f>"
                "<c:strCache><c:ptCount val=\"{}\"/>\n",
                chart.categories.size() + 1, chart.categories.size()
            );
            for (size_t i = 0; i < chart.categories.size(); ++i) {
                xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, escape_xml(chart.categories[i]));
            }
            xml += "          </c:strCache></c:strRef></c:cat>\n";
        } else {
            xml += std::format(
                "          <c:cat><c:strLit><c:ptCount val=\"{}\"/>\n",
                chart.categories.size()
            );
            for (size_t i = 0; i < chart.categories.size(); ++i) {
                xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, escape_xml(chart.categories[i]));
            }
            xml += "          </c:strLit></c:cat>\n";
        }

        if (embed && !s.values.empty()) {
            xml += std::format(
                "          <c:val><c:numRef><c:f>Sheet1!${}$2:${}${}</c:f>"
                "<c:numCache><c:formatCode>General</c:formatCode><c:ptCount val=\"{}\"/>\n",
                col, col, s.values.size() + 1, s.values.size()
            );
            for (size_t i = 0; i < s.values.size(); ++i) {
                const double val = std::isfinite(s.values[i]) ? s.values[i] : 0.0;
                xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, val);
            }
            xml += "          </c:numCache></c:numRef></c:val>\n";
        } else {
            xml += std::format(
                "          <c:val><c:numLit><c:ptCount val=\"{}\"/>\n",
                s.values.size()
            );
            for (size_t i = 0; i < s.values.size(); ++i) {
                const double val = std::isfinite(s.values[i]) ? s.values[i] : 0.0;
                xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, val);
            }
            xml += "          </c:numLit></c:val>\n";
        }
        xml += "        </c:ser>\n";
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
        "  </c:chart>\n";
    if (embed) {
        xml += std::format(
            "  <c:externalData r:id=\"{}\"><c:autoUpdate val=\"0\"/></c:externalData>\n",
            c.workbook_rel_id
        );
    }
    xml += "</c:chartSpace>\n";

    if (is_valid_utf8_xml(xml)) {
        c.xml_content = std::move(xml);
    } else {
        c.xml_content = sanitize_utf8_xml(xml);
    }
    c.parsed = parse_chart_xml(c.xml_content);
    c.parsed.width_px = c.width_px;
    c.parsed.height_px = c.height_px;

    m_impl->m_removed_archive_files.erase(ascii_lower_key(c.archive_path));
    if (embed) {
        m_impl->m_removed_archive_files.erase(ascii_lower_key(c.workbook_archive_path));
        const std::filesystem::path chart_path(c.archive_path);
        m_impl->m_removed_archive_files.erase(ascii_lower_key(std::format(
            "{}/_rels/{}.rels",
            path_to_utf8(chart_path.parent_path()),
            path_to_utf8(chart_path.filename()))));
    }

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
    const std::string_view chart_alt = trim_ascii_whitespace(chart.alt_text);
    if (!chart_alt.empty()) {
        set_attr_utf8(docPr, "descr", chart_alt);
        set_attr_utf8(docPr, "title", chart_alt);
    }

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
    if (!add_chart(p, chart)) {
        remove_paragraph(p);
        return Paragraph{};
    }
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> all;
    if (!m_impl || !m_impl->m_body) return all;

    auto collect_from_root = [&](pugi::xml_node root, std::string_view owner_part) {
        if (!root) return;
        for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
            auto cs = Paragraph(to_handle(p_node), self_anchor()).charts();
            for (auto& info : cs) {
                // Look up by (owner_part, rel_id) first: rel_id is unique only within a part
                const Impl::EmbeddedChart* emb =
                    m_impl->find_chart_for_part(owner_part, info.relationship_id);
                if (!emb) emb = m_impl->find_chart_for_part(kMainDocPart, info.relationship_id);
                if (!emb) emb = m_impl->find_chart(info.relationship_id);
                if (emb) {
                    info.archive_path = emb->archive_path;
                    info.title = emb->parsed.title;
                    info.type = emb->parsed.type;
                }
                all.push_back(std::move(info));
            }
        }
    };

    collect_from_root(m_impl->m_body, kMainDocPart);
    // Charts referenced from secondary parts (headers, footers, notes, comments) are part of
    // the document too: traverse every part (same xml_doc shared by several relationships once)
    StringSet seen_parts;
    for (const auto& entry : m_impl->m_header_footers) {
        if (!entry.xml_doc) continue;
        if (!seen_parts.insert(entry.archive_path).second) continue;
        pugi::xml_node root;
        for (pugi::xml_node n = entry.xml_doc->first_child(); n; n = n.next_sibling()) {
            if (n.type() == pugi::node_element) {
                root = n;
                break;
            }
        }
        collect_from_root(root, entry.archive_path);
    }
    if (m_impl->m_has_footnotes_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes"), "word/footnotes.xml");
    }
    if (m_impl->m_has_endnotes_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes"), "word/endnotes.xml");
    }
    if (m_impl->m_has_comments_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_comments_doc, "comments"), "word/comments.xml");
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

} // namespace ooxpress
