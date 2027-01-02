// Footnotes, endnotes, comments, and revision acceptance.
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

// Removes/moves revision and comment markup in a subtree. Every removed subtree is retired
// (tombstoned) BEFORE remove_child so wrappers on its nodes become invalid (H-1)
void sanitize_revisions_and_comments_in_node(pugi::xml_node parent,
                                             AnchorBlock* anchor_block,
                                             std::size_t depth = 0) noexcept {
    if (!parent || depth >= kMaxDomDepth) return;

    for (pugi::xml_node child = parent.first_child(); child;) {
        pugi::xml_node next = child.next_sibling();
        std::string_view name = child.name();

        if (name == "w:del" || name == "w:moveFrom" ||
            name == "w:moveFromRangeStart" || name == "w:moveFromRangeEnd" ||
            name == "w:moveToRangeStart" || name == "w:moveToRangeEnd" ||
            name == "w:commentRangeStart" || name == "w:commentRangeEnd" ||
            name == "w:commentReference" || name == "w:proofErr" ||
            name.ends_with("Change")) {
            anchor_retire_subtree(anchor_block, child);
            parent.remove_child(child);
            child = next;
            continue;
        }

        if (name == "w:ins" || name == "w:moveTo") {
            sanitize_revisions_and_comments_in_node(child, anchor_block, depth + 1);
            // Children are MOVED out of the wrapper and survive (their wrappers must stay valid);
            // only the emptied wrapper node itself is retired and removed
            for (pugi::xml_node grand = child.first_child(); grand;) {
                pugi::xml_node gnext = grand.next_sibling();
                parent.insert_move_before(grand, child);
                grand = gnext;
            }
            anchor_retire_subtree(anchor_block, child);
            parent.remove_child(child);
            child = next;
            continue;
        }

        sanitize_revisions_and_comments_in_node(child, anchor_block, depth + 1);

        if (name == "w:r") {
            bool has_content = false;
            for (pugi::xml_node rc : child.children()) {
                if (std::strcmp(rc.name(), "w:rPr") != 0) {
                    has_content = true;
                    break;
                }
            }
            if (!has_content) {
                anchor_retire_subtree(anchor_block, child);
                parent.remove_child(child);
            }
        }

        child = next;
    }
}

// ---- Threaded comments helpers (word/commentsExtended.xml, w15:commentsEx) ----

[[nodiscard]] pugi::xml_node find_element_doc_root(const pugi::xml_document& doc) {
    for (pugi::xml_node n = doc.first_child(); n; n = n.next_sibling()) {
        if (n.type() == pugi::node_element) return n;
    }
    return pugi::xml_node{};
}

[[nodiscard]] std::string local_attr_value(pugi::xml_node node, std::string_view local) {
    if (!node) return {};
    for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
        if (local_name(a.name()) == local) return a.as_string();
    }
    return {};
}

[[nodiscard]] bool attr_truthy(pugi::xml_attribute attr) {
    if (!attr) return false;
    const std::string_view v = attr.as_string();
    return v == "1" || ascii_iequals(v, "true") || ascii_iequals(v, "on");
}

template <typename ImplT>
[[nodiscard]] std::string generate_unique_para_id(ImplT& impl) {
    if (!impl.m_used_para_ids_ready) {
        auto scan = [&](pugi::xml_node root) {
            if (!root) return;
            for_each_descendant(root, [&](pugi::xml_node cur) {
                for (pugi::xml_attribute a = cur.first_attribute(); a; a = a.next_attribute()) {
                    if (local_name(a.name()) == "paraId") {
                        const std::string_view value = a.as_string();
                        if (!value.empty()) impl.m_used_para_ids.insert(ascii_lower_key(value));
                        break;
                    }
                }
            });
        };
        scan(find_element_doc_root(impl.m_comments_doc));
        scan(find_element_doc_root(impl.m_comments_extended_doc));
        impl.m_used_para_ids_ready = true;
    }
    for (int attempt = 0; attempt < 100000; ++attempt) {
        const std::uint32_t value = impl.m_next_para_id++;
        if (value == 0 || value == 0x7FFFFFFFU) continue;
        const std::string hex = std::format("{:08X}", value);
        if (impl.m_used_para_ids.insert(ascii_lower_key(hex)).second) return hex;
    }
    // Last resort: deterministic scan of the remaining upper range for a free value
    for (std::uint32_t value = 0x2B000000U; value != 0; ++value) {
        if (value == 0x7FFFFFFFU) continue;
        const std::string hex = std::format("{:08X}", value);
        if (impl.m_used_para_ids.insert(ascii_lower_key(hex)).second) {
            impl.m_next_para_id = value + 1;
            return hex;
        }
    }
    return "2AFFFFFF";
}

[[nodiscard]] std::string comment_last_para_id(pugi::xml_node comment) {
    if (!comment) return {};
    pugi::xml_node last_p;
    for (pugi::xml_node p : comment.children("w:p")) last_p = p;
    if (!last_p) return {};
    return local_attr_value(last_p, "paraId");
}

// Fallback for foreign comments that carry paraId only on an earlier paragraph
[[nodiscard]] std::string comment_any_para_id(pugi::xml_node comment) {
    std::string pid = comment_last_para_id(comment);
    if (!pid.empty()) return pid;
    for (pugi::xml_node p : comment.children("w:p")) {
        pid = local_attr_value(p, "paraId");
        if (!pid.empty()) break;
    }
    return pid;
}

template <typename ImplT>
[[nodiscard]] std::string ensure_comment_para_id(ImplT& impl, pugi::xml_node comment) {
    if (!comment) return {};
    pugi::xml_node last_p;
    for (pugi::xml_node p : comment.children("w:p")) last_p = p;
    if (!last_p) last_p = comment.append_child("w:p");
    for (pugi::xml_attribute a = last_p.first_attribute(); a; a = a.next_attribute()) {
        if (local_name(a.name()) == "paraId") {
            const std::string value = a.as_string();
            if (!value.empty()) return value;
        }
    }
    if (pugi::xml_node root = find_element_doc_root(impl.m_comments_doc)) {
        if (!root.attribute("xmlns:w14")) {
            root.append_attribute("xmlns:w14") = "http://schemas.microsoft.com/office/word/2010/wordml";
        }
    }
    const std::string hex = generate_unique_para_id(impl);
    last_p.append_attribute("w14:paraId") = hex.c_str();
    if (impl.m_comment_cache.ready) {
        const int id = comment.attribute("w:id").as_int(-1);
        if (id >= 0) impl.m_comment_cache.para_to_comment.emplace(hex, id);
    }
    return hex;
}

template <typename ImplT>
[[nodiscard]] pugi::xml_node find_comment_ex(ImplT& impl, std::string_view para_id) {
    if (!impl.m_has_comments_extended_doc || para_id.empty()) return {};
    impl.ensure_comment_cache();
    const auto it = impl.m_comment_cache.ex_by_para.find(std::string(para_id));
    return it == impl.m_comment_cache.ex_by_para.end() ? pugi::xml_node{} : it->second;
}

template <typename ImplT>
[[nodiscard]] pugi::xml_node ensure_comment_ex(ImplT& impl, pugi::xml_node comment, std::string& out_para_id) {
    impl.ensure_comments_extended_initialized();
    out_para_id = ensure_comment_para_id(impl, comment);
    if (pugi::xml_node existing = find_comment_ex(impl, out_para_id)) return existing;
    pugi::xml_node root = find_element_doc_root(impl.m_comments_extended_doc);
    if (!root) return {};
    pugi::xml_node ex = root.append_child("w15:commentEx");
    ex.append_attribute("w15:paraId") = out_para_id.c_str();
    ex.append_attribute("w15:done") = "0";
    if (impl.m_comment_cache.ready) {
        impl.m_comment_cache.ex_by_para[out_para_id] = ex;
        impl.m_comment_cache.done_of[out_para_id] = false;
    }
    return ex;
}

template <typename ImplT>
[[nodiscard]] pugi::xml_node find_comment_node(ImplT& impl, int id) {
    if (!impl.m_has_comments_doc) return {};
    impl.ensure_comment_cache();
    const auto it = impl.m_comment_cache.comment_by_id.find(id);
    return it == impl.m_comment_cache.comment_by_id.end() ? pugi::xml_node{} : it->second;
}

template <typename CacheT>
[[nodiscard]] std::string thread_root_para(const CacheT& cache, std::string para) {
    for (int guard = 0; guard < 64 && !para.empty(); ++guard) {
        auto it = cache.parent_of.find(para);
        if (it == cache.parent_of.end() || it->second.empty() || it->second == para) break;
        para = it->second;
    }
    return para;
}

template <typename ImplT>
[[nodiscard]] pugi::xml_node find_reference_paragraph(ImplT& impl, int comment_id) {
    impl.ensure_comment_cache();
    const auto it = impl.m_comment_cache.ref_paragraph_by_comment.find(comment_id);
    return it == impl.m_comment_cache.ref_paragraph_by_comment.end() ? pugi::xml_node{} : it->second;
}

} // namespace

// Builds the comments threading index once: comment nodes by id, paraId -> comment id,
// commentsExtended entries (paraId -> node, parent of, done), and the anchor paragraph of
// every comment reference across the body, headers/footers, footnotes and endnotes.
void Document::Impl::ensure_comment_cache() const {
    if (m_comment_cache.ready) return;
    m_comment_cache = CommentCache{};
    if (m_has_comments_doc) {
        if (pugi::xml_node croot = find_element_doc_root(m_comments_doc)) {
            for (pugi::xml_node cm : croot.children("w:comment")) {
                const int id = cm.attribute("w:id").as_int(-1);
                if (id < 0) continue;
                m_comment_cache.comment_by_id.emplace(id, cm);
                const std::string pid = comment_any_para_id(cm);
                if (!pid.empty()) m_comment_cache.para_to_comment.emplace(pid, id);
            }
        }
    }
    if (m_has_comments_extended_doc) {
        if (pugi::xml_node eroot = find_element_doc_root(m_comments_extended_doc)) {
            for (pugi::xml_node child : eroot.children()) {
                if (local_name(child.name()) != "commentEx") continue;
                const std::string para = local_attr_value(child, "paraId");
                if (para.empty()) continue;
                m_comment_cache.ex_by_para.emplace(para, child);
                const std::string parent = local_attr_value(child, "paraIdParent");
                if (!parent.empty()) m_comment_cache.parent_of[para] = parent;
                bool done = false;
                for (pugi::xml_attribute a = child.first_attribute(); a; a = a.next_attribute()) {
                    if (local_name(a.name()) == "done") {
                        done = attr_truthy(a);
                        break;
                    }
                }
                m_comment_cache.done_of[para] = done;
            }
        }
    }
    auto scan_refs = [&](pugi::xml_node root) {
        if (!root) return;
        for_each_descendant(root, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:commentReference") != 0) return;
            const int id = cur.attribute("w:id").as_int(-1);
            if (id < 0 || m_comment_cache.ref_paragraph_by_comment.contains(id)) return;
            pugi::xml_node p = cur.parent();
            while (p && std::strcmp(p.name(), "w:p") != 0) p = p.parent();
            if (p) m_comment_cache.ref_paragraph_by_comment.emplace(id, p);
        });
    };
    scan_refs(m_body);
    for (const auto& hf : m_header_footers) {
        if (hf.xml_doc) scan_refs(find_element_doc_root(*hf.xml_doc));
    }
    if (m_has_footnotes_doc) scan_refs(find_element_doc_root(m_footnotes_doc));
    if (m_has_endnotes_doc) scan_refs(find_element_doc_root(m_endnotes_doc));
    m_comment_cache.ready = true;
}

void Document::Impl::ensure_footnotes_initialized() {
    if (m_has_footnotes_doc && m_footnotes_doc.child("w:footnotes")) return;
    m_footnotes_doc.reset();
    pugi::xml_node decl = m_footnotes_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_footnotes_doc.append_child("w:footnotes");
    ensure_part_root_namespaces(root);

    pugi::xml_node sep = root.append_child("w:footnote");
    sep.append_attribute("w:type") = "separator";
    sep.append_attribute("w:id") = "-1";
    sep.append_child("w:p").append_child("w:r").append_child("w:separator");

    pugi::xml_node csep = root.append_child("w:footnote");
    csep.append_attribute("w:type") = "continuationSeparator";
    csep.append_attribute("w:id") = "0";
    csep.append_child("w:p").append_child("w:r").append_child("w:continuationSeparator");

    m_has_footnotes_doc = true;
}

void Document::Impl::ensure_endnotes_initialized() {
    if (m_has_endnotes_doc && m_endnotes_doc.child("w:endnotes")) return;
    m_endnotes_doc.reset();
    pugi::xml_node decl = m_endnotes_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_endnotes_doc.append_child("w:endnotes");
    ensure_part_root_namespaces(root);

    pugi::xml_node sep = root.append_child("w:endnote");
    sep.append_attribute("w:type") = "separator";
    sep.append_attribute("w:id") = "-1";
    sep.append_child("w:p").append_child("w:r").append_child("w:separator");

    pugi::xml_node csep = root.append_child("w:endnote");
    csep.append_attribute("w:type") = "continuationSeparator";
    csep.append_attribute("w:id") = "0";
    csep.append_child("w:p").append_child("w:r").append_child("w:continuationSeparator");

    m_has_endnotes_doc = true;
}

void Document::Impl::ensure_comments_initialized() {
    if (m_has_comments_doc && m_comments_doc.child("w:comments")) return;
    m_comments_doc.reset();
    pugi::xml_node decl = m_comments_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_comments_doc.append_child("w:comments");
    ensure_part_root_namespaces(root);

    m_has_comments_doc = true;
    if (m_comment_cache.ready) {
        m_comment_cache.comment_by_id.clear();
        m_comment_cache.para_to_comment.clear();
        m_comment_cache.ref_paragraph_by_comment.clear();
    }
}

void Document::Impl::ensure_comments_extended_initialized() {
    if (m_has_comments_extended_doc && m_comments_extended_doc.child("w15:commentsEx")) return;
    m_comments_extended_doc.reset();
    pugi::xml_node decl = m_comments_extended_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_comments_extended_doc.append_child("w15:commentsEx");
    root.append_attribute("xmlns:w15") = "http://schemas.microsoft.com/office/word/2012/wordml";
    m_has_comments_extended_doc = true;
    if (m_comment_cache.ready) {
        m_comment_cache.ex_by_para.clear();
        m_comment_cache.parent_of.clear();
        m_comment_cache.done_of.clear();
    }
}

int Document::add_footnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style) {
    if (!m_impl || !target_paragraph) return -1;
    // The reference is inserted into the anchor paragraph's DOM: a foreign paragraph would cause a dangling reference
    // to a nonexistent word/footnotes.xml in another document
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return -1;
    }
    // Check BEFORE DOM mutations and ID allocation: otherwise the method partially modifies the DOM and returns
    // a valid id when the text is rejected
    if (report_embedded_nul(text, m_impl->m_active_anchor)) return -1;
    m_impl->ensure_footnotes_initialized();
    const int id = next_footnote_id();

    pugi::xml_node r_ref = to_node(target_paragraph.raw_handle()).append_child("w:r");
    pugi::xml_node rPr = ensure_rPr(r_ref);
    ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(rPr);
    ensure_attr(r_ref.append_child("w:footnoteReference"), "w:id").set_value(id);

    pugi::xml_node fn = m_impl->m_footnotes_doc.child("w:footnotes").append_child("w:footnote");
    ensure_attr(fn, "w:id").set_value(id);
    pugi::xml_node p = fn.append_child("w:p");
    pugi::xml_node r_mark = p.append_child("w:r");
    pugi::xml_node mark_rPr = ensure_rPr(r_mark);
    ensure_attr(ensure_child(mark_rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(mark_rPr);
    r_mark.append_child("w:footnoteRef");

    Paragraph fn_para(to_handle(p), self_anchor());
    fn_para.add_run(std::format(" {}", text), style);
    return id;
}

int Document::add_endnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style) {
    if (!m_impl || !target_paragraph) return -1;
    // See add_footnote: a foreign anchor paragraph corrupts another DOM with a dangling reference
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return -1;
    }
    // See add_footnote: check before DOM mutations and ID allocation
    if (report_embedded_nul(text, m_impl->m_active_anchor)) return -1;
    m_impl->ensure_endnotes_initialized();
    const int id = next_endnote_id();

    pugi::xml_node r_ref = to_node(target_paragraph.raw_handle()).append_child("w:r");
    pugi::xml_node rPr = ensure_rPr(r_ref);
    ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(rPr);
    ensure_attr(r_ref.append_child("w:endnoteReference"), "w:id").set_value(id);

    pugi::xml_node en = m_impl->m_endnotes_doc.child("w:endnotes").append_child("w:endnote");
    ensure_attr(en, "w:id").set_value(id);
    pugi::xml_node p = en.append_child("w:p");
    pugi::xml_node r_mark = p.append_child("w:r");
    pugi::xml_node mark_rPr = ensure_rPr(r_mark);
    ensure_attr(ensure_child(mark_rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(mark_rPr);
    r_mark.append_child("w:endnoteRef");

    Paragraph en_para(to_handle(p), self_anchor());
    en_para.add_run(std::format(" {}", text), style);
    return id;
}

std::vector<NoteInfo> Document::footnotes() const {
    std::vector<NoteInfo> res;
    if (!m_impl || !m_impl->m_has_footnotes_doc) return res;
    for (pugi::xml_node fn : m_impl->m_footnotes_doc.child("w:footnotes").children("w:footnote")) {
        const int id = fn.attribute("w:id").as_int(-1);
        // Service entries (separator/continuationSeparator/continuationNotice) are not real notes,
        // even when LibreOffice writes them with a positive w:id (C-2)
        if (id <= 0 || is_service_note_entry(fn)) continue;
        std::string txt;
        for (pugi::xml_node p : fn.children("w:p")) {
            txt += Paragraph(to_handle(p), self_anchor()).text();
        }
        if (!txt.empty() && txt.front() == ' ') txt.erase(0, 1);
        res.push_back(NoteInfo{.id = id, .text = std::move(txt), .is_endnote = false});
    }
    return res;
}

std::vector<NoteInfo> Document::endnotes() const {
    std::vector<NoteInfo> res;
    if (!m_impl || !m_impl->m_has_endnotes_doc) return res;
    for (pugi::xml_node en : m_impl->m_endnotes_doc.child("w:endnotes").children("w:endnote")) {
        const int id = en.attribute("w:id").as_int(-1);
        if (id <= 0 || is_service_note_entry(en)) continue;
        std::string txt;
        for (pugi::xml_node p : en.children("w:p")) {
            txt += Paragraph(to_handle(p), self_anchor()).text();
        }
        if (!txt.empty() && txt.front() == ' ') txt.erase(0, 1);
        res.push_back(NoteInfo{.id = id, .text = std::move(txt), .is_endnote = true});
    }
    return res;
}

int Document::add_comment(Paragraph target_paragraph,
                          std::string_view text,
                          std::string_view author,
                          std::string_view initials,
                          std::string_view date_iso8601) {
    if (!m_impl || !target_paragraph) return -1;
    // See add_footnote: a foreign anchor paragraph corrupts another DOM with a dangling reference
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return -1;
    }
    // See add_footnote: check before DOM mutations and ID allocation
    if (report_embedded_nul(text, m_impl->m_active_anchor)) return -1;
    m_impl->ensure_comments_initialized();
    const int id = next_comment_id();

    pugi::xml_node p_node = to_node(target_paragraph.raw_handle());
    pugi::xml_node pPr = p_node.child("w:pPr");
    pugi::xml_node start_node = pPr
        ? p_node.insert_child_after("w:commentRangeStart", pPr)
        : p_node.prepend_child("w:commentRangeStart");
    ensure_attr(start_node, "w:id").set_value(id);

    pugi::xml_node end_node = p_node.append_child("w:commentRangeEnd");
    ensure_attr(end_node, "w:id").set_value(id);

    pugi::xml_node ref_run = p_node.append_child("w:r");
    ensure_attr(ref_run.append_child("w:commentReference"), "w:id").set_value(id);

    pugi::xml_node cm = m_impl->m_comments_doc.child("w:comments").append_child("w:comment");
    ensure_attr(cm, "w:id").set_value(id);
    set_attr_utf8(cm, "w:author", author);
    set_attr_utf8(cm, "w:initials", initials);
    const std::string iso_date = date_iso8601.empty() ? current_iso8601_utc() : std::string(date_iso8601);
    set_attr_utf8(cm, "w:date", iso_date);

    Paragraph cm_para(to_handle(cm.append_child("w:p")), self_anchor());
    cm_para.add_run(text);
    if (m_impl->m_comment_cache.ready) {
        m_impl->m_comment_cache.comment_by_id[id] = cm;
        m_impl->m_comment_cache.ref_paragraph_by_comment[id] = p_node;
    }
    return id;
}

int Document::add_comment_reply(int parent_comment_id,
                                std::string_view text,
                                std::string_view author,
                                std::string_view initials,
                                std::string_view date_iso8601) {
    if (!m_impl || !m_impl->m_has_comments_doc) {
        if (m_impl) m_impl->set_error(ErrorCode::InvalidArgument, "add_comment_reply: unknown parent comment");
        return -1;
    }
    if (report_embedded_nul(text, m_impl->m_active_anchor)) return -1;
    pugi::xml_node parent_cm = find_comment_node(*m_impl, parent_comment_id);
    if (!parent_cm) {
        m_impl->set_error(ErrorCode::InvalidArgument, "add_comment_reply: unknown parent comment");
        return -1;
    }
    // Validate the comments part BEFORE mutating the body: a failure here must not leave
    // orphaned commentRangeStart/End/reference anchors in the anchor paragraph
    pugi::xml_node comments_root = find_element_doc_root(m_impl->m_comments_doc);
    if (!comments_root) {
        m_impl->set_error(ErrorCode::InvalidArgument, "add_comment_reply: comments part is empty");
        return -1;
    }

    m_impl->ensure_comment_cache();
    auto& cache = m_impl->m_comment_cache;
    std::string parent_para = comment_last_para_id(parent_cm);
    if (parent_para.empty()) parent_para = ensure_comment_para_id(*m_impl, parent_cm);
    const std::string root_para = thread_root_para(cache, parent_para);
    int root_id = parent_comment_id;
    if (auto it = cache.para_to_comment.find(root_para); it != cache.para_to_comment.end()) {
        root_id = it->second;
    }
    pugi::xml_node root_cm = (root_id == parent_comment_id) ? parent_cm : find_comment_node(*m_impl, root_id);
    if (!root_cm) {
        root_cm = parent_cm;
        root_id = parent_comment_id;
    }

    // Reply anchor: same paragraph as the parent comment reference (fallback: thread root).
    // The paragraph must still belong to a live part of this document: a removed paragraph
    // would leave the reply anchors in a detached node and the comment would vanish on save
    auto is_live_paragraph = [&](pugi::xml_node p) {
        if (!p || std::strcmp(p.name(), "w:p") != 0) return false;
        pugi::xml_node root = p.root();
        if (root == m_impl->m_doc.root()) return true;
        for (const auto& hf : m_impl->m_header_footers) {
            if (hf.xml_doc && root == hf.xml_doc->root()) return true;
        }
        if (m_impl->m_has_footnotes_doc && root == m_impl->m_footnotes_doc.root()) return true;
        if (m_impl->m_has_endnotes_doc && root == m_impl->m_endnotes_doc.root()) return true;
        return false;
    };
    pugi::xml_node anchor_p = find_reference_paragraph(*m_impl, parent_comment_id);
    if (!is_live_paragraph(anchor_p)) anchor_p = find_reference_paragraph(*m_impl, root_id);
    if (!is_live_paragraph(anchor_p)) {
        m_impl->set_error(ErrorCode::InvalidArgument, "add_comment_reply: parent comment has no anchor in the document");
        return -1;
    }

    const int id = next_comment_id();
    pugi::xml_node start_node = anchor_p.append_child("w:commentRangeStart");
    ensure_attr(start_node, "w:id").set_value(id);
    pugi::xml_node end_node = anchor_p.append_child("w:commentRangeEnd");
    ensure_attr(end_node, "w:id").set_value(id);
    pugi::xml_node ref_run = anchor_p.append_child("w:r");
    ensure_attr(ref_run.append_child("w:commentReference"), "w:id").set_value(id);
    cache.ref_paragraph_by_comment[id] = anchor_p;

    pugi::xml_node cm = comments_root.append_child("w:comment");
    ensure_attr(cm, "w:id").set_value(id);
    set_attr_utf8(cm, "w:author", author);
    set_attr_utf8(cm, "w:initials", initials);
    const std::string iso_date = date_iso8601.empty() ? current_iso8601_utc() : std::string(date_iso8601);
    set_attr_utf8(cm, "w:date", iso_date);
    Paragraph cm_para(to_handle(cm.append_child("w:p")), self_anchor());
    cm_para.add_run(text);
    cache.comment_by_id[id] = cm;

    m_impl->ensure_comments_extended_initialized();
    std::string root_para_id;
    (void)ensure_comment_ex(*m_impl, root_cm, root_para_id);
    const std::string reply_para_id = ensure_comment_para_id(*m_impl, cm);
    pugi::xml_node eroot = find_element_doc_root(m_impl->m_comments_extended_doc);
    if (eroot) {
        pugi::xml_node ex = eroot.append_child("w15:commentEx");
        ex.append_attribute("w15:paraId") = reply_para_id.c_str();
        ex.append_attribute("w15:paraIdParent") = root_para_id.c_str();
        ex.append_attribute("w15:done") = "0";
        cache.ex_by_para[reply_para_id] = ex;
        cache.parent_of[reply_para_id] = root_para_id;
        cache.done_of[reply_para_id] = false;
    }
    return id;
}

bool Document::set_comment_resolved(int comment_id, bool resolved) {
    if (!m_impl || !m_impl->m_has_comments_doc) return false;
    pugi::xml_node cm = find_comment_node(*m_impl, comment_id);
    if (!cm) return false;
    m_impl->ensure_comment_cache();
    auto& cache = m_impl->m_comment_cache;
    std::string para = comment_last_para_id(cm);
    if (para.empty()) para = ensure_comment_para_id(*m_impl, cm);
    const std::string root_para = thread_root_para(cache, para);
    pugi::xml_node root_cm = cm;
    int root_id = comment_id;
    if (auto it = cache.para_to_comment.find(root_para); it != cache.para_to_comment.end()) {
        root_id = it->second;
    }
    if (root_id != comment_id) {
        if (pugi::xml_node found = find_comment_node(*m_impl, root_id)) root_cm = found;
    }

    std::string root_para_id;
    pugi::xml_node ex = ensure_comment_ex(*m_impl, root_cm, root_para_id);
    if (!ex) return false;
    ensure_attr(ex, "w15:done").set_value(resolved ? "1" : "0");
    cache.done_of[root_para_id] = resolved;
    return true;
}

bool Document::is_comment_resolved(int comment_id) const {
    if (!m_impl || !m_impl->m_has_comments_doc) return false;
    const pugi::xml_node cm = find_comment_node(*m_impl, comment_id);
    if (!cm) return false;
    m_impl->ensure_comment_cache();
    const auto& cache = m_impl->m_comment_cache;
    const std::string para = comment_any_para_id(cm);
    const std::string root_para = thread_root_para(cache, para);
    if (auto it = cache.done_of.find(root_para); it != cache.done_of.end()) return it->second;
    return false;
}

std::vector<CommentInfo> Document::comments() const {
    std::vector<CommentInfo> res;
    if (!m_impl || !m_impl->m_has_comments_doc) return res;
    m_impl->ensure_comment_cache();
    const auto& cache = m_impl->m_comment_cache;
    pugi::xml_node root = find_element_doc_root(m_impl->m_comments_doc);
    if (!root) return res;
    for (pugi::xml_node cm : root.children("w:comment")) {
        CommentInfo info;
        info.id = cm.attribute("w:id").as_int(0);
        info.author = cm.attribute("w:author").as_string();
        info.initials = cm.attribute("w:initials").as_string();
        info.date_iso8601 = cm.attribute("w:date").as_string();
        for (pugi::xml_node p : cm.children("w:p")) {
            if (!info.text.empty()) info.text += '\n';
            info.text += Paragraph(to_handle(p), self_anchor()).text();
        }
        const std::string para = comment_any_para_id(cm);
        if (!para.empty()) {
            if (auto parent_it = cache.parent_of.find(para); parent_it != cache.parent_of.end()) {
                if (auto id_it = cache.para_to_comment.find(parent_it->second);
                    id_it != cache.para_to_comment.end()) {
                    info.parent_id = id_it->second;
                }
            }
            const std::string root_para = thread_root_para(cache, para);
            if (auto done_it = cache.done_of.find(root_para); done_it != cache.done_of.end()) {
                info.resolved = done_it->second;
            }
        }
        res.push_back(std::move(info));
    }
    return res;
}

void Document::accept_all_revisions_and_strip_comments() {
    if (!m_impl) return;
    // sanitize removes and moves nodes in all parts (body, headers/footers, footnotes) — including
    // rows and the tables themselves that the table structure cache could reference
    m_impl->invalidate_dom_caches();
    AnchorBlock* const anchor_block = m_impl->m_active_anchor.raw_block();
    if (m_impl->m_body) {
        sanitize_revisions_and_comments_in_node(m_impl->m_body, anchor_block);
        // Accepting revisions changes the list of direct body children (unwrapping w:ins/w:moveTo)
        m_impl->invalidate_sect_pr_cache();
    }
    for (auto& hf : m_impl->m_header_footers) {
        if (hf.xml_doc) {
            pugi::xml_node root = find_child_by_local_name(*hf.xml_doc, "hdr");
            if (!root) root = find_child_by_local_name(*hf.xml_doc, "ftr");
            sanitize_revisions_and_comments_in_node(root ? root : pugi::xml_node(*hf.xml_doc), anchor_block);
        }
    }
    // Footnotes and endnotes also contain revisions and may reference a removed
    // comments.xml — without traversal they keep unaccepted revisions and dangling references.
    if (m_impl->m_has_footnotes_doc) {
        pugi::xml_node root = find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes");
        sanitize_revisions_and_comments_in_node(root ? root : pugi::xml_node(m_impl->m_footnotes_doc), anchor_block);
    }
    if (m_impl->m_has_endnotes_doc) {
        pugi::xml_node root = find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes");
        sanitize_revisions_and_comments_in_node(root ? root : pugi::xml_node(m_impl->m_endnotes_doc), anchor_block);
    }
    // The whole comments part is destroyed: retire its nodes first so wrappers on comment
    // paragraphs/runs do not stay "valid" on freed memory (H-1)
    if (m_impl->m_has_comments_doc) {
        pugi::xml_node comments_root = find_child_by_local_name(m_impl->m_comments_doc, "comments");
        if (comments_root) anchor_retire_subtree(anchor_block, comments_root);
    }
    m_impl->m_comments_doc.reset();
    m_impl->m_has_comments_doc = false;
    m_impl->m_comments_extended_doc.reset();
    m_impl->m_has_comments_extended_doc = false;
    m_impl->invalidate_comment_cache();
    m_impl->m_used_para_ids.clear();
    m_impl->m_used_para_ids_ready = false;
    m_impl->m_comments_rels.clear();
    m_impl->m_comments_rels_doc.reset();
    m_impl->m_removed_archive_files.insert("word/comments.xml");
    m_impl->m_removed_archive_files.insert("word/_rels/comments.xml.rels");
    m_impl->m_removed_archive_files.insert("word/commentsExtended.xml");
    m_impl->m_removed_archive_files.insert("word/commentsIds.xml");
    m_impl->m_removed_archive_files.insert("word/commentsExtensible.xml");

    if (m_impl->m_has_rels_doc) {
        pugi::xml_node rels = find_child_by_local_name(m_impl->m_rels_doc, "Relationships");
        for (pugi::xml_node r = rels.first_child(); r;) {
            pugi::xml_node next = r.next_sibling();
            std::string_view type = r.attribute("Type").as_string();
            if (type.ends_with("/comments") || type.ends_with("/commentsExtended") ||
                type.ends_with("/commentsIds") || type.ends_with("/commentsExtensible")) {
                rels.remove_child(r);
            }
            r = next;
        }
    }
    if (m_impl->m_has_content_types_doc) {
        pugi::xml_node types = find_child_by_local_name(m_impl->m_content_types_doc, "Types");
        for (pugi::xml_node o = types.first_child(); o;) {
            pugi::xml_node next = o.next_sibling();
            const std::string_view part_name = o.attribute("PartName").as_string();
            if (ascii_iequals(part_name, "/word/comments.xml") ||
                ascii_iequals(part_name, "/word/commentsExtended.xml") ||
                ascii_iequals(part_name, "/word/commentsIds.xml") ||
                ascii_iequals(part_name, "/word/commentsExtensible.xml")) {
                types.remove_child(o);
            }
            o = next;
        }
    }
}

} // namespace ooxpress
