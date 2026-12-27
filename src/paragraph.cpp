#include "docxlite/paragraph.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace docxlite {

using namespace detail;

Paragraph::Paragraph(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

namespace {

struct TextNodeSegment {
    pugi::xml_node node; // <w:t> or a separator node (<w:br/>, <w:cr/>, <w:tab/>)
    std::string text;
    std::size_t start_offset = 0;
    std::size_t end_offset = 0;
    bool is_separator = false;
    bool modified = false;
    bool consumed_separator = false;
    bool has_special_chars = false;
    std::string separator_replacement;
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

void merge_t_nodes_in_run(pugi::xml_node r) {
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

void coalesce_container_runs(pugi::xml_node container, std::size_t depth = 0) {
    if (!container || depth >= kMaxDomDepth) return;

    for (pugi::xml_node child = container.first_child(); child;) {
        pugi::xml_node next = child.next_sibling();
        std::string_view name = child.name();

        if (name == "w:proofErr") {
            container.remove_child(child);
        } else if (name == "w:r") {
            child.remove_attribute("w:rsidR");
            child.remove_attribute("w:rsidRPr");
            child.remove_attribute("w:rsidDel");
        } else if (name == "w:hyperlink" || name == "w:ins" || name == "w:smartTag" || name == "w:fldSimple") {
            coalesce_container_runs(child, depth + 1);
        }
        child = next;
    }

    for (pugi::xml_node curr = container.first_child(); curr;) {
        if (!is_pure_text_run(curr)) {
            curr = curr.next_sibling();
            continue;
        }

        merge_t_nodes_in_run(curr);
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
            name == "w:pict" || name == "m:oMath" || name == "m:oMathPara") {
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
    for (pugi::xml_node r : node.children("w:r")) {
        res.emplace_back(to_handle(r), m_doc_anchor);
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
    if (!is_valid()) return false;
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node victim = to_node(run.raw_handle());
    // Tombstone and cache reset BEFORE remove_child: pugixml frees the subtree immediately on removal.
    // The run could contain a TextBox with a table of >= 8 rows (cached)
    if (subtree_contains_table(victim)) {
        invalidate_table_structure_cache(document());
    }
    anchor_retire_subtree(m_doc_anchor.raw_block(), victim);
    return node.remove_child(victim);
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
    add_run(text, style);
}

void Paragraph::coalesce_runs() {
    if (!is_valid()) return;
    pugi::xml_node node = to_node(m_handle);
    node.remove_attribute("w:rsidR");
    node.remove_attribute("w:rsidRPr");
    node.remove_attribute("w:rsidRDefault");
    node.remove_attribute("w:rsidP");
    coalesce_container_runs(node);
}

std::size_t Paragraph::replace_text(std::string_view placeholder, std::string_view replacement) {
    if (placeholder.empty()) return 0;
    const std::pair<std::string_view, std::string_view> single_pair{placeholder, replacement};
    return replace_all(std::span<const std::pair<std::string_view, std::string_view>>(&single_pair, 1));
}

std::size_t Paragraph::replace_all(std::span<const std::pair<std::string_view, std::string_view>> replacements) {
    if (!is_valid() || replacements.empty()) return 0;
    pugi::xml_node node = to_node(m_handle);

    // Fast pre-check without mutating the DOM: if no placeholder occurs in the paragraph text,
    // exit immediately without an extra coalesce_runs()
    std::string quick_text;
    collect_paragraph_visible_text(node, quick_text);
    if (quick_text.empty()) return 0;

    bool any_match_possible = false;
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

    bool invalid_replacement = false;
    for (const auto& [ph, repl] : replacements) {
        if (ph.empty()) continue;
        // A replacement value with an embedded NUL is not written (see TextRun::set_text): the placeholder
        // stays in place, otherwise the replacement would be silently truncated at the first '\0'
        if (repl.find('\0') != std::string_view::npos) {
            invalid_replacement = true;
            continue;
        }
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

    std::size_t total_replaced = 0;
    for (auto it = non_overlapping.rbegin(); it != non_overlapping.rend(); ++it) {
        const std::size_t match_pos = it->pos;
        const std::size_t match_end = match_pos + it->length;
        const std::string_view repl = it->replacement;
        const bool replacement_has_controls = contains_break_or_tab(repl);

        std::size_t first_text_seg_idx = segments.size();
        std::size_t first_any_seg_idx = segments.size();
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].end_offset > match_pos && segments[i].start_offset < match_end) {
                if (first_any_seg_idx == segments.size()) {
                    first_any_seg_idx = i;
                }
                if (!segments[i].is_separator && segments[i].node) {
                    first_text_seg_idx = i;
                    break;
                }
            }
        }

        if (first_any_seg_idx == segments.size()) continue;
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
                r.remove_child(cur);
                if (!has_non_text_run_children(r) && !r.child("w:t")) {
                    r.parent().remove_child(r);
                }
            }
            continue;
        }

        if (seg.text.empty()) {
            r.remove_child(cur);
            if (!has_non_text_run_children(r) && !r.child("w:t")) {
                r.parent().remove_child(r);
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
    pugi::xml_node style = to_node(m_handle).child("w:pPr").child("w:pStyle");
    if (!style) return 0;
    std::string_view val = style.attribute("w:val").as_string();
    if (val.starts_with("Heading") && val.size() == 8 && val[7] >= '1' && val[7] <= '9') {
        return val[7] - '0';
    }
    return 0;
}

void Paragraph::set_heading_level(int level) {
    if (!is_valid()) return;
    pugi::xml_node pPr = ensure_pPr(to_node(m_handle));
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
    // shape without text when the text is rejected (CORRECTIONS.md, item 10)
    if (report_embedded_nul(shape.text, m_doc_anchor)) return TextRun{};
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(shape.height_pt));

    Document* doc = document();
    const std::size_t docpr_id = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(docpr_id));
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

    const std::string fill_hex = sanitize_hex_color(shape.fill_color_hex, "D9E1F2");
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.c_str());

    const std::string stroke_hex = sanitize_hex_color(shape.stroke_color_hex, "2F5597");
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(shape.stroke_weight_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(stroke_hex.c_str());

    if (!shape.text.empty()) {
        pugi::xml_node txbx = wsp.append_child("wps:txbx");
        pugi::xml_node p_node = txbx.append_child("w:txbxContent").append_child("w:p");
        Paragraph(to_handle(p_node), m_doc_anchor).add_run(shape.text);
    }

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns") = "91440";
    bodyPr.append_attribute("tIns") = "45720";
    bodyPr.append_attribute("rIns") = "91440";
    bodyPr.append_attribute("bIns") = "45720";
    bodyPr.append_attribute("anchor") = "t";

    return TextRun(to_handle(r), m_doc_anchor);
}

TextBox Paragraph::add_text_box(const TextBoxOptions& opt) {
    if (!is_valid()) return TextBox{};
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(opt.height_pt));

    Document* doc = document();
    const std::size_t docpr_id = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(docpr_id));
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

    const std::string fill_hex = sanitize_hex_color(opt.fill_color_hex, "F2F4F8");
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.c_str());

    const std::string border_hex = sanitize_hex_color(opt.border_color_hex, "1F4E79");
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(opt.border_size_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(border_hex.c_str());

    pugi::xml_node content = wsp.append_child("wps:txbx").append_child("w:txbxContent");
    content.append_child("w:p");

    const long long ins_emu = pt_to_emu(opt.internal_margin_pt);
    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns").set_value(ins_emu);
    bodyPr.append_attribute("tIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("rIns").set_value(ins_emu);
    bodyPr.append_attribute("bIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("anchor") = "t";

    return TextBox(to_handle(wsp), to_handle(content), m_doc_anchor);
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
    ensure_attr(sp, "w:before").set_value(pt_to_twip(before_pt));
    ensure_attr(sp, "w:after").set_value(pt_to_twip(after_pt));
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
    // bookmark when the text is rejected (CORRECTIONS.md, item 10)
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

} // namespace docxlite