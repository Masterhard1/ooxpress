// Tracked changes (revisions): authoring (w:ins, w:del, w:rPrChange, w:pPrChange,
// paragraph-mark revisions), inspection (Paragraph::revisions / Document::revisions)
// and resolution (accept / reject by w:id and for the whole document).
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

[[nodiscard]] bool is_empty_text_style(const TextStyle& s) noexcept {
    return !s.bold && !s.italic && !s.underline && !s.strikethrough &&
           s.vert_align == VerticalAlign::Baseline && s.font_size_pt <= 0.0 &&
           s.color_hex.empty() && s.theme_color == ThemeColor::None &&
           s.theme_shade.empty() && s.theme_tint.empty() &&
           s.font_family.empty() && s.highlight_color.empty() &&
           s.background_hex.empty() && s.style_id.empty();
}

[[nodiscard]] std::string revision_date(std::string_view date) {
    return date.empty() ? current_iso8601_utc() : std::string(date);
}

void init_revision_element(pugi::xml_node node, int id, const TrackedChangeOptions& options) {
    ensure_attr(node, "w:id").set_value(id);
    const std::string_view author = options.author.empty() ? std::string_view("ooxpress")
                                                           : std::string_view(options.author);
    set_attr_utf8(node, "w:author", author);
    set_attr_utf8(node, "w:date", revision_date(options.date_iso8601));
}

[[nodiscard]] int next_revision_id_for(Document* doc) {
    return doc ? doc->next_revision_id() : 1;
}

[[nodiscard]] pugi::xml_node first_element_child(pugi::xml_node root) {
    for (pugi::xml_node c : root.children()) {
        if (c.type() == pugi::node_element) return c;
    }
    return {};
}

// ---- Tracked-change text replacement helpers ----

struct TrackedRunAtom {
    pugi::xml_node node{};
    std::string text{};
    bool is_text = false;
    std::size_t start = 0;
    std::size_t end = 0;
};

struct TrackedRunInfo {
    pugi::xml_node run{};
    std::vector<TrackedRunAtom> atoms;
    std::size_t start = 0;
    std::size_t end = 0;
    bool eligible = false;
};

void collect_visible_text(pugi::xml_node current, std::string& out, std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : current.children()) {
        const std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") {
            continue;
        }
        if (name == "w:t") {
            out += c.child_value();
        } else if (name == "w:br") {
            const std::string_view br_type = c.attribute("w:type").as_string();
            if (br_type.empty() || br_type == "textWrapping") out += '\n';
        } else if (name == "w:cr") {
            out += '\n';
        } else if (name == "w:tab") {
            out += '\t';
        } else if (name == "m:oMath" || name == "m:oMathPara") {
            collect_math_text(c, out);
        } else {
            collect_visible_text(c, out, depth + 1);
        }
    }
}

// Builds the virtual visible text of the paragraph and a map of its direct w:r runs.
// Runs containing only w:rPr and w:t/w:br(textWrapping)/w:cr/w:tab are eligible for tracked
// replacement; all other content is recorded as opaque spans and never modified.
void build_direct_run_map(pugi::xml_node p,
                          std::string& vtext,
                          std::vector<TrackedRunInfo>& runs,
                          std::vector<std::pair<std::size_t, std::size_t>>& opaque) {
    for (pugi::xml_node child : p.children()) {
        const std::string_view name = child.name();
        if (name == "w:pPr") continue;
        const std::size_t block_start = vtext.size();
        if (name == "w:r") {
            TrackedRunInfo info;
            info.run = child;
            info.start = block_start;
            bool eligible = true;
            for (pugi::xml_node c : child.children()) {
                const std::string_view cn = c.name();
                if (cn == "w:rPr") continue;
                if (cn == "w:t") {
                    TrackedRunAtom atom;
                    atom.node = c;
                    atom.text = c.child_value();
                    atom.is_text = true;
                    atom.start = vtext.size();
                    vtext += atom.text;
                    atom.end = vtext.size();
                    info.atoms.push_back(std::move(atom));
                } else if (cn == "w:br") {
                    const std::string_view bt = c.attribute("w:type").as_string();
                    if (bt.empty() || bt == "textWrapping") {
                        TrackedRunAtom atom;
                        atom.node = c;
                        atom.text = "\n";
                        atom.start = vtext.size();
                        vtext.push_back('\n');
                        atom.end = vtext.size();
                        info.atoms.push_back(std::move(atom));
                    } else {
                        eligible = false; // page/column break: keep the run untouched
                    }
                } else if (cn == "w:cr" || cn == "w:tab") {
                    TrackedRunAtom atom;
                    atom.node = c;
                    atom.text = (cn == "w:cr") ? "\n" : "\t";
                    atom.start = vtext.size();
                    vtext += atom.text;
                    atom.end = vtext.size();
                    info.atoms.push_back(std::move(atom));
                } else {
                    eligible = false;
                }
            }
            info.end = vtext.size();
            info.eligible = eligible;
            if (!eligible && info.end > info.start) {
                opaque.emplace_back(info.start, info.end);
            }
            runs.push_back(std::move(info));
        } else {
            std::string tmp;
            collect_visible_text(child, tmp);
            vtext += tmp;
            if (!tmp.empty()) opaque.emplace_back(block_start, vtext.size());
        }
    }
}

void append_text_element(pugi::xml_node run, const char* tag, std::string_view text) {
    if (text.empty()) return;
    pugi::xml_node el = run.append_child(tag);
    el.text().set(text.data(), text.size());
    if (needs_xml_space_preserve(text)) ensure_attr(el, "xml:space") = "preserve";
}

void copy_run_properties(pugi::xml_node dst_run, pugi::xml_node src_run) {
    if (pugi::xml_node rPr = src_run.child("w:rPr")) dst_run.append_copy(rPr);
}

// Applies one tracked replacement of the virtual range [ms, me) in a paragraph.
// Returns false when no eligible run intersects the range.
[[nodiscard]] bool apply_single_tracked_replacement(const std::vector<TrackedRunInfo>& runs,
                                                    std::size_t ms,
                                                    std::size_t me,
                                                    std::string_view replacement,
                                                    const TrackedChangeOptions& options,
                                                    const TextStyle& replacement_style,
                                                    Document* doc,
                                                    AnchorBlock* anchor_block,
                                                    const DocumentAnchor& anchor) {
    std::vector<const TrackedRunInfo*> affected;
    for (const auto& ri : runs) {
        if (!ri.eligible) continue;
        if (ri.end > ms && ri.start < me && ri.end > ri.start) affected.push_back(&ri);
    }
    if (affected.empty()) return false;
    const TrackedRunInfo* first = affected.front();
    const TrackedRunInfo* last = affected.back();
    pugi::xml_node parent = first->run.parent();
    if (!parent) return false;

    // Prefix: content of the first run before the match
    if (first->start < ms) {
        pugi::xml_node prefix = parent.insert_child_before("w:r", first->run);
        copy_run_properties(prefix, first->run);
        for (const auto& atom : first->atoms) {
            if (atom.start >= ms) break;
            if (atom.is_text) {
                const std::size_t take = std::min(atom.end, ms) - atom.start;
                if (take > 0) append_text_element(prefix, "w:t", std::string_view(atom.text).substr(0, take));
            } else if (atom.end <= ms) {
                prefix.append_copy(atom.node);
            }
        }
    }

    // Deleted content: one <w:del> containing a run per matched piece (formatting preserved)
    pugi::xml_node del = parent.insert_child_before("w:del", first->run);
    init_revision_element(del, next_revision_id_for(doc), options);
    for (const TrackedRunInfo* ri : affected) {
        const std::size_t os = std::max(ms, ri->start);
        const std::size_t oe = std::min(me, ri->end);
        pugi::xml_node del_run = del.append_child("w:r");
        copy_run_properties(del_run, ri->run);
        for (const auto& atom : ri->atoms) {
            if (atom.end <= os || atom.start >= oe) continue;
            if (atom.is_text) {
                const std::size_t s0 = std::max(os, atom.start) - atom.start;
                const std::size_t s1 = std::min(oe, atom.end) - atom.start;
                if (s1 > s0) {
                    append_text_element(del_run, "w:delText", std::string_view(atom.text).substr(s0, s1 - s0));
                }
            } else if (atom.start >= os && atom.end <= oe) {
                del_run.append_copy(atom.node);
            }
        }
    }

    // Replacement: a tracked insertion after the deletion
    if (!replacement.empty()) {
        pugi::xml_node ins = parent.insert_child_before("w:ins", first->run);
        init_revision_element(ins, next_revision_id_for(doc), options);
        pugi::xml_node ins_run = ins.append_child("w:r");
        TextRun wrapped(to_handle(ins_run), anchor);
        if (is_empty_text_style(replacement_style)) {
            copy_run_properties(ins_run, first->run);
            wrapped.set_text(replacement);
        } else {
            wrapped.set_text(replacement);
            wrapped.set_style(replacement_style);
        }
    }

    // Suffix: content of the last run after the match
    if (last->end > me) {
        pugi::xml_node suffix = parent.insert_child_before("w:r", first->run);
        copy_run_properties(suffix, last->run);
        for (const auto& atom : last->atoms) {
            if (atom.end <= me) continue;
            if (atom.is_text) {
                const std::size_t skip = (atom.start < me) ? (me - atom.start) : 0;
                if (skip < atom.text.size()) {
                    append_text_element(suffix, "w:t", std::string_view(atom.text).substr(skip));
                }
            } else if (atom.start >= me) {
                suffix.append_copy(atom.node);
            }
        }
    }

    // Remove the original matched runs (wrappers on them become invalid)
    for (const TrackedRunInfo* ri : affected) {
        if (ri->run.parent() == parent) {
            anchor_retire_subtree(anchor_block, ri->run);
            parent.remove_child(ri->run);
        }
    }
    return true;
}

// Converts all <w:t> descendants of a subtree into <w:delText> (deleted content)
void convert_t_to_del_text(pugi::xml_node root) {
    std::vector<pugi::xml_node> text_nodes;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:t") == 0) text_nodes.push_back(cur);
    });
    for (pugi::xml_node t : text_nodes) {
        pugi::xml_node parent = t.parent();
        if (!parent) continue;
        pugi::xml_node dt = parent.insert_child_before("w:delText", t);
        if (pugi::xml_attribute sp = t.attribute("xml:space")) {
            dt.append_attribute("xml:space") = sp.as_string();
        }
        dt.text().set(t.child_value());
        parent.remove_child(t);
    }
}

// Restores deleted content: every <w:delText> becomes <w:t> (keeps xml:space and text)
void restore_del_text(pugi::xml_node root) {
    std::vector<pugi::xml_node> del_text_nodes;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:delText") == 0) del_text_nodes.push_back(cur);
    });
    for (pugi::xml_node dt : del_text_nodes) {
        pugi::xml_node parent = dt.parent();
        if (!parent) continue;
        pugi::xml_node t = parent.insert_child_before("w:t", dt);
        if (pugi::xml_attribute sp = dt.attribute("xml:space")) {
            t.append_attribute("xml:space") = sp.as_string();
        }
        t.text().set(dt.child_value());
        parent.remove_child(dt);
    }
}

// ---- Revision inspection ----

void collect_revision_infos(pugi::xml_node current,
                            std::vector<RevisionInfo>& out,
                            std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return;
    for (pugi::xml_node c : current.children()) {
        const std::string_view name = c.name();
        if (name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") continue;

        bool is_revision = false;
        RevisionKind kind = RevisionKind::Insert;
        bool paragraph_mark = false;
        if (name == "w:ins" || name == "w:del" || name == "w:moveFrom" || name == "w:moveTo") {
            pugi::xml_node parent = c.parent();
            const std::string_view pname = parent ? parent.name() : std::string_view{};
            if (pname == "w:trPr" || pname == "w:tcPr") continue; // row/cell changes are not handled
            const std::string_view gname =
                (parent && parent.parent()) ? parent.parent().name() : std::string_view{};
            paragraph_mark = (pname == "w:rPr" && gname == "w:pPr");
            is_revision = true;
            if (name == "w:ins") kind = RevisionKind::Insert;
            else if (name == "w:del") kind = RevisionKind::Delete;
            else if (name == "w:moveFrom") kind = RevisionKind::MoveFrom;
            else kind = RevisionKind::MoveTo;
        } else if (name == "w:rPrChange") {
            is_revision = true;
            kind = RevisionKind::RunFormatChange;
        } else if (name == "w:pPrChange") {
            is_revision = true;
            kind = RevisionKind::ParagraphFormatChange;
        }

        if (is_revision) {
            RevisionInfo info;
            if (pugi::xml_attribute id_attr = c.attribute("w:id")) info.id = id_attr.as_int(0);
            info.kind = kind;
            info.author = c.attribute("w:author").as_string();
            info.date_iso8601 = c.attribute("w:date").as_string();
            info.paragraph_mark = paragraph_mark;
            if (!paragraph_mark && kind != RevisionKind::RunFormatChange &&
                kind != RevisionKind::ParagraphFormatChange) {
                std::string text;
                for_each_descendant(c, [&](pugi::xml_node d) {
                    const std::string_view dn = d.name();
                    if (dn == "w:t" || dn == "w:delText") text += d.child_value();
                });
                info.text = std::move(text);
            }
            out.push_back(std::move(info));
            continue; // revision elements are not expected to contain nested tracked changes
        }
        collect_revision_infos(c, out, depth + 1);
    }
}

[[nodiscard]] pugi::xml_node find_revision_node(pugi::xml_node current, int id, std::size_t depth = 0) {
    if (!current || depth >= kMaxDomDepth) return {};
    for (pugi::xml_node c : current.children()) {
        const std::string_view name = c.name();
        if (name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") continue;
        if (name == "w:ins" || name == "w:del" || name == "w:moveFrom" || name == "w:moveTo") {
            pugi::xml_node parent = c.parent();
            const std::string_view pname = parent ? parent.name() : std::string_view{};
            if (pname == "w:trPr" || pname == "w:tcPr") continue;
            if (pugi::xml_attribute id_attr = c.attribute("w:id"); id_attr && id_attr.as_int(0) == id) {
                return c;
            }
            continue;
        }
        if (name == "w:rPrChange" || name == "w:pPrChange") {
            if (pugi::xml_attribute id_attr = c.attribute("w:id"); id_attr && id_attr.as_int(0) == id) {
                return c;
            }
            continue;
        }
        if (pugi::xml_node found = find_revision_node(c, id, depth + 1)) return found;
    }
    return {};
}

// Merges the content of paragraph p (all children except w:pPr) into the following w:p
// and removes p. Used when a paragraph mark revision is accepted/rejected.
void merge_paragraph_with_next(pugi::xml_node p, AnchorBlock* anchor_block) {
    pugi::xml_node next = p.next_sibling();
    while (next && (next.type() != pugi::node_element || std::strcmp(next.name(), "w:p") != 0)) {
        next = next.next_sibling();
    }
    if (!next) return;
    pugi::xml_node next_pPr = next.child("w:pPr");
    pugi::xml_node insert_before = next_pPr ? next_pPr.next_sibling() : next.first_child();
    std::vector<pugi::xml_node> content;
    for (pugi::xml_node c = p.first_child(); c; c = c.next_sibling()) {
        if (std::strcmp(c.name(), "w:pPr") != 0) content.push_back(c);
    }
    for (pugi::xml_node c : content) {
        if (insert_before) {
            next.insert_move_before(c, insert_before);
        } else {
            next.append_move(c);
        }
    }
    pugi::xml_node parent = p.parent();
    anchor_retire_subtree(anchor_block, p);
    if (parent) parent.remove_child(p);
}

// Accepts or rejects one revision element by w:id semantics
[[nodiscard]] bool apply_revision(pugi::xml_node el, bool accept, AnchorBlock* block) {
    if (!el) return false;
    pugi::xml_node parent = el.parent();
    if (!parent) return false;
    const std::string_view name = el.name();

    if (name == "w:ins" || name == "w:del" || name == "w:moveFrom" || name == "w:moveTo") {
        const std::string_view pname = parent.name();
        const std::string_view gname = parent.parent() ? parent.parent().name() : std::string_view{};
        const bool is_paragraph_mark = (pname == "w:rPr" && gname == "w:pPr");
        const bool insert_like = (name == "w:ins" || name == "w:moveTo");
        if (is_paragraph_mark) {
            anchor_retire_subtree(block, el);
            parent.remove_child(el);
            // Accepting a deleted paragraph mark or rejecting an inserted mark joins the
            // paragraph with the following one (the mark between them disappears)
            const bool merge_needed = (accept && name == "w:del") || (!accept && name == "w:ins");
            if (merge_needed) {
                pugi::xml_node p = parent.parent(); // w:pPr
                if (p && std::string_view(p.name()) == "w:pPr") {
                    pugi::xml_node para = p.parent();
                    if (para && std::string_view(para.name()) == "w:p") {
                        merge_paragraph_with_next(para, block);
                    }
                }
            }
            return true;
        }
        const bool keep_content = accept ? insert_like : !insert_like;
        if (keep_content) {
            if (!accept && (name == "w:del" || name == "w:moveFrom")) {
                restore_del_text(el);
            }
            for (pugi::xml_node grand = el.first_child(); grand;) {
                pugi::xml_node next = grand.next_sibling();
                parent.insert_move_before(grand, el);
                grand = next;
            }
            anchor_retire_subtree(block, el);
            parent.remove_child(el);
        } else {
            anchor_retire_subtree(block, el);
            parent.remove_child(el);
        }
        return true;
    }

    if (name == "w:rPrChange") {
        if (std::string_view(parent.name()) != "w:rPr") return false;
        if (accept) {
            parent.remove_child(el);
            if (!parent.first_child() && parent.parent() && std::string_view(parent.parent().name()) == "w:r") {
                pugi::xml_node run = parent.parent();
                run.remove_child(parent);
            }
            return true;
        }
        pugi::xml_document snap;
        pugi::xml_node snap_root = snap.append_child("w:rPr");
        if (pugi::xml_node old = el.child("w:rPr")) {
            for (pugi::xml_node c : old.children()) snap_root.append_copy(c);
        }
        while (pugi::xml_node c = parent.first_child()) parent.remove_child(c);
        for (pugi::xml_node c : snap_root.children()) parent.append_copy(c);
        sort_rPr(parent);
        return true;
    }

    if (name == "w:pPrChange") {
        if (std::string_view(parent.name()) != "w:pPr") return false;
        if (accept) {
            parent.remove_child(el);
            return true;
        }
        pugi::xml_document snap;
        pugi::xml_node snap_root = snap.append_child("w:pPr");
        if (pugi::xml_node old = el.child("w:pPr")) {
            for (pugi::xml_node c : old.children()) snap_root.append_copy(c);
        }
        std::vector<pugi::xml_node> to_remove;
        for (pugi::xml_node c : parent.children()) {
            const std::string_view n = c.name();
            if (n == "w:rPr" || n == "w:sectPr") continue;
            to_remove.push_back(c);
        }
        for (pugi::xml_node c : to_remove) parent.remove_child(c);
        for (pugi::xml_node c : snap_root.children()) parent.append_copy(c);
        sort_pPr(parent);
        return true;
    }
    return false;
}

} // namespace

// ============================================================================
// Public API: ID generator
// ============================================================================

int Document::next_revision_id() noexcept {
    if (!m_impl) return -1;
    if (m_impl->m_next_revision_id < std::numeric_limits<int>::max()) {
        return m_impl->m_next_revision_id++;
    }
    try {
        std::unordered_set<int> used;
        for (const char* element : {"w:ins", "w:del", "w:moveFrom", "w:moveTo", "w:rPrChange", "w:pPrChange"}) {
            m_impl->collect_used_int_ids(element, "w:id", used);
        }
        constexpr int kMaxInt = std::numeric_limits<int>::max();
        const int start = std::clamp(m_impl->m_sat_revision_hint, 1, kMaxInt - 1);
        for (int cand = start; cand < kMaxInt; ++cand) {
            if (!used.contains(cand)) {
                m_impl->m_sat_revision_hint = cand + 1;
                return cand;
            }
        }
        for (int cand = 1; cand < start; ++cand) {
            if (!used.contains(cand)) {
                m_impl->m_sat_revision_hint = cand + 1;
                return cand;
            }
        }
    } catch (...) {
        // fall through
    }
    return 1;
}

// ============================================================================
// Public API: TextRun::set_style_tracked
// ============================================================================

void TextRun::set_style_tracked(const TextStyle& style, const TrackedChangeOptions& options) {
    if (!is_valid()) return;
    Document* doc = document();
    const int id = next_revision_id_for(doc);
    pugi::xml_node node = to_node(m_handle);
    pugi::xml_node rPr = node.child("w:rPr");

    pugi::xml_document old_doc;
    pugi::xml_node old_rPr = old_doc.append_child("w:rPr");
    if (rPr) {
        for (pugi::xml_node c : rPr.children()) {
            if (std::strcmp(c.name(), "w:rPrChange") != 0) old_rPr.append_copy(c);
        }
        if (pugi::xml_node old_change = rPr.child("w:rPrChange")) rPr.remove_child(old_change);
    }

    set_style(style);
    rPr = node.child("w:rPr");
    if (!rPr) rPr = node.prepend_child("w:rPr");
    pugi::xml_node change = rPr.append_child("w:rPrChange");
    init_revision_element(change, id, options);
    pugi::xml_node inner = change.append_child("w:rPr");
    for (pugi::xml_node c : old_rPr.children()) inner.append_copy(c);
    sort_rPr(rPr);
}

// ============================================================================
// Public API: Paragraph tracked authoring
// ============================================================================

TextRun Paragraph::add_tracked_insertion(std::string_view text,
                                         const TextStyle& style,
                                         const TrackedChangeOptions& options) {
    if (!is_valid()) return TextRun{};
    if (report_embedded_nul(text, m_doc_anchor)) return TextRun{};
    pugi::xml_node p = to_node(m_handle);
    pugi::xml_node ins = p.append_child("w:ins");
    init_revision_element(ins, next_revision_id_for(document()), options);
    pugi::xml_node r = ins.append_child("w:r");
    TextRun run(to_handle(r), m_doc_anchor);
    run.set_text(text);
    if (!is_empty_text_style(style)) run.set_style(style);
    return run;
}

TextRun Paragraph::add_tracked_deletion(std::string_view text,
                                        const TextStyle& style,
                                        const TrackedChangeOptions& options) {
    if (!is_valid()) return TextRun{};
    if (report_embedded_nul(text, m_doc_anchor)) return TextRun{};
    pugi::xml_node p = to_node(m_handle);
    pugi::xml_node del = p.append_child("w:del");
    init_revision_element(del, next_revision_id_for(document()), options);
    pugi::xml_node r = del.append_child("w:r");
    TextRun run(to_handle(r), m_doc_anchor);
    run.set_text(text);
    if (!is_empty_text_style(style)) run.set_style(style);
    convert_t_to_del_text(r);
    return run;
}

std::size_t Paragraph::replace_text_tracked(std::string_view text,
                                            std::string_view replacement,
                                            const TrackedChangeOptions& options,
                                            const TextStyle& replacement_style) {
    if (!is_valid() || text.empty()) return 0;
    if (report_embedded_nul(replacement, m_doc_anchor)) return 0;
    Document* doc = document();
    AnchorBlock* const anchor_block = m_doc_anchor.raw_block();
    std::size_t count = 0;
    std::size_t search_from = 0;
    for (;;) {
        pugi::xml_node p = to_node(m_handle);
        std::string vtext;
        std::vector<TrackedRunInfo> runs;
        std::vector<std::pair<std::size_t, std::size_t>> opaque;
        build_direct_run_map(p, vtext, runs, opaque);

        bool found = false;
        std::size_t ms = 0;
        std::size_t me = 0;
        for (std::size_t pos = search_from; pos <= vtext.size();) {
            const std::size_t hit = vtext.find(text, pos);
            if (hit == std::string::npos) break;
            const std::size_t hend = hit + text.size();
            bool blocked = false;
            for (const auto& [os, oe] : opaque) {
                if (os < hend && oe > hit) {
                    blocked = true;
                    break;
                }
            }
            if (!blocked) {
                found = true;
                ms = hit;
                me = hend;
                break;
            }
            pos = hit + 1;
        }
        if (!found) break;

        if (!apply_single_tracked_replacement(runs, ms, me, replacement, options,
                                              replacement_style, doc, anchor_block, m_doc_anchor)) {
            break;
        }
        ++count;
        search_from = replacement.empty() ? ms : ms + replacement.size();
    }
    return count;
}

std::size_t Paragraph::delete_text_tracked(std::string_view text, const TrackedChangeOptions& options) {
    return replace_text_tracked(text, "", options, {});
}

void Paragraph::set_alignment_tracked(Alignment align, const TrackedChangeOptions& options) {
    if (!is_valid()) return;
    Document* doc = document();
    const int id = next_revision_id_for(doc);
    pugi::xml_node p = to_node(m_handle);
    pugi::xml_node pPr = ensure_pPr(p);

    pugi::xml_document old_doc;
    pugi::xml_node old_pPr = old_doc.append_child("w:pPr");
    for (pugi::xml_node c : pPr.children()) {
        const std::string_view n = c.name();
        if (n == "w:pPrChange" || n == "w:rPr" || n == "w:sectPr") continue;
        old_pPr.append_copy(c);
    }
    if (pugi::xml_node old_change = pPr.child("w:pPrChange")) pPr.remove_child(old_change);

    set_alignment(align);

    pPr = ensure_pPr(p);
    pugi::xml_node change = pPr.append_child("w:pPrChange");
    init_revision_element(change, id, options);
    pugi::xml_node inner = change.append_child("w:pPr");
    for (pugi::xml_node c : old_pPr.children()) inner.append_copy(c);
    sort_pPr(pPr);
}

void Paragraph::set_spacing_tracked(double before_pt,
                                    double after_pt,
                                    double line_multiplier,
                                    const TrackedChangeOptions& options) {
    if (!is_valid()) return;
    Document* doc = document();
    const int id = next_revision_id_for(doc);
    pugi::xml_node p = to_node(m_handle);
    pugi::xml_node pPr = ensure_pPr(p);

    pugi::xml_document old_doc;
    pugi::xml_node old_pPr = old_doc.append_child("w:pPr");
    for (pugi::xml_node c : pPr.children()) {
        const std::string_view n = c.name();
        if (n == "w:pPrChange" || n == "w:rPr" || n == "w:sectPr") continue;
        old_pPr.append_copy(c);
    }
    if (pugi::xml_node old_change = pPr.child("w:pPrChange")) pPr.remove_child(old_change);

    set_spacing(before_pt, after_pt, line_multiplier);

    pPr = ensure_pPr(p);
    pugi::xml_node change = pPr.append_child("w:pPrChange");
    init_revision_element(change, id, options);
    pugi::xml_node inner = change.append_child("w:pPr");
    for (pugi::xml_node c : old_pPr.children()) inner.append_copy(c);
    sort_pPr(pPr);
}

bool Paragraph::delete_paragraph_tracked(const TrackedChangeOptions& options) {
    if (!is_valid()) return false;
    Document* doc = document();
    AnchorBlock* const block = m_doc_anchor.raw_block();
    pugi::xml_node p = to_node(m_handle);
    pugi::xml_node pPr = ensure_pPr(p);
    if (pugi::xml_node existing_rPr = pPr.child("w:rPr")) {
        if (existing_rPr.child("w:del")) return false;
    }

    // Wrap content runs in <w:del>; inline containers keep their structure (w:del is placed
    // inside w:hyperlink / w:sdtContent where the schema allows it)
    auto wrap_container = [&](auto&& self, pugi::xml_node container, std::size_t depth) -> void {
        if (!container || depth >= kMaxDomDepth) return;
        for (pugi::xml_node child = container.first_child(); child;) {
            pugi::xml_node next = child.next_sibling();
            const std::string_view n = child.name();
            if (n == "w:r") {
                pugi::xml_node del = container.insert_child_before("w:del", child);
                init_revision_element(del, next_revision_id_for(doc), options);
                pugi::xml_node copied = del.append_copy(child);
                convert_t_to_del_text(copied);
                anchor_retire_subtree(block, child);
                container.remove_child(child);
            } else if (n == "w:hyperlink" || n == "w:smartTag" || n == "w:fldSimple" ||
                       n == "w:ins" || n == "w:moveTo") {
                self(self, child, depth + 1);
            } else if (n == "w:sdt") {
                if (pugi::xml_node content = child.child("w:sdtContent")) self(self, content, depth + 1);
            } else if (n == "w:sdtContent") {
                self(self, child, depth + 1);
            }
            child = next;
        }
    };
    wrap_container(wrap_container, p, 0);

    // Delete the paragraph mark: <w:pPr><w:rPr><w:del w:id w:author w:date/></w:rPr></w:pPr>
    pPr = ensure_pPr(p);
    pugi::xml_node rPr = ensure_child(pPr, "w:rPr");
    pugi::xml_node mark = rPr.prepend_child("w:del");
    init_revision_element(mark, next_revision_id_for(doc), options);
    sort_rPr(rPr);
    sort_pPr(pPr);
    return true;
}

std::vector<RevisionInfo> Paragraph::revisions() const {
    std::vector<RevisionInfo> res;
    if (!is_valid()) return res;
    collect_revision_infos(to_node(m_handle), res);
    return res;
}

// ============================================================================
// Public API: Document inspection and resolution
// ============================================================================

std::vector<RevisionInfo> Document::revisions() const {
    std::vector<RevisionInfo> res;
    if (!m_impl) return res;
    auto collect_roots = [&]() {
        std::vector<pugi::xml_node> roots;
        if (m_impl->m_body) roots.push_back(m_impl->m_body);
        StringSet seen_parts;
        for (const auto& hf : m_impl->m_header_footers) {
            if (!hf.xml_doc) continue;
            if (!seen_parts.insert(hf.archive_path).second) continue;
            pugi::xml_node root = find_child_by_local_name(*hf.xml_doc, "hdr");
            if (!root) root = find_child_by_local_name(*hf.xml_doc, "ftr");
            if (!root) root = first_element_child(*hf.xml_doc);
            if (root) roots.push_back(root);
        }
        if (m_impl->m_has_footnotes_doc) {
            if (pugi::xml_node r = find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes")) roots.push_back(r);
        }
        if (m_impl->m_has_endnotes_doc) {
            if (pugi::xml_node r = find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes")) roots.push_back(r);
        }
        if (m_impl->m_has_comments_doc) {
            if (pugi::xml_node r = find_child_by_local_name(m_impl->m_comments_doc, "comments")) roots.push_back(r);
        }
        return roots;
    };
    for (pugi::xml_node root : collect_roots()) {
        collect_revision_infos(root, res);
    }
    return res;
}

bool Document::accept_revision(int id) {
    if (!m_impl) return false;
    const std::vector<pugi::xml_node> roots = [&]() {
        std::vector<pugi::xml_node> r;
        if (m_impl->m_body) r.push_back(m_impl->m_body);
        StringSet seen_parts;
        for (const auto& hf : m_impl->m_header_footers) {
            if (!hf.xml_doc) continue;
            if (!seen_parts.insert(hf.archive_path).second) continue;
            pugi::xml_node root = find_child_by_local_name(*hf.xml_doc, "hdr");
            if (!root) root = find_child_by_local_name(*hf.xml_doc, "ftr");
            if (!root) root = first_element_child(*hf.xml_doc);
            if (root) r.push_back(root);
        }
        if (m_impl->m_has_footnotes_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes")) r.push_back(x);
        }
        if (m_impl->m_has_endnotes_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes")) r.push_back(x);
        }
        if (m_impl->m_has_comments_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_comments_doc, "comments")) r.push_back(x);
        }
        return r;
    }();
    AnchorBlock* const block = m_impl->m_active_anchor.raw_block();
    for (pugi::xml_node root : roots) {
        if (pugi::xml_node node = find_revision_node(root, id)) {
            const bool ok = apply_revision(node, true, block);
            if (ok) m_impl->invalidate_dom_caches();
            return ok;
        }
    }
    return false;
}

bool Document::reject_revision(int id) {
    if (!m_impl) return false;
    const std::vector<pugi::xml_node> roots = [&]() {
        std::vector<pugi::xml_node> r;
        if (m_impl->m_body) r.push_back(m_impl->m_body);
        StringSet seen_parts;
        for (const auto& hf : m_impl->m_header_footers) {
            if (!hf.xml_doc) continue;
            if (!seen_parts.insert(hf.archive_path).second) continue;
            pugi::xml_node root = find_child_by_local_name(*hf.xml_doc, "hdr");
            if (!root) root = find_child_by_local_name(*hf.xml_doc, "ftr");
            if (!root) root = first_element_child(*hf.xml_doc);
            if (root) r.push_back(root);
        }
        if (m_impl->m_has_footnotes_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes")) r.push_back(x);
        }
        if (m_impl->m_has_endnotes_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes")) r.push_back(x);
        }
        if (m_impl->m_has_comments_doc) {
            if (pugi::xml_node x = find_child_by_local_name(m_impl->m_comments_doc, "comments")) r.push_back(x);
        }
        return r;
    }();
    AnchorBlock* const block = m_impl->m_active_anchor.raw_block();
    for (pugi::xml_node root : roots) {
        if (pugi::xml_node node = find_revision_node(root, id)) {
            const bool ok = apply_revision(node, false, block);
            if (ok) m_impl->invalidate_dom_caches();
            return ok;
        }
    }
    return false;
}

void Document::accept_all_revisions() {
    if (!m_impl) return;
    for (int pass = 0; pass < 256; ++pass) {
        const std::vector<RevisionInfo> all = revisions();
        if (all.empty()) break;
        bool progressed = false;
        for (const auto& rev : all) {
            if (accept_revision(rev.id)) progressed = true;
        }
        if (!progressed) break;
    }
    m_impl->invalidate_dom_caches();
}

void Document::reject_all_revisions() {
    if (!m_impl) return;
    for (int pass = 0; pass < 256; ++pass) {
        const std::vector<RevisionInfo> all = revisions();
        if (all.empty()) break;
        bool progressed = false;
        for (const auto& rev : all) {
            if (reject_revision(rev.id)) progressed = true;
        }
        if (!progressed) break;
    }
    m_impl->invalidate_dom_caches();
}

} // namespace ooxpress
