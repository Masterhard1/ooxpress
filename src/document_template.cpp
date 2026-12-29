// Template engine: replace_text/replace_all, table Mail-Merge, and render_template
// (substitution of {{...}} placeholders, including DrawingML/VML).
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

// Single-pass replacement of a placeholder list in a string: all occurrences are collected by positions
// of the ORIGINAL string (as in Paragraph::replace_all), and the resulting string is built in one
// pass. Substituted values are never scanned again — second-order expansion of
// "value {{k1}} contains {{k2}}" is impossible regardless of the pair order
[[nodiscard]] std::size_t replace_all_pairs_in_string(
    std::string& str,
    std::span<const std::pair<std::string_view, std::string_view>> pairs,
    bool* out_invalid_replacement = nullptr) {
    if (str.empty() || pairs.empty()) return 0;

    struct MatchEntry {
        std::size_t pos = 0;
        std::size_t length = 0;
        std::size_t pair_index = 0;
    };
    std::vector<MatchEntry> matches;
    for (std::size_t pi = 0; pi < pairs.size(); ++pi) {
        const auto& [ph, repl] = pairs[pi];
        if (ph.empty()) continue;
        // A replacement with an embedded NUL is not performed (the placeholder stays in place) — the same
        // semantics as in Paragraph::replace_all
        if (repl.find('\0') != std::string_view::npos) {
            if (out_invalid_replacement) *out_invalid_replacement = true;
            continue;
        }
        std::size_t search_pos = 0;
        while ((search_pos = str.find(ph, search_pos)) != std::string::npos) {
            matches.push_back(MatchEntry{.pos = search_pos, .length = ph.size(), .pair_index = pi});
            search_pos += ph.size();
        }
    }
    if (matches.empty()) return 0;

    std::sort(matches.begin(), matches.end(), [](const MatchEntry& a, const MatchEntry& b) {
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.length > b.length;
    });

    std::string result;
    result.reserve(str.size());
    std::size_t current_end = 0;
    std::size_t copy_pos = 0;
    std::size_t count = 0;
    for (const auto& m : matches) {
        if (m.pos < current_end) continue; // overlaps an already accepted match
        result.append(str, copy_pos, m.pos - copy_pos);
        result.append(pairs[m.pair_index].second);
        copy_pos = m.pos + m.length;
        current_end = copy_pos;
        ++count;
    }
    result.append(str, copy_pos, str.size() - copy_pos);
    str = std::move(result);
    return count;
}

// Safe iterative placeholder replacement in DrawingML (<a:t>) and VML (<v:textpath string="..."/>) without XPath
[[nodiscard]] bool is_inside_cloned_row(pugi::xml_node node,
                                        const std::unordered_set<const void*>& cloned_rows) noexcept {
    if (cloned_rows.empty()) return false;
    for (pugi::xml_node cur = node; cur; cur = cur.parent()) {
        if (cloned_rows.contains(cur.internal_object())) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::size_t replace_in_drawing_and_vml(
    pugi::xml_node root,
    std::span<const std::pair<std::string_view, std::string_view>> pairs,
    const std::unordered_set<const void*>* skip_rows = nullptr,
    Document* owner_doc = nullptr) {
    if (!root || pairs.empty()) return 0;
    std::size_t count = 0;
    bool invalid_replacement = false;

    // Sanitize replacement values ON INPUT (L-4), same as Paragraph::replace_all: broken UTF-8
    // becomes U+FFFD and C0 control characters not allowed in XML 1.0 are dropped, so the raw
    // bytes never reach the DOM. Values with an embedded NUL are skipped entirely (InvalidArgument)
    std::vector<std::string> sanitized_storage;
    // At most one sanitized value per pair: reserved up front, so string_views into the storage
    // captured by clean_pairs stay valid
    sanitized_storage.reserve(pairs.size());
    std::vector<std::pair<std::string_view, std::string_view>> clean_pairs;
    clean_pairs.reserve(pairs.size());
    for (const auto& [ph, repl] : pairs) {
        if (ph.empty()) continue;
        if (repl.find('\0') != std::string_view::npos) {
            invalid_replacement = true;
            continue;
        }
        std::string_view value = repl;
        bool needs_sanitize = !is_valid_utf8_xml(value);
        if (!needs_sanitize) {
            for (const char c : value) {
                if (is_invalid_xml_char(c)) {
                    needs_sanitize = true;
                    break;
                }
            }
        }
        if (needs_sanitize) {
            sanitized_storage.push_back(sanitize_xml_utf8(value));
            value = sanitized_storage.back();
        }
        clean_pairs.emplace_back(ph, value);
    }
    if (clean_pairs.empty()) {
        if (invalid_replacement && owner_doc) {
            owner_doc->report_error(ErrorCode::InvalidArgument,
                                    "replacement value contains embedded NUL character (\\0)");
        }
        return 0;
    }

    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (skip_rows && is_inside_cloned_row(cur, *skip_rows)) return;
        std::string_view name = cur.name();
        if (name == "a:t") {
            std::string val = cur.child_value();
            const std::size_t c = replace_all_pairs_in_string(val, clean_pairs, &invalid_replacement);
            if (c > 0) {
                count += c;
                cur.text().set(val.c_str());
            }
        } else if (name == "v:textpath") {
            if (pugi::xml_attribute attr = cur.attribute("string")) {
                std::string val = attr.as_string();
                const std::size_t c = replace_all_pairs_in_string(val, clean_pairs, &invalid_replacement);
                if (c > 0) {
                    count += c;
                    attr.set_value(val.c_str());
                }
            }
        }
    });

    if (invalid_replacement && owner_doc) {
        owner_doc->report_error(ErrorCode::InvalidArgument,
                                "replacement value contains embedded NUL character (\\0)");
    }
    return count;
}

// Extracts the visible row text for block-marker detection WITHOUT mutating the DOM:
// Paragraph::text() already concatenates text across run boundaries, so coalescing runs here
// changed the document (and invalidated TextRun wrappers) even for tables without a template block
[[nodiscard]] std::string extract_row_text(pugi::xml_node tr, const detail::DocumentAnchor& anchor) {
    std::string result;
    for (pugi::xml_node tc : tr.children("w:tc")) {
        for (pugi::xml_node p : tc.children("w:p")) {
            Paragraph para(to_handle(p), anchor);
            result += para.text();
            result += '\n';
        }
    }
    return result;
}

// Regenerates unique IDs in a cloned table row: wp:docPr/@id, pic:cNvPr/@id
// and w:bookmarkStart/w:bookmarkEnd pairs. Without this, all copies of the row contain identical IDs
// of drawing objects and bookmarks, and Word treats the document as corrupted.
void regenerate_cloned_row_ids(pugi::xml_node tr, const detail::DocumentAnchor& anchor) {
    if (!tr) return;
    Document* doc = detail::anchor_get_owner(anchor.raw_block());

    // Old bookmark id -> new (for consistent bookmarkEnd update)
    std::unordered_map<std::string, std::string> bookmark_id_map;

    for_each_descendant(tr, [&](pugi::xml_node cur) {
        std::string_view name = cur.name();
        if (name == "wp:docPr" || name == "pic:cNvPr") {
            const std::size_t uid = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
            ensure_attr(cur, "id").set_value(static_cast<unsigned long long>(uid));
        } else if (name == "w:bookmarkStart") {
            pugi::xml_attribute old_id = cur.attribute("w:id");
            if (!old_id) return;
            const int new_id = doc ? doc->next_bookmark_id() : generate_unique_bookmark_id();
            bookmark_id_map[old_id.as_string()] = std::to_string(new_id);
            ensure_attr(cur, "w:id").set_value(new_id);
        } else if (name == "w:id" && cur.parent() && std::strcmp(cur.parent().name(), "w:sdtPr") == 0) {
            // Content control IDs must stay unique across cloned SDT blocks
            const std::size_t uid = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
            ensure_attr(cur, "w:val").set_value(static_cast<unsigned long long>(uid));
        }
    });

    if (!bookmark_id_map.empty()) {
        for_each_descendant(tr, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:bookmarkEnd") != 0) return;
            pugi::xml_attribute old_id = cur.attribute("w:id");
            if (!old_id) return;
            if (auto it = bookmark_id_map.find(old_id.as_string()); it != bookmark_id_map.end()) {
                ensure_attr(cur, "w:id").set_value(it->second.c_str());
            }
        });
    }
}

[[nodiscard]] std::size_t replace_in_table_rows(
    std::span<const pugi::xml_node> rows,
    std::string_view open_tag,
    std::string_view close_tag,
    const TemplateRowData& row_data,
    const std::unordered_map<std::string, std::string>* global_fallbacks,
    const detail::DocumentAnchor& anchor,
    std::unordered_map<const void*, std::string>* out_template_texts = nullptr) {
    std::size_t count = 0;

    // Snapshot the ORIGINAL template text of every cloned paragraph BEFORE data substitution:
    // block markers and image placeholders are recognized only in template text, never in
    // substituted data (prevents Second-Order Template Injection — H-2)
    if (out_template_texts) {
        for (pugi::xml_node tr : rows) {
            for (pugi::xml_node p_node : collect_descendant_paragraphs(tr)) {
                // insert_or_assign: pugixml may reuse the address of a freed node for a new clone
                (*out_template_texts)[p_node.internal_object()] =
                    Paragraph(to_handle(p_node), anchor).text();
            }
        }
    }

    std::vector<std::string> braced_storage;
    braced_storage.reserve(row_data.size() + (global_fallbacks ? global_fallbacks->size() : 0));

    std::vector<std::pair<std::string_view, std::string_view>> primary_pairs;
    primary_pairs.reserve(row_data.size() + (global_fallbacks ? global_fallbacks->size() : 0));

    std::vector<std::pair<std::string_view, std::string_view>> fallback_prefix_pairs;
    StringSet seen_braced_keys;

    for (const auto& [key, val] : row_data) {
        if (key.empty()) continue;
        if (key.starts_with("{{") && key.ends_with("}}")) {
            primary_pairs.emplace_back(key, val);
            seen_braced_keys.insert(key);
        } else {
            braced_storage.push_back(std::format("{{{{{}}}}}", key));
            primary_pairs.emplace_back(braced_storage.back(), val);
            seen_braced_keys.insert(braced_storage.back());
            if (key.front() == '$' || key.front() == '%' || key.front() == '@') {
                fallback_prefix_pairs.emplace_back(key, val);
            }
        }
    }

    if (global_fallbacks) {
        for (const auto& [gkey, gval] : *global_fallbacks) {
            if (gkey.empty() || seen_braced_keys.contains(gkey)) continue;
            primary_pairs.emplace_back(gkey, gval);
        }
    }

    std::vector<std::pair<std::string_view, std::string_view>> tag_cleanup_pairs;
    if (!open_tag.empty()) tag_cleanup_pairs.emplace_back(open_tag, "");
    if (!close_tag.empty()) tag_cleanup_pairs.emplace_back(close_tag, "");

    // Primary and fallback substitutions are passed as a SINGLE list to one replace_all call:
    // matching is done by positions in the original text (Paragraph::replace_all and
    // replace_all_pairs_in_string), so a value substituted for one key is
    // not scanned again — second-order injection ("{{email}}" = "ceo@domain.com",
    // "@domain" = "INJECTED" => "ceoINJECTED.com") is impossible. In a paragraph, both {{key}}
    // and $key may coexist — one firing does not cancel the other, both are matched independently
    std::vector<std::pair<std::string_view, std::string_view>> substitution_pairs;
    substitution_pairs.reserve(primary_pairs.size() + fallback_prefix_pairs.size());
    substitution_pairs.insert(substitution_pairs.end(), primary_pairs.begin(), primary_pairs.end());
    substitution_pairs.insert(substitution_pairs.end(), fallback_prefix_pairs.begin(), fallback_prefix_pairs.end());

    for (pugi::xml_node tr : rows) {
        for (pugi::xml_node p_node : collect_descendant_paragraphs(tr)) {
            Paragraph para(to_handle(p_node), anchor);
            if (!tag_cleanup_pairs.empty()) {
                (void)para.replace_all(tag_cleanup_pairs);
            }
            if (!substitution_pairs.empty()) {
                count += para.replace_all(substitution_pairs);
            }
        }
        // Row data is substituted into DrawingML/VML text (labels, WordArt) as well,
        // which is not paragraph content.
        if (!substitution_pairs.empty()) {
            count += replace_in_drawing_and_vml(tr, substitution_pairs, nullptr, anchor.owner());
        }

        for (pugi::xml_node tc : tr.children("w:tc")) {
            if (pugi::xml_node tcPr = tc.child("w:tcPr")) {
                sort_tcPr(tcPr);
            }
            if (!tc.last_child() || std::strcmp(tc.last_child().name(), "w:p") != 0) {
                tc.append_child("w:p");
            }
        }
        if (pugi::xml_node trPr = tr.child("w:trPr")) {
            sort_trPr(trPr);
        }
    }
    return count;
}

// Safe recursive table traversal without caching removed nested <w:tbl> (Heap UAF protection)
[[nodiscard]] std::size_t process_table_mail_merge_in_node(
    pugi::xml_node node,
    std::string_view open_tag,
    std::string_view close_tag,
    std::span<const TemplateRowData> rows_data,
    const std::unordered_map<std::string, std::string>* global_fallbacks,
    std::unordered_set<const void*>* out_cloned_rows,
    const detail::DocumentAnchor& anchor,
    std::size_t depth = 0,
    std::unordered_map<const void*, std::string>* out_template_texts = nullptr) {
    if (!node || depth >= kMaxDomDepth) return 0;

    std::size_t total_cloned_rows = 0;

    if (std::strcmp(node.name(), "w:tbl") == 0) {
        pugi::xml_node tbl = node;
        for (pugi::xml_node tr = tbl.child("w:tr"); tr;) {
            const std::string row_text = extract_row_text(tr, anchor);
            const std::size_t open_pos = row_text.find(open_tag);
            if (open_pos == std::string::npos) {
                tr = tr.next_sibling("w:tr");
                continue;
            }

            pugi::xml_node end_tr;
            if (row_text.find(close_tag, open_pos + open_tag.size()) != std::string::npos) {
                end_tr = tr;
            } else {
                for (pugi::xml_node scan = tr.next_sibling("w:tr"); scan; scan = scan.next_sibling("w:tr")) {
                    const std::string scan_text = extract_row_text(scan, anchor);
                    if (scan_text.find(close_tag) != std::string::npos) {
                        end_tr = scan;
                        break;
                    }
                }
            }

            if (!end_tr) {
                tr = tr.next_sibling("w:tr");
                continue;
            }

            std::vector<pugi::xml_node> template_rows;
            for (pugi::xml_node curr = tr;; curr = curr.next_sibling("w:tr")) {
                template_rows.push_back(curr);
                if (curr == end_tr) break;
            }

            pugi::xml_node next_after_block = end_tr.next_sibling("w:tr");

            for (const auto& item_map : rows_data) {
                std::vector<pugi::xml_node> cloned_group;
                cloned_group.reserve(template_rows.size());

                for (pugi::xml_node tmpl_tr : template_rows) {
                    pugi::xml_node cloned_tr = tbl.insert_copy_before(tmpl_tr, tr);
                    regenerate_cloned_row_ids(cloned_tr, anchor);
                    cloned_group.push_back(cloned_tr);
                    if (out_cloned_rows) {
                        out_cloned_rows->insert(cloned_tr.internal_object());
                    }
                }

                (void)replace_in_table_rows(cloned_group, open_tag, close_tag, item_map, global_fallbacks,
                                            anchor, out_template_texts);
                total_cloned_rows += cloned_group.size();
            }

            for (pugi::xml_node tmpl_tr : template_rows) {
                // Tombstone of removed template rows: wrappers on their nodes become invalid
                anchor_retire_subtree(anchor.raw_block(), tmpl_tr);
                tbl.remove_child(tmpl_tr);
            }

            if (!tbl.child("w:tr")) {
                pugi::xml_node fallback_tr = tbl.append_child("w:tr");
                std::size_t col_count = 1;
                if (pugi::xml_node grid = tbl.child("w:tblGrid")) {
                    std::size_t grid_cols = 0;
                    for ([[maybe_unused]] pugi::xml_node col : grid.children("w:gridCol")) {
                        ++grid_cols;
                    }
                    if (grid_cols > 0) col_count = grid_cols;
                }
                for (std::size_t c = 0; c < col_count; ++c) {
                    fallback_tr.append_child("w:tc").append_child("w:p");
                }
            }

            tr = next_after_block;
        }
    }

    // Recursively descend into child nodes only after modifying the rows of the current table
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        total_cloned_rows += process_table_mail_merge_in_node(
            child, open_tag, close_tag, rows_data, global_fallbacks, out_cloned_rows, anchor, depth + 1,
            out_template_texts);
    }

    return total_cloned_rows;
}

// ---- Paragraph block templates: {{#if}}/{{else}}/{{/if}} and paragraph loops {{#name}} ----

struct TemplateBlockState {
    const std::unordered_map<std::string, std::vector<TemplateRowData>>* paragraph_blocks = nullptr;
    const std::unordered_map<std::string, std::string>* globals = nullptr;
    const std::unordered_map<std::string, bool>* conditions = nullptr;
    std::unordered_set<const void*>* cloned_nodes = nullptr;
    // Original template text of cloned paragraphs (see replace_in_table_rows / substitute_cloned_template_node)
    std::unordered_map<const void*, std::string>* template_texts = nullptr;
    std::size_t* ops = nullptr;
};

enum class BlockMarkerKind {
    None,
    OpenIf,
    Else,
    CloseIf,
    OpenLoop,
    CloseLoop
};

struct BlockMarker {
    BlockMarkerKind kind = BlockMarkerKind::None;
    std::string name;
    std::string expr;
};

[[nodiscard]] std::string_view trim_sv(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

[[nodiscard]] BlockMarker parse_block_marker(pugi::xml_node node,
                                             const DocumentAnchor& anchor,
                                             const TemplateBlockState& st) {
    BlockMarker marker;
    if (!node || node.type() != pugi::node_element || std::strcmp(node.name(), "w:p") != 0) {
        return marker;
    }
    // For a cloned node, marker-ness is determined by the ORIGINAL template text snapshot: data
    // substituted into the clone can never turn a paragraph into a control construct (H-2)
    std::string text_storage;
    std::string_view text;
    if (st.template_texts) {
        if (auto it = st.template_texts->find(node.internal_object()); it != st.template_texts->end()) {
            text = it->second;
        } else {
            text_storage = Paragraph(to_handle(node), anchor).text();
            text = text_storage;
        }
    } else {
        text_storage = Paragraph(to_handle(node), anchor).text();
        text = text_storage;
    }
    const std::string_view trimmed = trim_sv(text);
    if (trimmed.size() < 4 || !trimmed.starts_with("{{") || !trimmed.ends_with("}}")) {
        return marker;
    }
    const std::string_view inner = trim_sv(trimmed.substr(2, trimmed.size() - 4));
    if (inner == "else") {
        marker.kind = BlockMarkerKind::Else;
        return marker;
    }
    if (inner == "#if" || inner.starts_with("#if ") || inner.starts_with("#if\t")) {
        marker.kind = BlockMarkerKind::OpenIf;
        marker.name = "if";
        marker.expr = std::string(trim_sv(inner.substr(3)));
        return marker;
    }
    if (inner.starts_with("/")) {
        const std::string_view name = trim_sv(inner.substr(1));
        if (name == "if") {
            marker.kind = BlockMarkerKind::CloseIf;
            marker.name = "if";
            return marker;
        }
        if (!name.empty()) {
            marker.kind = BlockMarkerKind::CloseLoop;
            marker.name = std::string(name);
        }
        return marker;
    }
    if (inner.starts_with("#each ") || inner.starts_with("#each\t")) {
        const std::string_view name = trim_sv(inner.substr(5));
        if (!name.empty()) {
            marker.kind = BlockMarkerKind::OpenLoop;
            marker.name = std::string(name);
        }
        return marker;
    }
    if (inner.starts_with("#")) {
        const std::string_view name = trim_sv(inner.substr(1));
        if (!name.empty() && st.paragraph_blocks && st.paragraph_blocks->contains(std::string(name))) {
            marker.kind = BlockMarkerKind::OpenLoop;
            marker.name = std::string(name);
        }
    }
    return marker;
}

[[nodiscard]] bool template_string_is_truthy(std::string_view value) noexcept {
    const std::string_view v = trim_sv(value);
    if (v.empty()) return false;
    return !(ascii_iequals(v, "0") || ascii_iequals(v, "false") ||
             ascii_iequals(v, "no") || ascii_iequals(v, "off") || ascii_iequals(v, "null"));
}

[[nodiscard]] bool evaluate_template_condition(std::string_view expr, const TemplateBlockState& st) {
    expr = trim_sv(expr);
    bool negate = false;
    if (!expr.empty() && expr.front() == '!') {
        negate = true;
        expr = trim_sv(expr.substr(1));
    } else if (expr.starts_with("not ")) {
        negate = true;
        expr = trim_sv(expr.substr(4));
    }
    if (expr.empty()) return false;

    bool result = false;
    bool found = false;
    if (st.conditions) {
        if (auto it = st.conditions->find(std::string(expr)); it != st.conditions->end()) {
            result = it->second;
            found = true;
        }
    }
    if (!found && st.globals) {
        const std::string braced = std::format("{{{{{}}}}}", expr);
        if (auto it = st.globals->find(braced); it != st.globals->end()) {
            result = template_string_is_truthy(it->second);
            found = true;
        } else if (auto it2 = st.globals->find(std::string(expr)); it2 != st.globals->end()) {
            result = template_string_is_truthy(it2->second);
            found = true;
        }
    }
    return negate ? !result : result;
}

void remove_template_node(pugi::xml_node node, const DocumentAnchor& anchor) {
    if (!node) return;
    if (node.type() == pugi::node_element) {
        anchor_retire_subtree(anchor.raw_block(), node);
    }
    pugi::xml_node parent = node.parent();
    if (parent) parent.remove_child(node);
}

[[nodiscard]] std::vector<pugi::xml_node> collect_sibling_nodes(pugi::xml_node open,
                                                              pugi::xml_node stop_before) {
    std::vector<pugi::xml_node> nodes;
    for (pugi::xml_node n = open ? open.next_sibling() : pugi::xml_node{}; n && n != stop_before;
         n = n.next_sibling()) {
        nodes.push_back(n);
    }
    return nodes;
}

void substitute_cloned_template_node(pugi::xml_node clone,
                                     const TemplateRowData& row_data,
                                     const std::unordered_map<std::string, std::string>* global_fallbacks,
                                     const DocumentAnchor& anchor,
                                     std::size_t& ops,
                                     std::unordered_map<const void*, std::string>* out_template_texts = nullptr) {
    if (!clone) return;

    std::vector<std::string> braced_storage;
    braced_storage.reserve(row_data.size() + (global_fallbacks ? global_fallbacks->size() : 0));
    std::vector<std::pair<std::string_view, std::string_view>> primary_pairs;
    std::vector<std::pair<std::string_view, std::string_view>> fallback_prefix_pairs;
    StringSet seen_braced_keys;

    for (const auto& [key, val] : row_data) {
        if (key.empty()) continue;
        if (key.starts_with("{{") && key.ends_with("}}")) {
            primary_pairs.emplace_back(key, val);
            seen_braced_keys.insert(key);
        } else {
            braced_storage.push_back(std::format("{{{{{}}}}}", key));
            primary_pairs.emplace_back(braced_storage.back(), val);
            seen_braced_keys.insert(braced_storage.back());
            if (key.front() == '$' || key.front() == '%' || key.front() == '@') {
                fallback_prefix_pairs.emplace_back(key, val);
            }
        }
    }
    if (global_fallbacks) {
        for (const auto& [gkey, gval] : *global_fallbacks) {
            if (gkey.empty() || seen_braced_keys.contains(gkey)) continue;
            primary_pairs.emplace_back(gkey, gval);
        }
    }

    std::vector<std::pair<std::string_view, std::string_view>> substitution_pairs;
    substitution_pairs.reserve(primary_pairs.size() + fallback_prefix_pairs.size());
    substitution_pairs.insert(substitution_pairs.end(), primary_pairs.begin(), primary_pairs.end());
    substitution_pairs.insert(substitution_pairs.end(), fallback_prefix_pairs.begin(), fallback_prefix_pairs.end());
    if (substitution_pairs.empty()) return;

    // Snapshot the ORIGINAL template text of the clone's paragraphs BEFORE data substitution:
    // block markers / image placeholders are recognized only in template text, never in data (H-2)
    if (out_template_texts) {
        auto snapshot = [&](pugi::xml_node p_node) {
            (*out_template_texts)[p_node.internal_object()] =
                Paragraph(to_handle(p_node), anchor).text();
        };
        if (std::strcmp(clone.name(), "w:p") == 0) snapshot(clone);
        for (pugi::xml_node p_node : collect_descendant_paragraphs(clone)) snapshot(p_node);
    }

    auto apply_to_paragraph = [&](pugi::xml_node p_node) {
        ops += Paragraph(to_handle(p_node), anchor).replace_all(substitution_pairs);
    };
    if (std::strcmp(clone.name(), "w:p") == 0) {
        apply_to_paragraph(clone);
    }
    for (pugi::xml_node p_node : collect_descendant_paragraphs(clone)) {
        apply_to_paragraph(p_node);
    }
    ops += replace_in_drawing_and_vml(clone, substitution_pairs, nullptr, anchor.owner());
}

struct CachedBlockMarker {
    BlockMarker marker;
    pugi::xml_node close_node; // matching close of OpenIf / OpenLoop (empty = unmatched)
    pugi::xml_node else_node;  // Else branch of OpenIf
};

using BlockMarkerCache = std::unordered_map<const void*, CachedBlockMarker>;

// Parses block markers and matches open/close pairs for every sibling from `start` until the
// first sibling that is already cached (the original nodes), in ONE linear pass with explicit
// stacks (if nesting and per-name loop stacks). A scan started at a dynamically inserted loop clone
// caches the whole contiguous clone region and stops at the next original sibling, so no original
// sibling is parsed again. This removes the O(B^2) rescan of all following siblings for every
// unmatched/nested block or loop iteration.
void build_block_marker_cache(pugi::xml_node start,
                              const DocumentAnchor& anchor,
                              const TemplateBlockState& st,
                              BlockMarkerCache& cache) {
    struct IfFrame {
        pugi::xml_node open;
        pugi::xml_node else_node;
    };
    std::vector<pugi::xml_node> if_opens;
    std::vector<pugi::xml_node> if_elses;
    std::unordered_map<std::string, std::vector<pugi::xml_node>> loop_stacks;
    // Opened loops in source order: the documented close form {{/each}} carries no collection
    // name, it closes the most recently opened loop (M-1)
    std::vector<std::pair<std::string, pugi::xml_node>> loop_open_order;

    for (pugi::xml_node n = start; n; n = n.next_sibling()) {
        const void* key = n.internal_object();
        if (cache.contains(key)) break; // reached already cached original siblings
        CachedBlockMarker entry;
        entry.marker = parse_block_marker(n, anchor, st);
        const BlockMarkerKind kind = entry.marker.kind;
        const std::string name = entry.marker.name;
        auto [it, inserted] = cache.emplace(key, std::move(entry));
        (void)inserted;
        if (kind == BlockMarkerKind::OpenIf) {
            if_opens.push_back(n);
            if_elses.emplace_back();
        } else if (kind == BlockMarkerKind::Else) {
            if (!if_opens.empty() && !if_elses.back()) {
                if_elses.back() = n;
            }
        } else if (kind == BlockMarkerKind::CloseIf) {
            if (!if_opens.empty()) {
                const pugi::xml_node open = if_opens.back();
                const pugi::xml_node else_node = if_elses.back();
                if_opens.pop_back();
                if_elses.pop_back();
                auto open_it = cache.find(open.internal_object());
                if (open_it != cache.end()) {
                    open_it->second.close_node = n;
                    open_it->second.else_node = else_node;
                }
            }
        } else if (kind == BlockMarkerKind::OpenLoop) {
            loop_stacks[name].push_back(n);
            loop_open_order.emplace_back(name, n);
        } else if (kind == BlockMarkerKind::CloseLoop) {
            // Resolve which open loop this close belongs to. {{/each}} closes the most recently
            // opened loop ({{#each name}} or {{#name}}) regardless of its collection name (M-1);
            // {{/name}} keeps matching the per-name stack
            std::string open_name;
            pugi::xml_node open;
            if (name == "each") {
                if (!loop_open_order.empty()) {
                    open_name = loop_open_order.back().first;
                    open = loop_open_order.back().second;
                    loop_open_order.pop_back();
                    auto stack_it = loop_stacks.find(open_name);
                    if (stack_it != loop_stacks.end() && !stack_it->second.empty() &&
                        stack_it->second.back() == open) {
                        stack_it->second.pop_back();
                    }
                }
            } else if (auto stack_it = loop_stacks.find(name);
                       stack_it != loop_stacks.end() && !stack_it->second.empty()) {
                open = stack_it->second.back();
                stack_it->second.pop_back();
                open_name = name;
                for (auto order_it = loop_open_order.rbegin(); order_it != loop_open_order.rend();
                     ++order_it) {
                    if (order_it->second == open) {
                        loop_open_order.erase(std::next(order_it).base());
                        break;
                    }
                }
            }
            if (open) {
                auto open_it = cache.find(open.internal_object());
                if (open_it != cache.end()) {
                    open_it->second.close_node = n;
                }
            }
        }
    }
}

void process_block_container(pugi::xml_node container,
                             const DocumentAnchor& anchor,
                             const TemplateBlockState& st,
                             bool allow_loops,
                             bool in_table,
                             std::size_t depth = 0) {
    if (!container || depth >= kMaxDomDepth) return;

    // 1. Resolve constructs at the direct children level in ONE forward pass.
    // All markers and their matching close/else nodes are precomputed in a single linear scan
    // (build_block_marker_cache), so neither nested nor unclosed blocks cause a quadratic rescan.
    // After a construct is resolved the cursor continues from the first node of the kept branch
    // (or the first clone of a loop), never from container.first_child()
    pugi::xml_node child = container.first_child();
    BlockMarkerCache marker_cache;
    build_block_marker_cache(child, anchor, st, marker_cache);
    while (child) {
        auto marker_it = marker_cache.find(child.internal_object());
        if (marker_it == marker_cache.end()) {
            // A dynamically inserted node (loop clone): scan from it to the end once and cache all markers
            build_block_marker_cache(child, anchor, st, marker_cache);
            marker_it = marker_cache.find(child.internal_object());
            if (marker_it == marker_cache.end()) {
                child = child.next_sibling();
                continue;
            }
        }
        const BlockMarkerKind kind = marker_it->second.marker.kind;

        if (kind == BlockMarkerKind::OpenIf) {
            const std::string expr = marker_it->second.marker.expr;
            const pugi::xml_node close_node = marker_it->second.close_node;
            const pugi::xml_node else_node = marker_it->second.else_node;
            if (!close_node) {
                child = child.next_sibling();
                continue;
            }
            pugi::xml_node after_block = close_node.next_sibling();
            const pugi::xml_node true_stop = else_node ? else_node : close_node;
            const auto true_nodes = collect_sibling_nodes(child, true_stop);
            std::vector<pugi::xml_node> false_nodes;
            if (else_node) {
                false_nodes = collect_sibling_nodes(else_node, close_node);
            }
            const bool condition = evaluate_template_condition(expr, st);
            const auto& to_remove = condition ? false_nodes : true_nodes;
            const auto& kept_nodes = condition ? true_nodes : false_nodes;
            for (pugi::xml_node n : to_remove) {
                marker_cache.erase(n.internal_object());
                remove_template_node(n, anchor);
            }
            marker_cache.erase(else_node.internal_object());
            remove_template_node(else_node, anchor);
            marker_cache.erase(close_node.internal_object());
            remove_template_node(close_node, anchor);
            marker_cache.erase(child.internal_object());
            remove_template_node(child, anchor);
            if (st.ops) ++(*st.ops);
            // The kept branch stays in place: continue the pass from its first node (or after the block)
            child = kept_nodes.empty() ? after_block : kept_nodes.front();
            continue;
        }

        if (kind == BlockMarkerKind::OpenLoop && allow_loops && !in_table &&
            st.paragraph_blocks && st.paragraph_blocks->contains(marker_it->second.marker.name)) {
            const std::string loop_name = marker_it->second.marker.name;
            const pugi::xml_node close_node = marker_it->second.close_node;
            if (!close_node) {
                child = child.next_sibling();
                continue;
            }
            pugi::xml_node after_block = close_node.next_sibling();
            const auto body_nodes = collect_sibling_nodes(child, close_node);
            const auto& rows = st.paragraph_blocks->at(loop_name);
            pugi::xml_node first_clone;
            for (const auto& row : rows) {
                for (pugi::xml_node tmpl_node : body_nodes) {
                    if (tmpl_node.type() != pugi::node_element) continue;
                    pugi::xml_node clone = container.insert_copy_before(tmpl_node, child);
                    if (!clone) continue;
                    if (!first_clone) first_clone = clone;
                    if (st.cloned_nodes) st.cloned_nodes->insert(clone.internal_object());
                    regenerate_cloned_row_ids(clone, anchor);
                    if (st.ops) ++(*st.ops);
                    std::size_t row_ops = 0;
                    substitute_cloned_template_node(clone, row, st.globals, anchor, row_ops,
                                                    st.template_texts);
                    if (st.ops) *st.ops += row_ops;
                }
            }
            for (pugi::xml_node body_node : body_nodes) {
                marker_cache.erase(body_node.internal_object());
                remove_template_node(body_node, anchor);
            }
            marker_cache.erase(close_node.internal_object());
            remove_template_node(close_node, anchor);
            marker_cache.erase(child.internal_object());
            remove_template_node(child, anchor);
            child = first_clone ? first_clone : after_block;
            continue;
        }

        child = child.next_sibling();
    }

    // 2. Descend into nested block containers: SDT content and table cells
    for (pugi::xml_node nested = container.first_child(); nested;) {
        pugi::xml_node next = nested.next_sibling();
        if (nested.type() == pugi::node_element) {
            const std::string_view name = nested.name();
            if (name == "w:sdt") {
                if (pugi::xml_node content = nested.child("w:sdtContent")) {
                    process_block_container(content, anchor, st, allow_loops, in_table, depth + 1);
                }
            } else if (name == "w:sdtContent") {
                process_block_container(nested, anchor, st, allow_loops, in_table, depth + 1);
            } else if (name == "w:tbl") {
                for (pugi::xml_node tr : nested.children("w:tr")) {
                    for (pugi::xml_node tc : tr.children("w:tc")) {
                        // Paragraph loops are defined for paragraphs outside tables; conditionals
                        // inside table cells are still resolved
                        process_block_container(tc, anchor, st, false, true, depth + 1);
                    }
                }
            }
        }
        nested = next;
    }
}

[[nodiscard]] pugi::xml_node first_element_child(pugi::xml_document& doc) {
    for (pugi::xml_node n : doc.children()) {
        if (n.type() == pugi::node_element) return n;
    }
    return pugi::xml_node{};
}

void process_blocks_on_root(pugi::xml_node root,
                            const DocumentAnchor& anchor,
                            const TemplateBlockState& st) {
    if (!root) return;
    const std::string_view name = root.name();
    if (name == "w:footnotes" || name == "w:endnotes" || name == "w:comments") {
        for (pugi::xml_node item : root.children()) {
            if (item.type() == pugi::node_element) {
                process_block_container(item, anchor, st, true, false);
            }
        }
        return;
    }
    process_block_container(root, anchor, st, true, false);
}

void process_template_images(Document* doc,
                             pugi::xml_node root,
                             const std::unordered_map<std::string, TemplateImage>& images,
                             std::size_t& ops,
                             const std::unordered_map<const void*, std::string>* template_texts = nullptr) {
    if (!doc || !root || images.empty()) return;
    const auto paragraphs = collect_descendant_paragraphs(root);
    for (pugi::xml_node p_node : paragraphs) {
        for (const auto& [key, tmpl_image] : images) {
            if (key.empty()) continue;
            const std::string token = std::format("{{{{image:{}}}}}", key);
            Paragraph para(to_handle(p_node), doc->self_anchor());
            if (!para.is_valid()) continue;
            const std::string p_text = para.text();
            // Cloned paragraphs are checked against their ORIGINAL template text: an
            // "{{image:key}}" string that came from row data must never be executed (H-2)
            std::string_view detect_text = p_text;
            if (template_texts) {
                if (auto it = template_texts->find(p_node.internal_object()); it != template_texts->end()) {
                    detect_text = it->second;
                }
            }
            if (detect_text.find(token) == std::string::npos) continue;

            std::vector<std::uint8_t> data = tmpl_image.data;
            std::string extension = tmpl_image.extension;
            if (data.empty() && !tmpl_image.path.empty()) {
                const std::filesystem::path img_path = std::filesystem::path(tmpl_image.path);
                std::ifstream f(img_path, std::ios::binary | std::ios::ate);
                if (f) {
                    const std::streamsize sz = f.tellg();
                    if (sz > 0) {
                        f.seekg(0, std::ios::beg);
                        data.resize(static_cast<std::size_t>(sz));
                        if (!f.read(reinterpret_cast<char*>(data.data()), sz)) data.clear();
                    }
                }
                if (extension.empty()) extension = path_to_utf8(img_path.extension());
            }
            if (data.empty()) continue;

            const std::string_view trimmed = trim_sv(detect_text);
            if (trimmed == token) {
                AnchorBlock* const anchor_block = doc->self_anchor().raw_block();
                for (pugi::xml_node c = p_node.first_child(); c;) {
                    pugi::xml_node next = c.next_sibling();
                    if (c.type() == pugi::node_element && std::strcmp(c.name(), "w:pPr") == 0) {
                        c = next;
                        continue;
                    }
                    // A text box inside the removed content may contain a cached table
                    if (subtree_contains_table(c)) {
                        invalidate_table_structure_cache(doc);
                    }
                    // Tombstone the removed children BEFORE remove_child (H-1)
                    anchor_retire_subtree(anchor_block, c);
                    p_node.remove_child(c);
                    c = next;
                }
                if (doc->add_image_from_memory(para, data.data(), data.size(), extension, tmpl_image.options)) {
                    ++ops;
                }
            } else {
                if (doc->add_image_from_memory(para, data.data(), data.size(), extension, tmpl_image.options)) {
                    const std::pair<std::string_view, std::string_view> empty_repl(token, "");
                    (void)para.replace_all(std::span<const std::pair<std::string_view, std::string_view>>(&empty_repl, 1));
                    ++ops;
                }
            }
        }
    }
}

} // namespace

std::string Document::get_text() const {
    std::string text;
    if (!m_impl || !m_impl->m_body) return text;
    collect_block_container_text(m_impl->m_body, self_anchor(), text);
    return text;
}

std::size_t Document::replace_text(std::string_view placeholder, std::string_view replacement) {
    if (!m_impl || placeholder.empty()) return 0;
    std::unordered_map<std::string, std::string> single_map{
        {std::string(placeholder), std::string(replacement)}
    };
    return replace_all(single_map);
}

std::size_t Document::replace_all(const std::unordered_map<std::string, std::string>& replacements) {
    if (!m_impl || replacements.empty()) return 0;

    std::size_t total_replaced = 0;
    std::vector<std::pair<std::string_view, std::string_view>> pairs;
    pairs.reserve(replacements.size());
    for (const auto& [k, v] : replacements) {
        if (!k.empty()) pairs.emplace_back(k, v);
    }
    if (pairs.empty()) return 0;

    auto process_root = [&](pugi::xml_node root) {
        if (!root) return;
        for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
            total_replaced += Paragraph(to_handle(p_node), self_anchor()).replace_all(pairs);
        }
        total_replaced += replace_in_drawing_and_vml(root, pairs, nullptr, this);
    };

    process_root(m_impl->m_body);

    for (auto& entry : m_impl->m_header_footers) {
        if (entry.xml_doc) {
            process_root(*entry.xml_doc);
        }
    }

    if (m_impl->m_has_footnotes_doc) {
        process_root(m_impl->m_footnotes_doc);
    }
    if (m_impl->m_has_endnotes_doc) {
        process_root(m_impl->m_endnotes_doc);
    }
    if (m_impl->m_has_comments_doc) {
        process_root(m_impl->m_comments_doc);
    }

    return total_replaced;
}

std::size_t Document::merge_table_rows(std::string_view block_name,
                                       std::span<const TemplateRowData> rows_data) {
    if (!m_impl || block_name.empty()) return 0;
    // Table Merge clones and removes <w:tr> directly in the DOM — the table structure cache becomes stale
    m_impl->m_table_cache.clear();

    std::string clean_name(block_name);
    if (clean_name.starts_with("{{#") && clean_name.ends_with("}}")) {
        clean_name = clean_name.substr(3, clean_name.size() - 5);
    } else if (clean_name.starts_with("{{") && clean_name.ends_with("}}")) {
        clean_name = clean_name.substr(2, clean_name.size() - 4);
    }

    if (clean_name.empty()) return 0;

    const std::string open_tag = std::format("{{{{#{}}}}}", clean_name);
    const std::string close_tag = std::format("{{{{/{}}}}}", clean_name);

    std::size_t total_cloned = 0;
    if (m_impl->m_body) {
        total_cloned += process_table_mail_merge_in_node(
            m_impl->m_body, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor());
    }
    for (auto& entry : m_impl->m_header_footers) {
        if (entry.xml_doc) {
            total_cloned += process_table_mail_merge_in_node(
                *entry.xml_doc, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor());
        }
    }
    // Template rows have been removed from the DOM: reset the table structure cache and increment
    // the DOM epoch (wrappers on removed rows/cells become dangling)
    m_impl->invalidate_dom_caches();
    return total_cloned;
}

std::size_t Document::render_template(
    const std::unordered_map<std::string, std::string>& global_replacements,
    const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks) {
    TemplateContext context;
    context.replacements = global_replacements;
    context.table_blocks = table_blocks;
    return render_document(context);
}

std::size_t Document::render_document(const TemplateContext& context) {
    if (!m_impl) return 0;
    // Template blocks clone and remove DOM nodes directly — the table structure cache becomes stale
    m_impl->m_table_cache.clear();
    std::size_t total_ops = 0;
    std::unordered_set<const void*> cloned_nodes;
    // Original template text of every cloned paragraph (set BEFORE data substitution, see H-2)
    std::unordered_map<const void*, std::string> template_texts;
    const DocumentAnchor anchor = self_anchor();

    const auto for_each_document_root = [&](auto&& fn) {
        if (m_impl->m_body) fn(m_impl->m_body);
        for (auto& entry : m_impl->m_header_footers) {
            if (entry.xml_doc) {
                if (pugi::xml_node root = first_element_child(*entry.xml_doc)) fn(root);
            }
        }
        if (m_impl->m_has_footnotes_doc) {
            if (pugi::xml_node root = first_element_child(m_impl->m_footnotes_doc)) fn(root);
        }
        if (m_impl->m_has_endnotes_doc) {
            if (pugi::xml_node root = first_element_child(m_impl->m_endnotes_doc)) fn(root);
        }
        if (m_impl->m_has_comments_doc) {
            if (pugi::xml_node root = first_element_child(m_impl->m_comments_doc)) fn(root);
        }
    };

    // 1. Clone table blocks with simultaneous single-pass substitution of row fields and global fields
    // (prevents Second-Order Template Injection when row data contains text like {{global_key}})
    for (const auto& [block_name, rows] : context.table_blocks) {
        if (block_name.empty()) continue;
        std::string clean_name(block_name);
        if (clean_name.starts_with("{{#") && clean_name.ends_with("}}")) {
            clean_name = clean_name.substr(3, clean_name.size() - 5);
        } else if (clean_name.starts_with("{{") && clean_name.ends_with("}}")) {
            clean_name = clean_name.substr(2, clean_name.size() - 4);
        }
        if (clean_name.empty()) continue;

        const std::string open_tag = std::format("{{{{#{}}}}}", clean_name);
        const std::string close_tag = std::format("{{{{/{}}}}}", clean_name);

        if (m_impl->m_body) {
            total_ops += process_table_mail_merge_in_node(
                m_impl->m_body, open_tag, close_tag, rows, &context.replacements, &cloned_nodes, anchor,
                0, &template_texts);
        }
        for (auto& entry : m_impl->m_header_footers) {
            if (entry.xml_doc) {
                total_ops += process_table_mail_merge_in_node(
                    *entry.xml_doc, open_tag, close_tag, rows, &context.replacements, &cloned_nodes, anchor,
                    0, &template_texts);
            }
        }
    }

    // Template rows have been removed from the DOM: reset the table structure cache and increment
    // the DOM epoch (wrappers on removed rows/cells become dangling)
    m_impl->invalidate_dom_caches();

    // 2. Resolve paragraph blocks ({{#if}}, {{#name}} loops) including inside w:sdt content controls
    if (!context.conditions.empty() || !context.paragraph_blocks.empty() || !context.replacements.empty()) {
        TemplateBlockState block_state;
        block_state.paragraph_blocks = &context.paragraph_blocks;
        block_state.globals = &context.replacements;
        block_state.conditions = &context.conditions;
        block_state.cloned_nodes = &cloned_nodes;
        block_state.template_texts = &template_texts;
        block_state.ops = &total_ops;
        for_each_document_root([&](pugi::xml_node root) {
            process_blocks_on_root(root, anchor, block_state);
        });
        m_impl->invalidate_dom_caches();
    }

    // 3. Image placeholders {{image:key}} are resolved before global replacement so that
    // substitution data cannot inject image placeholders
    if (!context.images.empty()) {
        for_each_document_root([&](pugi::xml_node root) {
            process_template_images(this, root, context.images, total_ops, &template_texts);
        });
    }

    // 4. Perform global replacement in all other document nodes, skipping cloned blocks
    if (!context.replacements.empty()) {
        std::vector<std::pair<std::string_view, std::string_view>> pairs;
        pairs.reserve(context.replacements.size());
        for (const auto& [k, v] : context.replacements) {
            if (!k.empty()) pairs.emplace_back(k, v);
        }
        if (!pairs.empty()) {
            for_each_document_root([&](pugi::xml_node root) {
                for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
                    if (!is_inside_cloned_row(p_node, cloned_nodes)) {
                        total_ops += Paragraph(to_handle(p_node), anchor).replace_all(pairs);
                    }
                }
                // Cloned blocks are already filled with row data — global replacement
                // in their DrawingML/VML is not performed (Second-Order Template Injection protection).
                total_ops += replace_in_drawing_and_vml(root, pairs, &cloned_nodes, anchor.owner());
            });
        }
    }

    return total_ops;
}

} // namespace ooxpress
