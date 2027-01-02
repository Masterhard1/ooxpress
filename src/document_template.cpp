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
#include <deque>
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

// ---- Template expressions: formatters, missing-key policy, render report ----

struct TemplateRenderState {
    MissingKeyPolicy policy = MissingKeyPolicy::KeepLiteral;
    TemplateRenderReport* report = nullptr;
    const TemplateContext* context = nullptr;
};

// Loop scope chain for nested loops: each nested loop pushes one node whose fields
// shadow the enclosing scopes (inner -> outer -> global replacements).
struct ScopeNode {
    const TemplateRowData* flat_fields = nullptr; // row of paragraph_blocks/table_blocks
    const TemplateRecord* record = nullptr;       // record of nested_blocks
    const ScopeNode* parent = nullptr;
};

// Lookup scope for a placeholder expression: row fields shadow global replacements.
// Any of the pointers may be null (global pass has no row; legacy merge_table_rows has no globals)
struct SubstitutionScope {
    const TemplateRowData* row = nullptr;
    const ScopeNode* scope = nullptr;
    const std::unordered_map<std::string, std::string>* globals = nullptr;
    const TemplateRenderState* state = nullptr;
};

[[nodiscard]] std::string sanitize_generated_value(std::string_view value) {
    bool needs_sanitize = !is_valid_utf8_xml(value);
    if (!needs_sanitize) {
        for (const char c : value) {
            if (is_invalid_xml_char(c)) {
                needs_sanitize = true;
                break;
            }
        }
    }
    return needs_sanitize ? sanitize_xml_utf8(value) : std::string(value);
}

[[nodiscard]] bool lookup_template_key(const SubstitutionScope& scope,
                                       std::string_view key,
                                       std::string_view& out) {
    auto find_in = [&](const auto& map, std::string_view k) -> bool {
        const auto it = map.find(std::string(k));
        if (it == map.end()) return false;
        out = it->second;
        return true;
    };
    auto find_with_braced = [&](const auto& map) -> bool {
        if (find_in(map, key)) return true;
        std::string braced;
        braced.reserve(key.size() + 4);
        braced += "{{";
        braced += key;
        braced += "}}";
        return find_in(map, braced);
    };
    if (scope.row && find_with_braced(*scope.row)) return true;
    for (const ScopeNode* node = scope.scope; node; node = node->parent) {
        if (node->flat_fields && find_with_braced(*node->flat_fields)) return true;
        if (node->record && find_with_braced(node->record->fields)) return true;
    }
    if (scope.globals && find_with_braced(*scope.globals)) return true;
    return false;
}

[[nodiscard]] std::string_view trim_sv(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

[[nodiscard]] bool template_string_is_truthy(std::string_view value) noexcept {
    const std::string_view v = trim_sv(value);
    if (v.empty()) return false;
    return !(ascii_iequals(v, "0") || ascii_iequals(v, "false") ||
             ascii_iequals(v, "no") || ascii_iequals(v, "off") || ascii_iequals(v, "null"));
}

[[nodiscard]] bool lookup_scope_field(const ScopeNode* scope, std::string_view key, std::string_view& out) {
    auto find_in = [&](const auto& map) -> bool {
        const auto it = map.find(std::string(key));
        if (it != map.end()) {
            out = it->second;
            return true;
        }
        std::string braced;
        braced.reserve(key.size() + 4);
        braced += "{{";
        braced += key;
        braced += "}}";
        const auto bit = map.find(braced);
        if (bit != map.end()) {
            out = bit->second;
            return true;
        }
        return false;
    };
    for (const ScopeNode* node = scope; node; node = node->parent) {
        if (node->flat_fields && find_in(*node->flat_fields)) return true;
        if (node->record && find_in(node->record->fields)) return true;
    }
    return false;
}

[[nodiscard]] bool evaluate_template_condition(std::string_view expr,
                                               const TemplateContext* ctx,
                                               const ScopeNode* scope) {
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
    if (ctx) {
        if (auto it = ctx->conditions.find(std::string(expr)); it != ctx->conditions.end()) {
            result = it->second;
            found = true;
        }
    }
    if (!found && scope) {
        std::string_view value;
        if (lookup_scope_field(scope, expr, value)) {
            result = template_string_is_truthy(value);
            found = true;
        }
    }
    if (!found && ctx) {
        const std::string braced = std::format("{{{{{}}}}}", expr);
        if (auto it = ctx->replacements.find(braced); it != ctx->replacements.end()) {
            result = template_string_is_truthy(it->second);
            found = true;
        } else if (auto it2 = ctx->replacements.find(std::string(expr)); it2 != ctx->replacements.end()) {
            result = template_string_is_truthy(it2->second);
            found = true;
        }
    }
    return !negate ? result : !result;
}

// ---- Inline conditionals inside a single paragraph: text {{#if expr}}...{{else}}...{{/if}} text ----

struct InlineConditionSpan {
    std::size_t start = 0;
    std::size_t end = 0;
};

struct InlineIfNode {
    std::size_t open_start = 0;
    std::size_t open_end = 0;
    std::size_t else_start = 0;
    std::size_t else_end = 0;
    std::size_t close_start = 0;
    std::size_t close_end = 0;
    bool has_else = false;
    std::string expr;
    std::vector<InlineIfNode> then_children;
    std::vector<InlineIfNode> else_children;
};

enum class InlineMarkerKind {
    OpenIf,
    Else,
    CloseIf
};

struct InlineMarkerToken {
    InlineMarkerKind kind = InlineMarkerKind::OpenIf;
    std::size_t start = 0;
    std::size_t end = 0;
    std::string expr;
};

[[nodiscard]] std::vector<InlineMarkerToken> tokenize_inline_markers(std::string_view text) {
    std::vector<InlineMarkerToken> tokens;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t open = text.find("{{", pos);
        if (open == std::string_view::npos) break;
        const std::size_t close = text.find("}}", open + 2);
        if (close == std::string_view::npos) break;
        const std::string_view inner = trim_sv(text.substr(open + 2, close - open - 2));
        const std::size_t token_end = close + 2;
        if (inner == "else") {
            tokens.push_back(InlineMarkerToken{.kind = InlineMarkerKind::Else, .start = open, .end = token_end});
        } else if (inner == "/if") {
            tokens.push_back(InlineMarkerToken{.kind = InlineMarkerKind::CloseIf, .start = open, .end = token_end});
        } else if (inner == "#if" || inner.starts_with("#if ") || inner.starts_with("#if\t")) {
            std::string expr(inner.size() > 3 ? trim_sv(inner.substr(3)) : std::string_view{});
            tokens.push_back(InlineMarkerToken{.kind = InlineMarkerKind::OpenIf, .start = open, .end = token_end,
                                               .expr = std::move(expr)});
        }
        pos = token_end;
    }
    return tokens;
}

// Returns 0 at the end of the token stream, 1 when stopped by {{else}}, 2 when stopped by {{/if}}
[[nodiscard]] int parse_inline_if_nodes(const std::vector<InlineMarkerToken>& tokens,
                                        std::size_t& idx,
                                        std::vector<InlineIfNode>& out,
                                        std::size_t depth) {
    constexpr std::size_t kMaxInlineDepth = 64;
    while (idx < tokens.size()) {
        const InlineMarkerToken& tok = tokens[idx];
        if (tok.kind == InlineMarkerKind::Else) return 1;
        if (tok.kind == InlineMarkerKind::CloseIf) return 2;
        if (tok.kind != InlineMarkerKind::OpenIf) {
            ++idx;
            continue;
        }
        if (depth >= kMaxInlineDepth) {
            ++idx;
            continue;
        }
        InlineIfNode node;
        node.open_start = tok.start;
        node.open_end = tok.end;
        node.expr = tok.expr;
        ++idx;
        int status = parse_inline_if_nodes(tokens, idx, node.then_children, depth + 1);
        if (status == 1) {
            node.has_else = true;
            node.else_start = tokens[idx].start;
            node.else_end = tokens[idx].end;
            ++idx;
            status = parse_inline_if_nodes(tokens, idx, node.else_children, depth + 1);
        }
        if (status == 2) {
            node.close_start = tokens[idx].start;
            node.close_end = tokens[idx].end;
            ++idx;
            out.push_back(std::move(node));
        }
        // Unmatched {{#if}}: the construct stays literal in the paragraph
    }
    return 0;
}

void collect_inline_condition_erases(const std::vector<InlineIfNode>& nodes,
                                     const TemplateContext* ctx,
                                     const ScopeNode* scope,
                                     std::vector<InlineConditionSpan>& erases,
                                     std::size_t& evaluated) {
    for (const InlineIfNode& node : nodes) {
        const bool condition = evaluate_template_condition(node.expr, ctx, scope);
        ++evaluated;
        erases.push_back(InlineConditionSpan{node.open_start, node.open_end});
        erases.push_back(InlineConditionSpan{node.close_start, node.close_end});
        if (condition) {
            if (node.has_else) {
                // {{else}} marker plus the whole false branch
                erases.push_back(InlineConditionSpan{node.else_start, node.close_start});
            }
            collect_inline_condition_erases(node.then_children, ctx, scope, erases, evaluated);
        } else if (node.has_else) {
            // Whole true branch and the {{else}} marker; the false branch stays
            erases.push_back(InlineConditionSpan{node.open_end, node.else_start});
            erases.push_back(InlineConditionSpan{node.else_start, node.else_end});
            collect_inline_condition_erases(node.else_children, ctx, scope, erases, evaluated);
        } else {
            erases.push_back(InlineConditionSpan{node.open_end, node.close_start});
        }
    }
}

struct InlineTextSegment {
    pugi::xml_node node{};
    std::size_t start = 0;
    std::size_t end = 0;
    std::string text;
    bool is_separator = false;
};

void collect_inline_segments(pugi::xml_node current,
                             std::vector<InlineTextSegment>& segments,
                             std::string& text,
                             std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node child : current.children()) {
        const std::string_view name = child.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") {
            continue;
        }
        if (name == "w:t" || name == "m:t") {
            std::string val = child.child_value();
            const std::size_t start = text.size();
            text += val;
            segments.push_back(InlineTextSegment{child, start, text.size(), std::move(val), false});
        } else if (name == "w:br") {
            const std::string_view br_type = child.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") {
                const std::size_t start = text.size();
                text.push_back('\n');
                segments.push_back(InlineTextSegment{child, start, text.size(), "\n", true});
            }
        } else if (name == "w:cr" || name == "w:tab") {
            const char sep = (name == "w:tab") ? '\t' : '\n';
            const std::size_t start = text.size();
            text.push_back(sep);
            segments.push_back(InlineTextSegment{child, start, text.size(), std::string(1, sep), true});
        } else {
            collect_inline_segments(child, segments, text, depth + 1);
        }
    }
}

void erase_paragraph_text_ranges(pugi::xml_node paragraph,
                                 std::vector<InlineConditionSpan> ranges,
                                 AnchorBlock* anchor_block) {
    if (!paragraph || ranges.empty()) return;
    std::sort(ranges.begin(), ranges.end(), [](const InlineConditionSpan& a, const InlineConditionSpan& b) {
        return a.start < b.start;
    });
    // Merge overlapping/adjacent ranges
    std::vector<InlineConditionSpan> merged;
    for (const InlineConditionSpan& r : ranges) {
        if (r.end <= r.start) continue;
        if (!merged.empty() && r.start <= merged.back().end) {
            merged.back().end = std::max(merged.back().end, r.end);
        } else {
            merged.push_back(r);
        }
    }
    if (merged.empty()) return;

    std::vector<InlineTextSegment> segments;
    std::string text;
    collect_inline_segments(paragraph, segments, text);

    auto remove_emptied_run = [&](pugi::xml_node run) {
        pugi::xml_node parent = run.parent();
        if (!parent || std::strcmp(run.name(), "w:r") != 0) return;
        bool has_content = false;
        for (pugi::xml_node rc : run.children()) {
            if (std::strcmp(rc.name(), "w:rPr") != 0) {
                has_content = true;
                break;
            }
        }
        if (has_content) return;
        anchor_retire_subtree(anchor_block, run);
        parent.remove_child(run);
        if (std::strcmp(parent.name(), "w:hyperlink") == 0 && !parent.first_child()) {
            anchor_retire_subtree(anchor_block, parent);
            if (pugi::xml_node grand = parent.parent()) grand.remove_child(parent);
        }
    };

    std::vector<pugi::xml_node> separators_to_remove;
    std::vector<std::pair<pugi::xml_node, std::string>> text_updates;

    for (const InlineTextSegment& seg : segments) {
        if (!seg.node) continue;
        bool intersected = false;
        for (const InlineConditionSpan& r : merged) {
            if (r.start < seg.end && r.end > seg.start) {
                intersected = true;
                break;
            }
        }
        if (!intersected) continue;
        if (seg.is_separator) {
            separators_to_remove.push_back(seg.node);
            continue;
        }
        std::string kept;
        kept.reserve(seg.text.size());
        std::size_t cursor = seg.start;
        for (const InlineConditionSpan& r : merged) {
            if (r.end <= seg.start) continue;
            if (r.start >= seg.end) break;
            const std::size_t keep_to = std::min(seg.end, r.start);
            if (keep_to > cursor) kept.append(seg.text, cursor - seg.start, keep_to - cursor);
            cursor = std::max(cursor, std::min(seg.end, r.end));
        }
        if (cursor < seg.end) kept.append(seg.text, cursor - seg.start, seg.end - cursor);
        if (kept.size() != seg.text.size()) {
            text_updates.emplace_back(seg.node, std::move(kept));
        }
    }

    // Retire removed nodes before remove_child: wrappers (TextRun) on them become invalid
    for (pugi::xml_node node : separators_to_remove) {
        pugi::xml_node r = node.parent();
        if (!r) continue;
        anchor_retire_subtree(anchor_block, node);
        r.remove_child(node);
        remove_emptied_run(r);
    }
    for (auto& [node, new_text] : text_updates) {
        pugi::xml_node r = node.parent();
        if (!r) continue;
        if (new_text.empty()) {
            anchor_retire_subtree(anchor_block, node);
            r.remove_child(node);
            remove_emptied_run(r);
        } else {
            node.text().set(new_text.c_str());
            if (needs_xml_space_preserve(new_text)) {
                ensure_attr(node, "xml:space") = "preserve";
            } else {
                node.remove_attribute("xml:space");
            }
        }
    }
}

// Evaluates and erases all matched inline {{#if}}/{{else}}/{{/if}} constructs of the
// paragraph. Returns the number of evaluated conditions.
std::size_t process_inline_conditions_in_paragraph(pugi::xml_node p_node,
                                                   const DocumentAnchor& anchor,
                                                   const TemplateContext* ctx,
                                                   const ScopeNode* scope) {
    if (!p_node || std::strcmp(p_node.name(), "w:p") != 0) return 0;
    Paragraph para(to_handle(p_node), anchor);
    if (!para.is_valid()) return 0;
    const std::string text = para.text();
    if (text.find("{{") == std::string::npos) return 0;
    const std::vector<InlineMarkerToken> tokens = tokenize_inline_markers(text);
    if (tokens.empty()) return 0;
    std::vector<InlineIfNode> nodes;
    std::size_t idx = 0;
    (void)parse_inline_if_nodes(tokens, idx, nodes, 0);
    if (nodes.empty()) return 0;
    std::vector<InlineConditionSpan> erases;
    std::size_t evaluated = 0;
    collect_inline_condition_erases(nodes, ctx, scope, erases, evaluated);
    if (!erases.empty()) {
        erase_paragraph_text_ranges(p_node, std::move(erases), anchor.raw_block());
    }
    return evaluated;
}


// Case conversion for ASCII and the Cyrillic block (U+0400..U+04FF basic pairs); other code
// points are copied unchanged. Parses UTF-8 manually so broken bytes are preserved as is
[[nodiscard]] std::string transform_template_case(std::string_view value, bool upper) {
    std::string out;
    out.reserve(value.size());
    std::size_t i = 0;
    while (i < value.size()) {
        const auto b0 = static_cast<unsigned char>(value[i]);
        std::uint32_t cp = 0;
        std::size_t len = 0;
        if (b0 < 0x80) {
            cp = b0;
            len = 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < value.size()) {
            cp = ((b0 & 0x1FU) << 6) | (static_cast<unsigned char>(value[i + 1]) & 0x3FU);
            len = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < value.size()) {
            cp = ((b0 & 0x0FU) << 12) | ((static_cast<unsigned char>(value[i + 1]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(value[i + 2]) & 0x3FU);
            len = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < value.size()) {
            cp = ((b0 & 0x07U) << 18) | ((static_cast<unsigned char>(value[i + 1]) & 0x3FU) << 12) |
                 ((static_cast<unsigned char>(value[i + 2]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(value[i + 3]) & 0x3FU);
            len = 4;
        } else {
            out.push_back(value[i++]);
            continue;
        }
        bool valid = true;
        for (std::size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(value[i + k]) & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            out.push_back(value[i++]);
            continue;
        }
        if (len == 1) {
            if (upper && cp >= 'a' && cp <= 'z') cp -= 0x20;
            else if (!upper && cp >= 'A' && cp <= 'Z') cp += 0x20;
        } else if (len == 2) {
            if (upper) {
                if (cp >= 0x0430 && cp <= 0x044F) cp -= 0x20;
                else if (cp == 0x0451) cp = 0x0401;
            } else {
                if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;
                else if (cp == 0x0401) cp = 0x0451;
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        i += len;
    }
    return out;
}

struct TemplateDateTime {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

[[nodiscard]] bool parse_template_digits(std::string_view s, std::size_t pos, std::size_t count, int& out) noexcept {
    if (pos + count > s.size()) return false;
    int value = 0;
    for (std::size_t k = 0; k < count; ++k) {
        const char c = s[pos + k];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

// Accepted input date formats: "YYYY-MM-DD", "YYYY/MM/DD", "DD.MM.YYYY", optionally followed
// by a space or 'T' and "HH:MM" or "HH:MM:SS" (trailing timezone characters are ignored)
[[nodiscard]] bool parse_template_datetime(std::string_view input, TemplateDateTime& dt) {
    input = trim_ascii_whitespace(input);
    std::string_view date_part = input;
    std::string_view time_part;
    if (const std::size_t sep = input.find_first_of("T "); sep != std::string_view::npos) {
        date_part = input.substr(0, sep);
        time_part = trim_ascii_whitespace(input.substr(sep + 1));
    }
    bool ok = false;
    if (date_part.size() == 10 && date_part[4] == '-' && date_part[7] == '-') {
        ok = parse_template_digits(date_part, 0, 4, dt.year) &&
             parse_template_digits(date_part, 5, 2, dt.month) &&
             parse_template_digits(date_part, 8, 2, dt.day);
    } else if (date_part.size() == 10 && date_part[4] == '/' && date_part[7] == '/') {
        ok = parse_template_digits(date_part, 0, 4, dt.year) &&
             parse_template_digits(date_part, 5, 2, dt.month) &&
             parse_template_digits(date_part, 8, 2, dt.day);
    } else if (date_part.size() == 10 && date_part[2] == '.' && date_part[5] == '.') {
        ok = parse_template_digits(date_part, 0, 2, dt.day) &&
             parse_template_digits(date_part, 3, 2, dt.month) &&
             parse_template_digits(date_part, 6, 4, dt.year);
    }
    if (!ok || dt.month < 1 || dt.month > 12 || dt.day < 1 || dt.day > 31) return false;
    if (!time_part.empty()) {
        int hour = 0;
        int minute = 0;
        int second = 0;
        if (time_part.size() < 5 || time_part[2] != ':' ||
            !parse_template_digits(time_part, 0, 2, hour) ||
            !parse_template_digits(time_part, 3, 2, minute)) {
            return false;
        }
        if (time_part.size() >= 8) {
            if (time_part[5] != ':' || !parse_template_digits(time_part, 6, 2, second)) return false;
        }
        if (hour > 23 || minute > 59 || second > 59) return false;
        dt.hour = hour;
        dt.minute = minute;
        dt.second = second;
    }
    return true;
}

// Format tokens: yyyy/YYYY, yy/YY, MM (month, zero-padded), M, dd/DD, d/D, HH, H,
// mm (minutes, zero-padded), m, ss, s. Unknown characters are copied verbatim
[[nodiscard]] std::string format_template_date(const TemplateDateTime& dt, std::string_view fmt) {
    std::string out;
    out.reserve(fmt.size() + 8);
    auto append_num = [&](int value, std::size_t width) {
        const std::string digits = std::to_string(value);
        if (digits.size() < width) out.append(width - digits.size(), '0');
        out += digits;
    };
    std::size_t pos = 0;
    while (pos < fmt.size()) {
        const std::string_view rest = fmt.substr(pos);
        auto starts = [&](std::string_view token) { return rest.starts_with(token); };
        if (starts("yyyy") || starts("YYYY")) { append_num(dt.year, 4); pos += 4; }
        else if (starts("yy") || starts("YY")) { append_num(dt.year % 100, 2); pos += 2; }
        else if (starts("MM")) { append_num(dt.month, 2); pos += 2; }
        else if (starts("dd") || starts("DD")) { append_num(dt.day, 2); pos += 2; }
        else if (starts("HH")) { append_num(dt.hour, 2); pos += 2; }
        else if (starts("mm")) { append_num(dt.minute, 2); pos += 2; }
        else if (starts("ss")) { append_num(dt.second, 2); pos += 2; }
        else if (starts("M")) { append_num(dt.month, 1); pos += 1; }
        else if (starts("d") || starts("D")) { append_num(dt.day, 1); pos += 1; }
        else if (starts("H")) { append_num(dt.hour, 1); pos += 1; }
        else if (starts("m")) { append_num(dt.minute, 1); pos += 1; }
        else if (starts("s")) { append_num(dt.second, 1); pos += 1; }
        else { out.push_back(fmt[pos]); ++pos; }
    }
    return out;
}

// Numeric input for {{money}}: '.' is the decimal separator; ASCII spaces, non-breaking spaces,
// apostrophes and commas are ignored as thousands separators
[[nodiscard]] bool parse_template_money(std::string_view input, double& out) {
    input = trim_ascii_whitespace(input);
    std::string clean;
    clean.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if (c == ' ' || c == '\t' || c == ',' || c == '\'') continue;
        if (c == '\xC2' && i + 1 < input.size() && input[i + 1] == '\xA0') {
            ++i;
            continue;
        }
        clean.push_back(c);
    }
    if (clean.empty()) return false;
    constexpr double kNotANumber = std::numeric_limits<double>::quiet_NaN();
    const double value = parse_double_invariant(clean, kNotANumber);
    if (!std::isfinite(value)) return false;
    out = value;
    return true;
}

// Output of {{money}}: fixed 2 decimals, space-grouped thousands, decimal point, optional currency
// argument appended after a space: format_template_money(1234.5, "RUB") == "1 234.50 RUB"
[[nodiscard]] std::string format_template_money(double value, std::string_view currency) {
    const bool negative = value < 0.0;
    const double abs_value = std::fabs(value);
    const long long cents = std::llround(abs_value * 100.0);
    const long long whole = cents / 100;
    const int frac = static_cast<int>(cents % 100);
    const std::string digits = std::to_string(whole);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3 + 12);
    if (negative && cents != 0) out.push_back('-');
    const std::size_t first_group = (digits.size() % 3 == 0) ? 3 : (digits.size() % 3);
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && i >= first_group && (i - first_group) % 3 == 0) out.push_back(' ');
        out.push_back(digits[i]);
    }
    out.push_back('.');
    out.push_back(static_cast<char>('0' + frac / 10));
    out.push_back(static_cast<char>('0' + frac % 10));
    const std::string_view cur = trim_ascii_whitespace(currency);
    if (!cur.empty()) {
        out.push_back(' ');
        out.append(cur);
    }
    return out;
}

[[nodiscard]] bool is_known_template_formatter(std::string_view name) noexcept {
    return name == "upper" || name == "lower" || name == "date" || name == "money" || name == "default";
}

[[nodiscard]] std::string apply_template_formatter(std::string_view formatter,
                                                   std::string_view value,
                                                   const std::vector<std::string>& args) {
    if (formatter == "upper") return transform_template_case(value, true);
    if (formatter == "lower") return transform_template_case(value, false);
    if (formatter == "date") {
        TemplateDateTime dt;
        if (args.empty() || !parse_template_datetime(value, dt)) return std::string(value);
        return format_template_date(dt, args[0]);
    }
    if (formatter == "money") {
        double amount = 0.0;
        if (!parse_template_money(value, amount) || std::fabs(amount) > 1e15) return std::string(value);
        return format_template_money(amount, args.empty() ? std::string_view{} : std::string_view(args[0]));
    }
    return std::string(value);
}

[[nodiscard]] std::vector<std::string> tokenize_template_expression(std::string_view expr) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < expr.size()) {
        while (i < expr.size() && std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
        if (i >= expr.size()) break;
        if (expr[i] == '"' || expr[i] == '\'') {
            const char quote = expr[i++];
            std::string token;
            while (i < expr.size() && expr[i] != quote) {
                if (expr[i] == '\\' && i + 1 < expr.size() && (expr[i + 1] == quote || expr[i + 1] == '\\')) {
                    token.push_back(expr[i + 1]);
                    i += 2;
                } else {
                    token.push_back(expr[i++]);
                }
            }
            if (i < expr.size()) ++i; // closing quote
            tokens.push_back(std::move(token));
        } else {
            const std::size_t start = i;
            while (i < expr.size() && !std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
            tokens.emplace_back(expr.substr(start, i - start));
        }
    }
    return tokens;
}

// Appends substitution pairs for every braced {{...}} placeholder found in `text`:
//  - formatter expressions ({{upper key}}, {{lower key}}, {{date key "fmt"}},
//    {{money key "CUR"}}, {{default key "fallback"}}) are evaluated against the scope;
//  - resolved plain placeholders are emitted with their sanitized value (covers extra spaces
//    inside braces, e.g. {{ key }});
//  - unresolved placeholders are counted in the render report and, for
//    MissingKeyPolicy::Empty, replaced with an empty string; MissingKeyPolicy::Strict keeps
//    them literal and reports them via ErrorCode::MissingTemplateKey after the pass.
// Block markers (#, /, else, image:) are skipped. Generated strings are stored in `storage`
// (reserve before calling if needed); pairs reference `text` and `storage` and stay valid as
// long as both outlive the Paragraph::replace_all call.
void collect_expression_pairs(std::string_view text,
                              const SubstitutionScope& scope,
                              std::deque<std::string>& storage,
                              std::vector<std::pair<std::string_view, std::string_view>>& pairs) {
    if (!scope.state) return;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t open = text.find("{{", pos);
        if (open == std::string_view::npos) break;
        const std::size_t close = text.find("}}", open + 2);
        if (close == std::string_view::npos) break;
        const std::string_view token = text.substr(open, close + 2 - open);
        const std::string_view inner = trim_ascii_whitespace(text.substr(open + 2, close - open - 2));
        pos = close + 2;
        if (inner.empty() || inner.front() == '#' || inner.front() == '/' ||
            inner == "else" || inner.starts_with("image:") || inner.starts_with("include:") ||
            inner.starts_with("markdown:") || inner.starts_with("html:")) {
            continue;
        }
        const std::vector<std::string> tokens = tokenize_template_expression(inner);
        if (tokens.empty()) continue;

        std::string key;
        std::string formatter;
        std::vector<std::string> args;
        if (tokens.size() >= 2 && is_known_template_formatter(tokens[0])) {
            formatter = tokens[0];
            key = tokens[1];
            args.assign(tokens.begin() + 2, tokens.end());
        } else {
            key = (tokens.size() == 1) ? tokens[0] : std::string(inner);
        }

        auto emit = [&](std::string value) {
            storage.push_back(sanitize_generated_value(value));
            pairs.emplace_back(token, storage.back());
        };
        auto handle_missing = [&]() {
            TemplateRenderReport* report = scope.state->report;
            if (report) {
                ++report->missing_keys;
                if (std::find(report->missing_key_names.begin(), report->missing_key_names.end(), key) ==
                    report->missing_key_names.end()) {
                    report->missing_key_names.push_back(key);
                }
            }
            if (scope.state->policy == MissingKeyPolicy::Empty) {
                pairs.emplace_back(token, std::string_view{});
            }
        };

        std::string_view value;
        const bool found = lookup_template_key(scope, key, value);
        if (formatter == "default") {
            if (!found || trim_ascii_whitespace(value).empty()) {
                emit(args.empty() ? std::string{} : args[0]);
            } else {
                emit(std::string(value));
            }
            continue;
        }
        if (!found) {
            handle_missing();
            continue;
        }
        if (!formatter.empty()) {
            emit(apply_template_formatter(formatter, value, args));
        } else if (value.find('\0') == std::string_view::npos) {
            // an embedded NUL keeps the placeholder in place (same contract as replace_all)
            emit(std::string(value));
        }
    }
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
    Document* owner_doc = nullptr,
    const SubstitutionScope* scope = nullptr) {
    if (!root) return 0;
    const bool has_scope = scope && scope->state;
    if (pairs.empty() && !has_scope) return 0;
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
    if (clean_pairs.empty() && !has_scope) {
        if (invalid_replacement && owner_doc) {
            owner_doc->report_error(ErrorCode::InvalidArgument,
                                    "replacement value contains embedded NUL character (\\0)");
        }
        return 0;
    }

    // Applies the static clean pairs plus, when a scope is supplied, the formatter/missing-key
    // expression pairs found in this particular text node
    auto replace_in_string = [&](std::string& val) {
        std::deque<std::string> dynamic_storage;
        std::vector<std::pair<std::string_view, std::string_view>> combined(clean_pairs.begin(), clean_pairs.end());
        if (has_scope) {
            collect_expression_pairs(val, *scope, dynamic_storage, combined);
        }
        return replace_all_pairs_in_string(val, combined, &invalid_replacement);
    };

    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (skip_rows && is_inside_cloned_row(cur, *skip_rows)) return;
        std::string_view name = cur.name();
        if (name == "a:t") {
            std::string val = cur.child_value();
            const std::size_t c = replace_in_string(val);
            if (c > 0) {
                count += c;
                cur.text().set(val.c_str());
            }
        } else if (name == "v:textpath") {
            if (pugi::xml_attribute attr = cur.attribute("string")) {
                std::string val = attr.as_string();
                const std::size_t c = replace_in_string(val);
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
    std::unordered_map<const void*, std::string>* out_template_texts = nullptr,
    const TemplateRenderState* render_state = nullptr) {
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

    SubstitutionScope scope;
    scope.row = &row_data;
    scope.globals = global_fallbacks;
    scope.state = render_state;

    auto account = [&](std::size_t replaced, std::size_t& out) {
        out += replaced;
        if (render_state && render_state->report) {
            render_state->report->replacements += replaced;
        }
    };

    ScopeNode row_scope;
    row_scope.flat_fields = &row_data;
    const TemplateContext* const template_ctx = render_state ? render_state->context : nullptr;

    for (pugi::xml_node tr : rows) {
        for (pugi::xml_node p_node : collect_descendant_paragraphs(tr)) {
            Paragraph para(to_handle(p_node), anchor);
            // Inline {{#if}}/{{else}}/{{/if}} constructs inside the row text are evaluated
            // in the row scope before the row data substitution
            if (const std::size_t inline_conditions =
                    process_inline_conditions_in_paragraph(p_node, anchor, template_ctx, &row_scope);
                inline_conditions > 0) {
                account(inline_conditions, count);
            }
            if (!tag_cleanup_pairs.empty()) {
                (void)para.replace_all(tag_cleanup_pairs);
            }
            // Formatter expressions ({{upper key}}, {{date key "fmt"}}, ...) and missing-key
            // policy are evaluated per paragraph text; plain row/global pairs stay in the list
            std::deque<std::string> dynamic_storage;
            std::string para_text;
            std::vector<std::pair<std::string_view, std::string_view>> pairs(substitution_pairs.begin(),
                                                                             substitution_pairs.end());
            if (scope.state) {
                // para_text must outlive the pairs: they reference placeholder slices inside it
                para_text = para.text();
                collect_expression_pairs(para_text, scope, dynamic_storage, pairs);
            }
            if (!pairs.empty()) {
                account(para.replace_all(pairs), count);
            }
        }
        // Row data is substituted into DrawingML/VML text (labels, WordArt) as well,
        // which is not paragraph content.
        if (!substitution_pairs.empty() || scope.state) {
            account(replace_in_drawing_and_vml(tr, substitution_pairs, nullptr, anchor.owner(),
                                               scope.state ? &scope : nullptr),
                    count);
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
    std::unordered_map<const void*, std::string>* out_template_texts = nullptr,
    const TemplateRenderState* render_state = nullptr) {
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
                                            anchor, out_template_texts, render_state);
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
            out_template_texts, render_state);
    }

    return total_cloned_rows;
}

// ---- Paragraph block templates: {{#if}}/{{else}}/{{/if}}, inline conditions, and ----
// ---- scoped paragraph loops {{#name}} / {{#each name}} (nested same-name loops included) ----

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

struct TemplateBlockState {
    const TemplateContext* context = nullptr;
    std::unordered_set<const void*>* cloned_nodes = nullptr;
    // Original template text of cloned paragraphs: marker detection never sees substituted data
    std::unordered_map<const void*, std::string>* template_texts = nullptr;
    const TemplateRenderState* render_state = nullptr;
    std::size_t* ops = nullptr;
};

// Whether a loop collection name is known globally (paragraph_blocks / nested_blocks) or in
// one of the enclosing loop records (TemplateRecord::children)
[[nodiscard]] bool loop_name_is_known(std::string_view name, const TemplateContext* ctx, const ScopeNode* scope) {
    if (!ctx) return false;
    if (ctx->paragraph_blocks.contains(std::string(name)) ||
        ctx->nested_blocks.contains(std::string(name))) {
        return true;
    }
    for (const ScopeNode* node = scope; node; node = node->parent) {
        if (node->record && node->record->children.contains(std::string(name))) return true;
    }
    return false;
}

[[nodiscard]] BlockMarker parse_block_marker(pugi::xml_node node,
                                             const DocumentAnchor& anchor,
                                             const TemplateBlockState& st,
                                             const ScopeNode* scope) {
    BlockMarker marker;
    if (!node || node.type() != pugi::node_element || std::strcmp(node.name(), "w:p") != 0) {
        return marker;
    }
    // For a cloned node, marker-ness is determined by the ORIGINAL template text snapshot: data
    // substituted into the clone can never turn a paragraph into a control construct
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
        marker.expr = std::string(trim_sv(inner.size() > 3 ? inner.substr(3) : std::string_view{}));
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
        if (!name.empty() && loop_name_is_known(name, st.context, scope)) {
            marker.kind = BlockMarkerKind::OpenLoop;
            marker.name = std::string(name);
        }
    }
    return marker;
}

void remove_template_node(pugi::xml_node node, const DocumentAnchor& anchor) {
    if (!node) return;
    if (node.type() == pugi::node_element) {
        anchor_retire_subtree(anchor.raw_block(), node);
    }
    pugi::xml_node parent = node.parent();
    if (parent) parent.remove_child(node);
}

void snapshot_clone_template_texts(pugi::xml_node clone,
                                   const DocumentAnchor& anchor,
                                   std::unordered_map<const void*, std::string>* out) {
    if (!clone || !out) return;
    auto snapshot = [&](pugi::xml_node p_node) {
        (*out)[p_node.internal_object()] = Paragraph(to_handle(p_node), anchor).text();
    };
    if (std::strcmp(clone.name(), "w:p") == 0) snapshot(clone);
    for (pugi::xml_node p_node : collect_descendant_paragraphs(clone)) snapshot(p_node);
}

// Builds substitution pairs for a loop scope chain: outer scopes first, inner records
// shadow outer ones, global replacements fill the remaining keys.
void collect_scope_substitution_pairs(
    const ScopeNode* scope,
    const std::unordered_map<std::string, std::string>* globals,
    std::vector<std::string>& braced_storage,
    std::vector<std::pair<std::string_view, std::string_view>>& primary_pairs,
    std::vector<std::pair<std::string_view, std::string_view>>& fallback_prefix_pairs) {
    std::vector<const ScopeNode*> chain;
    for (const ScopeNode* s = scope; s; s = s->parent) chain.push_back(s);

    std::unordered_map<std::string, std::string_view> merged;
    std::vector<std::string> order;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const ScopeNode* s = *it;
        auto add_map = [&](const auto& map) {
            for (const auto& [key, val] : map) {
                if (key.empty()) continue;
                if (!merged.contains(key)) order.push_back(key);
                merged[key] = std::string_view(val);
            }
        };
        if (s->flat_fields) add_map(*s->flat_fields);
        if (s->record) add_map(s->record->fields);
    }

    braced_storage.reserve(order.size());
    StringSet seen_braced_keys;
    for (const std::string& key : order) {
        const std::string_view val = merged[key];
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
    if (globals) {
        for (const auto& [gkey, gval] : *globals) {
            if (gkey.empty() || seen_braced_keys.contains(gkey)) continue;
            primary_pairs.emplace_back(gkey, gval);
        }
    }
}

void substitute_scoped_node(pugi::xml_node node,
                            const ScopeNode* scope,
                            const TemplateBlockState& st,
                            const DocumentAnchor& anchor) {
    if (!node || !scope) return;
    const auto* globals = st.context ? &st.context->replacements : nullptr;
    std::vector<std::string> braced_storage;
    std::vector<std::pair<std::string_view, std::string_view>> primary_pairs;
    std::vector<std::pair<std::string_view, std::string_view>> fallback_pairs;
    collect_scope_substitution_pairs(scope, globals, braced_storage, primary_pairs, fallback_pairs);

    std::vector<std::pair<std::string_view, std::string_view>> substitution_pairs;
    substitution_pairs.reserve(primary_pairs.size() + fallback_pairs.size());
    substitution_pairs.insert(substitution_pairs.end(), primary_pairs.begin(), primary_pairs.end());
    substitution_pairs.insert(substitution_pairs.end(), fallback_pairs.begin(), fallback_pairs.end());
    if (substitution_pairs.empty() && !st.render_state) return;

    SubstitutionScope sub_scope;
    sub_scope.scope = scope;
    sub_scope.globals = globals;
    sub_scope.state = st.render_state;

    auto account = [&](std::size_t replaced) {
        if (st.ops) *st.ops += replaced;
        if (st.render_state && st.render_state->report) st.render_state->report->replacements += replaced;
    };
    auto apply_to_paragraph = [&](pugi::xml_node p_node) {
        Paragraph para(to_handle(p_node), anchor);
        if (!para.is_valid()) return;
        std::deque<std::string> dynamic_storage;
        std::string para_text;
        std::vector<std::pair<std::string_view, std::string_view>> pairs(substitution_pairs.begin(),
                                                                         substitution_pairs.end());
        if (st.render_state) {
            // para_text must outlive the pairs: they reference placeholder slices inside it
            para_text = para.text();
            collect_expression_pairs(para_text, sub_scope, dynamic_storage, pairs);
        }
        account(para.replace_all(pairs));
    };
    if (std::strcmp(node.name(), "w:p") == 0) apply_to_paragraph(node);
    for (pugi::xml_node p_node : collect_descendant_paragraphs(node)) apply_to_paragraph(p_node);
    account(replace_in_drawing_and_vml(node, substitution_pairs, nullptr, anchor.owner(),
                                       st.render_state ? &sub_scope : nullptr));
}

struct RangeMarkerInfo {
    BlockMarker marker;
    int close_idx = -1;
    int else_idx = -1;
};

// Parses block markers and matches open/close pairs for a sibling range in one linear pass
[[nodiscard]] std::vector<RangeMarkerInfo> analyze_range(const std::vector<pugi::xml_node>& nodes,
                                                         const DocumentAnchor& anchor,
                                                         const TemplateBlockState& st,
                                                         const ScopeNode* scope) {
    std::vector<RangeMarkerInfo> infos(nodes.size());
    struct IfFrame {
        int idx = -1;
        int else_idx = -1;
    };
    std::vector<IfFrame> if_stack;
    std::unordered_map<std::string, std::vector<int>> loop_stacks;
    // Open loops in source order: the documented close form {{/each}} carries no collection
    // name and closes the most recently opened loop
    std::vector<std::pair<std::string, int>> loop_open_order;

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        infos[i].marker = parse_block_marker(nodes[i], anchor, st, scope);
        const BlockMarkerKind kind = infos[i].marker.kind;
        const std::string& name = infos[i].marker.name;
        if (kind == BlockMarkerKind::OpenIf) {
            if_stack.push_back(IfFrame{static_cast<int>(i), -1});
        } else if (kind == BlockMarkerKind::Else) {
            if (!if_stack.empty() && if_stack.back().else_idx < 0) {
                if_stack.back().else_idx = static_cast<int>(i);
            }
        } else if (kind == BlockMarkerKind::CloseIf) {
            if (!if_stack.empty()) {
                const int open_idx = if_stack.back().idx;
                const int else_idx = if_stack.back().else_idx;
                if_stack.pop_back();
                infos[static_cast<std::size_t>(open_idx)].close_idx = static_cast<int>(i);
                infos[static_cast<std::size_t>(open_idx)].else_idx = else_idx;
            }
        } else if (kind == BlockMarkerKind::OpenLoop) {
            loop_stacks[name].push_back(static_cast<int>(i));
            loop_open_order.emplace_back(name, static_cast<int>(i));
        } else if (kind == BlockMarkerKind::CloseLoop) {
            int open_idx = -1;
            if (name == "each") {
                if (!loop_open_order.empty()) {
                    const std::string open_name = loop_open_order.back().first;
                    open_idx = loop_open_order.back().second;
                    loop_open_order.pop_back();
                    auto stack_it = loop_stacks.find(open_name);
                    if (stack_it != loop_stacks.end() && !stack_it->second.empty() &&
                        stack_it->second.back() == open_idx) {
                        stack_it->second.pop_back();
                    }
                }
            } else if (auto stack_it = loop_stacks.find(name);
                       stack_it != loop_stacks.end() && !stack_it->second.empty()) {
                open_idx = stack_it->second.back();
                stack_it->second.pop_back();
                for (auto order_it = loop_open_order.rbegin(); order_it != loop_open_order.rend(); ++order_it) {
                    if (order_it->second == open_idx) {
                        loop_open_order.erase(std::next(order_it).base());
                        break;
                    }
                }
            }
            if (open_idx >= 0) {
                infos[static_cast<std::size_t>(open_idx)].close_idx = static_cast<int>(i);
            }
        }
    }
    return infos;
}

struct LoopRow {
    const TemplateRowData* flat = nullptr;
    const TemplateRecord* record = nullptr;
};

// Resolves the collection for a paragraph loop: nested collections of the nearest enclosing
// record first (scoped nested loops, including same-name loops), then the top-level
// nested_blocks, then the flat paragraph_blocks
[[nodiscard]] bool resolve_loop_collection(std::string_view name,
                                           const TemplateContext* ctx,
                                           const ScopeNode* scope,
                                           std::vector<LoopRow>& out) {
    if (!ctx) return false;
    for (const ScopeNode* node = scope; node; node = node->parent) {
        if (!node->record) continue;
        if (auto it = node->record->children.find(std::string(name)); it != node->record->children.end()) {
            out.reserve(it->second.size());
            for (const TemplateRecord& rec : it->second) out.push_back(LoopRow{nullptr, &rec});
            return true;
        }
    }
    if (auto it = ctx->nested_blocks.find(std::string(name)); it != ctx->nested_blocks.end()) {
        out.reserve(it->second.size());
        for (const TemplateRecord& rec : it->second) out.push_back(LoopRow{nullptr, &rec});
        return true;
    }
    if (auto it2 = ctx->paragraph_blocks.find(std::string(name)); it2 != ctx->paragraph_blocks.end()) {
        out.reserve(it2->second.size());
        for (const TemplateRowData& row : it2->second) out.push_back(LoopRow{&row, nullptr});
        return true;
    }
    return false;
}

// Processes one sibling range of a container: resolves paragraph-level if/else blocks and
// paragraph loops (recursively, with loop scope chains), evaluates inline conditions and,
// for cloned ranges (substitute_scope = true), substitutes the row fields of the scope chain.
void process_sibling_range(pugi::xml_node container,
                           const std::vector<pugi::xml_node>& nodes,
                           const DocumentAnchor& anchor,
                           const TemplateBlockState& st,
                           const ScopeNode* scope,
                           bool allow_loops,
                           bool in_table,
                           bool substitute_scope,
                           std::size_t depth) {
    if (!container || nodes.empty() || depth >= kMaxDomDepth) return;

    const std::vector<RangeMarkerInfo> infos = analyze_range(nodes, anchor, st, scope);
    std::vector<char> removed(nodes.size(), 0);

    auto mark_removed = [&](int idx) {
        if (idx < 0 || static_cast<std::size_t>(idx) >= nodes.size()) return;
        const std::size_t ui = static_cast<std::size_t>(idx);
        if (removed[ui]) return;
        removed[ui] = 1;
        remove_template_node(nodes[ui], anchor);
    };

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (removed[i]) continue;
        if (!nodes[i] || nodes[i].parent() != container) {
            removed[i] = 1;
            continue;
        }
        const RangeMarkerInfo& info = infos[i];
        const BlockMarkerKind kind = info.marker.kind;
        const int ui = static_cast<int>(i);

        if (kind == BlockMarkerKind::OpenIf && info.close_idx > ui) {
            const int close_idx = info.close_idx;
            const int else_idx = info.else_idx;
            const bool condition = evaluate_template_condition(info.marker.expr, st.context, scope);
            mark_removed(ui);
            mark_removed(close_idx);
            if (else_idx > ui) mark_removed(else_idx);
            if (condition) {
                if (else_idx > ui) {
                    for (int k = else_idx + 1; k < close_idx; ++k) mark_removed(k);
                }
            } else {
                const int true_end = (else_idx > ui) ? else_idx : close_idx;
                for (int k = ui + 1; k < true_end; ++k) mark_removed(k);
            }
            if (st.ops) ++(*st.ops);
            continue;
        }

        if (kind == BlockMarkerKind::OpenLoop && allow_loops && !in_table && info.close_idx > ui) {
            std::vector<LoopRow> collection;
            if (!resolve_loop_collection(info.marker.name, st.context, scope, collection)) {
                continue; // unknown collection: keep the block literal
            }
            const int close_idx = info.close_idx;
            std::vector<pugi::xml_node> body_nodes;
            for (int k = ui + 1; k < close_idx; ++k) {
                const std::size_t uk = static_cast<std::size_t>(k);
                if (!removed[uk] && nodes[uk]) body_nodes.push_back(nodes[uk]);
            }
            const pugi::xml_node open_node = nodes[i];
            for (const LoopRow& row : collection) {
                std::vector<pugi::xml_node> clones;
                clones.reserve(body_nodes.size());
                for (pugi::xml_node tmpl_node : body_nodes) {
                    if (tmpl_node.type() != pugi::node_element) continue;
                    pugi::xml_node clone = container.insert_copy_before(tmpl_node, open_node);
                    if (!clone) continue;
                    clones.push_back(clone);
                    if (st.cloned_nodes) st.cloned_nodes->insert(clone.internal_object());
                    regenerate_cloned_row_ids(clone, anchor);
                    snapshot_clone_template_texts(clone, anchor, st.template_texts);
                    if (st.ops) ++(*st.ops);
                }
                if (clones.empty()) continue;
                ScopeNode child_scope;
                child_scope.flat_fields = row.flat;
                child_scope.record = row.record;
                child_scope.parent = scope;
                process_sibling_range(container, clones, anchor, st, &child_scope,
                                      true, false, true, depth + 1);
            }
            for (int k = ui + 1; k < close_idx; ++k) mark_removed(k);
            mark_removed(ui);
            mark_removed(close_idx);
            continue;
        }
    }

    // Inline conditions and scope substitution for the surviving nodes of the range
    auto process_paragraph = [&](pugi::xml_node p_node) {
        if (!substitute_scope && st.cloned_nodes && is_inside_cloned_row(p_node, *st.cloned_nodes)) {
            return;
        }
        if (process_inline_conditions_in_paragraph(p_node, anchor, st.context, scope) > 0) {
            if (st.ops) ++(*st.ops);
        }
    };

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (removed[i]) continue;
        pugi::xml_node node = nodes[i];
        if (!node || node.parent() != container || node.type() != pugi::node_element) continue;
        if (std::strcmp(node.name(), "w:p") == 0) {
            process_paragraph(node);
        } else {
            for (pugi::xml_node p_node : collect_descendant_paragraphs(node)) {
                process_paragraph(p_node);
            }
        }
        if (substitute_scope && scope) {
            substitute_scoped_node(node, scope, st, anchor);
        }
    }
}

void process_container_blocks(pugi::xml_node container,
                              const DocumentAnchor& anchor,
                              const TemplateBlockState& st,
                              bool allow_loops,
                              bool in_table,
                              std::size_t depth = 0) {
    if (!container || depth >= kMaxDomDepth) return;
    std::vector<pugi::xml_node> nodes;
    for (pugi::xml_node n = container.first_child(); n; n = n.next_sibling()) nodes.push_back(n);
    process_sibling_range(container, nodes, anchor, st, nullptr, allow_loops, in_table, false, depth);

    // Descend into SDT content controls and table cells: conditionals are resolved inside
    // table cells, paragraph loops are only defined outside tables
    for (pugi::xml_node nested = container.first_child(); nested;) {
        pugi::xml_node next = nested.next_sibling();
        if (nested.type() == pugi::node_element) {
            const std::string_view name = nested.name();
            if (name == "w:sdt") {
                if (pugi::xml_node content = nested.child("w:sdtContent")) {
                    process_container_blocks(content, anchor, st, allow_loops, in_table, depth + 1);
                }
            } else if (name == "w:sdtContent") {
                process_container_blocks(nested, anchor, st, allow_loops, in_table, depth + 1);
            } else if (name == "w:tbl") {
                for (pugi::xml_node tr : nested.children("w:tr")) {
                    for (pugi::xml_node tc : tr.children("w:tc")) {
                        process_container_blocks(tc, anchor, st, false, true, depth + 1);
                    }
                }
            }
        }
        nested = next;
    }
}

void process_blocks_on_root(pugi::xml_node root,
                            const DocumentAnchor& anchor,
                            const TemplateBlockState& st) {
    if (!root) return;
    const std::string_view name = root.name();
    if (name == "w:footnotes" || name == "w:endnotes" || name == "w:comments") {
        for (pugi::xml_node item : root.children()) {
            if (item.type() == pugi::node_element) {
                process_container_blocks(item, anchor, st, true, false);
            }
        }
        return;
    }
    process_container_blocks(root, anchor, st, true, false);
}

[[nodiscard]] pugi::xml_node first_element_child(pugi::xml_document& doc) {
    for (pugi::xml_node n : doc.children()) {
        if (n.type() == pugi::node_element) return n;
    }
    return pugi::xml_node{};
}

enum class InsertPlaceholderKind {
    None,
    Include,
    Markdown,
    Html
};

struct InsertPlaceholder {
    InsertPlaceholderKind kind = InsertPlaceholderKind::None;
    std::string key;
};

// Recognizes a paragraph that consists of a single insertion placeholder:
// {{include:key}}, {{markdown:key}}, or {{html:key}}
[[nodiscard]] InsertPlaceholder parse_insert_placeholder(std::string_view text) {
    const std::string_view trimmed = trim_sv(text);
    if (trimmed.size() < 8 || !trimmed.starts_with("{{") || !trimmed.ends_with("}}")) return {};
    const std::string_view inner = trim_sv(trimmed.substr(2, trimmed.size() - 4));
    auto extract = [&](std::string_view prefix, InsertPlaceholderKind kind) -> InsertPlaceholder {
        if (!inner.starts_with(prefix)) return {};
        const std::string_view key = trim_sv(inner.substr(prefix.size()));
        if (key.empty()) return {};
        return InsertPlaceholder{.kind = kind, .key = std::string(key)};
    };
    if (inner.starts_with("include:")) return extract("include:", InsertPlaceholderKind::Include);
    if (inner.starts_with("markdown:")) return extract("markdown:", InsertPlaceholderKind::Markdown);
    if (inner.starts_with("html:")) return extract("html:", InsertPlaceholderKind::Html);
    return {};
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

    TemplateRenderState merge_state;
    std::size_t total_cloned = 0;
    if (m_impl->m_body) {
        total_cloned += process_table_mail_merge_in_node(
            m_impl->m_body, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor(),
            0, nullptr, &merge_state);
    }
    for (auto& entry : m_impl->m_header_footers) {
        if (entry.xml_doc) {
            total_cloned += process_table_mail_merge_in_node(
                *entry.xml_doc, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor(),
                0, nullptr, &merge_state);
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

TemplateRenderReport Document::render_document_report(const TemplateContext& context) {
    TemplateRenderReport report;
    if (!m_impl) return report;
    // Template blocks clone and remove DOM nodes directly — the table structure cache becomes stale
    m_impl->m_table_cache.clear();
    // Phase 2 may process the comments part (loops / text substitution): cached comment nodes
    // could be removed or rewritten, so drop the threading index up front
    m_impl->invalidate_comment_cache();
    std::size_t total_ops = 0;
    TemplateRenderState render_state;
    render_state.policy = context.missing_key_policy;
    render_state.report = &report;
    render_state.context = &context;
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
                0, &template_texts, &render_state);
        }
        for (auto& entry : m_impl->m_header_footers) {
            if (entry.xml_doc) {
                total_ops += process_table_mail_merge_in_node(
                    *entry.xml_doc, open_tag, close_tag, rows, &context.replacements, &cloned_nodes, anchor,
                    0, &template_texts, &render_state);
            }
        }
    }

    // Template rows have been removed from the DOM: reset the table structure cache and increment
    // the DOM epoch (wrappers on removed rows/cells become dangling)
    m_impl->invalidate_dom_caches();

    // 2. Resolve paragraph blocks ({{#if}}, {{#name}} / {{#each name}} loops, nested scoped
    // loops), inline {{#if}}/{{else}}/{{/if}} conditions, including inside w:sdt content controls
    if (!context.conditions.empty() || !context.paragraph_blocks.empty() || !context.nested_blocks.empty() ||
        !context.replacements.empty()) {
        TemplateBlockState block_state;
        block_state.context = &context;
        block_state.cloned_nodes = &cloned_nodes;
        block_state.template_texts = &template_texts;
        block_state.ops = &total_ops;
        block_state.render_state = &render_state;
        for_each_document_root([&](pugi::xml_node root) {
            process_blocks_on_root(root, anchor, block_state);
        });
        m_impl->invalidate_dom_caches();
    }

    // Trusted insertion placeholders of the template paragraphs, captured after loop/row cloning
    // and before any data substitution (global replacements, images): only these paragraphs may
    // be expanded in step 5. Cloned paragraphs are checked against their template_texts snapshot.
    std::unordered_map<const void*, InsertPlaceholder> template_insert_placeholders;
    const bool has_insert_placeholders = !context.sub_templates.empty() ||
                                         !context.markdown_fragments.empty() ||
                                         !context.html_fragments.empty();
    if (has_insert_placeholders) {
        for_each_document_root([&](pugi::xml_node root) {
            for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
                if (template_texts.contains(p_node.internal_object())) continue;
                InsertPlaceholder parsed =
                    parse_insert_placeholder(Paragraph(to_handle(p_node), anchor).text());
                if (parsed.kind != InsertPlaceholderKind::None) {
                    template_insert_placeholders.emplace(p_node.internal_object(), std::move(parsed));
                }
            }
        });
    }

    // 3. Image placeholders {{image:key}} are resolved before global replacement so that
    // substitution data cannot inject image placeholders
    if (!context.images.empty()) {
        for_each_document_root([&](pugi::xml_node root) {
            process_template_images(this, root, context.images, total_ops, &template_texts);
        });
    }

    // 4. Perform global replacement (and formatter expressions / missing-key policy) in all
    // other document nodes, skipping cloned blocks
    {
        std::vector<std::pair<std::string_view, std::string_view>> base_pairs;
        base_pairs.reserve(context.replacements.size());
        for (const auto& [k, v] : context.replacements) {
            if (!k.empty()) base_pairs.emplace_back(k, v);
        }
        SubstitutionScope global_scope;
        global_scope.globals = &context.replacements;
        global_scope.state = &render_state;
        for_each_document_root([&](pugi::xml_node root) {
            for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
                if (is_inside_cloned_row(p_node, cloned_nodes)) continue;
                Paragraph para(to_handle(p_node), anchor);
                std::deque<std::string> dynamic_storage;
                const std::string para_text = para.text();
                std::vector<std::pair<std::string_view, std::string_view>> pairs(base_pairs.begin(),
                                                                                 base_pairs.end());
                collect_expression_pairs(para_text, global_scope, dynamic_storage, pairs);
                const std::size_t replaced = para.replace_all(pairs);
                total_ops += replaced;
                report.replacements += replaced;
            }
            // Cloned blocks are already filled with row data — global replacement
            // in their DrawingML/VML is not performed (Second-Order Template Injection protection).
            const std::size_t drawn = replace_in_drawing_and_vml(
                root, base_pairs, &cloned_nodes, anchor.owner(), &global_scope);
            total_ops += drawn;
            report.replacements += drawn;
        });
    }

    // 5. Paragraph-level insertion placeholders are expanded after the global replacement:
    // {{include:key}} (sub_templates), {{markdown:key}}, {{html:key}}. Only placeholders that
    // existed in the template text before any data substitution are expanded (records captured
    // in template_insert_placeholders / template_texts): a placeholder that appears from
    // substituted data (replacements, loop or table-row fields) is never executed. Inserted
    // content comes from context data or another rendered document and is never re-expanded by
    // this pass.
    if (!context.sub_templates.empty() || !context.markdown_fragments.empty() ||
        !context.html_fragments.empty()) {
        static thread_local std::vector<std::string> include_stack;
        struct IncludeStackScope {
            std::vector<std::string>& stack;
            ~IncludeStackScope() { stack.pop_back(); }
        };

        struct InsertCandidate {
            pugi::xml_node node;
            InsertPlaceholder placeholder;
        };
        std::vector<InsertCandidate> candidates;
        for_each_document_root([&](pugi::xml_node root) {
            for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
                InsertPlaceholder parsed;
                if (auto it = template_texts.find(p_node.internal_object()); it != template_texts.end()) {
                    parsed = parse_insert_placeholder(it->second);
                } else if (auto it2 = template_insert_placeholders.find(p_node.internal_object());
                           it2 != template_insert_placeholders.end()) {
                    parsed = it2->second;
                }
                if (parsed.kind == InsertPlaceholderKind::None) continue;
                // The paragraph must still consist of this placeholder (the global pass could
                // have replaced a part of it with data)
                const InsertPlaceholder current =
                    parse_insert_placeholder(Paragraph(to_handle(p_node), anchor).text());
                if (current.kind != parsed.kind || current.key != parsed.key) continue;
                candidates.push_back(InsertCandidate{p_node, std::move(parsed)});
            }
        });

        for (const InsertCandidate& candidate : candidates) {
            const InsertPlaceholder& placeholder = candidate.placeholder;
            pugi::xml_node target = candidate.node;
            if (!target || !target.parent()) continue;
            const bool known =
                (placeholder.kind == InsertPlaceholderKind::Include &&
                 context.sub_templates.contains(placeholder.key)) ||
                (placeholder.kind == InsertPlaceholderKind::Markdown &&
                 context.markdown_fragments.contains(placeholder.key)) ||
                (placeholder.kind == InsertPlaceholderKind::Html &&
                 context.html_fragments.contains(placeholder.key));
            if (!known) continue;

            Document fragment;
            std::string include_signature;
            if (placeholder.kind == InsertPlaceholderKind::Include) {
                const TemplateSubDocument& sub = context.sub_templates.at(placeholder.key);
                include_signature = placeholder.key;
                include_signature.push_back('|');
                if (!sub.data.empty()) {
                    include_signature += std::format("mem:{}", sub.data.size());
                } else {
                    include_signature += sub.path;
                }
                bool cycle = include_stack.size() >= 8;
                for (const std::string& active : include_stack) {
                    if (active == include_signature) {
                        cycle = true;
                        break;
                    }
                }
                bool loaded = false;
                if (!cycle) {
                    if (!sub.data.empty()) {
                        loaded = fragment.open_from_memory(
                            std::span<const std::uint8_t>(sub.data.data(), sub.data.size()));
                    } else if (!sub.path.empty()) {
                        loaded = fragment.open(std::filesystem::path(sub.path));
                    }
                }
                if (!loaded) continue;
                include_stack.push_back(include_signature);
                TemplateRenderReport sub_report;
                {
                    IncludeStackScope stack_scope{include_stack};
                    sub_report = fragment.render_document_report(context);
                }
                report.missing_keys += sub_report.missing_keys;
                for (const std::string& name : sub_report.missing_key_names) {
                    if (std::find(report.missing_key_names.begin(), report.missing_key_names.end(), name) ==
                        report.missing_key_names.end()) {
                        report.missing_key_names.push_back(name);
                    }
                }
            } else {
                fragment.create_empty();
                if (placeholder.kind == InsertPlaceholderKind::Markdown) {
                    (void)fragment.append_markdown(context.markdown_fragments.at(placeholder.key));
                } else {
                    (void)fragment.append_html(context.html_fragments.at(placeholder.key));
                }
            }

            const std::size_t copied = DocumentToolkit::insert_document_before(*this, target, fragment);
            ++total_ops;
            total_ops += copied;
            // The placeholder paragraph is replaced by the inserted blocks
            const void* const target_ptr = target.internal_object();
            pugi::xml_node parent = target.parent();
            anchor_retire_subtree(anchor.raw_block(), target);
            if (parent) parent.remove_child(target);
            // Stale template snapshots of the removed paragraph must not match reused addresses
            template_texts.erase(target_ptr);
            template_insert_placeholders.erase(target_ptr);
            m_impl->invalidate_dom_caches();
        }
    }

    report.operations = total_ops;
    if (render_state.policy == MissingKeyPolicy::Strict && report.missing_keys > 0) {
        std::string names;
        for (std::size_t i = 0; i < report.missing_key_names.size(); ++i) {
            if (i > 0) names += ", ";
            names += report.missing_key_names[i];
        }
        m_impl->set_error(ErrorCode::MissingTemplateKey,
                          std::format("unresolved template placeholder(s): {}", names));
    } else {
        m_impl->set_error(ErrorCode::Success, "");
    }
    return report;
}

std::size_t Document::render_document(const TemplateContext& context) {
    return render_document_report(context).operations;
}

} // namespace ooxpress
