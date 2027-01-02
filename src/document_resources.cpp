// OPC resources: purge_unused_resources (garbage collection of unused parts),
// ownership of rels and header/footer parts (Document::Impl).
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

// Removes the relationship with the given Id from the XML Relationships document
void remove_rel_by_id(pugi::xml_document& rels_doc, std::string_view rel_id) {
    if (pugi::xml_node rels = find_child_by_local_name(rels_doc, "Relationships")) {
        for (pugi::xml_node r = rels.first_child(); r;) {
            pugi::xml_node next = r.next_sibling();
            if (local_name(r.name()) == "Relationship" && r.attribute("Id").as_string() == rel_id) {
                rels.remove_child(r);
            }
            r = next;
        }
    }
}

// Registers every node of a header/footer (or other secondary part) document as retired.
// Called BEFORE the owning shared_ptr<pugi::xml_document> is destroyed: otherwise wrappers
// (HeaderFooter, Paragraph, TextRun, Table...) would stay is_valid() == true on freed memory
void retire_document_nodes(AnchorBlock* block, const pugi::xml_document& doc) {
    if (!block) return;
    for (pugi::xml_node c = doc.first_child(); c; c = c.next_sibling()) {
        if (c.type() == pugi::node_element) {
            anchor_retire_subtree(block, c);
        }
    }
}

} // namespace

// Single-pass iterative garbage collector for unused OPC resources (no XPath, no O(N^2)).
// When snapshot != nullptr (save path), every state piece is captured lazily right before its
// first mutation so a failed save can roll it back
void Document::Impl::purge_unused_resources(SaveSnapshot* snapshot) {
    if (!m_body) return;
    // Unused header/footer parts are destroyed together with their tables
    m_table_cache.clear();

    StringSet referenced_hf_rids;
    StringSet active_scoped_embeds;
    StringSet active_scoped_charts;
    StringSet active_scoped_links;
    std::unordered_set<int> active_fn_ids;
    std::unordered_set<int> active_en_ids;
    std::unordered_set<int> active_cm_ids;

    // 1. One iterative pass over the main document
    for_each_descendant(m_doc, [&](pugi::xml_node cur) {
        std::string_view name = cur.name();
        if (name == "w:headerReference" || name == "w:footerReference") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                referenced_hf_rids.insert(attr.as_string());
            }
        } else if (name == "a:blip") {
            if (pugi::xml_attribute attr = cur.attribute("r:embed")) {
                active_scoped_embeds.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
            if (pugi::xml_attribute attr = cur.attribute("r:link")) {
                active_scoped_embeds.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "v:imagedata") {
            pugi::xml_attribute attr = cur.attribute("r:id");
            if (!attr) attr = cur.attribute("r:embed");
            if (!attr) attr = cur.attribute("r:link");
            if (!attr) attr = cur.attribute("o:relid");
            if (attr) {
                active_scoped_embeds.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "c:chart") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                active_scoped_charts.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "w:hyperlink") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                active_scoped_links.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "w:footnoteReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_fn_ids.insert(attr.as_int());
            }
        } else if (name == "w:endnoteReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_en_ids.insert(attr.as_int());
            }
        } else if (name == "w:commentReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_cm_ids.insert(attr.as_int());
            }
        }
    });

    // 2. Remove unused headers and footers
    std::vector<std::string> candidate_removed_hf_paths;
    for (auto it = m_header_footers.begin(); it != m_header_footers.end();) {
        if (!referenced_hf_rids.contains(it->rel_id)) {
            candidate_removed_hf_paths.push_back(it->archive_path);
            // Records with different rIds may share one part (a common xml_doc). Part relationships
            // accumulated in the record being removed are transferred to the surviving one — otherwise they are lost on save
            for (auto& other : m_header_footers) {
                if (&other != &*it && other.xml_doc && other.xml_doc == it->xml_doc) {
                    other.part_rels.insert(other.part_rels.end(),
                                           std::make_move_iterator(it->part_rels.begin()),
                                           std::make_move_iterator(it->part_rels.end()));
                    break;
                }
            }
            // The .rels path is derived from the actual part directory (headers/footers in subdirectories):
            // word/headers/header1.xml -> word/headers/_rels/header1.xml.rels
            const std::filesystem::path removed_hf_fs_path(it->archive_path);
            m_removed_archive_files.insert(ascii_lower_key(std::format(
                "{}/_rels/{}.rels",
                removed_hf_fs_path.parent_path().empty()
                    ? std::string("word")
                    : path_to_utf8(removed_hf_fs_path.parent_path()),
                path_to_utf8(removed_hf_fs_path.filename()))));
            if (m_has_rels_doc) {
                if (snapshot) snapshot->capture_rels();
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            if (m_has_content_types_doc) {
                const std::string part_name = std::format("/{}", it->archive_path);
                pugi::xml_node types = find_child_by_local_name(m_content_types_doc, "Types");
                for (pugi::xml_node o = types.first_child(); o;) {
                    pugi::xml_node next = o.next_sibling();
                    if (local_name(o.name()) == "Override" &&
                        ascii_iequals(part_name, o.attribute("PartName").as_string())) {
                        if (snapshot) snapshot->capture_content_types();
                        types.remove_child(o);
                    }
                    o = next;
                }
            }
            // Remember whether another record still keeps the same xml_doc alive. If not, the DOM
            // is about to be destroyed by erase(): retire all its nodes first so wrappers on them
            // (HeaderFooter/Paragraph/TextRun/Table) become invalid instead of dangling (C-1)
            bool shared_with_other = false;
            for (const auto& other : m_header_footers) {
                if (&other != &*it && other.xml_doc && other.xml_doc == it->xml_doc) {
                    shared_with_other = true;
                    break;
                }
            }
            if (!shared_with_other && it->xml_doc) {
                retire_document_nodes(m_active_anchor.raw_block(), *it->xml_doc);
            }
            it = m_header_footers.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_hf_paths;
    for (const auto& hf : m_header_footers) still_used_hf_paths.insert(hf.archive_path);
    for (const auto& cand : candidate_removed_hf_paths) {
        if (!still_used_hf_paths.contains(cand)) {
            m_removed_archive_files.insert(ascii_lower_key(cand));
        }
    }

    // 3. Remove orphaned footnotes/endnotes/comments BEFORE scanning secondary-part media,
    // so that media files of removed footnotes/comments are not left in the archive.
    // References are collected across all parts (document, headers/footers, footnotes, comments):
    // a comment may be anchored in a header/footer or in footnote text.
    auto prune_orphaned_notes_and_comments = [&]() -> std::size_t {
        active_fn_ids.clear();
        active_en_ids.clear();
        active_cm_ids.clear();

        auto collect_note_refs = [&](pugi::xml_node root) {
            if (!root) return;
            for_each_descendant(root, [&](pugi::xml_node cur) {
                std::string_view rname = cur.name();
                if (rname == "w:footnoteReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_fn_ids.insert(attr.as_int());
                } else if (rname == "w:endnoteReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_en_ids.insert(attr.as_int());
                } else if (rname == "w:commentReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_cm_ids.insert(attr.as_int());
                }
            });
        };

        collect_note_refs(m_doc);
        for (const auto& hf : m_header_footers) {
            if (hf.xml_doc) collect_note_refs(*hf.xml_doc);
        }
        collect_note_refs(m_footnotes_doc);
        collect_note_refs(m_endnotes_doc);
        collect_note_refs(m_comments_doc);

        std::size_t removed_count = 0;
        if (m_has_footnotes_doc) {
            pugi::xml_node fn_root = m_footnotes_doc.child("w:footnotes");
            for (pugi::xml_node fn = fn_root.child("w:footnote"); fn;) {
                pugi::xml_node next = fn.next_sibling("w:footnote");
                const int id = fn.attribute("w:id").as_int(0);
                // Service entries (separator/continuationSeparator/continuationNotice) are never
                // "orphans", even when they carry a positive w:id (LibreOffice writes id="1") — C-2
                if (id > 0 && !active_fn_ids.contains(id) && !is_service_note_entry(fn)) {
                    if (snapshot) snapshot->capture_footnotes();
                    anchor_retire_subtree(m_active_anchor.raw_block(), fn);
                    fn_root.remove_child(fn);
                    ++removed_count;
                }
                fn = next;
            }
        }
        if (m_has_endnotes_doc) {
            pugi::xml_node en_root = m_endnotes_doc.child("w:endnotes");
            for (pugi::xml_node en = en_root.child("w:endnote"); en;) {
                pugi::xml_node next = en.next_sibling("w:endnote");
                const int id = en.attribute("w:id").as_int(0);
                if (id > 0 && !active_en_ids.contains(id) && !is_service_note_entry(en)) {
                    if (snapshot) snapshot->capture_endnotes();
                    anchor_retire_subtree(m_active_anchor.raw_block(), en);
                    en_root.remove_child(en);
                    ++removed_count;
                }
                en = next;
            }
        }
        if (m_has_comments_doc) {
            pugi::xml_node cm_root = m_comments_doc.child("w:comments");
            for (pugi::xml_node cm = cm_root.child("w:comment"); cm;) {
                pugi::xml_node next = cm.next_sibling("w:comment");
                const int id = cm.attribute("w:id").as_int(0);
                if (!active_cm_ids.contains(id)) {
                    if (snapshot) snapshot->capture_comments();
                    anchor_retire_subtree(m_active_anchor.raw_block(), cm);
                    cm_root.remove_child(cm);
                    ++removed_count;
                }
                cm = next;
            }
        }
        return removed_count;
    };
    // Repeat to a fixpoint: removing a footnote may orphan a reference inside it
    for (int prune_pass = 0; prune_pass < 8 && prune_orphaned_notes_and_comments() > 0; ++prune_pass) {}

    // Drop commentsExtended entries of pruned comments (their w14:paraId no longer exists)
    if (m_has_comments_extended_doc && m_has_comments_doc) {
        StringSet live_para_ids;
        for_each_descendant(m_comments_doc, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:p") != 0) return;
            for (pugi::xml_attribute a = cur.first_attribute(); a; a = a.next_attribute()) {
                if (local_name(a.name()) == "paraId") {
                    live_para_ids.insert(ascii_lower_key(a.as_string()));
                    break;
                }
            }
        });
        if (pugi::xml_node ex_root = find_child_by_local_name(m_comments_extended_doc, "commentsEx")) {
            for (pugi::xml_node ex = ex_root.first_child(); ex;) {
                pugi::xml_node next = ex.next_sibling();
                if (local_name(ex.name()) == "commentEx") {
                    std::string para;
                    for (pugi::xml_attribute a = ex.first_attribute(); a; a = a.next_attribute()) {
                        if (local_name(a.name()) == "paraId") {
                            para = a.as_string();
                            break;
                        }
                    }
                    if (para.empty() || !live_para_ids.contains(ascii_lower_key(para))) {
                        if (snapshot) snapshot->capture_comments_extended();
                        ex_root.remove_child(ex);
                    }
                }
                ex = next;
            }
        }
    }
    // Comment nodes / commentEx entries may have been removed above: drop cached node handles
    invalidate_comment_cache();

    // 4. Collect active relationships of secondary parts and clean their part_rels + loaded rels_doc
    auto scan_secondary_part = [&](std::string_view part_path,
                                   const pugi::xml_node& root,
                                   std::vector<PartRelationship>& part_rels,
                                   const std::shared_ptr<pugi::xml_document>& rels_doc) {
        if (!root) return;
        StringSet local_embeds, local_charts, local_links;
        for_each_descendant(root, [&](pugi::xml_node cur) {
            std::string_view name = cur.name();
            if (name == "a:blip") {
                // Embedded and linked images: a linked image is referenced by r:link, not r:embed (M-9)
                if (pugi::xml_attribute attr = cur.attribute("r:embed")) {
                    local_embeds.insert(attr.as_string());
                }
                if (pugi::xml_attribute attr = cur.attribute("r:link")) {
                    local_embeds.insert(attr.as_string());
                }
            } else if (name == "v:imagedata") {
                pugi::xml_attribute attr = cur.attribute("r:id");
                if (!attr) attr = cur.attribute("r:embed");
                if (!attr) attr = cur.attribute("r:link");
                if (!attr) attr = cur.attribute("o:relid");
                if (attr) local_embeds.insert(attr.as_string());
            } else if (name == "c:chart") {
                if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                    local_charts.insert(attr.as_string());
                }
            } else if (name == "w:hyperlink") {
                if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                    local_links.insert(attr.as_string());
                }
            }
        });

        for (const auto& id : local_embeds) active_scoped_embeds.insert(make_scoped_rel_key(part_path, id));
        for (const auto& id : local_charts) active_scoped_charts.insert(make_scoped_rel_key(part_path, id));
        for (const auto& id : local_links)  active_scoped_links.insert(make_scoped_rel_key(part_path, id));

        std::erase_if(part_rels, [&](const PartRelationship& pr) {
            // External image relationships (linked images) are never garbage-collected (M-9)
            if (ascii_iequals(pr.target_mode, "External") && pr.type.ends_with("/image")) {
                return false;
            }
            return !local_embeds.contains(pr.rel_id) &&
                   !local_charts.contains(pr.rel_id) &&
                   !local_links.contains(pr.rel_id);
        });

        // Remove orphaned image/chart/hyperlink relationships from the part's loaded rels_doc,
        // so as not to leave broken references to removed media files
        if (rels_doc) {
            if (pugi::xml_node rels = find_child_by_local_name(*rels_doc, "Relationships")) {
                for (pugi::xml_node r = rels.first_child(); r;) {
                    pugi::xml_node next = r.next_sibling();
                    if (local_name(r.name()) == "Relationship") {
                        std::string_view rtype = r.attribute("Type").as_string();
                        std::string_view rid = r.attribute("Id").as_string();
                        const bool is_external = ascii_iequals(r.attribute("TargetMode").as_string(), "External");
                        // Linked (external) image relationships stay in the package (M-9)
                        const bool keep_external_image = is_external && rtype.ends_with("/image");
                        if (!keep_external_image &&
                            ((rtype.ends_with("/image") && !local_embeds.contains(rid)) ||
                             (rtype.ends_with("/chart") && !local_charts.contains(rid)) ||
                             (rtype.ends_with("/hyperlink") && !local_links.contains(rid)))) {
                            if (snapshot) snapshot->capture_shared_doc(rels_doc);
                            rels.remove_child(r);
                        }
                    }
                    r = next;
                }
            }
        }
    };

    for (auto& hf : m_header_footers) {
        if (hf.xml_doc) {
            scan_secondary_part(hf.archive_path, *hf.xml_doc, hf.part_rels, hf.rels_doc);
        }
    }
    if (m_has_footnotes_doc) {
        scan_secondary_part("word/footnotes.xml", m_footnotes_doc, m_footnotes_rels, m_footnotes_rels_doc);
    }
    if (m_has_endnotes_doc) {
        scan_secondary_part("word/endnotes.xml", m_endnotes_doc, m_endnotes_rels, m_endnotes_rels_doc);
    }
    if (m_has_comments_doc) {
        scan_secondary_part("word/comments.xml", m_comments_doc, m_comments_rels, m_comments_rels_doc);
    }

    // 5. Clean up unused media files with scope awareness (owner_part, rel_id)
    std::vector<std::string> removed_media_paths;
    for (auto it = m_media.begin(); it != m_media.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_embeds.contains(scoped_key)) {
            removed_media_paths.push_back(it->archive_path);
            if (snapshot) snapshot->capture_media();
            if (m_has_rels_doc && !it->in_secondary_part) {
                if (snapshot) snapshot->capture_rels();
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_media.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_media_paths;
    still_used_media_paths.reserve(m_media.size());
    for (const auto& m : m_media) still_used_media_paths.insert(m.archive_path);
    for (const auto& path : removed_media_paths) {
        if (!still_used_media_paths.contains(path)) {
            m_removed_archive_files.insert(ascii_lower_key(path));
        }
    }

    // 6. Clean up unused charts
    std::vector<std::string> removed_chart_paths;
    for (auto it = m_charts.begin(); it != m_charts.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_charts.contains(scoped_key)) {
            removed_chart_paths.push_back(it->archive_path);
            if (snapshot) snapshot->capture_charts();
            if (m_has_rels_doc && !it->in_secondary_part) {
                if (snapshot) snapshot->capture_rels();
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_charts.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_chart_paths;
    still_used_chart_paths.reserve(m_charts.size());
    for (const auto& c : m_charts) still_used_chart_paths.insert(c.archive_path);
    for (const auto& path : removed_chart_paths) {
        if (!still_used_chart_paths.contains(path)) {
            m_removed_archive_files.insert(ascii_lower_key(path));
            if (m_has_content_types_doc) {
                const std::string part_name = std::format("/{}", path);
                pugi::xml_node types = find_child_by_local_name(m_content_types_doc, "Types");
                for (pugi::xml_node o = types.first_child(); o;) {
                    pugi::xml_node next = o.next_sibling();
                    if (local_name(o.name()) == "Override" &&
                        ascii_iequals(part_name, o.attribute("PartName").as_string())) {
                        if (snapshot) snapshot->capture_content_types();
                        types.remove_child(o);
                    }
                    o = next;
                }
            }
        }
    }

    // 7. Clean up unused hyperlinks
    for (auto it = m_hyperlinks.begin(); it != m_hyperlinks.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_links.contains(scoped_key)) {
            if (snapshot) snapshot->capture_hyperlinks();
            if (m_has_rels_doc && !it->in_secondary_part) {
                if (snapshot) snapshot->capture_rels();
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_hyperlinks.erase(it);
        } else {
            ++it;
        }
    }

    // 8. Rebuild the fast "rId" aliases (keys without "part_path|"): the removed scoped keys were deleted
    // above, so extract_image_data / extract_chart_data no longer resolve removed relationships
    {
        StringMap<std::string> rebuilt_aliases;
        for (const auto& [key, target] : m_known_rels) {
            const std::size_t sep = key.find('|');
            if (sep == std::string::npos) continue;
            if (key.compare(0, sep, kMainDocPart) == 0) {
                rebuilt_aliases.insert_or_assign(key.substr(sep + 1), target);
            } else {
                rebuilt_aliases.emplace(key.substr(sep + 1), target);
            }
        }
        for (const auto& [rid, target] : rebuilt_aliases) {
            m_known_rels.insert_or_assign(rid, target);
        }
    }
}

Document::Impl::HeaderFooterEntry* Document::Impl::find_owner_header_footer(pugi::xml_node node) noexcept {
    if (!node) return nullptr;
    pugi::xml_node root = find_child_by_local_name(node.root(), "hdr");
    if (!root) root = find_child_by_local_name(node.root(), "ftr");
    if (!root) return nullptr;
    for (auto& entry : m_header_footers) {
        if (entry.xml_doc &&
            (find_child_by_local_name(*entry.xml_doc, "hdr") == root ||
             find_child_by_local_name(*entry.xml_doc, "ftr") == root)) {
            return &entry;
        }
    }
    return nullptr;
}

std::string Document::Impl::detect_owner_part(pugi::xml_node target_node) const {
    if (!target_node) return std::string(kMainDocPart);
    pugi::xml_node doc_root = target_node.root();
    if (pugi::xml_node hf_root = find_child_by_local_name(doc_root, "hdr")) {
        for (const auto& entry : m_header_footers) {
            if (entry.xml_doc && find_child_by_local_name(*entry.xml_doc, "hdr") == hf_root) {
                return entry.archive_path;
            }
        }
    }
    if (pugi::xml_node hf_root = find_child_by_local_name(doc_root, "ftr")) {
        for (const auto& entry : m_header_footers) {
            if (entry.xml_doc && find_child_by_local_name(*entry.xml_doc, "ftr") == hf_root) {
                return entry.archive_path;
            }
        }
    }
    if (m_has_footnotes_doc && doc_root == m_footnotes_doc.root()) return "word/footnotes.xml";
    if (m_has_endnotes_doc && doc_root == m_endnotes_doc.root())   return "word/endnotes.xml";
    if (m_has_comments_doc && doc_root == m_comments_doc.root())   return "word/comments.xml";
    return std::string(kMainDocPart);
}

namespace {

// Converts an archive target expressed relative to the "word" directory (the library convention
// for new resources: "media/image1.png", "charts/chart1.xml") into a Target relative to the
// directory of the owner part: word/headers/header1.xml -> "../media/image1.png".
// OPC resolves Target against the directory of the part that owns the relationship
[[nodiscard]] std::string make_target_relative_to_owner(std::string_view target,
                                                        std::string_view owner_part) {
    std::string resolved;
    if (!resolve_safe_opc_target(target, "word", resolved)) return std::string(target);
    const std::size_t owner_slash = owner_part.rfind('/');
    const std::string_view owner_dir = owner_slash == std::string_view::npos
        ? std::string_view("word")
        : owner_part.substr(0, owner_slash);

    auto split = [](std::string_view path) {
        std::vector<std::string_view> segs;
        while (!path.empty()) {
            const std::size_t slash = path.find('/');
            if (slash == std::string_view::npos) {
                segs.push_back(path);
                break;
            }
            segs.push_back(path.substr(0, slash));
            path.remove_prefix(slash + 1);
        }
        return segs;
    };
    const auto owner_segs = split(owner_dir);
    const auto target_segs = split(resolved);
    std::size_t common = 0;
    while (common < owner_segs.size() && common < target_segs.size() &&
           owner_segs[common] == target_segs[common]) {
        ++common;
    }
    std::string out;
    for (std::size_t i = common; i < owner_segs.size(); ++i) out += "../";
    for (std::size_t i = common; i < target_segs.size(); ++i) {
        if (i > common) out.push_back('/');
        out.append(target_segs[i]);
    }
    return out.empty() ? std::string(".") : out;
}

} // namespace

bool Document::Impl::register_relationship_for_node(pugi::xml_node target_node,
                                                    std::string_view rel_id,
                                                    std::string_view type,
                                                    std::string_view target,
                                                    std::string_view target_mode,
                                                    std::string& out_owner_part) {
    out_owner_part = detect_owner_part(target_node);
    // Relationship Target is relative to the directory of the owning part: a header/footer part
    // in a subdirectory (word/headers/header1.xml) needs "../media/..." instead of "media/..."
    const std::string stored_target = (target_mode != "External" && !target.empty())
        ? make_target_relative_to_owner(target, out_owner_part)
        : std::string(target);
    m_known_rels[make_scoped_rel_key(out_owner_part, rel_id)] = stored_target;
    if (out_owner_part == kMainDocPart || !m_known_rels.contains(rel_id)) {
        m_known_rels[std::string(rel_id)] = stored_target;
    }

    PartRelationship pr{
        .rel_id = std::string(rel_id),
        .type = std::string(type),
        .target = stored_target,
        .target_mode = std::string(target_mode)
    };

    if (auto* hf = find_owner_header_footer(target_node)) {
        hf->part_rels.push_back(std::move(pr));
        return true;
    }

    if (target_node) {
        pugi::xml_node doc_root = target_node.root();
        if (m_has_footnotes_doc && doc_root == m_footnotes_doc.root()) {
            m_footnotes_rels.push_back(std::move(pr));
            return true;
        }
        if (m_has_endnotes_doc && doc_root == m_endnotes_doc.root()) {
            m_endnotes_rels.push_back(std::move(pr));
            return true;
        }
        if (m_has_comments_doc && doc_root == m_comments_doc.root()) {
            m_comments_rels.push_back(std::move(pr));
            return true;
        }
    }
    return false;
}

Header Document::Impl::get_or_create_header_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");

    pugi::xml_node existing_ref;
    for (pugi::xml_node ref : sect.children("w:headerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) != 0) continue;
        existing_ref = ref;
        std::string_view r_id = ref.attribute("r:id").as_string();
        for (auto& entry : m_header_footers) {
            if (entry.is_header && entry.rel_id == r_id && entry.xml_doc) {
                pugi::xml_node hdr = ensure_root_element(*entry.xml_doc, "w:hdr", "hdr");
                ensure_part_root_namespaces(hdr);
                return Header(to_handle(hdr), m_self->self_anchor());
            }
        }
        // The reference of this type exists but its part/relationship is missing (dangling):
        // reuse the reference below instead of appending a duplicate of the same type
        break;
    }

    const std::size_t uid = m_self->next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = true;
    entry.type = type;
    entry.rel_id = std::format("rIdHdr{}", uid);
    entry.filename = std::format("header{}.xml", uid);
    entry.archive_path = std::format("word/{}", entry.filename);
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node hdr = entry.xml_doc->append_child("w:hdr");
    ensure_part_root_namespaces(hdr);

    m_removed_archive_files.erase(ascii_lower_key(entry.archive_path));
    const std::filesystem::path hdr_fs_path(entry.archive_path);
    m_removed_archive_files.erase(ascii_lower_key(std::format(
        "{}/_rels/{}.rels",
        hdr_fs_path.parent_path().empty() ? std::string("word") : path_to_utf8(hdr_fs_path.parent_path()),
        path_to_utf8(hdr_fs_path.filename()))));

    if (existing_ref) {
        ensure_attr(existing_ref, "r:id") = entry.rel_id.c_str();
    } else {
        pugi::xml_node ref = sect.append_child("w:headerReference");
        ensure_attr(ref, "r:id") = entry.rel_id.c_str();
        ensure_attr(ref, "w:type") = type_str;
    }
    sort_sect_pr(sect);

    m_header_footers.push_back(std::move(entry));
    return Header(to_handle(hdr), m_self->self_anchor());
}

Footer Document::Impl::get_or_create_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");

    pugi::xml_node existing_ref;
    for (pugi::xml_node ref : sect.children("w:footerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) != 0) continue;
        existing_ref = ref;
        std::string_view r_id = ref.attribute("r:id").as_string();
        for (auto& entry : m_header_footers) {
            if (!entry.is_header && entry.rel_id == r_id && entry.xml_doc) {
                pugi::xml_node ftr = ensure_root_element(*entry.xml_doc, "w:ftr", "ftr");
                ensure_part_root_namespaces(ftr);
                return Footer(to_handle(ftr), m_self->self_anchor());
            }
        }
        // Same as for headerReference: reuse a dangling reference of this type
        break;
    }

    const std::size_t uid = m_self->next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = false;
    entry.type = type;
    entry.rel_id = std::format("rIdFtr{}", uid);
    entry.filename = std::format("footer{}.xml", uid);
    entry.archive_path = std::format("word/{}", entry.filename);
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node ftr = entry.xml_doc->append_child("w:ftr");
    ensure_part_root_namespaces(ftr);

    m_removed_archive_files.erase(ascii_lower_key(entry.archive_path));
    const std::filesystem::path ftr_fs_path(entry.archive_path);
    m_removed_archive_files.erase(ascii_lower_key(std::format(
        "{}/_rels/{}.rels",
        ftr_fs_path.parent_path().empty() ? std::string("word") : path_to_utf8(ftr_fs_path.parent_path()),
        path_to_utf8(ftr_fs_path.filename()))));

    if (existing_ref) {
        ensure_attr(existing_ref, "r:id") = entry.rel_id.c_str();
    } else {
        pugi::xml_node ref = sect.append_child("w:footerReference");
        ensure_attr(ref, "r:id") = entry.rel_id.c_str();
        ensure_attr(ref, "w:type") = type_str;
    }
    sort_sect_pr(sect);

    m_header_footers.push_back(std::move(entry));
    return Footer(to_handle(ftr), m_self->self_anchor());
}

bool Document::Impl::has_header_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    for (pugi::xml_node ref : sect.children("w:headerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) return true;
    }
    return false;
}

bool Document::Impl::has_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    for (pugi::xml_node ref : sect.children("w:footerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) return true;
    }
    return false;
}

namespace {

// Retires header/footer parts whose last reference has just been removed: wrappers created
// before remove_header()/remove_footer() become invalid immediately instead of staying "valid"
// on a part that will be destroyed by purge_unused_resources() on save
template <typename EntryT>
void retire_unreferenced_parts_after_removal(std::vector<EntryT>& entries,
                                             pugi::xml_node doc,
                                             const StringSet& removed_rids,
                                             AnchorBlock* anchor_block) {
    if (!doc || removed_rids.empty() || !anchor_block) return;
    StringSet still_referenced;
    for_each_descendant(doc, [&](pugi::xml_node cur) {
        std::string_view n = cur.name();
        if (n == "w:headerReference" || n == "w:footerReference") {
            const std::string_view rid = cur.attribute("r:id").as_string();
            if (!rid.empty()) still_referenced.insert(std::string(rid));
        }
    });
    std::vector<const pugi::xml_document*> retired_docs;
    for (const auto& entry : entries) {
        if (!entry.xml_doc || !removed_rids.contains(entry.rel_id) ||
            still_referenced.contains(entry.rel_id)) {
            continue;
        }
        bool doc_still_used = false;
        for (const auto& other : entries) {
            if (other.xml_doc == entry.xml_doc && still_referenced.contains(other.rel_id)) {
                doc_still_used = true;
                break;
            }
        }
        if (doc_still_used) continue;
        if (std::find(retired_docs.begin(), retired_docs.end(), entry.xml_doc.get()) != retired_docs.end()) {
            continue;
        }
        retired_docs.push_back(entry.xml_doc.get());
        retire_document_nodes(anchor_block, *entry.xml_doc);
    }
}

} // namespace

bool Document::Impl::remove_header_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    bool removed = false;
    StringSet removed_rids;
    for (pugi::xml_node ref = sect.child("w:headerReference"); ref;) {
        pugi::xml_node next = ref.next_sibling("w:headerReference");
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            const std::string_view rid = ref.attribute("r:id").as_string();
            if (!rid.empty()) removed_rids.insert(std::string(rid));
            sect.remove_child(ref);
            removed = true;
        }
        ref = next;
    }
    if (removed) {
        retire_unreferenced_parts_after_removal(m_header_footers, m_doc, removed_rids,
                                                m_active_anchor.raw_block());
    }
    return removed;
}

bool Document::Impl::remove_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    bool removed = false;
    StringSet removed_rids;
    for (pugi::xml_node ref = sect.child("w:footerReference"); ref;) {
        pugi::xml_node next = ref.next_sibling("w:footerReference");
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            const std::string_view rid = ref.attribute("r:id").as_string();
            if (!rid.empty()) removed_rids.insert(std::string(rid));
            sect.remove_child(ref);
            removed = true;
        }
        ref = next;
    }
    if (removed) {
        retire_unreferenced_parts_after_removal(m_header_footers, m_doc, removed_rids,
                                                m_active_anchor.raw_block());
    }
    return removed;
}

} // namespace ooxpress
