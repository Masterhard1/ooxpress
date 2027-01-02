// Structured document export: Markdown (GFM), HTML, and JSON.
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

// Collects top-level body blocks (w:p / w:tbl), descending into block-level content controls
// (w:sdt / w:sdtContent): paragraphs and tables inside a content control are part of the
// document body and are exported like ordinary blocks.
void collect_export_blocks(pugi::xml_node container, std::vector<pugi::xml_node>& out, std::size_t depth = 0) {
    if (!container || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : container.children()) {
        if (c.type() != pugi::node_element) continue;
        const std::string_view name = c.name();
        if (name == "w:sdt") {
            if (pugi::xml_node content = c.child("w:sdtContent")) {
                collect_export_blocks(content, out, depth + 1);
            }
        } else if (name == "w:sdtContent") {
            collect_export_blocks(c, out, depth + 1);
        } else if (name == "w:p" || name == "w:tbl") {
            out.push_back(c);
        }
    }
}

struct ExportRun {
    std::string text;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool code = false;
    std::string link;
    std::string tooltip;
};

[[nodiscard]] bool rpr_toggle(pugi::xml_node rPr, const char* tag) {
    if (!rPr) return false;
    return check_openxml_toggle(rPr.child(tag));
}

[[nodiscard]] bool rpr_underline(pugi::xml_node rPr) {
    if (!rPr) return false;
    pugi::xml_node u = rPr.child("w:u");
    if (!u) return false;
    const std::string_view val = u.attribute("w:val").as_string();
    return !(val == "none" || val == "false" || val == "0");
}

[[nodiscard]] bool rpr_monospace(pugi::xml_node rPr) {
    if (!rPr) return false;
    pugi::xml_node fonts = rPr.child("w:rFonts");
    if (!fonts) return false;
    const std::string_view ascii = fonts.attribute("w:ascii").as_string();
    if (ascii.empty()) return false;
    std::string lower(ascii);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("consolas") != std::string::npos || lower.find("courier") != std::string::npos ||
           lower.find("mono") != std::string::npos || lower.find("menlo") != std::string::npos;
}

template <typename ImplT>
[[nodiscard]] std::string hyperlink_target(pugi::xml_node hyperlink, const ImplT& impl) {
    if (pugi::xml_attribute anchor = hyperlink.attribute("w:anchor"); anchor && *anchor.as_string()) {
        return std::format("#{}", anchor.as_string());
    }
    if (pugi::xml_attribute rid = hyperlink.attribute("r:id"); rid && *rid.as_string()) {
        const std::string_view id = rid.as_string();
        for (const auto& hl : impl.m_hyperlinks) {
            if (hl.rel_id == id && hl.owner_part == kMainDocPart) return hl.url;
        }
        for (const auto& hl : impl.m_hyperlinks) {
            if (hl.rel_id == id) return hl.url;
        }
    }
    return {};
}

void append_export_run(std::vector<ExportRun>& out, std::string text,
                       bool bold, bool italic, bool underline, bool strike, bool code,
                       const std::string& link, const std::string& tooltip) {
    if (text.empty()) return;
    if (!out.empty()) {
        ExportRun& last = out.back();
        if (last.bold == bold && last.italic == italic && last.underline == underline &&
            last.strike == strike && last.code == code && last.link == link && last.tooltip == tooltip) {
            last.text += text;
            return;
        }
    }
    ExportRun run;
    run.text = std::move(text);
    run.bold = bold;
    run.italic = italic;
    run.underline = underline;
    run.strike = strike;
    run.code = code;
    run.link = link;
    run.tooltip = tooltip;
    out.push_back(std::move(run));
}

template <typename ImplT>
void collect_runs_recursive(pugi::xml_node node,
                            const ImplT& impl,
                            const std::string& link,
                            const std::string& tooltip,
                            std::vector<ExportRun>& out,
                            std::size_t depth = 0) {
    if (!node || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : node.children()) {
        const std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" || name == "w:drawing" || name == "w:pict" ||
            name == "wps:txbx" || name == "w:txbxContent") {
            continue;
        }
        if (name == "w:hyperlink") {
            const std::string href = hyperlink_target(c, impl);
            std::string link_tooltip = c.attribute("w:tooltip").as_string();
            collect_runs_recursive(c, impl, href, link_tooltip, out, depth + 1);
            continue;
        }
        if (name == "w:r") {
            pugi::xml_node rPr = c.child("w:rPr");
            const bool bold = rpr_toggle(rPr, "w:b");
            const bool italic = rpr_toggle(rPr, "w:i");
            const bool underline = rpr_underline(rPr);
            const bool strike = rpr_toggle(rPr, "w:strike") || rpr_toggle(rPr, "w:dstrike");
            const bool code = rpr_monospace(rPr);
            for (pugi::xml_node rc : c.children()) {
                const std::string_view rname = rc.name();
                if (rname == "w:t") {
                    append_export_run(out, rc.child_value(), bold, italic, underline, strike, code, link, tooltip);
                } else if (rname == "w:tab") {
                    append_export_run(out, "\t", bold, italic, underline, strike, code, link, tooltip);
                } else if (rname == "w:br" || rname == "w:cr") {
                    append_export_run(out, "\n", bold, italic, underline, strike, code, link, tooltip);
                }
            }
            continue;
        }
        if (name == "w:ins" || name == "w:moveTo" || name == "w:smartTag" || name == "w:fldSimple" ||
            name == "w:sdt" || name == "w:sdtContent" || name == "w:customXml") {
            collect_runs_recursive(c, impl, link, tooltip, out, depth + 1);
        }
    }
}

template <typename ImplT>
[[nodiscard]] std::vector<ExportRun> collect_paragraph_runs(pugi::xml_node p, const ImplT& impl) {
    std::vector<ExportRun> runs;
    collect_runs_recursive(p, impl, {}, {}, runs);
    return runs;
}

[[nodiscard]] std::string runs_plain_text(const std::vector<ExportRun>& runs) {
    std::string text;
    for (const ExportRun& r : runs) text += r.text;
    return text;
}

[[nodiscard]] std::string escape_html(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

[[nodiscard]] std::string escape_html_attr(std::string_view s) {
    return escape_html(s);
}

// Escapes text so that it survives a Markdown -> DOCX -> Markdown round trip unchanged:
// inline special characters, and block markers (#, -, +, "1." / "1)") that would otherwise be
// reinterpreted as a heading, list item or horizontal rule when the text starts a line
[[nodiscard]] std::string markdown_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    bool line_has_content = false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\n') {
            out += "  \n";
            line_has_content = false;
            continue;
        }
        if (!line_has_content && c != ' ' && c != '\t') {
            line_has_content = true;
            if (c == '#' || c == '-' || c == '+') {
                out.push_back('\\');
                out.push_back(c);
                continue;
            }
            if (c >= '0' && c <= '9') {
                std::size_t j = i;
                while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
                if (j + 1 < s.size() && (s[j] == '.' || s[j] == ')') &&
                    (s[j + 1] == ' ' || s[j + 1] == '\t')) {
                    out.append(s, i, j - i);
                    out.push_back('\\');
                    out.push_back(s[j]);
                    i = j;
                    continue;
                }
            }
        }
        if (c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' || c == ']' || c == '<' ||
            c == '>' || c == '~' || c == '&') {
            out.push_back('\\');
            out.push_back(c);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

[[nodiscard]] std::string markdown_inline(const std::vector<ExportRun>& runs, const ExportOptions& options) {
    std::string out;
    for (const ExportRun& r : runs) {
        std::string text = markdown_escape(r.text);
        if (!options.inline_formatting) {
            out += text;
            continue;
        }
        if (r.strike) text = "~~" + text + "~~";
        if (r.bold && r.italic) text = "***" + text + "***";
        else if (r.bold) text = "**" + text + "**";
        else if (r.italic) text = "*" + text + "*";
        const bool has_link = !r.link.empty() && options.links;
        if (r.underline && !has_link) text = "<u>" + text + "</u>";
        if (has_link) {
            std::string url = r.link;
            // Parentheses inside URLs break Markdown link destinations: percent-encode them
            std::string safe;
            safe.reserve(url.size() + 8);
            for (char c : url) {
                if (c == '(') safe += "%28";
                else if (c == ')') safe += "%29";
                else if (c == ' ') safe += "%20";
                else safe.push_back(c);
            }
            text = "[" + text + "](" + safe + ")";
        }
        out += text;
    }
    return out;
}

[[nodiscard]] std::string html_inline(const std::vector<ExportRun>& runs, const ExportOptions& options) {
    std::string out;
    for (const ExportRun& r : runs) {
        std::string text = escape_html(r.text);
        // Preserve line breaks inside a paragraph
        std::string with_breaks;
        for (char c : text) {
            if (c == '\n') with_breaks += "<br>";
            else with_breaks.push_back(c);
        }
        text = std::move(with_breaks);
        const bool has_link = !r.link.empty() && options.links;
        if (options.inline_formatting) {
            if (r.code) text = "<code>" + text + "</code>";
            if (r.strike) text = "<s>" + text + "</s>";
            if (r.underline && !has_link) text = "<u>" + text + "</u>";
            if (r.italic) text = "<em>" + text + "</em>";
            if (r.bold) text = "<strong>" + text + "</strong>";
        }
        if (has_link) {
            std::string open = "<a href=\"" + escape_html_attr(r.link) + "\"";
            if (!r.tooltip.empty()) open += " title=\"" + escape_html_attr(r.tooltip) + "\"";
            open += ">";
            text = open + text + "</a>";
        }
        out += text;
    }
    return out;
}

struct ExportTable {
    bool header_row = false;
    std::vector<std::vector<std::vector<ExportRun>>> rows;
};

template <typename ImplT>
[[nodiscard]] ExportTable collect_table(pugi::xml_node tbl, const ImplT& impl) {
    ExportTable table;
    bool first = true;
    for (pugi::xml_node tr : tbl.children("w:tr")) {
        if (first) {
            if (pugi::xml_node trPr = tr.child("w:trPr")) {
                if (check_openxml_toggle(trPr.child("w:tblHeader"))) table.header_row = true;
            }
            if (pugi::xml_node tblPr = tbl.child("w:tblPr")) {
                if (pugi::xml_node look = tblPr.child("w:tblLook")) {
                    const std::string_view first_row = look.attribute("w:firstRow").as_string();
                    if (first_row == "1" || first_row == "true" || first_row == "on") table.header_row = true;
                }
            }
            first = false;
        }
        std::vector<std::vector<ExportRun>> row;
        for (pugi::xml_node tc : tr.children("w:tc")) {
            std::vector<ExportRun> cell_runs;
            bool first_p = true;
            for (pugi::xml_node p : tc.children("w:p")) {
                if (!first_p) append_export_run(cell_runs, "\n", false, false, false, false, false, {}, {});
                first_p = false;
                std::vector<ExportRun> pr = collect_paragraph_runs(p, impl);
                for (ExportRun& run : pr) {
                    append_export_run(cell_runs, std::move(run.text), run.bold, run.italic, run.underline,
                                      run.strike, run.code, run.link, run.tooltip);
                }
            }
            row.push_back(std::move(cell_runs));
        }
        table.rows.push_back(std::move(row));
    }
    return table;
}

[[nodiscard]] std::string table_cell_markdown(const std::vector<ExportRun>& runs) {
    std::string raw;
    for (const ExportRun& r : runs) raw += r.text;
    // Cell text is plain: escape inline/block Markdown markers so the text is not
    // reinterpreted as formatting on re-import
    const std::string escaped = markdown_escape(raw);
    std::string text;
    text.reserve(escaped.size() + 8);
    for (std::size_t i = 0; i < escaped.size(); ++i) {
        const char c = escaped[i];
        if (c == '|') {
            text += "\\|";
        } else if (c == '\n') {
            // markdown_escape marks a hard break with two trailing spaces before '\n'
            if (text.size() >= 2 && text[text.size() - 1] == ' ' && text[text.size() - 2] == ' ') {
                text.resize(text.size() - 2);
            }
            text += "<br>";
        } else {
            text.push_back(c);
        }
    }
    return text;
}

// ---- JSON writer ----

[[nodiscard]] std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += std::format("\\u{:04x}", static_cast<unsigned>(c));
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

class JsonWriter {
    bool m_pretty = true;
    std::string m_out;

public:
    explicit JsonWriter(bool pretty) : m_pretty(pretty) {}

    [[nodiscard]] std::string str(std::string_view s) const { return json_escape(s); }
    void raw(std::string_view s) { m_out += s; }
    void nl(int indent) {
        if (!m_pretty) return;
        m_out.push_back('\n');
        m_out.append(static_cast<std::size_t>(indent) * 2, ' ');
    }
    void sep(bool& first, int indent) {
        if (!first) m_out.push_back(',');
        first = false;
        nl(indent);
    }
    [[nodiscard]] const std::string& get() const noexcept { return m_out; }
};

[[nodiscard]] std::string runs_json(const std::vector<ExportRun>& runs, bool pretty) {
    JsonWriter w(pretty);
    w.raw("[");
    bool first = true;
    for (const ExportRun& r : runs) {
        w.sep(first, 1);
        w.raw("{\"text\":" + w.str(r.text));
        if (r.bold) w.raw(",\"bold\":true");
        if (r.italic) w.raw(",\"italic\":true");
        if (r.underline) w.raw(",\"underline\":true");
        if (r.strike) w.raw(",\"strike\":true");
        if (r.code) w.raw(",\"code\":true");
        if (!r.link.empty()) w.raw(",\"link\":" + w.str(r.link));
        if (!r.tooltip.empty()) w.raw(",\"tooltip\":" + w.str(r.tooltip));
        w.raw("}");
    }
    if (!runs.empty()) w.nl(0);
    w.raw("]");
    return w.get();
}


} // namespace

std::string Document::to_markdown(const ExportOptions& options) const {
    if (!m_impl || !m_impl->m_body) return {};
    std::string out;
    const Document::Impl& impl = *m_impl;
    auto append_blank = [&]() {
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
        out.push_back('\n');
    };

    std::vector<pugi::xml_node> blocks;
    collect_export_blocks(impl.m_body, blocks);
    for (pugi::xml_node c : blocks) {
        const std::string_view name = c.name();
        if (name == "w:tbl" && options.tables) {
            const ExportTable table = collect_table(c, impl);
            if (table.rows.empty()) continue;
            std::size_t cols = 0;
            for (const auto& row : table.rows) cols = std::max(cols, row.size());
            if (cols == 0) continue;
            auto cell_md = [&](const std::vector<std::vector<ExportRun>>& row, std::size_t col) {
                if (col < row.size()) return table_cell_markdown(row[col]);
                return std::string{};
            };
            out += "|";
            for (std::size_t col = 0; col < cols; ++col) {
                out += " " + cell_md(table.rows[0], col) + " |";
            }
            out += "\n|";
            for (std::size_t col = 0; col < cols; ++col) out += " --- |";
            out += "\n";
            for (std::size_t r = 1; r < table.rows.size(); ++r) {
                out += "|";
                for (std::size_t col = 0; col < cols; ++col) {
                    out += " " + cell_md(table.rows[r], col) + " |";
                }
                out += "\n";
            }
            append_blank();
            continue;
        }
        if (name != "w:p") continue;
        Paragraph para(to_handle(c), self_anchor());
        if (!para.is_valid()) continue;
        const int heading = para.heading_level();
        const ListType list_type = para.list_type();
        const int list_level = para.list_level();
        const std::vector<ExportRun> runs = collect_paragraph_runs(c, impl);
        const std::string inline_text = markdown_inline(runs, options);
        if (heading > 0) {
            const int level = std::clamp(heading + options.heading_offset, 1, 6);
            out += std::string(static_cast<std::size_t>(level), '#') + " " + inline_text + "\n\n";
        } else if (list_type != ListType::None && options.lists) {
            const std::string indent(static_cast<std::size_t>(std::clamp(list_level, 0, 8)) * 2, ' ');
            out += indent + (list_type == ListType::Numbered ? "1. " : "- ") + inline_text + "\n";
        } else {
            out += inline_text + "\n\n";
        }
    }
    // collapse trailing newlines to a single one
    while (out.size() >= 2 && out[out.size() - 1] == '\n' && out[out.size() - 2] == '\n') out.pop_back();
    return out;
}

std::string Document::to_html(const ExportOptions& options) const {
    if (!m_impl || !m_impl->m_body) return {};
    const Document::Impl& impl = *m_impl;
    std::string body;
    std::string heading;
    // Stack of currently open list containers (one entry per nesting level)
    std::vector<ListType> open_lists;

    auto close_top_list = [&]() {
        if (open_lists.empty()) return;
        body += (open_lists.back() == ListType::Numbered) ? "</ol>\n" : "</ul>\n";
        open_lists.pop_back();
    };
    auto close_lists = [&]() {
        while (!open_lists.empty()) close_top_list();
    };
    auto open_list_tag = [](ListType type) {
        return type == ListType::Numbered ? "<ol>\n" : "<ul>\n";
    };

    std::vector<pugi::xml_node> blocks;
    collect_export_blocks(impl.m_body, blocks);
    for (pugi::xml_node c : blocks) {
        const std::string_view name = c.name();
        if (name != "w:p" && name != "w:tbl") continue;
        if (name == "w:tbl") {
            close_lists();
            if (!options.tables) {
                const ExportTable table = collect_table(c, impl);
                for (const auto& row : table.rows) {
                    std::string row_text;
                    for (const auto& cell : row) {
                        if (!row_text.empty()) row_text += " | ";
                        row_text += runs_plain_text(cell);
                    }
                    body += "<p>" + escape_html(row_text) + "</p>\n";
                }
                continue;
            }
            const ExportTable table = collect_table(c, impl);
            body += "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\">\n";
            std::size_t start_row = 0;
            if (table.header_row && !table.rows.empty()) {
                body += "<thead><tr>";
                for (const auto& cell : table.rows[0]) {
                    body += "<th>" + html_inline(cell, options) + "</th>";
                }
                body += "</tr></thead>\n";
                start_row = 1;
            }
            body += "<tbody>\n";
            for (std::size_t r = start_row; r < table.rows.size(); ++r) {
                body += "<tr>";
                for (const auto& cell : table.rows[r]) {
                    body += "<td>" + html_inline(cell, options) + "</td>";
                }
                body += "</tr>\n";
            }
            body += "</tbody>\n</table>\n";
            continue;
        }
        Paragraph para(to_handle(c), self_anchor());
        if (!para.is_valid()) continue;
        const std::vector<ExportRun> runs = collect_paragraph_runs(c, impl);
        const int heading_level = para.heading_level();
        const ListType list_type = para.list_type();
        const int list_level = std::clamp(para.list_level(), 0, 8);
        if (list_type != ListType::None && options.lists) {
            const std::size_t want_depth = static_cast<std::size_t>(list_level) + 1;
            while (open_lists.size() > want_depth) close_top_list();
            if (open_lists.size() == want_depth && open_lists.back() != list_type) close_top_list();
            while (open_lists.size() < want_depth) {
                open_lists.push_back(list_type);
                body += open_list_tag(list_type);
            }
            body += "<li>" + html_inline(runs, options) + "</li>\n";
            continue;
        }
        close_lists();
        if (heading_level > 0) {
            const int level = std::clamp(heading_level + options.heading_offset, 1, 6);
            body += std::format("<h{}>{}</h{}>\n", level, html_inline(runs, options), level);
            if (heading.empty()) heading = runs_plain_text(runs);
        } else {
            body += "<p>" + html_inline(runs, options) + "</p>\n";
        }
    }
    close_lists();
    if (!options.html_full_document) return body;
    std::string title = properties().title;
    if (title.empty()) title = heading;
    if (title.empty()) title = "Document";
    std::string html = "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<title>";
    html += escape_html(title);
    html += "</title>\n</head>\n<body>\n";
    html += body;
    html += "</body>\n</html>\n";
    return html;
}

std::string Document::to_json(const ExportOptions& options) const {
    if (!m_impl || !m_impl->m_body) return "{}";
    const Document::Impl& impl = *m_impl;
    const bool pretty = options.json_pretty;
    JsonWriter w(pretty);
    w.raw("{");
    bool first_root = true;
    w.sep(first_root, 1);
    w.raw("\"title\":" + w.str(properties().title));
    w.raw(",");
    if (pretty) w.raw("\n  ");
    w.raw("\"blocks\":[");

    bool first_block = true;
    bool first_heading = true;
    bool first_link = true;
    bool first_list = true;
    std::string headings_json;
    std::string links_json;
    std::string lists_json;

    auto add_heading_json = [&](int level, std::string_view text) {
        JsonWriter hw(pretty);
        if (!first_heading) hw.raw(",");
        first_heading = false;
        if (pretty) hw.raw("\n    ");
        hw.raw("{\"level\":" + std::to_string(level) + ",\"text\":" + hw.str(text) + "}");
        headings_json += hw.get();
    };
    auto add_link_json = [&](std::string_view text, std::string_view url) {
        JsonWriter lw(pretty);
        if (!first_link) lw.raw(",");
        first_link = false;
        if (pretty) lw.raw("\n    ");
        lw.raw("{\"text\":" + lw.str(text) + ",\"url\":" + lw.str(url) + "}");
        links_json += lw.get();
    };
    auto add_list_json = [&](const char* type, int level, std::string_view text) {
        JsonWriter lw(pretty);
        if (!first_list) lw.raw(",");
        first_list = false;
        if (pretty) lw.raw("\n    ");
        lw.raw(std::string("{\"type\":") + lw.str(type) + ",\"level\":" + std::to_string(level) +
               ",\"text\":" + lw.str(text) + "}");
        lists_json += lw.get();
    };
    auto collect_links = [&](const std::vector<ExportRun>& runs) {
        for (const ExportRun& r : runs) {
            if (!r.link.empty()) {
                const std::string_view text = trim_ascii_whitespace(r.text);
                if (!text.empty()) add_link_json(text, r.link);
            }
        }
    };

    std::vector<pugi::xml_node> blocks;
    collect_export_blocks(impl.m_body, blocks);
    for (pugi::xml_node c : blocks) {
        const std::string_view name = c.name();
        if (name == "w:p") {
            Paragraph para(to_handle(c), self_anchor());
            if (!para.is_valid()) continue;
            const std::vector<ExportRun> runs = collect_paragraph_runs(c, impl);
            const std::string text = runs_plain_text(runs);
            const int heading = para.heading_level();
            const ListType list_type = para.list_type();
            const int list_level = std::clamp(para.list_level(), 0, 8);
            collect_links(runs);
            if (heading > 0) add_heading_json(heading, trim_ascii_whitespace(text));

            JsonWriter bw(pretty);
            if (!first_block) bw.raw(",");
            first_block = false;
            bw.nl(2);
            if (heading > 0) {
                bw.raw("{\"type\":\"heading\",\"level\":" + std::to_string(heading));
            } else if (list_type != ListType::None) {
                bw.raw("{\"type\":\"list_item\",\"list_type\":");
                bw.raw(list_type == ListType::Numbered ? "\"numbered\"" : "\"bullet\"");
                bw.raw(",\"level\":" + std::to_string(list_level));
                add_list_json(list_type == ListType::Numbered ? "numbered" : "bullet", list_level,
                              trim_ascii_whitespace(text));
            } else {
                bw.raw("{\"type\":\"paragraph\"");
            }
            bw.raw(",\"text\":" + bw.str(text));
            bw.raw(",\"runs\":" + runs_json(runs, pretty));
            bw.raw("}");
            w.raw(bw.get());
        } else if (name == "w:tbl") {
            const ExportTable table = collect_table(c, impl);
            JsonWriter bw(pretty);
            if (!first_block) bw.raw(",");
            first_block = false;
            bw.nl(2);
            bw.raw("{\"type\":\"table\",\"header_row\":");
            bw.raw(table.header_row ? "true" : "false");
            bw.raw(",\"rows\":[");
            bool first_row = true;
            for (const auto& row : table.rows) {
                if (!first_row) bw.raw(",");
                first_row = false;
                bw.nl(3);
                bw.raw("[");
                bool first_cell = true;
                for (const auto& cell : row) {
                    if (!first_cell) bw.raw(",");
                    first_cell = false;
                    collect_links(cell);
                    bw.raw("{\"text\":" + bw.str(runs_plain_text(cell)) +
                           ",\"runs\":" + runs_json(cell, pretty) + "}");
                }
                bw.raw("]");
            }
            if (!table.rows.empty()) bw.nl(2);
            bw.raw("]}");
            w.raw(bw.get());
        }
    }
    if (!first_block) w.nl(1);
    w.raw("],");
    if (pretty) w.raw("\n  ");
    w.raw("\"headings\":[" + headings_json + (headings_json.empty() || !pretty ? "" : "\n  ") + "],");
    if (pretty) w.raw("\n  ");
    w.raw("\"links\":[" + links_json + (links_json.empty() || !pretty ? "" : "\n  ") + "],");
    if (pretty) w.raw("\n  ");
    w.raw("\"lists\":[" + lists_json + (lists_json.empty() || !pretty ? "" : "\n  ") + "]");
    if (pretty) w.raw("\n");
    w.raw("}");
    return w.get();
}

} // namespace ooxpress
