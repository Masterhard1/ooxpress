#include "ooxpress/paragraph.hpp"
#include "ooxpress/document.hpp"
#include "detail/xml_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace ooxpress {

using namespace detail;

Paragraph::Paragraph(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

namespace {

struct TextNodeSegment {
    pugi::xml_node node{}; // <w:t> or a separator node (<w:br/>, <w:cr/>, <w:tab/>)
    std::string text{};
    std::size_t start_offset = 0;
    std::size_t end_offset = 0;
    bool is_separator = false;
    bool modified = false;
    bool consumed_separator = false;
    bool has_special_chars = false;
    std::string separator_replacement{};
};

[[nodiscard]] bool has_non_text_run_children(pugi::xml_node r) noexcept {
    for (pugi::xml_node c : r.children()) {
        std::string_view name = c.name();
        if (name != "w:rPr" && name != "w:t") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool is_pure_text_run(pugi::xml_node r) noexcept {
    if (!r || std::strcmp(r.name(), "w:r") != 0) return false;
    bool has_t = false;
    for (pugi::xml_node c : r.children()) {
        std::string_view name = c.name();
        if (name == "w:t") {
            has_t = true;
        } else if (name != "w:rPr") {
            return false;
        }
    }
    return has_t;
}

[[nodiscard]] bool contains_break_or_tab(std::string_view sv) noexcept {
    return sv.find('\n') != std::string_view::npos ||
           sv.find('\t') != std::string_view::npos ||
           sv.find('\r') != std::string_view::npos;
}

// Compares two XML subtrees with a recursion depth limit (Stack Overflow protection)
[[nodiscard]] bool xml_nodes_equal_ignoring_lang(pugi::xml_node a,
                                                 pugi::xml_node b,
                                                 std::size_t depth = 0) noexcept {
    if (!a && !b) return true;
    if (!a || !b) return false;
    if (depth >= kMaxDomDepth) return false;
    if (std::strcmp(a.name(), b.name()) != 0) return false;
    if (std::strcmp(a.value(), b.value()) != 0) return false;

    auto attr_a = a.attributes();
    auto attr_b = b.attributes();
    if (!std::equal(attr_a.begin(), attr_a.end(), attr_b.begin(), attr_b.end(),
                    [](pugi::xml_attribute x, pugi::xml_attribute y) noexcept {
                        return std::strcmp(x.name(), y.name()) == 0 &&
                               std::strcmp(x.value(), y.value()) == 0;
                    })) {
        return false;
    }

    auto next_non_lang = [](pugi::xml_node n) noexcept {
        while (n && std::strcmp(n.name(), "w:lang") == 0) {
            n = n.next_sibling();
        }
        return n;
    };

    pugi::xml_node ca = next_non_lang(a.first_child());
    pugi::xml_node cb = next_non_lang(b.first_child());
    while (ca && cb) {
        if (!xml_nodes_equal_ignoring_lang(ca, cb, depth + 1)) return false;
        ca = next_non_lang(ca.next_sibling());
        cb = next_non_lang(cb.next_sibling());
    }
    return !ca && !cb;
}

void merge_t_nodes_in_run(pugi::xml_node r, AnchorBlock* anchor_block) {
    pugi::xml_node first_t = r.child("w:t");
    if (!first_t) return;

    pugi::xml_node next_t = first_t.next_sibling("w:t");
    if (!next_t) {
        std::string_view sv = first_t.child_value();
        if (needs_xml_space_preserve(sv)) {
            ensure_attr(first_t, "xml:space") = "preserve";
        } else {
            first_t.remove_attribute("xml:space");
        }
        return;
    }

    std::string combined = first_t.child_value();
    while (next_t) {
        pugi::xml_node to_remove = next_t;
        next_t = next_t.next_sibling("w:t");
        combined += to_remove.child_value();
        anchor_retire_subtree(anchor_block, to_remove);
        r.remove_child(to_remove);
    }

    first_t.text().set(combined.c_str());
    if (needs_xml_space_preserve(combined)) {
        ensure_attr(first_t, "xml:space") = "preserve";
    } else {
        first_t.remove_attribute("xml:space");
    }
}

// Writes text into an existing <w:t>, expanding '\n' -> <w:br/>, '\t' -> <w:tab/> and removing '\r'
void set_t_node_text_with_controls(pugi::xml_node t_node, std::string_view text) {
    pugi::xml_node r = t_node.parent();
    if (!r) return;

    if (!contains_break_or_tab(text)) {
        t_node.text().set(text.data(), text.size());
        if (needs_xml_space_preserve(text)) {
            ensure_attr(t_node, "xml:space") = "preserve";
        } else {
            t_node.remove_attribute("xml:space");
        }
        return;
    }

    pugi::xml_node cursor = t_node;
    bool used_initial_t = false;
    std::string buf;
    buf.reserve(text.size());

    auto flush_buf = [&](bool force_initial) {
        if (buf.empty() && !force_initial) return;
        pugi::xml_node current_t;
        if (!used_initial_t) {
            current_t = t_node;
            used_initial_t = true;
        } else {
            current_t = r.insert_child_after("w:t", cursor);
        }
        current_t.text().set(buf.data(), buf.size());
        if (needs_xml_space_preserve(buf)) {
            ensure_attr(current_t, "xml:space") = "preserve";
        } else {
            current_t.remove_attribute("xml:space");
        }
        cursor = current_t;
        buf.clear();
    };

    for (char c : text) {
        if (c == '\r') {
            continue;
        }
        if (c == '\n' || c == '\t') {
            flush_buf(!used_initial_t);
            cursor = r.insert_child_after((c == '\n') ? "w:br" : "w:tab", cursor);
        } else {
            buf.push_back(c);
        }
    }
    flush_buf(!used_initial_t);

    // If the original t_node remained empty while <w:br/>/<w:tab/> were inserted after it, remove the empty <w:t>
    if (used_initial_t && std::strlen(t_node.child_value()) == 0 && t_node != cursor) {
        r.remove_child(t_node);
    }
}

void coalesce_container_runs(pugi::xml_node container, AnchorBlock* anchor_block, std::size_t depth = 0) {
    if (!container || depth >= kMaxDomDepth) return;

    for (pugi::xml_node child = container.first_child(); child;) {
        pugi::xml_node next = child.next_sibling();
        std::string_view name = child.name();

        if (name == "w:proofErr") {
            anchor_retire_subtree(anchor_block, child);
            container.remove_child(child);
        } else if (name == "w:r") {
            child.remove_attribute("w:rsidR");
            child.remove_attribute("w:rsidRPr");
            child.remove_attribute("w:rsidDel");
        } else if (name == "w:hyperlink" || name == "w:ins" || name == "w:smartTag" || name == "w:fldSimple") {
            coalesce_container_runs(child, anchor_block, depth + 1);
        }
        child = next;
    }

    for (pugi::xml_node curr = container.first_child(); curr;) {
        if (!is_pure_text_run(curr)) {
            curr = curr.next_sibling();
            continue;
        }

        merge_t_nodes_in_run(curr, anchor_block);
        pugi::xml_node next = curr.next_sibling();

        // Accumulator: the text of merged runs is accumulated in std::string and written
        // to <w:t> once at the end, rather than copied entirely on every iteration (otherwise O(L·N))
        std::string combined;
        bool merged_any = false;
        while (next && is_pure_text_run(next)) {
            if (!xml_nodes_equal_ignoring_lang(curr.child("w:rPr"), next.child("w:rPr"))) {
                break;
            }
            if (!merged_any) {
                combined = curr.child("w:t").child_value();
                merged_any = true;
            }
            for (pugi::xml_node t : next.children("w:t")) {
                combined += t.child_value();
            }

            pugi::xml_node to_delete = next;
            next = next.next_sibling();
            // Tombstone BEFORE remove_child: wrappers (TextRun) on merged runs become invalid (H-1)
            anchor_retire_subtree(anchor_block, to_delete);
            container.remove_child(to_delete);
        }
        if (merged_any) {
            pugi::xml_node t = curr.child("w:t");
            t.text().set(combined.c_str());
            if (needs_xml_space_preserve(combined)) {
                ensure_attr(t, "xml:space") = "preserve";
            } else {
                t.remove_attribute("xml:space");
            }
        }
        curr = next;
    }
}

void collect_paragraph_visible_text(pugi::xml_node current, std::string& out, std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : current.children()) {
        std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") {
            continue;
        }

        if (name == "w:t") {
            out += c.child_value();
        } else if (name == "w:br") {
            std::string_view br_type = c.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") {
                out += '\n';
            }
        } else if (name == "w:cr") {
            out += '\n';
        } else if (name == "w:tab") {
            out += '\t';
        } else if (name == "m:oMath" || name == "m:oMathPara") {
            collect_math_text(c, out);
        } else {
            collect_paragraph_visible_text(c, out, depth + 1);
        }
    }
}

// Collects OMML <m:t> text nodes as segments in the same document order as collect_math_text(),
// so replace_text()/replace_all() also replace text inside formulas (M-5)
void collect_math_segments(pugi::xml_node math_root,
                           std::vector<TextNodeSegment>& segments,
                           std::string& virtual_text) {
    for_each_descendant(math_root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "m:t") != 0) return;
        std::string val = cur.child_value();
        const std::size_t start = virtual_text.size();
        virtual_text += val;
        segments.push_back(TextNodeSegment{
            .node = cur,
            .text = std::move(val),
            .start_offset = start,
            .end_offset = virtual_text.size(),
            .is_separator = false
        });
    });
}

void collect_paragraph_segments(pugi::xml_node current,
                                std::vector<TextNodeSegment>& segments,
                                std::string& virtual_text,
                                std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node child : current.children()) {
        std::string_view name = child.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" ||
            name == "w:pict") {
            continue;
        }
        if (name == "m:oMath" || name == "m:oMathPara") {
            collect_math_segments(child, segments, virtual_text);
            continue;
        }

        if (name == "w:t") {
            std::string val = child.child_value();
            const std::size_t start = virtual_text.size();
            virtual_text += val;
            segments.push_back(TextNodeSegment{
                .node = child,
                .text = std::move(val),
                .start_offset = start,
                .end_offset = virtual_text.size(),
                .is_separator = false
            });
        } else if (name == "w:br") {
            std::string_view br_type = child.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") {
                const std::size_t start = virtual_text.size();
                virtual_text.push_back('\n');
                segments.push_back(TextNodeSegment{
                    .node = child,
                    .text = "\n",
                    .start_offset = start,
                    .end_offset = virtual_text.size(),
                    .is_separator = true
                });
            }
        } else if (name == "w:cr" || name == "w:tab") {
            const char sep = (name == "w:tab") ? '\t' : '\n';
            const std::size_t start = virtual_text.size();
            virtual_text.push_back(sep);
            segments.push_back(TextNodeSegment{
                .node = child,
                .text = std::string(1, sep),
                .start_offset = start,
                .end_offset = virtual_text.size(),
                .is_separator = true
            });
        } else {
            collect_paragraph_segments(child, segments, virtual_text, depth + 1);
        }
    }
}

[[nodiscard]] std::string vml_length_pt(double pt) {
    if (!std::isfinite(pt) || pt < 0.0) pt = 0.0;
    if (pt > 100000.0) pt = 100000.0;
    return std::format("{}pt", pt);
}

void ensure_vml_root_namespaces(pugi::xml_node node) {
    pugi::xml_node root = node.root();
    pugi::xml_node root_element = root;
    if (root && root.type() == pugi::node_document) {
        root_element = pugi::xml_node{};
        for (pugi::xml_node child : root.children()) {
            if (child.type() == pugi::node_element) {
                root_element = child;
                break;
            }
        }
    }
    if (!root_element) return;
    ensure_attr(root_element, "xmlns:v") = "urn:schemas-microsoft-com:vml";
    ensure_attr(root_element, "xmlns:o") = "urn:schemas-microsoft-com:office:office";
}

[[nodiscard]] bool has_vml_shapetype(pugi::xml_node root, std::string_view id) {
    bool found = false;
    for_each_descendant(root, [&](pugi::xml_node cur) -> bool {
        if (std::strcmp(cur.name(), "v:shapetype") == 0 && cur.attribute("id").as_string() == id) {
            found = true;
            return false;
        }
        return true;
    });
    return found;
}

void append_vml_textbox_shapetype(pugi::xml_node pict) {
    pugi::xml_node shapetype = pict.append_child("v:shapetype");
    ensure_attr(shapetype, "id") = "_x0000_t202";
    ensure_attr(shapetype, "coordsize") = "21600,21600";
    ensure_attr(shapetype, "o:spt") = "202";
    ensure_attr(shapetype, "path") = "m,l,21600r21600,l21600,xe";
    pugi::xml_node stroke = shapetype.append_child("v:stroke");
    ensure_attr(stroke, "joinstyle") = "miter";
    pugi::xml_node path = shapetype.append_child("v:path");
    ensure_attr(path, "gradientshapeok") = "t";
    ensure_attr(path, "o:connecttype") = "rect";
}

void append_vml_shape_text(pugi::xml_node shape, std::string_view text,
                           const detail::DocumentAnchor& anchor,
                           std::string_view inset) {
    if (text.empty()) return;
    pugi::xml_node textbox = shape.append_child("v:textbox");
    if (!inset.empty()) ensure_attr(textbox, "inset") = inset;
    pugi::xml_node content = textbox.append_child("w:txbxContent");
    pugi::xml_node p_node = content.append_child("w:p");
    Paragraph(to_handle(p_node), anchor).add_run(text);
}

[[nodiscard]] bool is_vml_textbox_host(std::string_view name) noexcept {
    return name == "v:shape" || name == "v:rect" || name == "v:roundrect" || name == "v:oval";
}

void collect_text_boxes_recursive(pugi::xml_node current,
                                  const detail::DocumentAnchor& anchor,
                                  std::vector<TextBox>& out,
                                  std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node child : current.children()) {
        if (std::strcmp(child.name(), "wps:wsp") == 0) {
            if (pugi::xml_node content = child.child("wps:txbx").child("w:txbxContent")) {
                out.emplace_back(to_handle(child), to_handle(content), anchor);
            }
        } else if (is_vml_textbox_host(child.name())) {
            if (pugi::xml_node content = child.child("v:textbox").child("w:txbxContent")) {
                out.emplace_back(to_handle(child), to_handle(content), anchor);
            }
        } else {
            collect_text_boxes_recursive(child, anchor, out, depth + 1);
        }
    }
}

} // namespace

std::string Paragraph::text() const {
    std::string res;
    if (is_valid()) {
        collect_paragraph_visible_text(to_node(m_handle), res);
    }
    return res;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    // Direct runs and runs inside inline containers (w:hyperlink, w:ins, w:sdt, w:fldSimple,
    // w:smartTag, w:customXml). Nested paragraphs (text boxes, shapes) are not part of this paragraph
    std::vector<pugi::xml_node> stack;
    for (pugi::xml_node c = node.last_child(); c; c = c.previous_sibling()) {
        if (c.type() == pugi::node_element) stack.push_back(c);
    }
    while (!stack.empty()) {
        pugi::xml_node cur = stack.back();
        stack.pop_back();
        const std::string_view name = cur.name();
        if (name == "w:r") {
            res.emplace_back(to_handle(cur), m_doc_anchor);
            continue;
        }
        if (name == "w:p" || name == "w:pPr" || name == "w:rPr" ||
            name == "w:drawing" || name == "w:pict" ||
            // Deleted content (tracked changes) is invisible: text() excludes w:del/w:moveFrom,
            // so runs() must skip them as well to stay consistent (L-3)
            name == "w:del" || name == "w:moveFrom") {
            continue;
        }
        for (pugi::xml_node c = cur.last_child(); c; c = c.previous_sibling()) {
            if (c.type() == pugi::node_element) stack.push_back(c);
        }
    }
    return res;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return TextRun{};
    // Text with an embedded NUL is not written at all (see TextRun::set_text): we do not leave
    // an empty run in the paragraph, but return an invalid TextRun with ErrorCode::InvalidArgument
    if (report_embedded_nul(text, m_doc_anchor)) return TextRun{};
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node r = node.append_child("w:r");
    TextRun run(to_handle(r), m_doc_anchor);
    if (!text.empty()) run.set_text(text);
    run.set_style(style);
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    if (!is_valid() || !run.is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node victim = to_node(run.raw_handle());
    if (!victim || std::strcmp(victim.name(), "w:r") != 0) return false;
    // The run must belong to THIS paragraph: directly or through an inline container
    // (w:hyperlink, w:ins, w:sdt, w:fldSimple). A run of another paragraph/document is rejected
    // WITHOUT touching its subtree: otherwise remove_child() fails but the foreign run was
    // already tombstoned
    bool owned = false;
    for (pugi::xml_node anc = victim.parent(); anc; anc = anc.parent()) {
        if (anc == node) {
            owned = true;
            break;
        }
        if (std::strcmp(anc.name(), "w:p") == 0) break;
    }
    if (!owned) return false;
    pugi::xml_node parent = victim.parent();
    // Tombstone and cache reset BEFORE remove_child: pugixml frees the subtree immediately on removal.
    // The run could contain a TextBox with a table of >= 8 rows (cached)
    if (subtree_contains_table(victim)) {
        invalidate_table_structure_cache(document());
    }
    anchor_retire_subtree(m_doc_anchor.raw_block(), victim);
    const bool removed = parent.remove_child(victim);
    // A w:hyperlink wrapper left without any run keeps an empty element and a dead relationship:
    // Document::hyperlinks() would keep reporting a link with empty text forever (L-2). Remove the
    // emptied wrapper as well — same behaviour as Word when the link text is deleted
    if (removed && std::strcmp(parent.name(), "w:hyperlink") == 0 && !parent.first_child()) {
        anchor_retire_subtree(m_doc_anchor.raw_block(), parent);
        if (pugi::xml_node grand = parent.parent()) {
            grand.remove_child(parent);
        }
    }
    if (removed) invalidate_comment_cache(document());
    return removed;
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    if (!is_valid()) return;
    // Check BEFORE clearing the content: text with NUL is rejected, the paragraph is not emptied
    if (report_embedded_nul(text, m_doc_anchor)) return;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node pPr = node.child("w:pPr");
    auto retire_child = [&](pugi::xml_node c) {
        if (subtree_contains_table(c)) {
            invalidate_table_structure_cache(document());
        }
        anchor_retire_subtree(m_doc_anchor.raw_block(), c);
        node.remove_child(c);
    };
    if (pPr) {
        for (pugi::xml_node c = node.first_child(); c;) {
            pugi::xml_node next = c.next_sibling();
            if (c != pPr) retire_child(c);
            c = next;
        }
    } else {
        while (pugi::xml_node c = node.first_child()) {
            retire_child(c);
        }
    }
    // Comment range/reference markers of the paragraph were removed together with the content
    invalidate_comment_cache(document());
    add_run(text, style);
}

void Paragraph::coalesce_runs() {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    node.remove_attribute("w:rsidR");
    node.remove_attribute("w:rsidRPr");
    node.remove_attribute("w:rsidRDefault");
    node.remove_attribute("w:rsidP");
    coalesce_container_runs(node, m_doc_anchor.raw_block());
}

std::size_t Paragraph::replace_text(std::string_view placeholder, std::string_view replacement) {
    if (placeholder.empty()) return 0;
    const std::pair<std::string_view, std::string_view> single_pair{placeholder, replacement};
    return replace_all(std::span<const std::pair<std::string_view, std::string_view>>(&single_pair, 1));
}

std::size_t Paragraph::replace_all(std::span<const std::pair<std::string_view, std::string_view>> replacements) {
    if (!is_valid() || replacements.empty()) return 0;
    pugi::xml_node node = to_node(m_handle);

    // Sanitize replacement values ON INPUT (L-4): broken UTF-8 becomes U+FFFD and C0 control
    // characters not allowed in XML 1.0 are dropped — the same contract as TextRun::set_text.
    // Without this the raw bytes would sit in the DOM (get_text()) until serialization cleaned them
    bool invalid_replacement = false;
    std::vector<std::string> sanitized_storage;
    // At most one sanitized value per input pair: reserving up front guarantees the storage never
    // reallocates, so the string_views captured in clean_replacements stay valid
    sanitized_storage.reserve(replacements.size());
    std::vector<std::pair<std::string_view, std::string_view>> clean_replacements;
    clean_replacements.reserve(replacements.size());
    for (const auto& [ph, repl] : replacements) {
        if (ph.empty()) continue;
        // A replacement value with an embedded NUL is not written (see TextRun::set_text): the placeholder
        // stays in place, otherwise the replacement would be silently truncated at the first '\0'
        if (repl.find('\0') != std::string_view::npos) {
            invalid_replacement = true;
            continue;
        }
        std::string_view value = repl;
        if (!value.empty() && !is_valid_utf8_xml(value)) {
            sanitized_storage.push_back(sanitize_xml_utf8(value));
            value = sanitized_storage.back();
        } else {
            for (const char c : value) {
                if (is_invalid_xml_char(c)) {
                    sanitized_storage.push_back(sanitize_xml_utf8(value));
                    value = sanitized_storage.back();
                    break;
                }
            }
        }
        clean_replacements.emplace_back(ph, value);
    }

    // Fast pre-check without mutating the DOM: if no placeholder occurs in the paragraph text,
    // exit immediately without an extra coalesce_runs()
    std::string quick_text;
    collect_paragraph_visible_text(node, quick_text);
    if (quick_text.empty()) return 0;

    bool any_match_possible = false;
    // The pre-check iterates the ORIGINAL pair list (not clean_replacements): a pair skipped due
    // to an embedded NUL must still count, otherwise the InvalidArgument report below would be
    // skipped together with it
    for (const auto& [ph, repl] : replacements) {
        if (!ph.empty() && quick_text.find(ph) != std::string::npos) {
            any_match_possible = true;
            break;
        }
    }
    if (!any_match_possible) return 0;

    coalesce_runs();

    std::vector<TextNodeSegment> segments;
    std::string virtual_text;
    collect_paragraph_segments(node, segments, virtual_text);
    if (segments.empty()) return 0;

    struct MatchEntry {
        std::size_t pos = 0;
        std::size_t length = 0;
        std::string_view replacement;
    };
    std::vector<MatchEntry> all_matches;

    for (const auto& [ph, repl] : clean_replacements) {
        std::size_t search_pos = 0;
        while (search_pos <= virtual_text.size()) {
            const std::size_t pos = virtual_text.find(ph, search_pos);
            if (pos == std::string::npos) break;
            all_matches.push_back(MatchEntry{.pos = pos, .length = ph.size(), .replacement = repl});
            search_pos = pos + ph.size();
        }
    }

    if (invalid_replacement) {
        if (Document* doc = document()) {
            doc->report_error(ErrorCode::InvalidArgument, "replacement value contains embedded NUL character (\\0)");
        }
    }

    if (all_matches.empty()) return 0;

    std::sort(all_matches.begin(), all_matches.end(), [](const MatchEntry& a, const MatchEntry& b) {
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.length > b.length;
    });

    std::vector<MatchEntry> non_overlapping;
    non_overlapping.reserve(all_matches.size());
    std::size_t current_end = 0;
    for (const auto& m : all_matches) {
        if (m.pos >= current_end) {
            non_overlapping.push_back(m);
            current_end = m.pos + m.length;
        }
    }

    AnchorBlock* const anchor_block = m_doc_anchor.raw_block();
    std::size_t total_replaced = 0;
    // Matches are processed in reverse (descending positions), so one cursor over the segments
    // only moves left: O(M + S) instead of scanning all segments from the beginning for every
    // match (O(M*S) quadratic on paragraphs with many formatted runs, M-1)
    std::size_t seg_cursor = segments.size();
    for (auto it = non_overlapping.rbegin(); it != non_overlapping.rend(); ++it) {
        const std::size_t match_pos = it->pos;
        const std::size_t match_end = match_pos + it->length;
        const std::string_view repl = it->replacement;
        const bool replacement_has_controls = contains_break_or_tab(repl);

        while (seg_cursor > 0 && segments[seg_cursor - 1].end_offset > match_pos) {
            --seg_cursor;
        }
        if (seg_cursor >= segments.size()) continue;
        const std::size_t first_any_seg_idx = seg_cursor;
        std::size_t first_text_seg_idx = segments.size();
        for (std::size_t i = seg_cursor; i < segments.size(); ++i) {
            if (segments[i].start_offset >= match_end) break;
            if (!segments[i].is_separator && segments[i].node) {
                first_text_seg_idx = i;
                break;
            }
        }
        ++total_replaced;

        for (std::size_t i = first_any_seg_idx; i < segments.size(); ++i) {
            auto& seg = segments[i];
            if (seg.start_offset >= match_end) break;
            if (seg.end_offset <= match_pos || !seg.node) continue;

            if (seg.is_separator) {
                seg.consumed_separator = true;
                if (first_text_seg_idx == segments.size() && i == first_any_seg_idx) {
                    seg.separator_replacement = std::string(repl);
                    seg.has_special_chars = replacement_has_controls;
                }
                seg.modified = true;
                continue;
            }

            const std::size_t overlap_start = std::max(seg.start_offset, match_pos);
            const std::size_t overlap_end = std::min(seg.end_offset, match_end);
            const std::size_t local_start = overlap_start - seg.start_offset;
            const std::size_t local_count = overlap_end - overlap_start;

            if (i == first_text_seg_idx) {
                seg.text.replace(local_start, local_count, repl);
                if (replacement_has_controls) {
                    seg.has_special_chars = true;
                }
            } else {
                seg.text.erase(local_start, local_count);
            }
            seg.modified = true;
        }
    }

    for (const auto& seg : segments) {
        if (!seg.modified || !seg.node) continue;

        pugi::xml_node cur = seg.node;
        pugi::xml_node r = cur.parent();
        if (!r) continue;

        if (seg.is_separator) {
            if (seg.consumed_separator) {
                if (!seg.separator_replacement.empty()) {
                    pugi::xml_node t = r.insert_child_before("w:t", cur);
                    set_t_node_text_with_controls(t, seg.separator_replacement);
                }
                anchor_retire_subtree(anchor_block, cur);
                r.remove_child(cur);
                if (!has_non_text_run_children(r) && !r.child("w:t")) {
                    // Tombstone the emptied run before removing it: wrappers (TextRun) on it become invalid (H-1)
                    anchor_retire_subtree(anchor_block, r);
                    if (pugi::xml_node parent = r.parent()) parent.remove_child(r);
                }
            }
            continue;
        }

        if (seg.text.empty()) {
            anchor_retire_subtree(anchor_block, cur);
            r.remove_child(cur);
            if (!has_non_text_run_children(r) && !r.child("w:t")) {
                // Tombstone the emptied run before removing it (H-1)
                anchor_retire_subtree(anchor_block, r);
                if (pugi::xml_node parent = r.parent()) parent.remove_child(r);
            }
        } else if (seg.has_special_chars) {
            set_t_node_text_with_controls(cur, seg.text);
        } else {
            cur.text().set(seg.text.c_str());
            if (needs_xml_space_preserve(seg.text)) {
                ensure_attr(cur, "xml:space") = "preserve";
            } else {
                cur.remove_attribute("xml:space");
            }
        }
    }

    return total_replaced;
}

Alignment Paragraph::alignment() const noexcept {
    if (!is_valid()) return Alignment::Left;
    pugi::xml_node jc = to_node(m_handle).child("w:pPr").child("w:jc");
    return jc ? jc_val_to_alignment(jc.attribute("w:val").as_string()) : Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = alignment_to_jc_val(align);
    sort_pPr(pPr);
}

int Paragraph::heading_level() const noexcept {
    if (!is_valid()) return 0;
    pugi::xml_node pPr = to_node(m_handle).child("w:pPr");
    // Direct paragraph outline level overrides the style (0..8 = Heading 1..9, 9 = body text)
    if (pugi::xml_node outline = pPr.child("w:outlineLvl")) {
        const int val = outline.attribute("w:val").as_int(-1);
        if (val >= 0 && val <= 8) return val + 1;
        if (val == 9) return 0;
    }
    pugi::xml_node style = pPr.child("w:pStyle");
    if (!style) return 0;
    // Resolve the style through word/styles.xml: Word saves built-in headings under styleId
    // "1".."6" with the name "heading 1".."heading 6" and w:outlineLvl, not as "HeadingN"
    return detail::resolve_style_heading_level(document(), style.attribute("w:val").as_string());
}

void Paragraph::set_heading_level(int level) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    if (level <= 0) {
        pPr.remove_child("w:pStyle");
        pPr.remove_child("w:outlineLvl");
    } else {
        // Levels 1..9 match heading_level() (Word styles "heading 7".."heading 9", outlineLvl
        // 6..8); ensure_heading_style_id creates the missing HeadingN style for 7..9 as well (L-9)
        const int clamped = std::clamp(level, 1, 9);
        // Reuse the existing styleId of this heading level (e.g. "1" in a Word document) or create
        // the canonical "HeadingN" style, so the pStyle reference is never dangling
        std::string heading_id = detail::ensure_heading_style_id(document(), clamped);
        if (heading_id.empty()) heading_id = std::format("Heading{}", clamped);
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val") = heading_id.c_str();
        ensure_attr(ensure_child(pPr, "w:outlineLvl"), "w:val").set_value(clamped - 1);
    }
    sort_pPr(pPr);
}

std::string Paragraph::style_id() const {
    if (!is_valid()) return {};
    pugi::xml_node st = to_node(m_handle).child("w:pPr").child("w:pStyle");
    return st ? st.attribute("w:val").as_string() : "";
}

void Paragraph::set_style_id(std::string_view id) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    if (id.empty()) {
        pPr.remove_child("w:pStyle");
    } else {
        set_attr_utf8(ensure_child(pPr, "w:pStyle"), "w:val", id);
    }
    sort_pPr(pPr);
}

int Paragraph::add_footnote(std::string_view text, const TextStyle& style) {
    if (Document* doc = document()) {
        return doc->add_footnote(*this, text, style);
    }
    return -1;
}

int Paragraph::add_endnote(std::string_view text, const TextStyle& style) {
    if (Document* doc = document()) {
        return doc->add_endnote(*this, text, style);
    }
    return -1;
}

int Paragraph::add_comment(std::string_view text,
                           std::string_view author,
                           std::string_view initials,
                           std::string_view date_iso8601) {
    if (Document* doc = document()) {
        return doc->add_comment(*this, text, author, initials, date_iso8601);
    }
    return -1;
}

ListType Paragraph::list_type() const noexcept {
    if (!is_valid()) return ListType::None;
    pugi::xml_node numPr = to_node(m_handle).child("w:pPr").child("w:numPr");
    if (!numPr) return ListType::None;
    const int num_id = numPr.child("w:numId").attribute("w:val").as_int(0);
    if (num_id <= 0) return ListType::None;
    // The list type is determined semantically via numbering.xml: numId in existing
    // Word files may reference any definition, not just 1/2.
    if (const Document* doc = document()) {
        return doc->list_numid_is_numbered(num_id) ? ListType::Numbered : ListType::Bulleted;
    }
    return (num_id == 2) ? ListType::Numbered : ListType::Bulleted;
}

int Paragraph::list_level() const noexcept {
    if (!is_valid()) return 0;
    pugi::xml_node numPr = to_node(m_handle).child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:ilvl").attribute("w:val").as_int(0) : 0;
}

int Paragraph::list_num_id() const noexcept {
    if (!is_valid()) return 0;
    pugi::xml_node numPr = to_node(m_handle).child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:numId").attribute("w:val").as_int(0) : 0;
}

void Paragraph::set_multilevel_list(int level) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    int num_id = 2;
    if (Document* doc = document()) {
        num_id = doc->ensure_multilevel_list_definition();
    }
    if (num_id <= 0) return;
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::clamp(level, 0, 8));
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value(num_id);
    sort_pPr(pPr);
}

void Paragraph::set_list(ListType type, int level) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    if (type == ListType::None) {
        pPr.remove_child("w:numPr");
        return;
    }
    // numId is not hardcoded: take an existing (or add a new) list definition
    // of the required type in word/numbering.xml, so lists work on Word files as well,
    // where numId 1/2 may mean another type or be absent altogether.
    int num_id = (type == ListType::Numbered) ? 2 : 1;
    if (Document* doc = document()) {
        num_id = doc->ensure_list_definition(type);
    }
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::clamp(level, 0, 8));
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value(num_id);
    sort_pPr(pPr);
}

TextRun Paragraph::add_shape(const ShapeInfo& shape) {
    if (!is_valid()) return TextRun{};
    // Check BEFORE ID allocation and drawing construction: otherwise the method would leave a partial
    // shape without text when the text is rejected
    if (report_embedded_nul(shape.text, m_doc_anchor)) return TextRun{};
    pugi::xml_node node = to_node(m_handle);
    ensure_vml_root_namespaces(node);

    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node pict = r.append_child("w:pict");

    Document* doc = document();
    const std::size_t shape_uid = doc ? doc->next_docpr_id() : generate_unique_drawing_id();

    pugi::xml_node vml_shape;
    switch (shape.type) {
        case ShapeType::RoundedRectangle: {
            vml_shape = pict.append_child("v:roundrect");
            ensure_attr(vml_shape, "arcsize") = "10923f";
            break;
        }
        case ShapeType::Ellipse:
            vml_shape = pict.append_child("v:oval");
            break;
        case ShapeType::Line:
            vml_shape = pict.append_child("v:line");
            break;
        case ShapeType::Rectangle:
        default:
            vml_shape = pict.append_child("v:rect");
            break;
    }

    ensure_attr(vml_shape, "id") = std::format("Shape_{}", shape_uid).c_str();
    ensure_attr(vml_shape, "o:spid") = std::format("_x0000_s{}", 1024ULL + static_cast<unsigned long long>(shape_uid)).c_str();
    const std::string_view shape_alt = trim_ascii_whitespace(shape.alt_text);
    if (!shape_alt.empty()) {
        set_attr_utf8(vml_shape, "alt", shape_alt);
        set_attr_utf8(vml_shape, "o:title", shape_alt);
    }

    const std::string style = std::format("width:{};height:{}",
                                          vml_length_pt(shape.width_pt),
                                          vml_length_pt(shape.height_pt));
    ensure_attr(vml_shape, "style") = style.c_str();

    if (shape.type == ShapeType::Line) {
        ensure_attr(vml_shape, "from") = "0,0";
        const std::string to_attr = std::format("{},{}", vml_length_pt(shape.width_pt), vml_length_pt(shape.height_pt));
        ensure_attr(vml_shape, "to") = to_attr.c_str();
    } else {
        const std::string fill_hex = sanitize_hex_color(shape.fill_color_hex, "D9E1F2");
        ensure_attr(vml_shape, "fillcolor") = std::format("#{}", fill_hex).c_str();
    }

    const std::string stroke_hex = sanitize_hex_color(shape.stroke_color_hex, "2F5597");
    ensure_attr(vml_shape, "strokecolor") = std::format("#{}", stroke_hex).c_str();
    ensure_attr(vml_shape, "strokeweight") = vml_length_pt(shape.stroke_weight_pt).c_str();

    if (!shape.text.empty()) {
        append_vml_shape_text(vml_shape, shape.text, m_doc_anchor, "4pt,2pt,4pt,2pt");
    }

    return TextRun(to_handle(r), m_doc_anchor);
}

TextBox Paragraph::add_text_box(const TextBoxOptions& opt) {
    if (!is_valid()) return TextBox{};
    pugi::xml_node node = to_node(m_handle);
    ensure_vml_root_namespaces(node);

    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node pict = r.append_child("w:pict");

    Document* doc = document();
    const std::size_t box_uid = doc ? doc->next_docpr_id() : generate_unique_drawing_id();

    if (!has_vml_shapetype(node.root(), "_x0000_t202")) {
        append_vml_textbox_shapetype(pict);
    }

    pugi::xml_node shape;
    if (opt.rounded_corners) {
        shape = pict.append_child("v:roundrect");
        ensure_attr(shape, "arcsize") = "10923f";
        ensure_attr(shape, "type") = "#_x0000_t202";
    } else {
        shape = pict.append_child("v:shape");
        ensure_attr(shape, "type") = "#_x0000_t202";
    }

    ensure_attr(shape, "id") = std::format("TextBox_{}", box_uid).c_str();
    ensure_attr(shape, "o:spid") = std::format("_x0000_s{}", 1024ULL + static_cast<unsigned long long>(box_uid)).c_str();

    const std::string style = std::format("width:{};height:{}",
                                          vml_length_pt(opt.width_pt),
                                          vml_length_pt(opt.height_pt));
    ensure_attr(shape, "style") = style.c_str();

    const std::string fill_hex = sanitize_hex_color(opt.fill_color_hex, "F2F4F8");
    ensure_attr(shape, "fillcolor") = std::format("#{}", fill_hex).c_str();
    const std::string border_hex = sanitize_hex_color(opt.border_color_hex, "1F4E79");
    ensure_attr(shape, "strokecolor") = std::format("#{}", border_hex).c_str();
    ensure_attr(shape, "strokeweight") = vml_length_pt(opt.border_size_pt).c_str();

    const double margin_pt = (std::isfinite(opt.internal_margin_pt) && opt.internal_margin_pt >= 0.0)
        ? opt.internal_margin_pt : 7.2;
    const std::string inset = std::format("{},{},{},{}",
                                          vml_length_pt(margin_pt),
                                          vml_length_pt(margin_pt / 2.0),
                                          vml_length_pt(margin_pt),
                                          vml_length_pt(margin_pt / 2.0));
    pugi::xml_node textbox = shape.append_child("v:textbox");
    ensure_attr(textbox, "inset") = inset.c_str();
    pugi::xml_node content = textbox.append_child("w:txbxContent");
    content.append_child("w:p");

    return TextBox(to_handle(shape), to_handle(content), m_doc_anchor);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> res;
    if (is_valid()) {
        collect_text_boxes_recursive(to_node(m_handle), m_doc_anchor, res);
    }
    return res;
}

Equation Paragraph::add_equation() {
    if (!is_valid()) return Equation{};
    pugi::xml_node oMath = to_node(m_handle).append_child("m:oMath");
    return Equation(to_handle(oMath), m_doc_anchor);
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node child : node.children()) {
        if (std::strcmp(child.name(), "m:oMath") == 0) {
            res.emplace_back(to_handle(child), m_doc_anchor);
        } else if (std::strcmp(child.name(), "m:oMathPara") == 0) {
            for (pugi::xml_node eq : child.children("m:oMath")) {
                res.emplace_back(to_handle(eq), m_doc_anchor);
            }
        }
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
        ImageInfo info = r.image_info();
        if (!info.relationship_id.empty()) {
            res.push_back(std::move(info));
        }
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
        ChartInfo info = r.chart_info();
        if (!info.relationship_id.empty()) {
            res.push_back(std::move(info));
        }
    }
    return res;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    // w:before / w:after are unsigned ST_TwipsMeasure in the XSD: negative or NaN values are
    // clamped to 0 so the written attribute is always schema-valid (M-3)
    ensure_attr(sp, "w:before").set_value(pt_to_twip(clamp_unsigned_spacing_pt(before_pt)));
    ensure_attr(sp, "w:after").set_value(pt_to_twip(clamp_unsigned_spacing_pt(after_pt)));
    ensure_attr(sp, "w:line").set_value(safe_scale_round(line_multiplier, 240.0, 24LL, 31680LL));
    ensure_attr(sp, "w:lineRule") = "auto";
    sort_pPr(pPr);
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    switch (rule) {
        case LineSpacingRule::Multiple:
            ensure_attr(sp, "w:line").set_value(safe_scale_round(value, 240.0, 24LL, 31680LL));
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
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    pugi::xml_node shd = ensure_child(pPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    const std::string clean = sanitize_hex_color(hex_color, "auto");
    ensure_attr(shd, "w:fill").set_value(clean.c_str());
    if (theme_color != ThemeColor::None) {
        ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme_color);
    } else {
        shd.remove_attribute("w:themeFill");
    }
    sort_pPr(pPr);
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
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
    if (!is_valid()) return;
    pugi::xml_node pPr = to_node(m_handle).child("w:pPr");
    if (pPr) pPr.remove_child("w:pBdr");
}

void Paragraph::add_page_break() {
    add_break(BreakType::Page);
}

void Paragraph::add_break(BreakType type) {
    if (!is_valid()) return;
    pugi::xml_node r = to_node(m_handle).append_child("w:r");
    pugi::xml_node br = r.append_child("w:br");
    switch (type) {
        case BreakType::Page:         ensure_attr(br, "w:type") = "page"; break;
        case BreakType::Column:       ensure_attr(br, "w:type") = "column"; break;
        case BreakType::TextWrapping: ensure_attr(br, "w:type") = "textWrapping"; break;
    }
}

bool Paragraph::has_page_break() const noexcept {
    if (!is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);
    if (check_openxml_toggle(node.child("w:pPr").child("w:pageBreakBefore"))) return true;
    for (pugi::xml_node r : node.children("w:r")) {
        for (pugi::xml_node br : r.children("w:br")) {
            if (std::strcmp(br.attribute("w:type").as_string(), "page") == 0) return true;
        }
    }
    return false;
}

void Paragraph::set_page_break_before(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    set_toggle_child(pPr, "w:pageBreakBefore", enable);
    sort_pPr(pPr);
}

bool Paragraph::page_break_before() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:pageBreakBefore"));
}

void Paragraph::set_keep_with_next(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    set_toggle_child(pPr, "w:keepNext", enable);
    sort_pPr(pPr);
}

bool Paragraph::keep_with_next() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:keepNext"));
}

void Paragraph::set_keep_lines_together(bool enable) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    set_toggle_child(pPr, "w:keepLines", enable);
    sort_pPr(pPr);
}

bool Paragraph::keep_lines_together() const noexcept {
    if (!is_valid()) return false;
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:keepLines"));
}

int Paragraph::add_bookmark(std::string_view name, int bookmark_id) {
    if (!is_valid()) return -1;
    const std::string clean_name = sanitize_bookmark_name(name);
    if (clean_name.empty()) return -1;
    pugi::xml_node node = to_node(m_handle);
    Document* doc = document();
    const int id = (bookmark_id >= 0)
        ? bookmark_id
        : (doc ? doc->next_bookmark_id() : generate_unique_bookmark_id());

    pugi::xml_node bm_start = node.append_child("w:bookmarkStart");
    ensure_attr(bm_start, "w:id").set_value(id);
    ensure_attr(bm_start, "w:name").set_value(clean_name.c_str());

    pugi::xml_node bm_end = node.append_child("w:bookmarkEnd");
    ensure_attr(bm_end, "w:id").set_value(id);
    return id;
}

TextRun Paragraph::add_bookmarked_run(std::string_view bookmark_name,
                                      std::string_view text,
                                      const TextStyle& style,
                                      int bookmark_id) {
    if (!is_valid()) return TextRun{};
    // Check BEFORE ID allocation and bookmark addition: otherwise the method would leave an empty
    // bookmark when the text is rejected
    if (report_embedded_nul(text, m_doc_anchor)) return TextRun{};
    pugi::xml_node node = to_node(m_handle);
    Document* doc = document();
    const int id = (bookmark_id >= 0)
        ? bookmark_id
        : (doc ? doc->next_bookmark_id() : generate_unique_bookmark_id());

    const std::string clean_name = sanitize_bookmark_name(bookmark_name);
    if (!clean_name.empty()) {
        pugi::xml_node bm_start = node.append_child("w:bookmarkStart");
        ensure_attr(bm_start, "w:id").set_value(id);
        ensure_attr(bm_start, "w:name").set_value(clean_name.c_str());
    }

    TextRun run = add_run(text, style);

    if (!clean_name.empty()) {
        pugi::xml_node bm_end = node.append_child("w:bookmarkEnd");
        ensure_attr(bm_end, "w:id").set_value(id);
    }
    return run;
}

std::vector<BookmarkInfo> Paragraph::bookmarks() const {
    std::vector<BookmarkInfo> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node bm : node.children("w:bookmarkStart")) {
        BookmarkInfo info;
        info.id = bm.attribute("w:id").as_int(0);
        info.name = bm.attribute("w:name").as_string();
        if (!info.name.empty()) {
            res.push_back(std::move(info));
        }
    }
    return res;
}

TextRun Paragraph::add_internal_hyperlink(std::string_view anchor,
                                          std::string_view text,
                                          const TextStyle& style,
                                          std::string_view tooltip) {
    if (!is_valid()) return TextRun{};
    pugi::xml_node node = to_node(m_handle);
    if (!anchor.empty() && anchor.front() == '#') {
        anchor.remove_prefix(1);
    }
    const std::string clean_anchor = sanitize_bookmark_name(anchor);

    pugi::xml_node hl_node = node.append_child("w:hyperlink");
    ensure_attr(hl_node, "w:anchor").set_value(clean_anchor.c_str());
    if (!tooltip.empty()) {
        set_attr_utf8(hl_node, "w:tooltip", tooltip);
    }
    ensure_attr(hl_node, "w:history") = "1";

    TextRun run(to_handle(hl_node.append_child("w:r")), m_doc_anchor);
    run.set_text(text);

    TextStyle link_style = style;
    if (link_style.color_hex.empty() && link_style.theme_color == ThemeColor::None) {
        link_style.color_hex = "0563C1";
    }
    link_style.underline = true;
    run.set_style(link_style);
    return run;
}

TextRun Paragraph::add_external_hyperlink_with_rel(std::string_view rel_id,
                                                   std::string_view text,
                                                   const TextStyle& style,
                                                   std::string_view tooltip) {
    if (!is_valid()) return TextRun{};
    pugi::xml_node node = to_node(m_handle);

    pugi::xml_node hl_node = node.append_child("w:hyperlink");
    set_attr_utf8(hl_node, "r:id", rel_id);
    if (!tooltip.empty()) {
        set_attr_utf8(hl_node, "w:tooltip", tooltip);
    }
    ensure_attr(hl_node, "w:history") = "1";

    TextRun run(to_handle(hl_node.append_child("w:r")), m_doc_anchor);
    run.set_text(text);

    TextStyle link_style = style;
    if (link_style.color_hex.empty() && link_style.theme_color == ThemeColor::None) {
        link_style.color_hex = "0563C1";
    }
    link_style.underline = true;
    run.set_style(link_style);
    return run;
}

std::vector<HyperlinkInfo> Paragraph::hyperlinks() const {
    std::vector<HyperlinkInfo> res;
    if (!is_valid()) return res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node hl : node.children("w:hyperlink")) {
        HyperlinkInfo info;
        info.relationship_id = hl.attribute("r:id").as_string();
        info.anchor = hl.attribute("w:anchor").as_string();
        info.tooltip = hl.attribute("w:tooltip").as_string();
        collect_paragraph_visible_text(hl, info.text);
        res.push_back(std::move(info));
    }
    return res;
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    if (!is_valid()) return TextRun{};
    pugi::xml_node fld = to_node(m_handle).append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "PAGE";
    TextRun run(to_handle(fld.append_child("w:r")), m_doc_anchor);
    run.set_text("1");
    run.set_style(style);
    return run;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    if (!is_valid()) return TextRun{};
    pugi::xml_node fld = to_node(m_handle).append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "NUMPAGES";
    TextRun run(to_handle(fld.append_child("w:r")), m_doc_anchor);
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
    // NUMPAGES — the "total pages" field: without an infix separator, gluing PAGE+NUMPAGES
    // would give "Page 210" instead of "Page 2", so it is not added when infix is empty.
    if (!infix.empty()) {
        add_run(infix, style);
        add_total_pages(style);
    }
    if (!suffix.empty()) add_run(suffix, style);
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
    pugi::xml_node ind = ensure_child(pPr, "w:ind");
    if (std::abs(left_pt) > 1e-6) {
        ensure_attr(ind, "w:left").set_value(pt_to_twip(left_pt));
    } else {
        ind.remove_attribute("w:left");
    }

    if (std::abs(right_pt) > 1e-6) {
        ensure_attr(ind, "w:right").set_value(pt_to_twip(right_pt));
    } else {
        ind.remove_attribute("w:right");
    }

    if (first_line_pt > 1e-6) {
        ensure_attr(ind, "w:firstLine").set_value(pt_to_twip(first_line_pt));
        ind.remove_attribute("w:hanging");
    } else if (first_line_pt < -1e-6) {
        ensure_attr(ind, "w:hanging").set_value(pt_to_twip(-first_line_pt));
        ind.remove_attribute("w:firstLine");
    } else {
        ind.remove_attribute("w:firstLine");
        ind.remove_attribute("w:hanging");
    }

    if (!ind.first_attribute()) {
        pPr.remove_child(ind);
    }
    sort_pPr(pPr);
}

} // namespace ooxpress