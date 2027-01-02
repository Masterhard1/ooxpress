// Document assembly: append/merge, clone, split by sections, and the internal DocumentToolkit
// used by template fragment/sub-template insertion and compare().
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

[[nodiscard]] pugi::xml_node find_root_child(const pugi::xml_document& doc, std::string_view local) {
    for (pugi::xml_node n = doc.first_child(); n; n = n.next_sibling()) {
        if (n.type() == pugi::node_element && local_name(n.name()) == local) return n;
    }
    return pugi::xml_node{};
}

[[nodiscard]] std::string unique_bookmark_name(const StringSet& used, std::string_view base) {
    if (!used.contains(std::string(base))) return std::string(base);
    for (int suffix = 2;; ++suffix) {
        std::string candidate = std::format("{}_{}", base, suffix);
        if (!used.contains(candidate)) return candidate;
    }
}

void strip_section_references(pugi::xml_node sect) {
    if (!sect) return;
    std::vector<pugi::xml_node> to_remove;
    for (pugi::xml_node c : sect.children()) {
        const std::string_view name = c.name();
        if (name == "w:headerReference" || name == "w:footerReference") to_remove.push_back(c);
    }
    for (pugi::xml_node c : to_remove) sect.remove_child(c);
}

} // namespace

// ============================================================================
// detail::DocumentToolkit
// ============================================================================

namespace detail {

void DocumentToolkit::import_styles(Document& dst, const Document& src, CopyState& st,
                                    const AppendOptions& options) {
    if (!dst.m_impl || !src.m_impl || !src.m_impl->m_has_styles_doc) return;
    pugi::xml_node src_root = find_root_child(src.m_impl->m_styles_doc, "styles");
    if (!src_root) return;
    dst.m_impl->ensure_styles_initialized();
    pugi::xml_node dst_root = find_root_child(dst.m_impl->m_styles_doc, "styles");
    if (!dst_root) return;

    StringSet existing;
    for (pugi::xml_node style : dst_root.children("w:style")) {
        const std::string_view id = style.attribute("w:styleId").as_string();
        if (!id.empty()) existing.insert(std::string(id));
    }
    bool changed = false;
    std::vector<pugi::xml_node> added;
    for (pugi::xml_node style : src_root.children("w:style")) {
        const std::string_view id = style.attribute("w:styleId").as_string();
        if (id.empty() || existing.contains(std::string(id))) continue;
        added.push_back(dst_root.append_copy(style));
        existing.insert(std::string(id));
        changed = true;
    }
    if (!added.empty() && options.numbering && src.m_impl->m_has_numbering_doc) {
        // Styles may carry their own list reference (w:style/w:pPr/w:numPr/w:numId): import the
        // referenced numbering definitions and remap the copied style references to the ids
        // assigned in the destination
        import_numbering(dst, src, added, st);
        for (pugi::xml_node style : added) {
            for_each_descendant(style, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), "w:numId") != 0) return;
                const int old_id = cur.attribute("w:val").as_int(0);
                if (auto it = st.num_remap.find(old_id); it != st.num_remap.end()) {
                    ensure_attr(cur, "w:val").set_value(it->second);
                }
            });
        }
    }
    if (changed) dst.m_impl->invalidate_style_heading_cache();
}

void DocumentToolkit::import_numbering(Document& dst,
                                       const Document& src,
                                       const std::vector<pugi::xml_node>& blocks,
                                       CopyState& st) {
    if (!dst.m_impl || !src.m_impl || !src.m_impl->m_has_numbering_doc) return;

    std::unordered_set<int> used_num_ids;
    for (pugi::xml_node block : blocks) {
        if (!block) continue;
        auto collect = [&](pugi::xml_node root) {
            for_each_descendant(root, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), "w:numId") == 0) {
                    const int id = cur.attribute("w:val").as_int(0);
                    if (id > 0 && !st.num_remap.contains(id)) used_num_ids.insert(id);
                }
            });
        };
        if (std::strcmp(block.name(), "w:numId") == 0) {
            const int id = block.attribute("w:val").as_int(0);
            if (id > 0 && !st.num_remap.contains(id)) used_num_ids.insert(id);
        }
        collect(block);
    }
    if (used_num_ids.empty()) return;

    pugi::xml_node src_root = find_root_child(src.m_impl->m_numbering_doc, "numbering");
    if (!src_root) return;

    // Source definitions and destination counters are cached per copy pass: a document with
    // thousands of unique restarted lists does not rescan both numbering trees on every block
    if (!st.src_numbering_indexed) {
        st.src_abs_by_id.clear();
        st.src_num_by_id.clear();
        for (pugi::xml_node c : src_root.children()) {
            if (std::strcmp(c.name(), "w:abstractNum") == 0) {
                st.src_abs_by_id.emplace(c.attribute("w:abstractNumId").as_int(-1), c);
            } else if (std::strcmp(c.name(), "w:num") == 0) {
                st.src_num_by_id.emplace(c.attribute("w:numId").as_int(-1), c);
            }
        }
        st.src_numbering_indexed = true;
    }

    dst.m_impl->ensure_numbering_doc_initialized();
    pugi::xml_node dst_root = find_root_child(dst.m_impl->m_numbering_doc, "numbering");
    if (!dst_root) return;

    if (!st.dst_numbering_ready) {
        st.dst_max_abs_id = 0;
        st.dst_max_num_id = 0;
        for (pugi::xml_node c : dst_root.children()) {
            if (std::strcmp(c.name(), "w:abstractNum") == 0) {
                st.dst_max_abs_id = std::max(st.dst_max_abs_id, c.attribute("w:abstractNumId").as_int(0));
            } else if (std::strcmp(c.name(), "w:num") == 0) {
                st.dst_max_num_id = std::max(st.dst_max_num_id, c.attribute("w:numId").as_int(0));
            }
        }
        st.dst_first_num = dst_root.child("w:num");
        st.dst_numbering_ready = true;
    }

    // Deterministic order of newly created definitions: ascending source numId
    std::vector<int> ordered_ids(used_num_ids.begin(), used_num_ids.end());
    std::sort(ordered_ids.begin(), ordered_ids.end());

    struct AbsRemapEntry {
        int new_id = 0;
        pugi::xml_node source;
    };
    std::unordered_map<int, AbsRemapEntry> abs_remap;
    bool changed = false;
    for (int old_num_id : ordered_ids) {
        auto num_it = st.src_num_by_id.find(old_num_id);
        if (num_it == st.src_num_by_id.end()) continue;
        pugi::xml_node abs_id_node = num_it->second.child("w:abstractNumId");
        const int old_abs_id = abs_id_node ? abs_id_node.attribute("w:val").as_int(-1) : -1;
        int new_abs_id = 0;
        auto abs_it = abs_remap.find(old_abs_id);
        if (abs_it != abs_remap.end()) {
            new_abs_id = abs_it->second.new_id;
        } else {
            auto src_abs_it = st.src_abs_by_id.find(old_abs_id);
            if (src_abs_it == st.src_abs_by_id.end()) continue;
            new_abs_id = ++st.dst_max_abs_id;
            pugi::xml_node abs_copy = st.dst_first_num
                ? dst_root.insert_copy_before(src_abs_it->second, st.dst_first_num)
                : dst_root.append_copy(src_abs_it->second);
            ensure_attr(abs_copy, "w:abstractNumId").set_value(new_abs_id);
            abs_remap.emplace(old_abs_id, AbsRemapEntry{new_abs_id, src_abs_it->second});
        }
        const int new_num_id = ++st.dst_max_num_id;
        pugi::xml_node num_copy = dst_root.append_copy(num_it->second);
        ensure_attr(num_copy, "w:numId").set_value(new_num_id);
        if (pugi::xml_node copied_abs_id = num_copy.child("w:abstractNumId")) {
            ensure_attr(copied_abs_id, "w:val").set_value(new_abs_id);
        }
        if (!st.dst_first_num) st.dst_first_num = num_copy;
        st.num_remap[old_num_id] = new_num_id;
        changed = true;
    }
    if (changed) dst.m_impl->invalidate_numbering_cache();
}

void DocumentToolkit::prepare_copy_state(Document& dst, const Document& src, CopyState& st,
                                         const AppendOptions& options) {
    if (!dst.m_impl || !src.m_impl || st.prepared) return;
    Document::Impl& di = *dst.m_impl;
    if (options.styles) import_styles(dst, src, st, options);

    auto scan_bookmark_names = [&](pugi::xml_node root) {
        if (!root) return;
        for_each_descendant(root, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:bookmarkStart") == 0) {
                const std::string_view name = cur.attribute("w:name").as_string();
                if (!name.empty()) st.used_bookmark_names.insert(std::string(name));
            }
        });
    };
    scan_bookmark_names(di.m_body);
    for (const auto& hf : di.m_header_footers) {
        if (hf.xml_doc) scan_bookmark_names(find_root_child(*hf.xml_doc, hf.is_header ? "hdr" : "ftr"));
    }
    if (di.m_has_footnotes_doc) scan_bookmark_names(find_root_child(di.m_footnotes_doc, "footnotes"));
    if (di.m_has_endnotes_doc) scan_bookmark_names(find_root_child(di.m_endnotes_doc, "endnotes"));
    if (di.m_has_comments_doc) scan_bookmark_names(find_root_child(di.m_comments_doc, "comments"));
    if (di.m_has_rels_doc) {
        if (pugi::xml_node rels = find_root_child(di.m_rels_doc, "Relationships")) {
            for (pugi::xml_node r : rels.children()) {
                if (local_name(r.name()) != "Relationship") continue;
                const std::string_view id = r.attribute("Id").as_string();
                if (!id.empty()) st.used_rel_ids.insert(std::string(id));
            }
        }
    }
    for (const auto& m : di.m_media) {
        if (!m.rel_id.empty()) st.used_rel_ids.insert(m.rel_id);
        st.used_media_paths.insert(ascii_lower_key(m.archive_path));
    }
    for (const auto& c : di.m_charts) {
        if (!c.rel_id.empty()) st.used_rel_ids.insert(c.rel_id);
        st.used_chart_paths.insert(ascii_lower_key(c.archive_path));
        if (!c.workbook_archive_path.empty()) {
            st.used_workbook_paths.insert(ascii_lower_key(c.workbook_archive_path));
        }
    }
    for (const auto& hl : di.m_hyperlinks) {
        if (!hl.rel_id.empty()) st.used_rel_ids.insert(hl.rel_id);
    }
    for (const auto& hf : di.m_header_footers) {
        if (!hf.rel_id.empty()) st.used_rel_ids.insert(hf.rel_id);
    }
    st.prepared = true;
}

void DocumentToolkit::register_copy_bookmarks(CopyState& st, pugi::xml_node block) {
    if (!block || block.type() != pugi::node_element) return;
    for_each_descendant(block, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:bookmarkStart") != 0) return;
        const std::string_view old_name = cur.attribute("w:name").as_string();
        if (old_name.empty() || st.bookmark_name_map.contains(std::string(old_name))) return;
        std::string new_name = unique_bookmark_name(st.used_bookmark_names, old_name);
        st.used_bookmark_names.insert(new_name);
        st.bookmark_name_map.emplace(std::string(old_name), std::move(new_name));
    });
}

std::size_t DocumentToolkit::copy_block_into(Document& dst,
                                             const Document& src,
                                             pugi::xml_node block,
                                             pugi::xml_node position,
                                             CopyState& st,
                                             const AppendOptions& options) {
    if (!dst.m_impl || !src.m_impl || !block || block.type() != pugi::node_element) return 0;
    if (std::strcmp(block.name(), "w:sectPr") == 0) return 0; // handled by the callers
    Document::Impl& di = *dst.m_impl;
    const Document::Impl& si = *src.m_impl;
    if (options.numbering) {
        const std::vector<pugi::xml_node> single{block};
        import_numbering(dst, src, single, st);
    }
    di.ensure_body_initialized();
    pugi::xml_node insert_pos = position;
    if (!insert_pos) insert_pos = di.ensure_sect_pr();
    pugi::xml_node container = insert_pos.parent();
    if (!container) return 0;

    auto make_rel_id = [&](std::string_view prefix) {
        for (;;) {
            const std::size_t uid = dst.next_docpr_id();
            std::string id = std::format("{}{}", prefix, uid);
            if (st.used_rel_ids.insert(id).second) return id;
        }
    };
    auto make_media_path = [&](std::string_view ext) {
        const std::string clean_ext = ext.empty() ? std::string("bin") : sanitize_media_extension(ext);
        for (;;) {
            const std::size_t uid = dst.next_docpr_id();
            std::string path = std::format("word/media/image_oo{}.{}", uid, clean_ext);
            if (st.used_media_paths.insert(ascii_lower_key(path)).second) return path;
        }
    };
    auto make_chart_path = [&]() {
        for (;;) {
            const std::size_t uid = dst.next_docpr_id();
            std::string path = std::format("word/charts/chart_oo{}.xml", uid);
            if (st.used_chart_paths.insert(ascii_lower_key(path)).second) return path;
        }
    };

    auto import_media = [&](std::string_view old_rid) -> std::string {
        if (!options.media) return {};
        const Document::Impl::EmbeddedMedia* found = nullptr;
        for (const auto& m : si.m_media) {
            if (m.rel_id == old_rid && (m.owner_part == kMainDocPart || !found)) {
                found = &m;
                if (m.owner_part == kMainDocPart) break;
            }
        }
        if (!found) return {};
        std::vector<std::uint8_t> data = src.extract_image_data(old_rid);
        if (data.empty()) data = found->data;
        if (data.empty()) return {};
        Document::Impl::EmbeddedMedia nm;
        nm.owner_part = std::string(kMainDocPart);
        nm.rel_id = make_rel_id("rIdImg");
        nm.archive_path = make_media_path(found->extension);
        nm.filename = path_to_utf8(std::filesystem::path(nm.archive_path).filename());
        nm.target_in_word = nm.archive_path.starts_with("word/")
            ? nm.archive_path.substr(5)
            : std::format("../{}", nm.archive_path);
        nm.extension = found->extension;
        nm.content_type = found->content_type.empty() ? mime_type_for_extension(found->extension)
                                                      : found->content_type;
        nm.data = std::move(data);
        nm.is_lazy_in_source = false;
        nm.in_secondary_part = false;
        di.m_media.push_back(std::move(nm));
        return di.m_media.back().rel_id;
    };

    auto import_chart = [&](std::string_view old_rid) -> std::string {
        if (!options.charts) return {};
        const Document::Impl::EmbeddedChart* found = nullptr;
        for (const auto& c : si.m_charts) {
            if (c.rel_id == old_rid && (c.owner_part == kMainDocPart || !found)) {
                found = &c;
                if (c.owner_part == kMainDocPart) break;
            }
        }
        if (!found) return {};
        Document::Impl::EmbeddedChart nc = *found;
        nc.owner_part = std::string(kMainDocPart);
        nc.rel_id = make_rel_id("rIdChart");
        nc.archive_path = make_chart_path();
        nc.target_in_word = nc.archive_path.starts_with("word/")
            ? nc.archive_path.substr(5)
            : std::format("../{}", nc.archive_path);
        nc.in_secondary_part = false;
        // The copied chart lives under a new part path and its workbook target is regenerated:
        // do not reuse the raw source .rels, let save() emit one for the remapped workbook
        nc.rels_xml.clear();
        if (!nc.workbook_archive_path.empty()) {
            const std::filesystem::path old_wb(nc.workbook_archive_path);
            const std::string wb_ext = old_wb.extension().empty() ? std::string(".xlsx") : path_to_utf8(old_wb.extension());
            std::string new_wb_path;
            for (;;) {
                const std::size_t uid = dst.next_docpr_id();
                new_wb_path = std::format("word/embeddings/Microsoft_Excel_Worksheet_oo{}{}", uid, wb_ext);
                if (st.used_workbook_paths.insert(ascii_lower_key(new_wb_path)).second) break;
            }
            nc.workbook_archive_path = new_wb_path;
            nc.workbook_target = std::format("../embeddings/{}",
                                             path_to_utf8(std::filesystem::path(new_wb_path).filename()));
        }
        di.m_charts.push_back(std::move(nc));
        return di.m_charts.back().rel_id;
    };

    auto import_hyperlink = [&](std::string_view old_rid) -> std::string {
        if (!options.hyperlinks) return {};
        const Document::Impl::EmbeddedHyperlink* found = nullptr;
        for (const auto& hl : si.m_hyperlinks) {
            if (hl.rel_id == old_rid && (hl.owner_part == kMainDocPart || !found)) {
                found = &hl;
                if (hl.owner_part == kMainDocPart) break;
            }
        }
        if (!found) return {};
        Document::Impl::EmbeddedHyperlink nh;
        nh.owner_part = std::string(kMainDocPart);
        nh.rel_id = make_rel_id("rIdHlTk");
        nh.url = found->url;
        nh.in_secondary_part = false;
        di.m_hyperlinks.push_back(std::move(nh));
        return di.m_hyperlinks.back().rel_id;
    };

    std::vector<pugi::xml_node> to_remove;

    auto fresh_rel = [&](pugi::xml_node element, const char* attr_name,
                         const std::function<bool(std::string_view, std::string&)>& importer) {
        pugi::xml_attribute attr = element.attribute(attr_name);
        if (!attr) return;
        const std::string old_rid = attr.as_string();
        if (old_rid.empty()) {
            element.remove_attribute(attr_name);
            return;
        }
        if (auto mapped = st.rel_map.find(old_rid); mapped != st.rel_map.end()) {
            attr.set_value(mapped->second.c_str());
            return;
        }
        std::string new_rid;
        if (importer(old_rid, new_rid) && !new_rid.empty()) {
            st.rel_map.emplace(old_rid, new_rid);
            attr.set_value(new_rid.c_str());
        } else {
            // The relationship is not imported (option disabled or missing in the source):
            // drop the attribute instead of leaving an empty/dangling reference
            element.remove_attribute(attr_name);
        }
    };

    std::function<void(pugi::xml_node)> process_node = [&](pugi::xml_node cur) {
        const std::string_view name = cur.name();
        if (name == "wp:docPr" || name == "pic:cNvPr") {
            ensure_attr(cur, "id").set_value(static_cast<unsigned long long>(dst.next_docpr_id()));
        } else if (name == "w:bookmarkStart") {
            const std::string old_id = cur.attribute("w:id").as_string();
            int new_id;
            if (old_id.empty()) {
                new_id = dst.next_bookmark_id();
            } else {
                auto [it, inserted] = st.bookmark_id_map.emplace(old_id, 0);
                if (inserted) it->second = dst.next_bookmark_id();
                new_id = it->second;
            }
            ensure_attr(cur, "w:id").set_value(new_id);
            const std::string_view old_name = cur.attribute("w:name").as_string();
            if (auto it = st.bookmark_name_map.find(std::string(old_name)); it != st.bookmark_name_map.end()) {
                set_attr_utf8(cur, "w:name", it->second);
            }
        } else if (name == "w:bookmarkEnd") {
            const std::string old_id = cur.attribute("w:id").as_string();
            if (auto it = st.bookmark_id_map.find(old_id); it != st.bookmark_id_map.end()) {
                ensure_attr(cur, "w:id").set_value(it->second);
            } else {
                // The matching bookmarkStart was not copied: drop the dangling end marker
                to_remove.push_back(cur);
            }
        } else if (name == "w:sdtPr") {
            if (pugi::xml_node id_node = cur.child("w:id")) {
                ensure_attr(id_node, "w:val").set_value(static_cast<unsigned long long>(dst.next_docpr_id()));
            }
        } else if (name == "w:hyperlink") {
            if (pugi::xml_attribute anchor = cur.attribute("w:anchor")) {
                const std::string old_anchor = anchor.as_string();
                if (auto it = st.bookmark_name_map.find(old_anchor); it != st.bookmark_name_map.end()) {
                    set_attr_utf8(cur, "w:anchor", it->second);
                }
            }
            fresh_rel(cur, "r:id", [&](std::string_view rid, std::string& out) {
                out = import_hyperlink(rid);
                return !out.empty();
            });
        } else if (name == "w:numId") {
            const int old_num = cur.attribute("w:val").as_int(0);
            if (auto it = st.num_remap.find(old_num); it != st.num_remap.end()) {
                ensure_attr(cur, "w:val").set_value(it->second);
            }
        } else if (name == "a:blip") {
            fresh_rel(cur, "r:embed", [&](std::string_view rid, std::string& out) {
                out = import_media(rid);
                return !out.empty();
            });
            fresh_rel(cur, "r:link", [&](std::string_view rid, std::string& out) {
                out = import_media(rid);
                return !out.empty();
            });
        } else if (name == "v:imagedata") {
            for (const char* attr : {"r:id", "r:embed", "r:link", "o:relid"}) {
                fresh_rel(cur, attr, [&](std::string_view rid, std::string& out) {
                    out = import_media(rid);
                    return !out.empty();
                });
            }
        } else if (name == "c:chart") {
            fresh_rel(cur, "r:id", [&](std::string_view rid, std::string& out) {
                out = import_chart(rid);
                return !out.empty();
            });
        } else if (name == "w:footnoteReference" || name == "w:endnoteReference" ||
                   name == "w:commentReference" || name == "w:commentRangeStart" ||
                   name == "w:commentRangeEnd") {
            // Notes and comments of the source are not imported: remove dangling anchors
            to_remove.push_back(cur);
        } else if (name == "w:sectPr") {
            std::vector<pugi::xml_node> refs;
            for (pugi::xml_node c : cur.children()) {
                if (std::strcmp(c.name(), "w:headerReference") == 0 ||
                    std::strcmp(c.name(), "w:footerReference") == 0) {
                    refs.push_back(c);
                }
            }
            for (pugi::xml_node c : refs) cur.remove_child(c);
        } else if (name == "w:ins" || name == "w:del" || name == "w:moveFrom" || name == "w:moveTo" ||
                   name == "w:rPrChange" || name == "w:pPrChange") {
            // Tracked-change ids are unique per document: give every copied revision a fresh id
            ensure_attr(cur, "w:id").set_value(dst.next_revision_id());
        } else {
            // Unhandled elements may still carry OOXML relationship attributes (OLE objects,
            // media, VML fills ...). Their relationships are not imported: drop the attribute so
            // the copy can never point at a foreign or missing relationship of the destination
            for (const char* attr : {"r:id", "r:embed", "r:link", "o:relid"}) {
                if (cur.attribute(attr)) cur.remove_attribute(attr);
            }
        }
    };

    pugi::xml_node copy = container.insert_copy_before(block, insert_pos);
    if (!copy) return 0;
    to_remove.clear();
    for_each_descendant(copy, process_node);
    process_node(copy);
    for (pugi::xml_node n : to_remove) {
        if (pugi::xml_node parent = n.parent()) parent.remove_child(n);
    }
    di.invalidate_dom_caches();
    return 1;
}

std::size_t DocumentToolkit::copy_nodes_into(Document& dst,
                                             const Document& src,
                                             const std::vector<pugi::xml_node>& blocks,
                                             pugi::xml_node position,
                                             const AppendOptions& options) {
    if (!dst.m_impl || !src.m_impl) return 0;
    CopyState st;
    prepare_copy_state(dst, src, st, options);
    // Reserve unique names for all bookmarks of the copied blocks before inserting any copy:
    // anchors referring to a bookmark located in a later block get the same renamed target
    for (pugi::xml_node block : blocks) register_copy_bookmarks(st, block);
    std::size_t copied = 0;
    for (pugi::xml_node block : blocks) {
        copied += copy_block_into(dst, src, block, position, st, options);
    }
    return copied;
}

std::size_t DocumentToolkit::copy_body_into(Document& dst,
                                            const Document& src,
                                            pugi::xml_node position,
                                            const AppendOptions& options) {
    if (!dst.m_impl || !src.m_impl || !src.m_impl->m_body) return 0;
    std::vector<pugi::xml_node> blocks;
    for (pugi::xml_node c : src.m_impl->m_body.children()) {
        if (std::strcmp(c.name(), "w:sectPr") == 0) continue;
        blocks.push_back(c);
    }
    return copy_nodes_into(dst, src, blocks, position, options);
}

std::size_t DocumentToolkit::insert_document_before(Document& dst,
                                                    pugi::xml_node position,
                                                    const Document& src) {
    return copy_body_into(dst, src, position, AppendOptions{});
}

Document DocumentToolkit::full_clone(const Document& src) {
    Document out;
    if (!src.m_impl || !out.m_impl) return out;
    const Document::Impl& si = *src.m_impl;
    Document::Impl& di = *out.m_impl;

    auto copy_xml_doc = [](pugi::xml_document& dst, const pugi::xml_document& s) {
        dst.reset();
        for (pugi::xml_node c = s.first_child(); c; c = c.next_sibling()) dst.append_copy(c);
    };
    auto copy_shared_doc = [&](const std::shared_ptr<pugi::xml_document>& s) -> std::shared_ptr<pugi::xml_document> {
        if (!s) return nullptr;
        auto d = std::make_shared<pugi::xml_document>();
        copy_xml_doc(*d, *s);
        return d;
    };

    copy_xml_doc(di.m_doc, si.m_doc);
    di.m_body = pugi::xml_node{};
    di.m_sect_pr = pugi::xml_node{};
    di.m_sect_pr_cached = false;
    if (pugi::xml_node root = find_child_by_local_name(di.m_doc, "document")) {
        di.m_body = root.child("w:body");
    }
    if (!di.m_body) di.ensure_body_initialized();

    copy_xml_doc(di.m_rels_doc, si.m_rels_doc);
    di.m_has_rels_doc = si.m_has_rels_doc;
    copy_xml_doc(di.m_content_types_doc, si.m_content_types_doc);
    di.m_has_content_types_doc = si.m_has_content_types_doc;
    copy_xml_doc(di.m_settings_doc, si.m_settings_doc);
    di.m_has_settings_doc = si.m_has_settings_doc;
    copy_xml_doc(di.m_styles_doc, si.m_styles_doc);
    di.m_has_styles_doc = si.m_has_styles_doc;
    copy_xml_doc(di.m_numbering_doc, si.m_numbering_doc);
    di.m_has_numbering_doc = si.m_has_numbering_doc;
    copy_xml_doc(di.m_footnotes_doc, si.m_footnotes_doc);
    di.m_has_footnotes_doc = si.m_has_footnotes_doc;
    copy_xml_doc(di.m_endnotes_doc, si.m_endnotes_doc);
    di.m_has_endnotes_doc = si.m_has_endnotes_doc;
    copy_xml_doc(di.m_comments_doc, si.m_comments_doc);
    di.m_has_comments_doc = si.m_has_comments_doc;
    copy_xml_doc(di.m_comments_extended_doc, si.m_comments_extended_doc);
    di.m_has_comments_extended_doc = si.m_has_comments_extended_doc;
    copy_xml_doc(di.m_core_props_doc, si.m_core_props_doc);
    di.m_has_core_props_doc = si.m_has_core_props_doc;
    copy_xml_doc(di.m_app_props_doc, si.m_app_props_doc);
    di.m_has_app_props_doc = si.m_has_app_props_doc;

    di.m_footnotes_rels_doc = copy_shared_doc(si.m_footnotes_rels_doc);
    di.m_endnotes_rels_doc = copy_shared_doc(si.m_endnotes_rels_doc);
    di.m_comments_rels_doc = copy_shared_doc(si.m_comments_rels_doc);
    di.m_footnotes_rels = si.m_footnotes_rels;
    di.m_endnotes_rels = si.m_endnotes_rels;
    di.m_comments_rels = si.m_comments_rels;

    // Header/footer entries: entries sharing one part keep sharing its copy
    std::unordered_map<const pugi::xml_document*, std::shared_ptr<pugi::xml_document>> doc_map;
    std::unordered_map<const pugi::xml_document*, std::shared_ptr<pugi::xml_document>> rels_map;
    di.m_header_footers.clear();
    di.m_header_footers.reserve(si.m_header_footers.size());
    for (const auto& hf : si.m_header_footers) {
        Document::Impl::HeaderFooterEntry dst_hf = hf;
        if (hf.xml_doc) {
            auto it = doc_map.find(hf.xml_doc.get());
            if (it == doc_map.end()) {
                it = doc_map.emplace(hf.xml_doc.get(), copy_shared_doc(hf.xml_doc)).first;
            }
            dst_hf.xml_doc = it->second;
        }
        if (hf.rels_doc) {
            auto it = rels_map.find(hf.rels_doc.get());
            if (it == rels_map.end()) {
                it = rels_map.emplace(hf.rels_doc.get(), copy_shared_doc(hf.rels_doc)).first;
            }
            dst_hf.rels_doc = it->second;
        }
        di.m_header_footers.push_back(std::move(dst_hf));
    }

    // Media: lazy entries from the source archive are materialized (the copy has no source archive)
    di.m_media.clear();
    di.m_media.reserve(si.m_media.size());
    for (const auto& m : si.m_media) {
        Document::Impl::EmbeddedMedia copy = m;
        if (copy.is_lazy_in_source && copy.data.empty()) {
            std::vector<std::uint8_t> data = src.extract_image_data(m.archive_path);
            if (!data.empty()) {
                copy.data = std::move(data);
                copy.is_lazy_in_source = false;
            }
        }
        di.m_media.push_back(std::move(copy));
    }
    di.m_charts = si.m_charts;
    di.m_hyperlinks = si.m_hyperlinks;

    di.m_removed_archive_files = si.m_removed_archive_files;
    di.m_known_rels = si.m_known_rels;
    di.m_properties = si.m_properties;
    di.m_update_fields_on_open = si.m_update_fields_on_open;
    di.m_different_odd_even = si.m_different_odd_even;
    di.m_pretty_print_xml = si.m_pretty_print_xml;
    di.m_security_limits = si.m_security_limits;

    di.m_next_docpr_id = si.m_next_docpr_id;
    di.m_next_bookmark_id = si.m_next_bookmark_id;
    di.m_next_footnote_id = si.m_next_footnote_id;
    di.m_next_endnote_id = si.m_next_endnote_id;
    di.m_next_comment_id = si.m_next_comment_id;
    di.m_next_revision_id = si.m_next_revision_id;
    di.m_next_para_id = si.m_next_para_id;
    di.m_sat_docpr_hint = si.m_sat_docpr_hint;
    di.m_sat_bookmark_hint = si.m_sat_bookmark_hint;
    di.m_sat_footnote_hint = si.m_sat_footnote_hint;
    di.m_sat_endnote_hint = si.m_sat_endnote_hint;
    di.m_sat_comment_hint = si.m_sat_comment_hint;
    di.m_sat_revision_hint = si.m_sat_revision_hint;

    di.invalidate_style_heading_cache();
    di.invalidate_numbering_cache();
    di.m_used_para_ids.clear();
    di.m_used_para_ids_ready = false;
    di.invalidate_comment_cache();
    di.invalidate_dom_caches();
    di.m_table_cache.clear();
    return out;
}

} // namespace detail

// ============================================================================
// Public Document assembly API
// ============================================================================

bool Document::append_document(const Document& other, const AppendOptions& options) {
    if (!m_impl || !other.m_impl || &other == this || !other.m_impl->m_body) {
        if (m_impl) m_impl->set_error(ErrorCode::InvalidArgument, "append_document: invalid source document");
        return false;
    }
    m_impl->ensure_body_initialized();
    (void)DocumentToolkit::copy_body_into(*this, other, pugi::xml_node{}, options);
    m_impl->invalidate_dom_caches();
    return true;
}

bool Document::append_document(const std::filesystem::path& file_path, const AppendOptions& options) {
    if (!m_impl) return false;
    Document source;
    if (!source.open(file_path)) {
        m_impl->set_error(source.last_error_code(), source.last_error(), path_to_utf8(file_path));
        return false;
    }
    return append_document(source, options);
}

Document Document::clone() const {
    Document out;
    out.create_empty();
    if (!m_impl) return out;
    out.set_properties(properties());
    if (m_impl->m_has_styles_doc) {
        const std::string lang = language();
        if (!lang.empty()) out.set_language(lang);
    }
    if (m_impl->m_body) {
        (void)DocumentToolkit::copy_body_into(out, *this, pugi::xml_node{}, AppendOptions{});
        if (pugi::xml_node src_sect = m_impl->find_sect_pr()) {
            pugi::xml_node dst_sect = out.m_impl->ensure_sect_pr();
            for (pugi::xml_node c = dst_sect.first_child(); c;) {
                pugi::xml_node next = c.next_sibling();
                dst_sect.remove_child(c);
                c = next;
            }
            for (pugi::xml_attribute a = src_sect.first_attribute(); a; a = a.next_attribute()) {
                ensure_attr(dst_sect, a.name()).set_value(a.value());
            }
            for (pugi::xml_node c : src_sect.children()) dst_sect.append_copy(c);
            strip_section_references(dst_sect);
            sort_sect_pr(dst_sect);
        }
    }
    out.m_impl->invalidate_dom_caches();
    return out;
}

std::vector<Document> Document::split_by_sections() const {
    std::vector<Document> parts;
    if (!m_impl || !m_impl->m_body) return parts;

    struct SectionGroup {
        std::vector<pugi::xml_node> blocks;
        pugi::xml_node sect_pr;
        bool inline_sect = false;
    };
    std::vector<SectionGroup> groups;
    SectionGroup current;

    auto finish_group = [&](pugi::xml_node sect, bool inline_sect) {
        current.sect_pr = sect;
        current.inline_sect = inline_sect;
        groups.push_back(std::move(current));
        current = SectionGroup{};
    };

    for (pugi::xml_node c : m_impl->m_body.children()) {
        if (std::strcmp(c.name(), "w:sectPr") == 0) {
            finish_group(c, false);
            break;
        }
        current.blocks.push_back(c);
        if (std::strcmp(c.name(), "w:p") == 0) {
            if (pugi::xml_node pPr = c.child("w:pPr")) {
                if (pugi::xml_node sect = pPr.child("w:sectPr")) {
                    finish_group(sect, true);
                }
            }
        }
    }
    if (!current.blocks.empty()) finish_group(pugi::xml_node{}, false);

    for (const SectionGroup& group : groups) {
        if (group.blocks.empty() && !group.sect_pr) continue;
        Document part;
        part.create_empty();
        part.set_properties(properties());
        if (m_impl->m_has_styles_doc) {
            const std::string lang = language();
            if (!lang.empty()) part.set_language(lang);
        }
        (void)DocumentToolkit::copy_nodes_into(part, *this, group.blocks, pugi::xml_node{}, AppendOptions{});

        // The inline section break paragraph becomes the last paragraph of the part: its
        // w:pPr/w:sectPr (and header/footer references) is removed and replaced by the part's
        // trailing w:sectPr carrying the same section properties
        if (group.inline_sect) {
            pugi::xml_node last = part.m_impl->m_body.last_child();
            while (last && std::strcmp(last.name(), "w:sectPr") == 0) last = last.previous_sibling();
            if (last && std::strcmp(last.name(), "w:p") == 0) {
                if (pugi::xml_node pPr = last.child("w:pPr")) pPr.remove_child("w:sectPr");
            }
        }

        if (group.sect_pr) {
            pugi::xml_node dst_sect = part.m_impl->ensure_sect_pr();
            for (pugi::xml_node c = dst_sect.first_child(); c;) {
                pugi::xml_node next = c.next_sibling();
                dst_sect.remove_child(c);
                c = next;
            }
            for (pugi::xml_attribute a = group.sect_pr.first_attribute(); a; a = a.next_attribute()) {
                ensure_attr(dst_sect, a.name()).set_value(a.value());
            }
            for (pugi::xml_node c : group.sect_pr.children()) dst_sect.append_copy(c);
            strip_section_references(dst_sect);
            sort_sect_pr(dst_sect);
        }
        part.m_impl->invalidate_dom_caches();
        parts.push_back(std::move(part));
    }
    return parts;
}

} // namespace ooxpress
