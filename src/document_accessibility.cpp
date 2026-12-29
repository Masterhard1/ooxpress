// Accessibility audit: Document::check_accessibility().
// The audit is read-only: it inspects the DOM (body, headers/footers, footnotes, endnotes,
// comments) and document properties, and never mutates the document.
#include "detail/document_impl.hpp"

#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace ooxpress {

using namespace detail;

namespace {

struct AuditState {
    std::vector<AccessibilityIssue>& issues;
    std::size_t table_counter = 0;

    void add(AccessibilityIssueKind kind, std::string_view location, std::string detail) {
        issues.push_back(AccessibilityIssue{kind, std::string(location), std::move(detail)});
    }
};

// Word marks decorative images with the adec:decorative extension inside wp:docPr/a:extLst
[[nodiscard]] bool docpr_is_decorative(pugi::xml_node docPr) {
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

[[nodiscard]] bool is_watermark_shape(pugi::xml_node shape) {
    const std::string_view id = shape.attribute("id").as_string();
    if (id.starts_with("PowerPlusWatermark")) return true;
    return std::string_view(shape.attribute("type").as_string()) == "#_x0000_t136";
}

// Text boxes carry their content as regular paragraphs and are not flagged as unlabeled shapes
[[nodiscard]] bool is_text_box_shape(pugi::xml_node shape) {
    if (std::string_view(shape.attribute("type").as_string()) == "#_x0000_t202") return true;
    return std::string_view(shape.attribute("id").as_string()).starts_with("TextBox_");
}

[[nodiscard]] bool is_alt_text_present(std::string_view text) noexcept {
    return !trim_ascii_whitespace(text).empty();
}

void audit_alt_text(AuditState& st, pugi::xml_node root, std::string_view location) {
    if (!root) return;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        const std::string_view name = cur.name();
        if (name == "wp:docPr") {
            pugi::xml_node frame = cur.parent();
            if (!frame) return;
            const bool is_image = static_cast<bool>(find_descendant(frame, "pic:pic"));
            const bool is_chart = static_cast<bool>(find_descendant(frame, "c:chart"));
            if (!is_image && !is_chart) return;
            std::string descr = cur.attribute("descr").as_string();
            if (descr.empty() && is_image) {
                for_each_descendant(frame, [&](pugi::xml_node n) {
                    if (descr.empty() && std::strcmp(n.name(), "pic:cNvPr") == 0) {
                        descr = n.attribute("descr").as_string();
                    }
                });
            }
            if (is_alt_text_present(descr) || docpr_is_decorative(cur)) return;
            std::string obj_name = cur.attribute("name").as_string();
            if (obj_name.empty()) obj_name = std::format("id={}", cur.attribute("id").as_string());
            st.add(AccessibilityIssueKind::MissingAltText, location,
                   std::format("{} \"{}\" has no alt text and is not marked decorative",
                               is_image ? "image" : "chart", obj_name));
            return;
        }
        // VML shapes/images: alt text lives in the "alt" (or legacy o:title) attribute
        if (name == "v:shape" || name == "v:rect" || name == "v:roundrect" ||
            name == "v:oval" || name == "v:line") {
            if (is_watermark_shape(cur) || is_text_box_shape(cur)) return;
            std::string alt = cur.attribute("alt").as_string();
            if (alt.empty()) alt = cur.attribute("o:title").as_string();
            if (is_alt_text_present(alt)) return;
            std::string obj_name = cur.attribute("id").as_string();
            if (obj_name.empty()) obj_name = "shape";
            st.add(AccessibilityIssueKind::MissingAltText, location,
                   std::format("shape \"{}\" has no alt text", obj_name));
        }
    });
}

void audit_tables(AuditState& st, pugi::xml_node root, std::string_view location) {
    if (!root) return;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:tbl") != 0) return;
        ++st.table_counter;
        bool has_header = false;
        if (pugi::xml_node first_tr = cur.child("w:tr")) {
            has_header = check_openxml_toggle(first_tr.child("w:trPr").child("w:tblHeader"));
        }
        if (!has_header) {
            if (pugi::xml_node look = cur.child("w:tblPr").child("w:tblLook")) {
                const std::string_view first_row = look.attribute("w:firstRow").as_string();
                has_header = (first_row == "1" || ascii_iequals(first_row, "true") ||
                              ascii_iequals(first_row, "on"));
                if (!has_header && look.attribute("w:firstRow")) {
                    // explicit firstRow="0": not a header row
                } else if (!has_header) {
                    // Legacy hex bitmask form of w:tblLook/@w:val: bit 0x0020 = first row
                    const std::string hex_val(look.attribute("w:val").as_string());
                    if (!hex_val.empty()) {
                        char* end_ptr = nullptr;
                        const unsigned long mask = std::strtoul(hex_val.c_str(), &end_ptr, 16);
                        if (end_ptr != hex_val.c_str() && (mask & 0x0020UL) != 0) has_header = true;
                    }
                }
            }
        }
        if (has_header) return;
        std::string label = cur.child("w:tblPr").child("w:tblCaption").attribute("w:val").as_string();
        if (label.empty()) label = std::format("#{}", st.table_counter);
        st.add(AccessibilityIssueKind::TableWithoutHeaderRow, location,
               std::format("table {} has no header row", label));
    });
}

void audit_headings(AuditState& st, const DocumentAnchor& anchor, pugi::xml_node body) {
    if (!body) return;
    int prev_level = 0;
    for (pugi::xml_node child : body.children("w:p")) {
        Paragraph para(to_handle(child), anchor);
        const int level = para.heading_level();
        if (level <= 0) continue;
        if (trim_ascii_whitespace(para.text()).empty()) {
            st.add(AccessibilityIssueKind::EmptyHeading, "body",
                   std::format("heading level {} has no text", level));
        }
        if (level > prev_level + 1) {
            if (prev_level == 0) {
                st.add(AccessibilityIssueKind::HeadingLevelSkipped, "body",
                       std::format("first heading has level {} (expected level 1)", level));
            } else {
                st.add(AccessibilityIssueKind::HeadingLevelSkipped, "body",
                       std::format("heading level {} follows heading level {}", level, prev_level));
            }
        }
        prev_level = level;
    }
}

[[nodiscard]] pugi::xml_node first_element_child(const pugi::xml_document& doc) {
    for (pugi::xml_node n : doc.children()) {
        if (n.type() == pugi::node_element) return n;
    }
    return {};
}

} // namespace

AccessibilityReport Document::check_accessibility() const {
    AccessibilityReport report;
    if (!m_impl) return report;
    AuditState st{report.issues};

    const std::string_view title = trim_ascii_whitespace(m_impl->m_properties.title);
    if (title.empty() || title == "ooxpress Document") {
        st.add(AccessibilityIssueKind::MissingTitle, "docProps",
               "document title is missing or still the default placeholder");
    }
    if (language().empty()) {
        st.add(AccessibilityIssueKind::MissingLanguage, "docProps",
               "document language is not set (use Document::set_language)");
    }

    audit_headings(st, self_anchor(), m_impl->m_body);
    audit_alt_text(st, m_impl->m_body, "body");
    audit_tables(st, m_impl->m_body, "body");

    StringSet seen_parts;
    for (const auto& entry : m_impl->m_header_footers) {
        if (!entry.xml_doc) continue;
        if (!seen_parts.insert(entry.archive_path).second) continue;
        const std::string_view location = entry.is_header ? "header" : "footer";
        pugi::xml_node root = first_element_child(*entry.xml_doc);
        audit_alt_text(st, root, location);
        audit_tables(st, root, location);
    }
    if (m_impl->m_has_footnotes_doc) {
        pugi::xml_node root = first_element_child(m_impl->m_footnotes_doc);
        audit_alt_text(st, root, "footnote");
        audit_tables(st, root, "footnote");
    }
    if (m_impl->m_has_endnotes_doc) {
        pugi::xml_node root = first_element_child(m_impl->m_endnotes_doc);
        audit_alt_text(st, root, "endnote");
        audit_tables(st, root, "endnote");
    }
    if (m_impl->m_has_comments_doc) {
        pugi::xml_node root = first_element_child(m_impl->m_comments_doc);
        audit_alt_text(st, root, "comment");
        audit_tables(st, root, "comment");
    }
    return report;
}

} // namespace ooxpress
