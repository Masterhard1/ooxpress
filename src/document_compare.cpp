// Document comparison: Document::compare(original, modified) builds a copy of `modified`
// whose body carries tracked changes (w:ins / w:del) describing the differences from
// `original`. Paragraphs are aligned with an LCS diff over block signatures; paired
// paragraphs are diffed at word level; tables are compared cell by cell.
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

[[nodiscard]] std::string node_visible_text(pugi::xml_node node, std::size_t depth = 0) {
    if (!node || depth >= kMaxDomDepth) return {};
    std::string out;
    for (pugi::xml_node c : node.children()) {
        const std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" || name == "w:drawing" || name == "w:pict" ||
            name == "wps:txbx" || name == "w:txbxContent") {
            continue;
        }
        if (name == "w:t" || name == "m:t") {
            out += c.child_value();
        } else if (name == "w:tab") {
            out.push_back('\t');
        } else if (name == "w:br" || name == "w:cr") {
            const std::string_view br_type = c.attribute("w:type").as_string();
            if (name == "w:cr" || br_type.empty() || br_type == "textWrapping") out.push_back('\n');
        } else {
            out += node_visible_text(c, depth + 1);
        }
    }
    return out;
}

// Resolves a relationship id to its target so that inline structure differences with the same
// visible text (e.g. two hyperlinks with the same label but different URLs) are detected.
using RelationTargetResolver = std::function<std::string(std::string_view)>;

// Structural fingerprint of a paragraph's inline content: element names and attributes of
// everything that is not plain text or formatting. Run boundaries and run properties are
// ignored (formatting-only differences are handled by rPrChange/pPrChange), while hyperlinks
// and their targets, simple/complex fields, bookmarks, comment anchors, drawings and tracked
// wrappers are included. Two paragraphs with the same visible text but different inline
// structure get different signatures, so compare() takes the structural replacement path and
// reject_all_revisions() restores the original.
void append_inline_structure(pugi::xml_node node,
                             const RelationTargetResolver& resolve_rel,
                             std::string& out,
                             std::size_t depth = 0) {
    if (!node || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : node.children()) {
        if (c.type() != pugi::node_element) continue;
        const std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:proofErr" || name == "w:bookmarkEnd" ||
            name == "w:t" || name == "w:delText" || name == "m:t" || name == "w:tab" ||
            name == "w:cr") {
            continue;
        }
        if (name == "w:br") {
            // Text-wrapping breaks are part of the visible text; page/column breaks are not
            // and must change the structural fingerprint
            const std::string_view bt = c.attribute("w:type").as_string();
            if (!bt.empty() && bt != "textWrapping") {
                out += "w:br:";
                out += bt;
                out.push_back('\x1e');
            }
            continue;
        }
        if (name == "w:r") {
            // Runs are not structural by themselves: only their non-text children matter
            append_inline_structure(c, resolve_rel, out, depth + 1);
            continue;
        }
        if (name == "w:instrText") {
            out += "instr:";
            out += c.child_value();
            out.push_back('\x1e');
            continue;
        }
        out += name;
        const bool skip_attrs = name == "wp:docPr" || name == "pic:cNvPr" ||
                                name == "w:ins" || name == "w:del" || name == "w:moveFrom" ||
                                name == "w:moveTo" || name == "w:rPrChange" || name == "w:pPrChange";
        const bool revision = name == "w:ins" || name == "w:del" || name == "w:moveFrom" ||
                              name == "w:moveTo" || name == "w:rPrChange" || name == "w:pPrChange";
        if (!skip_attrs) {
            out.push_back('[');
            for (pugi::xml_attribute a = c.first_attribute(); a; a = a.next_attribute()) {
                const std::string_view an = a.name();
                if (an == "w:id" && (name == "w:bookmarkStart" || name == "w:commentRangeStart" ||
                                     name == "w:commentRangeEnd" || name == "w:commentReference")) {
                    continue;
                }
                std::string value(a.value());
                if (an == "r:id" || an == "r:embed" || an == "r:link") {
                    const std::string resolved = resolve_rel(value);
                    if (!resolved.empty()) value = resolved;
                }
                out += an;
                out.push_back('=');
                out += value;
                out.push_back('\x1d');
            }
            out.push_back(']');
        } else if (revision) {
            // Revision identity (id, author, date) is not structural; the wrapper name is
            out += "[]";
        }
        out.push_back('\x1e');
        if (!c.first_child()) continue;
        append_inline_structure(c, resolve_rel, out, depth + 1);
    }
}

[[nodiscard]] std::string block_signature(pugi::xml_node block,
                                          const DocumentAnchor& anchor,
                                          const RelationTargetResolver& resolve_rel) {
    if (!block || block.type() != pugi::node_element) return {};
    const std::string_view name = block.name();
    if (name == "w:p") {
        Paragraph para(to_handle(block), anchor);
        std::string structure;
        append_inline_structure(block, resolve_rel, structure);
        return std::format("P|{}|{}|{}|{}|{}", para.heading_level(), static_cast<int>(para.list_type()),
                           para.list_level(), para.text(), structure);
    }
    if (name == "w:tbl") {
        std::string sig = "T|";
        for (pugi::xml_node tr : block.children("w:tr")) {
            sig += "r|";
            for (pugi::xml_node tc : tr.children("w:tc")) {
                sig += "c|";
                for (pugi::xml_node p : tc.children("w:p")) {
                    sig += Paragraph(to_handle(p), anchor).text();
                    sig.push_back('\x1e');
                    append_inline_structure(p, resolve_rel, sig);
                    sig.push_back('\x1f');
                }
            }
        }
        return sig;
    }
    return "O|" + std::string(name) + "|" + node_visible_text(block);
}

struct BlockDiffOp {
    char kind = '='; // '=' equal, '-' delete (original only), '+' insert (modified only)
    std::size_t orig_idx = 0;
    std::size_t mod_idx = 0;
};

// LCS diff of two signature sequences: O(N*M) DP for typical documents, linear fallback
// (delete-all + insert-all of the differing middle) for very large inputs.
[[nodiscard]] std::vector<BlockDiffOp> diff_signatures(const std::vector<std::string>& a,
                                                       const std::vector<std::string>& b) {
    std::vector<BlockDiffOp> ops;
    std::size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) {
        ops.push_back(BlockDiffOp{'=', prefix, prefix});
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < a.size() - prefix && suffix < b.size() - prefix &&
           a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }
    const std::size_t n = a.size() - prefix - suffix;
    const std::size_t m = b.size() - prefix - suffix;
    constexpr std::size_t kMaxDpCells = 4'000'000;
    if (n == 0) {
        for (std::size_t j = 0; j < m; ++j) ops.push_back(BlockDiffOp{'+', 0, prefix + j});
    } else if (m == 0) {
        for (std::size_t i = 0; i < n; ++i) ops.push_back(BlockDiffOp{'-', prefix + i, 0});
    } else if (n + 1 > kMaxDpCells / (m + 1)) {
        for (std::size_t i = 0; i < n; ++i) ops.push_back(BlockDiffOp{'-', prefix + i, 0});
        for (std::size_t j = 0; j < m; ++j) ops.push_back(BlockDiffOp{'+', 0, prefix + j});
    } else {
        const std::size_t cols = m + 1;
        std::vector<std::uint32_t> dp((n + 1) * cols, 0);
        for (std::size_t i = 1; i <= n; ++i) {
            for (std::size_t j = 1; j <= m; ++j) {
                if (a[prefix + i - 1] == b[prefix + j - 1]) {
                    dp[i * cols + j] = dp[(i - 1) * cols + (j - 1)] + 1;
                } else {
                    dp[i * cols + j] = std::max(dp[(i - 1) * cols + j], dp[i * cols + (j - 1)]);
                }
            }
        }
        std::vector<BlockDiffOp> reversed;
        std::size_t i = n;
        std::size_t j = m;
        while (i > 0 || j > 0) {
            if (i > 0 && j > 0 && a[prefix + i - 1] == b[prefix + j - 1]) {
                reversed.push_back(BlockDiffOp{'=', prefix + i - 1, prefix + j - 1});
                --i;
                --j;
            } else if (j > 0 && (i == 0 || dp[i * cols + (j - 1)] >= dp[(i - 1) * cols + j])) {
                reversed.push_back(BlockDiffOp{'+', 0, prefix + j - 1});
                --j;
            } else {
                reversed.push_back(BlockDiffOp{'-', prefix + i - 1, 0});
                --i;
            }
        }
        for (auto it = reversed.rbegin(); it != reversed.rend(); ++it) ops.push_back(*it);
    }
    for (std::size_t k = 0; k < suffix; ++k) {
        ops.push_back(BlockDiffOp{'=', a.size() - suffix + k, b.size() - suffix + k});
    }
    return ops;
}

// ---- Word-level token diff ----

[[nodiscard]] bool is_word_byte(unsigned char c) noexcept {
    return c >= 0x80 || std::isalnum(c) != 0;
}

[[nodiscard]] std::vector<std::string> tokenize_words(std::string_view text) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isspace(c) != 0) {
            std::size_t j = i + 1;
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j])) != 0) ++j;
            tokens.emplace_back(text.substr(i, j - i));
            i = j;
        } else if (is_word_byte(c)) {
            std::size_t j = i + 1;
            while (j < text.size()) {
                const unsigned char n = static_cast<unsigned char>(text[j]);
                if (std::isspace(n) != 0 || !is_word_byte(n)) break;
                ++j;
            }
            tokens.emplace_back(text.substr(i, j - i));
            i = j;
        } else {
            tokens.emplace_back(text.substr(i, 1));
            ++i;
        }
    }
    return tokens;
}

struct TokenOp {
    char kind = '='; // '=' equal, '-' delete, '+' insert
    std::string text;
};

void push_token_op(std::vector<TokenOp>& ops, char kind, const std::string& text) {
    if (text.empty()) return;
    if (!ops.empty() && ops.back().kind == kind) ops.back().text += text;
    else ops.push_back(TokenOp{kind, text});
}

[[nodiscard]] std::vector<TokenOp> diff_tokens(const std::vector<std::string>& a,
                                               const std::vector<std::string>& b) {
    std::vector<TokenOp> ops;
    std::size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) {
        push_token_op(ops, '=', a[prefix]);
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < a.size() - prefix && suffix < b.size() - prefix &&
           a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }
    const std::size_t n = a.size() - prefix - suffix;
    const std::size_t m = b.size() - prefix - suffix;
    std::vector<TokenOp> middle;
    constexpr std::size_t kMaxDpCells = 4'000'000;
    if (n == 0) {
        for (std::size_t j = 0; j < m; ++j) push_token_op(middle, '+', b[prefix + j]);
    } else if (m == 0) {
        for (std::size_t i = 0; i < n; ++i) push_token_op(middle, '-', a[prefix + i]);
    } else if (n + 1 > kMaxDpCells / (m + 1)) {
        for (std::size_t i = 0; i < n; ++i) push_token_op(middle, '-', a[prefix + i]);
        for (std::size_t j = 0; j < m; ++j) push_token_op(middle, '+', b[prefix + j]);
    } else {
        const std::size_t cols = m + 1;
        std::vector<std::uint32_t> dp((n + 1) * cols, 0);
        for (std::size_t i = 1; i <= n; ++i) {
            for (std::size_t j = 1; j <= m; ++j) {
                if (a[prefix + i - 1] == b[prefix + j - 1]) {
                    dp[i * cols + j] = dp[(i - 1) * cols + (j - 1)] + 1;
                } else {
                    dp[i * cols + j] = std::max(dp[(i - 1) * cols + j], dp[i * cols + (j - 1)]);
                }
            }
        }
        std::vector<TokenOp> reversed;
        std::size_t i = n;
        std::size_t j = m;
        while (i > 0 || j > 0) {
            if (i > 0 && j > 0 && a[prefix + i - 1] == b[prefix + j - 1]) {
                reversed.push_back(TokenOp{'=', a[prefix + i - 1]});
                --i;
                --j;
            } else if (j > 0 && (i == 0 || dp[i * cols + (j - 1)] >= dp[(i - 1) * cols + j])) {
                reversed.push_back(TokenOp{'+', b[prefix + j - 1]});
                --j;
            } else {
                reversed.push_back(TokenOp{'-', a[prefix + i - 1]});
                --i;
            }
        }
        for (auto it = reversed.rbegin(); it != reversed.rend(); ++it) {
            push_token_op(middle, it->kind, it->text);
        }
    }
    for (const TokenOp& op : middle) push_token_op(ops, op.kind, op.text);
    for (std::size_t k = 0; k < suffix; ++k) {
        push_token_op(ops, '=', a[a.size() - suffix + k]);
    }
    return ops;
}

// ---- Paragraph text/styles and revision helpers ----

struct StyledSegment {
    std::size_t start = 0;
    std::size_t end = 0;
    pugi::xml_node rPr{};
};

void collect_styled_segments(pugi::xml_node node,
                             std::vector<StyledSegment>& segments,
                             std::string& text,
                             std::size_t depth = 0) {
    if (!node || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : node.children()) {
        const std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" || name == "w:drawing" || name == "w:pict" ||
            name == "wps:txbx" || name == "w:txbxContent") {
            continue;
        }
        if (name == "w:r") {
            pugi::xml_node rPr = c.child("w:rPr");
            for (pugi::xml_node rc : c.children()) {
                const std::string_view rname = rc.name();
                auto push = [&](std::string_view piece) {
                    if (piece.empty()) return;
                    const std::size_t start = text.size();
                    text += piece;
                    segments.push_back(StyledSegment{start, text.size(), rPr});
                };
                if (rname == "w:t") push(rc.child_value());
                else if (rname == "w:tab") push("\t");
                else if (rname == "w:br" || rname == "w:cr") push("\n");
            }
            continue;
        }
        if (name == "w:hyperlink" || name == "w:ins" || name == "w:moveTo" || name == "w:sdt" ||
            name == "w:sdtContent" || name == "w:fldSimple" || name == "w:smartTag" || name == "w:customXml") {
            collect_styled_segments(c, segments, text, depth + 1);
        }
    }
}

void append_text_with_controls(pugi::xml_node run, std::string_view text, bool deleted) {
    std::string buf;
    auto flush = [&]() {
        if (buf.empty()) return;
        pugi::xml_node t = run.append_child(deleted ? "w:delText" : "w:t");
        t.text().set(buf.data(), buf.size());
        if (needs_xml_space_preserve(buf)) ensure_attr(t, "xml:space") = "preserve";
        buf.clear();
    };
    for (char c : text) {
        if (c == '\r') continue;
        if (c == '\n') {
            flush();
            run.append_child("w:br");
        } else if (c == '\t') {
            flush();
            run.append_child("w:tab");
        } else {
            buf.push_back(c);
        }
    }
    flush();
}

void add_revision_attrs(pugi::xml_node node, Document& doc, const TrackedChangeOptions& options) {
    ensure_attr(node, "w:id").set_value(doc.next_revision_id());
    set_attr_utf8(node, "w:author", options.author);
    set_attr_utf8(node, "w:date", options.date_iso8601);
}

// ---- Character / paragraph formatting comparison (w:rPrChange, w:pPrChange) ----

// Canonical, order-independent property serialization for comparison of run properties
// (w:rPr, w:rPrChange excluded) and paragraph properties (w:pPr, excluding w:rPr, w:sectPr and
// w:pPrChange). Cached per DOM node so repeated segments share one comparison string.
struct FormattingCompare {
    std::unordered_map<const void*, std::string> rpr_cache;
    std::unordered_map<const void*, std::string> ppr_cache;

    static void append_canonical(pugi::xml_node node, std::string& out, int depth = 0) {
        if (depth > 16) return;
        out += node.name();
        std::vector<std::string> parts;
        for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
            std::string item = "@";
            item += a.name();
            item += '=';
            item += a.value();
            parts.push_back(std::move(item));
        }
        for (pugi::xml_node c : node.children()) {
            if (c.type() != pugi::node_element) continue;
            std::string chunk;
            append_canonical(c, chunk, depth + 1);
            parts.push_back(std::move(chunk));
        }
        std::sort(parts.begin(), parts.end());
        for (const std::string& part : parts) {
            out.push_back('\x1f');
            out += part;
        }
    }

    [[nodiscard]] const std::string& canonical(pugi::xml_node node, bool paragraph) {
        static const std::string kEmpty;
        if (!node) return kEmpty;
        auto& cache = paragraph ? ppr_cache : rpr_cache;
        if (auto it = cache.find(node.internal_object()); it != cache.end()) return it->second;
        std::vector<std::string> parts;
        for (pugi::xml_node c : node.children()) {
            if (c.type() != pugi::node_element) continue;
            const std::string_view cname = c.name();
            if (paragraph) {
                if (cname == "w:pPrChange" || cname == "w:rPr" || cname == "w:sectPr") continue;
            } else if (cname == "w:rPrChange") {
                continue;
            }
            std::string chunk;
            append_canonical(c, chunk);
            parts.push_back(std::move(chunk));
        }
        for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
            std::string item = "@";
            item += a.name();
            item += '=';
            item += a.value();
            parts.push_back(std::move(item));
        }
        std::sort(parts.begin(), parts.end());
        std::string out;
        for (const std::string& part : parts) {
            out.push_back('\x1f');
            out += part;
        }
        return cache.emplace(node.internal_object(), std::move(out)).first->second;
    }

    [[nodiscard]] const std::string& rpr(pugi::xml_node rPr) { return canonical(rPr, false); }
    [[nodiscard]] const std::string& ppr(pugi::xml_node pPr) { return canonical(pPr, true); }
};

// Copies the run properties of every styled segment into `storage` BEFORE the paragraph
// content is removed: the segments keep node handles into runs that the rebuild frees
// (pugixml may reuse the freed page slots for the new runs).
void snapshot_segment_rprs(std::vector<StyledSegment>& segments, pugi::xml_document& storage) {
    if (segments.empty()) return;
    pugi::xml_node root = storage.append_child("rpr-snapshot");
    std::unordered_map<const void*, pugi::xml_node> copied;
    for (StyledSegment& seg : segments) {
        if (!seg.rPr) continue;
        auto it = copied.find(seg.rPr.internal_object());
        if (it == copied.end()) {
            pugi::xml_node copy = root.append_copy(seg.rPr);
            it = copied.emplace(seg.rPr.internal_object(), copy).first;
        }
        seg.rPr = it->second;
    }
}

[[nodiscard]] pugi::xml_node styled_rpr_at(const std::vector<StyledSegment>& segments, std::size_t offset) {
    for (const StyledSegment& seg : segments) {
        if (offset >= seg.start && offset < seg.end) return seg.rPr;
    }
    if (segments.empty()) return {};
    return offset < segments.front().start ? segments.front().rPr : segments.back().rPr;
}

void add_style_cuts(const std::vector<StyledSegment>& segments, std::size_t limit,
                    std::vector<std::size_t>& cuts) {
    for (const StyledSegment& seg : segments) {
        if (seg.start > 0 && seg.start < limit) cuts.push_back(seg.start);
        if (seg.end > 0 && seg.end < limit) cuts.push_back(seg.end);
    }
}

void clear_paragraph_content(pugi::xml_node p) {
    pugi::xml_node pPr = p.child("w:pPr");
    std::vector<pugi::xml_node> content;
    for (pugi::xml_node c : p.children()) {
        if (c != pPr) content.push_back(c);
    }
    for (pugi::xml_node c : content) p.remove_child(c);
}

// Attaches <w:rPrChange> to `run` recording the original run properties (empty snapshot when
// the original run had none). The run keeps the modified properties; accepting the revision
// removes rPrChange, rejecting restores the snapshot.
void attach_rpr_change(pugi::xml_node run, pugi::xml_node old_rPr, Document& doc,
                       const TrackedChangeOptions& options) {
    if (!run) return;
    pugi::xml_node new_rPr = run.child("w:rPr");
    if (!new_rPr) new_rPr = ensure_rPr(run);
    if (pugi::xml_node existing = new_rPr.child("w:rPrChange")) new_rPr.remove_child(existing);
    pugi::xml_node change = new_rPr.append_child("w:rPrChange");
    add_revision_attrs(change, doc, options);
    pugi::xml_node old_snap = change.append_child("w:rPr");
    if (old_rPr) {
        for (pugi::xml_node c : old_rPr.children()) {
            if (c.type() == pugi::node_element && std::strcmp(c.name(), "w:rPrChange") != 0) {
                old_snap.append_copy(c);
            }
        }
    }
    sort_rPr(new_rPr);
}

// Attaches <w:pPrChange> to the modified paragraph recording the original paragraph
// properties (w:rPr / w:sectPr are kept separately by the resolver and are not recorded).
void attach_ppr_change(pugi::xml_node mod_p, pugi::xml_node orig_p, Document& doc,
                       const TrackedChangeOptions& options) {
    if (!mod_p) return;
    pugi::xml_node pPr = mod_p.child("w:pPr");
    if (!pPr) pPr = ensure_pPr(mod_p);
    if (pugi::xml_node existing = pPr.child("w:pPrChange")) pPr.remove_child(existing);
    pugi::xml_node change = pPr.append_child("w:pPrChange");
    add_revision_attrs(change, doc, options);
    pugi::xml_node old_snap = change.append_child("w:pPr");
    if (pugi::xml_node orig_pPr = orig_p.child("w:pPr")) {
        for (pugi::xml_node c : orig_pPr.children()) {
            if (c.type() != pugi::node_element) continue;
            const std::string_view cname = c.name();
            if (cname == "w:rPr" || cname == "w:sectPr" || cname == "w:pPrChange") continue;
            old_snap.append_copy(c);
        }
    }
    sort_pPr(pPr);
}

[[nodiscard]] bool paragraph_has_inline_sect_pr(pugi::xml_node p) {
    return p && p.child("w:pPr").child("w:sectPr");
}

// Emits one text token as runs split along the styled segments of the target paragraph.
// For '=' tokens `old_segments`/`old_start_offset` describe the original paragraph text at the
// corresponding position: when the canonical run properties differ, the run keeps the modified
// properties and receives <w:rPrChange> with the original properties. Deleted text is written
// as w:delText.
void append_diff_token(pugi::xml_node parent,
                       std::string_view text,
                       std::size_t start_offset,
                       const std::vector<StyledSegment>& target_segments,
                       const std::vector<StyledSegment>* old_segments,
                       std::size_t old_start_offset,
                       bool deleted,
                       Document& doc,
                       const TrackedChangeOptions& options,
                       FormattingCompare& fmt) {
    if (text.empty()) return;
    const std::size_t end_offset = start_offset + text.size();
    std::vector<std::size_t> cuts;
    cuts.reserve(12);
    cuts.push_back(start_offset);
    cuts.push_back(end_offset);
    auto add_window_cuts = [&](const std::vector<StyledSegment>& segments, std::size_t window_start,
                               std::size_t window_end, std::size_t dest_offset) {
        for (const StyledSegment& seg : segments) {
            if (seg.end <= window_start || seg.start >= window_end) continue;
            const std::size_t a = (seg.start > window_start ? seg.start : window_start) - window_start;
            const std::size_t b = (seg.end < window_end ? seg.end : window_end) - window_start;
            if (b <= a) continue;
            cuts.push_back(dest_offset + a);
            cuts.push_back(dest_offset + b);
        }
    };
    add_window_cuts(target_segments, start_offset, end_offset, start_offset);
    if (old_segments) add_window_cuts(*old_segments, old_start_offset, old_start_offset + text.size(), start_offset);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
        const std::size_t a = cuts[i];
        const std::size_t b = cuts[i + 1];
        if (b <= a || a < start_offset || b > end_offset) continue;
        const std::string_view piece = text.substr(a - start_offset, b - a);
        const pugi::xml_node new_rPr = styled_rpr_at(target_segments, a);
        pugi::xml_node run = parent.append_child("w:r");
        if (new_rPr) run.append_copy(new_rPr);
        append_text_with_controls(run, piece, deleted);
        if (old_segments && !deleted) {
            const std::size_t old_offset = old_start_offset + (a - start_offset);
            const pugi::xml_node old_rPr = styled_rpr_at(*old_segments, old_offset);
            if (fmt.rpr(old_rPr) != fmt.rpr(new_rPr)) {
                attach_rpr_change(run, old_rPr, doc, options);
            }
        }
    }
}

// Whether two paragraphs share the same paragraph-level layout (heading level, list type and
// level): paired paragraphs are diffed in place and keep the modified paragraph properties, so
// a layout difference must take the structural replacement path — otherwise rejecting all
// revisions would restore the text but not the original heading/list properties
[[nodiscard]] bool same_paragraph_layout(pugi::xml_node a, const DocumentAnchor& a_anchor,
                                         pugi::xml_node b, const DocumentAnchor& b_anchor) {
    Paragraph pa(to_handle(a), a_anchor);
    Paragraph pb(to_handle(b), b_anchor);
    return pa.heading_level() == pb.heading_level() && pa.list_type() == pb.list_type() &&
           pa.list_level() == pb.list_level();
}

// A paragraph can be rebuilt from its plain text when its content model consists only of
// direct runs with text, tabs and line breaks (plus paragraph properties). Property subtrees
// (w:pPr, w:rPr) are preserved as is, so styles, alignment, spacing and character formatting
// do not disqualify a paragraph; hyperlinks, fields, drawings, tracked-change wrappers,
// bookmarks and comment anchors do (the rebuilt paragraph would lose them).
[[nodiscard]] bool paragraph_is_plain_text(pugi::xml_node p) {
    if (!p || std::strcmp(p.name(), "w:p") != 0) return false;
    if (pugi::xml_node pPr = p.child("w:pPr")) {
        if (pPr.child("w:sectPr")) return false;
    }
    for (pugi::xml_node child : p.children()) {
        if (child.type() != pugi::node_element) continue;
        const std::string_view name = child.name();
        if (name == "w:pPr" || name == "w:proofErr") continue;
        if (name != "w:r") return false;
        for (pugi::xml_node rc : child.children()) {
            if (rc.type() != pugi::node_element) continue;
            const std::string_view rname = rc.name();
            if (rname == "w:rPr" || rname == "w:t" || rname == "w:tab" || rname == "w:cr") continue;
            if (rname == "w:br") {
                const std::string_view br_type = rc.attribute("w:type").as_string();
                if (br_type.empty() || br_type == "textWrapping") continue;
            }
            return false;
        }
    }
    return true;
}

// Rebuilds a plain paragraph from the token diff between `orig_p` and `mod_p` (content only,
// paragraph properties stay unchanged): equal runs that differ in formatting get rPrChange,
// insertions are wrapped in w:ins, deletions in w:del with w:delText.
void rebuild_paragraph_with_diff(pugi::xml_node mod_p,
                                 pugi::xml_node orig_p,
                                 Document& doc,
                                 const TrackedChangeOptions& options,
                                 FormattingCompare& fmt) {
    std::vector<StyledSegment> orig_segments;
    std::vector<StyledSegment> mod_segments;
    std::string orig_text;
    std::string mod_text;
    collect_styled_segments(orig_p, orig_segments, orig_text);
    collect_styled_segments(mod_p, mod_segments, mod_text);
    const std::vector<TokenOp> ops = diff_tokens(tokenize_words(orig_text), tokenize_words(mod_text));

    // The modified content is about to be removed: keep copies of its run properties first
    pugi::xml_document mod_rpr_storage;
    snapshot_segment_rprs(mod_segments, mod_rpr_storage);
    clear_paragraph_content(mod_p);

    std::size_t orig_offset = 0;
    std::size_t mod_offset = 0;
    for (const TokenOp& op : ops) {
        const std::size_t len = op.text.size();
        if (op.kind == '=') {
            append_diff_token(mod_p, op.text, mod_offset, mod_segments,
                              &orig_segments, orig_offset, false, doc, options, fmt);
            orig_offset += len;
            mod_offset += len;
        } else if (op.kind == '-') {
            pugi::xml_node del = mod_p.append_child("w:del");
            add_revision_attrs(del, doc, options);
            append_diff_token(del, op.text, orig_offset, orig_segments, nullptr, 0, true,
                              doc, options, fmt);
            orig_offset += len;
        } else {
            pugi::xml_node ins = mod_p.append_child("w:ins");
            add_revision_attrs(ins, doc, options);
            append_diff_token(ins, op.text, mod_offset, mod_segments, nullptr, 0, false,
                              doc, options, fmt);
            mod_offset += len;
        }
    }
}

// Compares formatting of an equal-text pair of paragraphs: differing paragraph properties add
// <w:pPrChange> to the modified paragraph; for plain paragraphs differing run properties add
// <w:rPrChange> on the rebuilt modified runs. Returns true when at least one revision was added.
bool diff_paragraph_formatting(pugi::xml_node mod_p, pugi::xml_node orig_p, Document& doc,
                               const TrackedChangeOptions& options, FormattingCompare& fmt) {
    if (!mod_p || !orig_p || std::strcmp(mod_p.name(), "w:p") != 0 || std::strcmp(orig_p.name(), "w:p") != 0) {
        return false;
    }
    if (paragraph_has_inline_sect_pr(mod_p) || paragraph_has_inline_sect_pr(orig_p)) return false;
    bool changed = false;
    if (fmt.ppr(mod_p.child("w:pPr")) != fmt.ppr(orig_p.child("w:pPr"))) {
        attach_ppr_change(mod_p, orig_p, doc, options);
        changed = true;
    }
    if (!paragraph_is_plain_text(mod_p) || !paragraph_is_plain_text(orig_p)) return changed;

    std::vector<StyledSegment> orig_segments;
    std::vector<StyledSegment> mod_segments;
    std::string orig_text;
    std::string mod_text;
    collect_styled_segments(orig_p, orig_segments, orig_text);
    collect_styled_segments(mod_p, mod_segments, mod_text);
    if (orig_text != mod_text) return changed;

    std::vector<std::size_t> cuts;
    if (!orig_text.empty()) {
        cuts.push_back(0);
        cuts.push_back(orig_text.size());
        add_style_cuts(mod_segments, orig_text.size(), cuts);
        add_style_cuts(orig_segments, orig_text.size(), cuts);
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    }
    bool style_differs = false;
    for (std::size_t i = 0; i + 1 < cuts.size() && !style_differs; ++i) {
        if (cuts[i + 1] <= cuts[i]) continue;
        if (fmt.rpr(styled_rpr_at(orig_segments, cuts[i])) != fmt.rpr(styled_rpr_at(mod_segments, cuts[i]))) {
            style_differs = true;
        }
    }
    if (!style_differs) return changed;

    // Keep copies of the modified run properties, then rebuild the paragraph content
    pugi::xml_document mod_rpr_storage;
    snapshot_segment_rprs(mod_segments, mod_rpr_storage);
    clear_paragraph_content(mod_p);
    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
        const std::size_t a = cuts[i];
        const std::size_t b = cuts[i + 1];
        if (b <= a) continue;
        const pugi::xml_node new_rPr = styled_rpr_at(mod_segments, a);
        const pugi::xml_node old_rPr = styled_rpr_at(orig_segments, a);
        pugi::xml_node run = mod_p.append_child("w:r");
        if (new_rPr) run.append_copy(new_rPr);
        append_text_with_controls(run, mod_text.substr(a, b - a), false);
        if (fmt.rpr(old_rPr) != fmt.rpr(new_rPr)) {
            attach_rpr_change(run, old_rPr, doc, options);
        }
    }
    return true;
}

// Formatting comparison of an equal table pair: walks matching rows/cells/paragraphs and calls
// diff_paragraph_formatting for every paragraph pair. Rows/cells with a different structure
// are skipped (formatting there is outside the tracked scope).
void diff_equal_table_formatting(pugi::xml_node mod_tbl, pugi::xml_node orig_tbl, Document& doc,
                                 const TrackedChangeOptions& options, FormattingCompare& fmt) {
    std::vector<pugi::xml_node> mod_rows;
    std::vector<pugi::xml_node> orig_rows;
    for (pugi::xml_node tr : mod_tbl.children("w:tr")) mod_rows.push_back(tr);
    for (pugi::xml_node tr : orig_tbl.children("w:tr")) orig_rows.push_back(tr);
    if (mod_rows.size() != orig_rows.size()) return;
    for (std::size_t r = 0; r < mod_rows.size(); ++r) {
        std::vector<pugi::xml_node> mod_cells;
        std::vector<pugi::xml_node> orig_cells;
        for (pugi::xml_node tc : mod_rows[r].children("w:tc")) mod_cells.push_back(tc);
        for (pugi::xml_node tc : orig_rows[r].children("w:tc")) orig_cells.push_back(tc);
        if (mod_cells.size() != orig_cells.size()) continue;
        for (std::size_t c = 0; c < mod_cells.size(); ++c) {
            std::vector<pugi::xml_node> mod_paras;
            std::vector<pugi::xml_node> orig_paras;
            for (pugi::xml_node para : mod_cells[c].children("w:p")) mod_paras.push_back(para);
            for (pugi::xml_node para : orig_cells[c].children("w:p")) orig_paras.push_back(para);
            if (mod_paras.size() != orig_paras.size()) continue;
            for (std::size_t k = 0; k < mod_paras.size(); ++k) {
                (void)diff_paragraph_formatting(mod_paras[k], orig_paras[k], doc, options, fmt);
            }
        }
    }
}

// Moves the paragraph content into revision wrappers. CT_RunTrackChange does not allow
// w:hyperlink or w:fldSimple directly, so those containers stay outside the wrapper and their
// own content is wrapped recursively in place (w:ins/w:del inside w:hyperlink is valid).
void wrap_paragraph_content(pugi::xml_node p, const char* wrapper_name, Document& doc,
                            const TrackedChangeOptions& options, bool convert_to_del_text) {
    auto wrap_into = [&](auto&& self, pugi::xml_node container, bool is_paragraph) -> void {
        std::vector<pugi::xml_node> children;
        for (pugi::xml_node c : container.children()) {
            if (c.type() != pugi::node_element) continue;
            if (is_paragraph && std::strcmp(c.name(), "w:pPr") == 0) continue;
            children.push_back(c);
        }
        pugi::xml_node wrapper;
        auto close_wrapper = [&]() {
            if (wrapper && !wrapper.first_child() && wrapper.parent()) {
                wrapper.parent().remove_child(wrapper);
            }
            wrapper = pugi::xml_node{};
        };
        for (pugi::xml_node c : children) {
            const std::string_view name = c.name();
            if (name == "w:hyperlink" || name == "w:fldSimple" || name == "w:subDoc") {
                close_wrapper();
                if (name != "w:subDoc") self(self, c, false);
                continue;
            }
            if (!wrapper) {
                wrapper = container.insert_child_before(wrapper_name, c);
                add_revision_attrs(wrapper, doc, options);
            }
            wrapper.append_move(c);
        }
        close_wrapper();
    };
    wrap_into(wrap_into, p, true);
    if (convert_to_del_text) {
        for_each_descendant(p, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:t") == 0) cur.set_name("w:delText");
        });
    }
}

void mark_paragraph_inserted(pugi::xml_node p, Document& doc, const TrackedChangeOptions& options) {
    wrap_paragraph_content(p, "w:ins", doc, options, false);
    pugi::xml_node pPr = ensure_pPr(p);
    pugi::xml_node rPr = ensure_child(pPr, "w:rPr");
    if (!rPr.child("w:ins") && !rPr.child("w:del")) {
        pugi::xml_node mark = rPr.append_child("w:ins");
        add_revision_attrs(mark, doc, options);
    }
    sort_pPr(pPr);
    sort_rPr(rPr);
}

void mark_paragraph_content_inserted(pugi::xml_node p, Document& doc, const TrackedChangeOptions& options) {
    wrap_paragraph_content(p, "w:ins", doc, options, false);
}

void mark_paragraph_content_deleted(pugi::xml_node p, Document& doc, const TrackedChangeOptions& options) {
    wrap_paragraph_content(p, "w:del", doc, options, true);
}

// Marks every row of the table with a row-level revision (w:trPr/w:ins or w:trPr/w:del):
// accepting or rejecting the row revision removes the whole row (and the table once it has
// no rows), so no empty table shells are left behind
void mark_table_rows(pugi::xml_node tbl, const char* wrapper_name, Document& doc,
                     const TrackedChangeOptions& options) {
    for (pugi::xml_node tr : tbl.children("w:tr")) {
        pugi::xml_node trPr = ensure_trPr(tr);
        pugi::xml_node mark = ensure_child(trPr, wrapper_name);
        add_revision_attrs(mark, doc, options);
        sort_trPr(trPr);
    }
}

void mark_table_inserted(pugi::xml_node tbl, Document& doc, const TrackedChangeOptions& options) {
    mark_table_rows(tbl, "w:ins", doc, options);
    for (pugi::xml_node p : collect_descendant_paragraphs(tbl)) {
        mark_paragraph_content_inserted(p, doc, options);
    }
}

void mark_table_deleted(pugi::xml_node tbl, Document& doc, const TrackedChangeOptions& options) {
    mark_table_rows(tbl, "w:del", doc, options);
    for (pugi::xml_node p : collect_descendant_paragraphs(tbl)) {
        mark_paragraph_content_deleted(p, doc, options);
    }
}

// Cell-by-cell comparison of two tables with identical row/cell structure and plain
// paragraph text inside cells. Returns false when the structure differs.
[[nodiscard]] bool diff_table_pair(pugi::xml_node mod_tbl,
                                   pugi::xml_node orig_tbl,
                                   Document& doc,
                                   const TrackedChangeOptions& options,
                                   const DocumentAnchor& mod_anchor,
                                   const DocumentAnchor& orig_anchor,
                                   FormattingCompare& fmt) {
    std::vector<pugi::xml_node> mod_rows;
    std::vector<pugi::xml_node> orig_rows;
    for (pugi::xml_node tr : mod_tbl.children("w:tr")) mod_rows.push_back(tr);
    for (pugi::xml_node tr : orig_tbl.children("w:tr")) orig_rows.push_back(tr);
    if (mod_rows.size() != orig_rows.size()) return false;

    struct CellPair {
        pugi::xml_node mod_p;
        pugi::xml_node orig_p;
    };
    std::vector<CellPair> pairs;
    for (std::size_t r = 0; r < mod_rows.size(); ++r) {
        std::vector<pugi::xml_node> mod_cells;
        std::vector<pugi::xml_node> orig_cells;
        for (pugi::xml_node tc : mod_rows[r].children("w:tc")) mod_cells.push_back(tc);
        for (pugi::xml_node tc : orig_rows[r].children("w:tc")) orig_cells.push_back(tc);
        if (mod_cells.size() != orig_cells.size()) return false;
        for (std::size_t c = 0; c < mod_cells.size(); ++c) {
            if (mod_cells[c].child("w:tbl") || orig_cells[c].child("w:tbl")) return false;
            std::vector<pugi::xml_node> mod_paras;
            std::vector<pugi::xml_node> orig_paras;
            for (pugi::xml_node p : mod_cells[c].children("w:p")) mod_paras.push_back(p);
            for (pugi::xml_node p : orig_cells[c].children("w:p")) orig_paras.push_back(p);
            if (mod_paras.size() != orig_paras.size()) return false;
            for (std::size_t k = 0; k < mod_paras.size(); ++k) {
                if (!paragraph_is_plain_text(mod_paras[k]) || !paragraph_is_plain_text(orig_paras[k]) ||
                    !same_paragraph_layout(mod_paras[k], mod_anchor, orig_paras[k], orig_anchor)) {
                    return false;
                }
                pairs.push_back(CellPair{mod_paras[k], orig_paras[k]});
            }
        }
    }
    for (const CellPair& pair : pairs) {
        rebuild_paragraph_with_diff(pair.mod_p, pair.orig_p, doc, options, fmt);
        if (fmt.ppr(pair.mod_p.child("w:pPr")) != fmt.ppr(pair.orig_p.child("w:pPr"))) {
            attach_ppr_change(pair.mod_p, pair.orig_p, doc, options);
        }
    }
    return true;
}

} // namespace

Document Document::compare(const Document& original,
                           const Document& modified,
                           const CompareOptions& options) {
    if (!modified.m_impl || !modified.m_impl->m_body) return Document{};
    // Full copy of `modified` (body, headers/footers, notes, comments, styles, numbering,
    // media, charts, properties): the diff touches only the body, the rest of the package
    // stays as in `modified`
    Document result = DocumentToolkit::full_clone(modified);
    if (!original.m_impl || !original.m_impl->m_body || !result.m_impl || !result.m_impl->m_body) {
        return result;
    }

    TrackedChangeOptions tracked = options.tracked;
    if (tracked.author.empty()) tracked.author = "ooxpress";
    if (tracked.date_iso8601.empty()) tracked.date_iso8601 = current_iso8601_utc();

    auto collect_body_blocks = [](pugi::xml_node body) {
        std::vector<pugi::xml_node> blocks;
        for (pugi::xml_node c : body.children()) {
            if (std::strcmp(c.name(), "w:sectPr") == 0) continue;
            blocks.push_back(c);
        }
        return blocks;
    };
    const std::vector<pugi::xml_node> orig_blocks = collect_body_blocks(original.m_impl->m_body);
    const std::vector<pugi::xml_node> mod_blocks = collect_body_blocks(modified.m_impl->m_body);
    const std::vector<pugi::xml_node> res_blocks = collect_body_blocks(result.m_impl->m_body);
    if (res_blocks.size() != mod_blocks.size()) return result;

    // One shared copy session for all deleted blocks copied from `original`: destination
    // identifiers are scanned once (not per block), and bookmark names of all original blocks
    // are reserved before copying so cross-block anchors resolve consistently
    const AppendOptions copy_options;
    CopyState copy_state;
    DocumentToolkit::prepare_copy_state(result, original, copy_state, copy_options);
    for (pugi::xml_node b : orig_blocks) DocumentToolkit::register_copy_bookmarks(copy_state, b);

    std::vector<std::string> orig_sigs;
    std::vector<std::string> mod_sigs;
    orig_sigs.reserve(orig_blocks.size());
    mod_sigs.reserve(mod_blocks.size());
    const DocumentAnchor orig_anchor = original.self_anchor();
    const DocumentAnchor mod_anchor = modified.self_anchor();
    auto make_relation_resolver = [](const Document& d) -> RelationTargetResolver {
        return [&d](std::string_view rid) -> std::string {
            if (!d.m_impl) return {};
            // Body paragraphs are signed, so prefer main-document records when a secondary
            // part uses the same relationship id
            for (const auto& hl : d.m_impl->m_hyperlinks) {
                if (hl.rel_id == rid && hl.owner_part == kMainDocPart) return "u:" + hl.url;
            }
            for (const auto& hl : d.m_impl->m_hyperlinks) {
                if (hl.rel_id == rid) return "u:" + hl.url;
            }
            for (const auto& m : d.m_impl->m_media) {
                if (m.rel_id == rid && m.owner_part == kMainDocPart) return "m:" + m.archive_path;
            }
            for (const auto& m : d.m_impl->m_media) {
                if (m.rel_id == rid) return "m:" + m.archive_path;
            }
            for (const auto& c : d.m_impl->m_charts) {
                if (c.rel_id == rid && c.owner_part == kMainDocPart) return "c:" + c.archive_path;
            }
            for (const auto& c : d.m_impl->m_charts) {
                if (c.rel_id == rid) return "c:" + c.archive_path;
            }
            return {};
        };
    };
    const RelationTargetResolver orig_rel_resolver = make_relation_resolver(original);
    const RelationTargetResolver mod_rel_resolver = make_relation_resolver(modified);
    for (pugi::xml_node b : orig_blocks) {
        orig_sigs.push_back(block_signature(b, orig_anchor, orig_rel_resolver));
    }
    for (pugi::xml_node b : mod_blocks) {
        mod_sigs.push_back(block_signature(b, mod_anchor, mod_rel_resolver));
    }

    const std::vector<BlockDiffOp> ops = diff_signatures(orig_sigs, mod_sigs);
    pugi::xml_node sect = result.m_impl->ensure_sect_pr();
    FormattingCompare fmt;

    auto insert_deleted_copy = [&](pugi::xml_node orig_block, pugi::xml_node position) -> pugi::xml_node {
        if (!orig_block || !position) return {};
        const std::size_t copied = DocumentToolkit::copy_block_into(result, original, orig_block, position,
                                                                     copy_state, copy_options);
        if (copied == 0) return {};
        pugi::xml_node copy = position.previous_sibling();
        if (!copy) return {};
        if (std::strcmp(copy.name(), "w:p") == 0) {
            Paragraph para(to_handle(copy), result.self_anchor());
            (void)para.delete_paragraph_tracked(tracked);
        } else if (std::strcmp(copy.name(), "w:tbl") == 0) {
            mark_table_deleted(copy, result, tracked);
        }
        return copy;
    };

    std::size_t op_index = 0;
    while (op_index < ops.size()) {
        if (ops[op_index].kind == '=') {
            // Equal blocks (same text and paragraph layout): formatting-only differences are
            // tracked as w:pPrChange / w:rPrChange so rejecting all revisions restores the
            // original formatting as well
            const pugi::xml_node orig_block = orig_blocks[ops[op_index].orig_idx];
            const pugi::xml_node mod_block = res_blocks[ops[op_index].mod_idx];
            if (orig_block && mod_block) {
                if (std::strcmp(orig_block.name(), "w:p") == 0 && std::strcmp(mod_block.name(), "w:p") == 0) {
                    (void)diff_paragraph_formatting(mod_block, orig_block, result, tracked, fmt);
                } else if (std::strcmp(orig_block.name(), "w:tbl") == 0 &&
                           std::strcmp(mod_block.name(), "w:tbl") == 0) {
                    diff_equal_table_formatting(mod_block, orig_block, result, tracked, fmt);
                }
            }
            ++op_index;
            continue;
        }
        // A hunk of consecutive non-equal operations between two equal blocks
        std::vector<std::size_t> dels;
        std::vector<std::size_t> ins;
        std::size_t hunk_end = op_index;
        while (hunk_end < ops.size() && ops[hunk_end].kind != '=') {
            if (ops[hunk_end].kind == '-') dels.push_back(ops[hunk_end].orig_idx);
            else ins.push_back(ops[hunk_end].mod_idx);
            ++hunk_end;
        }
        std::size_t next_mod_idx = mod_blocks.size();
        if (hunk_end < ops.size()) next_mod_idx = ops[hunk_end].mod_idx;
        pugi::xml_node cursor_after = (next_mod_idx < res_blocks.size()) ? res_blocks[next_mod_idx] : sect;
        pugi::xml_node cursor_before_hunk = !ins.empty() && ins.front() < res_blocks.size()
            ? res_blocks[ins.front()]
            : cursor_after;

        const std::size_t paired = std::min(dels.size(), ins.size());
        for (std::size_t k = 0; k < paired; ++k) {
            pugi::xml_node orig_block = orig_blocks[dels[k]];
            pugi::xml_node mod_block = res_blocks[ins[k]];
            if (!orig_block || !mod_block) continue;
            const std::string_view oname = orig_block.name();
            const std::string_view mname = mod_block.name();
            bool handled = false;
            if (std::strcmp(oname.data(), "w:p") == 0 && std::strcmp(mname.data(), "w:p") == 0 &&
                paragraph_is_plain_text(orig_block) && paragraph_is_plain_text(mod_block) &&
                same_paragraph_layout(orig_block, orig_anchor, mod_block, mod_anchor)) {
                rebuild_paragraph_with_diff(mod_block, orig_block, result, tracked, fmt);
                if (!paragraph_has_inline_sect_pr(mod_block) && !paragraph_has_inline_sect_pr(orig_block) &&
                    fmt.ppr(mod_block.child("w:pPr")) != fmt.ppr(orig_block.child("w:pPr"))) {
                    attach_ppr_change(mod_block, orig_block, result, tracked);
                }
                handled = true;
            } else if (std::strcmp(oname.data(), "w:tbl") == 0 && std::strcmp(mname.data(), "w:tbl") == 0) {
                handled = diff_table_pair(mod_block, orig_block, result, tracked, mod_anchor, orig_anchor, fmt);
            }
            if (!handled) {
                // Structural/complex replacement: deleted copy + inserted modified block
                (void)insert_deleted_copy(orig_block, mod_block);
                if (std::strcmp(mname.data(), "w:p") == 0) {
                    mark_paragraph_inserted(mod_block, result, tracked);
                } else if (std::strcmp(mname.data(), "w:tbl") == 0) {
                    mark_table_inserted(mod_block, result, tracked);
                }
            }
        }
        for (std::size_t k = paired; k < ins.size(); ++k) {
            pugi::xml_node mod_block = res_blocks[ins[k]];
            if (!mod_block) continue;
            if (std::strcmp(mod_block.name(), "w:p") == 0) {
                mark_paragraph_inserted(mod_block, result, tracked);
            } else if (std::strcmp(mod_block.name(), "w:tbl") == 0) {
                mark_table_inserted(mod_block, result, tracked);
            }
        }
        for (std::size_t k = paired; k < dels.size(); ++k) {
            (void)insert_deleted_copy(orig_blocks[dels[k]], cursor_before_hunk);
        }
        op_index = hunk_end;
    }

    result.m_impl->invalidate_dom_caches();
    return result;
}

} // namespace ooxpress
