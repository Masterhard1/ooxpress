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

} // namespace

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
    return id;
}

std::vector<CommentInfo> Document::comments() const {
    std::vector<CommentInfo> res;
    if (!m_impl || !m_impl->m_has_comments_doc) return res;
    for (pugi::xml_node cm : m_impl->m_comments_doc.child("w:comments").children("w:comment")) {
        CommentInfo info;
        info.id = cm.attribute("w:id").as_int(0);
        info.author = cm.attribute("w:author").as_string();
        info.initials = cm.attribute("w:initials").as_string();
        info.date_iso8601 = cm.attribute("w:date").as_string();
        for (pugi::xml_node p : cm.children("w:p")) {
            if (!info.text.empty()) info.text += '\n';
            info.text += Paragraph(to_handle(p), self_anchor()).text();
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
    m_impl->m_comments_rels.clear();
    m_impl->m_comments_rels_doc.reset();
    m_impl->m_removed_archive_files.insert("word/comments.xml");
    m_impl->m_removed_archive_files.insert("word/_rels/comments.xml.rels");

    if (m_impl->m_has_rels_doc) {
        pugi::xml_node rels = find_child_by_local_name(m_impl->m_rels_doc, "Relationships");
        for (pugi::xml_node r = rels.first_child(); r;) {
            pugi::xml_node next = r.next_sibling();
            std::string_view type = r.attribute("Type").as_string();
            if (type.ends_with("/comments")) {
                rels.remove_child(r);
            }
            r = next;
        }
    }
    if (m_impl->m_has_content_types_doc) {
        pugi::xml_node types = find_child_by_local_name(m_impl->m_content_types_doc, "Types");
        for (pugi::xml_node o = types.first_child(); o;) {
            pugi::xml_node next = o.next_sibling();
            if (ascii_iequals(o.attribute("PartName").as_string(), "/word/comments.xml")) {
                types.remove_child(o);
            }
            o = next;
        }
    }
}

} // namespace ooxpress
