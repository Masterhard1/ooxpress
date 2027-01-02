// Loading DOCX: Document::open / open_from_memory / create_empty and
// Document::Impl::load_from_zip_reader (deserialization of all OPC parts).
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

constexpr void advance_int_id_counter(int& counter, int observed) noexcept {
    if (observed > 0 && observed < kMaxAcceptedIntId && observed >= counter) {
        counter = observed + 1;
    }
}

constexpr void advance_docpr_id_counter(std::size_t& counter, std::size_t observed) noexcept {
    if (observed > 0 && observed <= kMaxAcceptedDocPrId && observed >= counter) {
        counter = observed + 1;
    }
}

[[nodiscard]] std::string to_word_relative_target(std::string_view resolved_archive_path) {
    if (resolved_archive_path.starts_with("word/")) {
        return std::string(resolved_archive_path.substr(5));
    }
    return std::format("../{}", resolved_archive_path);
}

constexpr std::string_view kWmlNamespace =
    "http://schemas.openxmlformats.org/wordprocessingml/2006/main";

[[nodiscard]] const char* canonical_prefix_for_namespace(std::string_view uri) noexcept {
    if (uri == kWmlNamespace) return "w";
    if (uri == "http://schemas.openxmlformats.org/officeDocument/2006/relationships") return "r";
    if (uri == "http://schemas.openxmlformats.org/officeDocument/2006/math") return "m";
    if (uri == "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing") return "wp";
    if (uri == "http://schemas.openxmlformats.org/drawingml/2006/main") return "a";
    if (uri == "http://schemas.openxmlformats.org/drawingml/2006/picture") return "pic";
    if (uri == "http://schemas.openxmlformats.org/drawingml/2006/chart") return "c";
    if (uri == "urn:schemas-microsoft-com:vml") return "v";
    if (uri == "urn:schemas-microsoft-com:office:office") return "o";
    if (uri == "urn:schemas-microsoft-com:office:word") return "w10";
    if (uri == "http://schemas.microsoft.com/office/word/2010/wordprocessingShape") return "wps";
    if (uri == "http://schemas.openxmlformats.org/markup-compatibility/2006") return "mc";
    return nullptr;
}

struct NamespaceScope {
    std::string default_ns;
    StringMap<std::string> prefixes;
};

// A valid DOCX may declare OOXML namespaces as the default namespace (<document xmlns="...wml...">
// instead of <w:document>) or under arbitrary prefixes (ns0:document, wml:body, ...). The whole library
// matches literal canonical qnames ("w:*", "r:*", "m:*", ...), so such documents opened "empty" or lost
// parts of their content. Normalization resolves every element/attribute qname through the in-scope
// namespace declarations at load time and rewrites known OOXML namespaces to canonical prefixes.
// Unprefixed attributes of WordprocessingML elements are treated as w:* (w:val etc.). The canonical
// xmlns declarations needed after renaming are added to the root element. The DOM (and the save
// round-trip) then uses the same prefixed qnames as all other documents.
void normalize_namespaces(pugi::xml_document& doc) {
    pugi::xml_node root;
    for (pugi::xml_node n = doc.first_child(); n; n = n.next_sibling()) {
        if (n.type() == pugi::node_element) {
            root = n;
            break;
        }
    }
    if (!root) return;

    std::unordered_map<std::string, std::string> used_prefixes; // canonical prefix -> namespace URI

    auto has_declarations = [](pugi::xml_node node) {
        for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
            const std::string_view an = a.name();
            if (an == "xmlns" || an.starts_with("xmlns:")) return true;
        }
        return false;
    };
    auto make_scope = [](pugi::xml_node node,
                         const std::shared_ptr<const NamespaceScope>& parent) -> std::shared_ptr<const NamespaceScope> {
        auto scope = std::make_shared<NamespaceScope>(parent ? *parent : NamespaceScope{});
        for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
            const std::string_view an = a.name();
            if (an == "xmlns") {
                scope->default_ns = a.as_string();
            } else if (an.starts_with("xmlns:")) {
                scope->prefixes[std::string(an.substr(6))] = a.as_string();
            }
        }
        return scope;
    };

    struct PendingNode {
        pugi::xml_node node;
        std::shared_ptr<const NamespaceScope> scope; // inherited scope before this node's declarations
    };
    const auto root_scope = std::make_shared<NamespaceScope>();
    std::vector<PendingNode> stack;
    stack.push_back(PendingNode{root, root_scope});

    while (!stack.empty()) {
        PendingNode item = std::move(stack.back());
        stack.pop_back();
        pugi::xml_node node = item.node;
        // The scope object is shared by all descendants until another xmlns declaration appears:
        // ordinary documents with declarations only on the root allocate nothing per element
        std::shared_ptr<const NamespaceScope> scope = has_declarations(node)
            ? make_scope(node, item.scope)
            : std::move(item.scope);

        const std::string_view qname = node.name();
        const std::size_t colon = qname.find(':');
        const std::string_view orig_prefix = colon == std::string_view::npos ? std::string_view{} : qname.substr(0, colon);
        const std::string_view local = colon == std::string_view::npos ? qname : qname.substr(colon + 1);
        std::string_view elem_ns;
        if (orig_prefix.empty()) {
            elem_ns = scope->default_ns;
        } else if (auto it = scope->prefixes.find(orig_prefix); it != scope->prefixes.end()) {
            elem_ns = it->second;
        }
        if (const char* canonical = elem_ns.empty() ? nullptr : canonical_prefix_for_namespace(elem_ns)) {
            if (orig_prefix != canonical) {
                const std::string new_name = std::format("{}:{}", canonical, local);
                node.set_name(new_name.c_str());
                used_prefixes.emplace(canonical, std::string(elem_ns));
            }
        }

        for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
            const std::string_view an = a.name();
            if (an.empty() || an == "xmlns" || an.starts_with("xmlns:") || an.starts_with("xml:")) continue;
            const std::size_t acolon = an.find(':');
            if (acolon == std::string_view::npos) {
                if (elem_ns == kWmlNamespace) {
                    const std::string new_attr = std::format("w:{}", an);
                    a.set_name(new_attr.c_str());
                    used_prefixes.emplace("w", std::string(kWmlNamespace));
                }
                continue;
            }
            const std::string_view aprefix = an.substr(0, acolon);
            const std::string_view alocal = an.substr(acolon + 1);
            auto it = scope->prefixes.find(aprefix);
            if (it == scope->prefixes.end()) continue;
            if (const char* canonical = canonical_prefix_for_namespace(it->second)) {
                if (aprefix != canonical) {
                    const std::string new_attr = std::format("{}:{}", canonical, alocal);
                    a.set_name(new_attr.c_str());
                    used_prefixes.emplace(canonical, it->second);
                }
            }
        }

        for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) {
            if (c.type() == pugi::node_element) {
                stack.push_back(PendingNode{c, scope});
            }
        }
    }

    for (const auto& [prefix, uri] : used_prefixes) {
        const std::string attr_name = std::format("xmlns:{}", prefix);
        if (!root.attribute(attr_name.c_str())) {
            root.append_attribute(attr_name.c_str()) = uri.c_str();
        }
    }
}
} // namespace

void Document::Impl::ensure_namespaces() {
    pugi::xml_node root = ensure_root_element(m_doc, "w:document", "document");
    ensure_part_root_namespaces(root);
}

void Document::Impl::ensure_body_initialized() {
    if (!m_body) {
        pugi::xml_node root = ensure_root_element(m_doc, "w:document", "document");
        m_body = root.child("w:body");
        if (!m_body) {
            m_body = root.append_child("w:body");
        }
        ensure_namespaces();
    }
}

void Document::Impl::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    std::lock_guard<std::mutex> lock(m_error_mutex);
    m_last_error_info.code = code;
    m_last_error_info.message = msg;
    m_last_error_info.target_path = target;
    m_last_error_info.system_code = sys_code;
    // Atomic copy for non-blocking reads in last_error_code()
    m_last_error_code.store(code, std::memory_order_release);
}

void Document::Impl::reset_state() {
    rotate_anchor();
    set_error(ErrorCode::Success, "");
    // A failed open()/open_from_memory() must not leave a previously bound save path behind:
    // save() without an explicit path would silently overwrite a file that was not opened
    m_source_path.clear();
    m_doc.reset();
    m_body = pugi::xml_node{};
    invalidate_dom_caches();
    m_header_footers.clear();
    m_footnotes_rels.clear();
    m_endnotes_rels.clear();
    m_comments_rels.clear();
    m_footnotes_rels_doc.reset();
    m_endnotes_rels_doc.reset();
    m_comments_rels_doc.reset();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_removed_archive_files.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_styles_doc.reset();
    m_has_styles_doc = false;
    invalidate_style_heading_cache();
    m_footnotes_doc.reset();
    m_has_footnotes_doc = false;
    m_endnotes_doc.reset();
    m_has_endnotes_doc = false;
    m_comments_doc.reset();
    m_has_comments_doc = false;
    m_comments_extended_doc.reset();
    m_has_comments_extended_doc = false;
    m_next_para_id = 0x2A000000U;
    m_used_para_ids.clear();
    m_used_para_ids_ready = false;
    invalidate_comment_cache();
    m_core_props_doc.reset();
    m_has_core_props_doc = false;
    m_app_props_doc.reset();
    m_has_app_props_doc = false;
    m_properties = DocProperties{};
    m_update_fields_on_open = false;
    m_numbering_doc.reset();
    m_has_numbering_doc = false;
    invalidate_numbering_cache();
    m_next_docpr_id = 100;
    m_next_bookmark_id = 1;
    m_next_footnote_id = 1;
    m_next_endnote_id = 1;
    m_next_comment_id = 1;
    m_next_revision_id = 1;
    m_sat_docpr_hint = 100;
    m_sat_bookmark_hint = 1;
    m_sat_footnote_hint = 1;
    m_sat_endnote_hint = 1;
    m_sat_comment_hint = 1;
    m_sat_revision_hint = 1;
    m_different_odd_even = false;
}

bool Document::Impl::load_from_zip_reader(ZipReaderGuard& reader, std::string_view source_label) {
    const mz_uint num_entries = mz_zip_reader_get_num_files(reader.ptr());
    if (num_entries > m_security_limits.max_archive_entries) {
        set_error(ErrorCode::DecompressionLimitExceeded,
                  "zip archive file count limit exceeded",
                  source_label);
        return false;
    }

    auto extract_xml_part = [&](const char* archive_path, pugi::xml_document& target_doc, bool mandatory) -> bool {
        int idx = reader.locate_file(archive_path);
        if (idx < 0) {
            if (mandatory) {
                set_error(ErrorCode::MissingDocumentXml,
                          std::format("missing required file {} in archive", archive_path),
                          source_label);
            }
            return false;
        }
        std::size_t sz = 0;
        ErrorCode err = ErrorCode::Success;
        std::string err_msg;
        ExtractedPartBuffer buf = reader.extract_part_safe(idx, m_security_limits, sz, err, err_msg);
        if (!buf) {
            set_error(err, err_msg, source_label);
            return false;
        }
        const auto* part_bytes = static_cast<const unsigned char*>(buf.get());
        const bool utf16_bom = sz >= 2 && ((part_bytes[0] == 0xFF && part_bytes[1] == 0xFE) ||
                                           (part_bytes[0] == 0xFE && part_bytes[1] == 0xFF));
        const bool utf16_decl_without_bom = sz >= 4 &&
            ((part_bytes[0] == '<' && part_bytes[1] == 0 && part_bytes[2] == '?' && part_bytes[3] == 0) ||
             (part_bytes[0] == 0 && part_bytes[1] == '<' && part_bytes[2] == 0 && part_bytes[3] == '?'));
        if (utf16_bom || utf16_decl_without_bom) {
            set_error(ErrorCode::XmlParseError,
                      std::format("XML part is encoded in UTF-16, which is not supported (expected UTF-8): {}", archive_path),
                      source_label);
            return false;
        }
        pugi::xml_parse_result res = target_doc.load_buffer(
            buf.get(), sz, pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single);
        if (!res) {
            set_error(ErrorCode::XmlParseError, res.description(), source_label);
            return false;
        }
        normalize_namespaces(target_doc);
        return true;
    };

    if (!extract_xml_part("word/document.xml", m_doc, /*mandatory=*/true)) {
        return false;
    }

    pugi::xml_node doc_root = find_child_by_local_name(m_doc, "document");
    m_body = doc_root ? find_child_by_local_name(doc_root, "body") : pugi::xml_node{};
    invalidate_dom_caches();
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "w:document/w:body element not found", source_label);
        return false;
    }
    ensure_namespaces();

    auto try_load_optional_xml = [&](const char* path, pugi::xml_document& doc_out, bool& flag_out) -> bool {
        int idx = reader.locate_file(path);
        if (idx < 0) return true;
        if (!extract_xml_part(path, doc_out, /*mandatory=*/false)) {
            return false;
        }
        flag_out = true;
        return true;
    };

    // Loads the chart's own relationships part (word/charts/_rels/chartN.xml.rels) and the
    // embedded workbook (word/embeddings/*.xlsx) it points to. The in-memory chart record needs
    // both to survive paths that build a new package without the source archive (clone, append,
    // compare, split), otherwise Word reports the resulting document as corrupted.
    auto load_chart_workbook = [&](EmbeddedChart& ch) -> bool {
        const std::filesystem::path chart_path(ch.archive_path);
        const std::string base_dir = chart_path.parent_path().empty()
            ? std::string("word/charts")
            : path_to_utf8(chart_path.parent_path());
        const std::string rels_path = std::format("{}/_rels/{}.rels", base_dir,
                                                  path_to_utf8(chart_path.filename()));
        if (reader.locate_file(rels_path) < 0) return true;
        pugi::xml_document rels_doc;
        if (!extract_xml_part(rels_path.c_str(), rels_doc, /*mandatory=*/false)) return false;
        ch.rels_xml = serialize_xml_doc(rels_doc, 1024, false);
        pugi::xml_node rels_root = find_child_by_local_name(rels_doc, "Relationships");
        for (pugi::xml_node r : rels_root.children()) {
            if (local_name(r.name()) != "Relationship") continue;
            const std::string rtype = r.attribute("Type").as_string();
            const std::string rmode = r.attribute("TargetMode").as_string();
            if (rmode == "External" || !rtype.ends_with("/package")) continue;
            const std::string rtarget = r.attribute("Target").as_string();
            std::string resolved;
            if (!resolve_safe_opc_target(rtarget, base_dir, resolved)) {
                set_error(ErrorCode::SecurityViolation,
                          std::format("unsafe target path in chart relationships {}: {}", rels_path, rtarget),
                          source_label);
                return false;
            }
            const int wb_idx = reader.locate_file(resolved);
            if (wb_idx < 0) continue;
            std::size_t wb_sz = 0;
            ErrorCode wb_err = ErrorCode::Success;
            std::string wb_err_msg;
            ExtractedPartBuffer wb_buf = reader.extract_part_safe(wb_idx, m_security_limits, wb_sz, wb_err, wb_err_msg);
            if (!wb_buf) {
                set_error(wb_err, wb_err_msg, source_label);
                return false;
            }
            ch.workbook_rel_id = r.attribute("Id").as_string();
            ch.workbook_archive_path = resolved;
            ch.workbook_target = rtarget;
            const auto* wb_ptr = static_cast<const std::uint8_t*>(wb_buf.get());
            ch.workbook_data.assign(wb_ptr, wb_ptr + wb_sz);
            return true;
        }
        return true;
    };

    if (!try_load_optional_xml("[Content_Types].xml", m_content_types_doc, m_has_content_types_doc)) return false;
    if (!try_load_optional_xml("word/settings.xml", m_settings_doc, m_has_settings_doc)) return false;
    if (!try_load_optional_xml("word/styles.xml", m_styles_doc, m_has_styles_doc)) return false;
    if (!try_load_optional_xml("word/numbering.xml", m_numbering_doc, m_has_numbering_doc)) return false;
    if (!try_load_optional_xml("word/footnotes.xml", m_footnotes_doc, m_has_footnotes_doc)) return false;
    if (!try_load_optional_xml("word/endnotes.xml", m_endnotes_doc, m_has_endnotes_doc)) return false;
    if (!try_load_optional_xml("word/comments.xml", m_comments_doc, m_has_comments_doc)) return false;
    if (!try_load_optional_xml("word/commentsExtended.xml", m_comments_extended_doc, m_has_comments_extended_doc)) return false;
    if (!try_load_optional_xml("docProps/core.xml", m_core_props_doc, m_has_core_props_doc)) return false;
    if (!try_load_optional_xml("docProps/app.xml", m_app_props_doc, m_has_app_props_doc)) return false;

    // Load .rels for footnotes, endnotes, comments, and headers/footers to preserve
    // them on Round-Trip. The .rels path and base for relative Targets are built from the ACTUAL
    // part directory (ECMA-376 Part 2): word/headers/header1.xml -> word/headers/_rels/header1.xml.rels,
    // Target "media/image1.png" is resolved relative to word/headers
    auto try_load_secondary_rels = [&](std::string_view owner_part,
                                       std::shared_ptr<pugi::xml_document>& out_doc) -> bool {
        const std::filesystem::path part_fs_path(owner_part);
        const std::string base_dir = part_fs_path.parent_path().empty()
            ? std::string("word")
            : path_to_utf8(part_fs_path.parent_path());
        const std::string rels_path = std::format(
            "{}/_rels/{}.rels", base_dir, path_to_utf8(part_fs_path.filename()));

        int idx = reader.locate_file(rels_path);
        if (idx < 0) return true;
        auto doc_ptr = std::make_shared<pugi::xml_document>();
        if (!extract_xml_part(rels_path.c_str(), *doc_ptr, /*mandatory=*/false)) {
            return false;
        }
        pugi::xml_node rels_root = find_child_by_local_name(*doc_ptr, "Relationships");
        for (pugi::xml_node r : rels_root.children()) {
            if (local_name(r.name()) != "Relationship") continue;
            std::string rid = r.attribute("Id").as_string();
            std::string rtype = r.attribute("Type").as_string();
            std::string rtarget = r.attribute("Target").as_string();
            std::string rmode = r.attribute("TargetMode").as_string();

            std::string resolved;
            if (rmode != "External") {
                if (!resolve_safe_opc_target(rtarget, base_dir, resolved)) {
                    set_error(ErrorCode::SecurityViolation,
                              std::format("unsafe target path in relationships {}: {}", rels_path, rtarget),
                              source_label);
                    return false;
                }
            }
            const std::size_t rid_num = extract_max_numeric_id(rid);
            advance_docpr_id_counter(m_next_docpr_id, rid_num);
            // The numeric index of Target ("media/image100.png" -> 100) also advances the uid counter:
            // otherwise the next add_image_from_memory would generate a taken path and silently overwrite
            // an image of a secondary part on save
            const std::size_t tgt_num = extract_max_numeric_id(rtarget);
            advance_docpr_id_counter(m_next_docpr_id, tgt_num);

            m_known_rels[make_scoped_rel_key(owner_part, rid)] = rtarget;
            if (!m_known_rels.contains(rid)) {
                m_known_rels[rid] = rtarget;
            }
            if (rmode != "External" && rtype.ends_with("/image")) {
                // A relationship may point to a part missing from the archive (dangling image rel).
                // Word opens and re-saves such documents, but a lazy media entry without a source
                // file would make every save() fail with MediaReadFailed (M-2): skip the missing
                // part so open() and save() stay consistent — the relationship remains "dangling"
                // exactly as in the source package
                if (reader.locate_file(resolved) >= 0) {
                    EmbeddedMedia m;
                    m.owner_part = std::string(owner_part);
                    m.rel_id = rid;
                    m.archive_path = resolved;
                    m.target_in_word = to_word_relative_target(resolved);
                    m.filename = path_to_utf8(std::filesystem::path(resolved).filename());
                    m.extension = sanitize_media_extension(path_to_utf8(std::filesystem::path(resolved).extension()));
                    m.content_type = mime_type_for_extension(m.extension);
                    m.is_lazy_in_source = true;
                    m.in_secondary_part = true;
                    m_media.push_back(std::move(m));
                }
            } else if (rmode != "External" && rtype.ends_with("/chart")) {
                // Charts of secondary parts also survive a round-trip: without loading /chart
                // the part is lost from m_charts, extract_chart_data is empty, and the archive is littered with
                // orphaned word/charts/chartN.xml and <Override> in [Content_Types].xml
                EmbeddedChart ch;
                ch.owner_part = std::string(owner_part);
                ch.rel_id = rid;
                ch.archive_path = resolved;
                ch.target_in_word = to_word_relative_target(resolved);
                ch.in_secondary_part = true;
                int ch_idx = reader.locate_file(ch.archive_path);
                if (ch_idx >= 0) {
                    std::size_t ch_sz = 0;
                    ErrorCode err = ErrorCode::Success;
                    std::string err_msg;
                    ExtractedPartBuffer ch_buf = reader.extract_part_safe(ch_idx, m_security_limits, ch_sz, err, err_msg);
                    if (!ch_buf) {
                        set_error(err, err_msg, source_label);
                        return false;
                    }
                    std::string_view raw_chart_xml(static_cast<const char*>(ch_buf.get()), ch_sz);
                    if (is_valid_utf8_xml(raw_chart_xml)) {
                        ch.xml_content.assign(raw_chart_xml);
                    } else {
                        ch.xml_content = sanitize_utf8_xml(raw_chart_xml);
                    }
                    ch.parsed = parse_chart_xml(ch.xml_content);
                    ch.parsed.width_px = ch.width_px;
                    ch.parsed.height_px = ch.height_px;
                    if (!load_chart_workbook(ch)) return false;
                    m_charts.push_back(std::move(ch));
                }
            }
        }
        out_doc = std::move(doc_ptr);
        return true;
    };

    if (m_has_footnotes_doc && !try_load_secondary_rels("word/footnotes.xml", m_footnotes_rels_doc)) {
        return false;
    }
    if (m_has_endnotes_doc && !try_load_secondary_rels("word/endnotes.xml", m_endnotes_rels_doc)) {
        return false;
    }
    if (m_has_comments_doc && !try_load_secondary_rels("word/comments.xml", m_comments_rels_doc)) {
        return false;
    }

    if (m_has_settings_doc) {
        if (pugi::xml_node settings_root = find_child_by_local_name(m_settings_doc, "settings")) {
            if (check_openxml_toggle(find_child_by_local_name(settings_root, "evenAndOddHeaders"))) {
                m_different_odd_even = true;
            }
            if (check_openxml_toggle(find_child_by_local_name(settings_root, "updateFields"))) {
                m_update_fields_on_open = true;
            }
        }
    }

    if (m_has_core_props_doc) {
        if (pugi::xml_node cp = find_child_by_local_name(m_core_props_doc, "coreProperties")) {
            // Fields missing in the source document are reset to an empty value,
            // so as not to overwrite metadata with "ooxpress" defaults on save.
            if (pugi::xml_node n = find_child_by_local_name(cp, "title"))          m_properties.title = n.child_value();
            else m_properties.title.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "subject"))        m_properties.subject = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "creator"))        m_properties.author = n.child_value();
            else m_properties.author.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "keywords"))       m_properties.keywords = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "description"))    m_properties.description = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "lastModifiedBy")) m_properties.last_modified_by = n.child_value();
            else m_properties.last_modified_by.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "revision"))       m_properties.revision = n.text().as_int(1);
            if (pugi::xml_node n = find_child_by_local_name(cp, "category"))       m_properties.category = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "created"))        m_properties.created_iso8601 = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "modified"))       m_properties.modified_iso8601 = n.child_value();
        }
    }

    if (m_has_app_props_doc) {
        if (pugi::xml_node ap = find_child_by_local_name(m_app_props_doc, "Properties")) {
            if (pugi::xml_node n = find_child_by_local_name(ap, "Company"))     m_properties.company = n.child_value();
            else m_properties.company.clear();
            // Missing fields are reset to empty, not left at the "ooxpress"/"1.0000" defaults (L-1)
            if (pugi::xml_node n = find_child_by_local_name(ap, "Application")) m_properties.application = n.child_value();
            else m_properties.application.clear();
            if (pugi::xml_node n = find_child_by_local_name(ap, "AppVersion"))  m_properties.app_version = n.child_value();
            else m_properties.app_version.clear();
        }
    }

    // One iterative pass over m_body instead of recursive XPath to collect bookmark IDs, docPr, sectPr, and chart sizes
    StringMap<HeaderFooterType> hf_type_by_rid;
    StringMap<std::pair<double, double>> chart_size_by_rid;

    auto scan_ids_in_subtree = [&](pugi::xml_node root) {
        for_each_descendant(root, [&](pugi::xml_node cur) {
            std::string_view name = cur.name();
            if (name == "w:bookmarkStart") {
                const int bm_id = cur.attribute("w:id").as_int(0);
                advance_int_id_counter(m_next_bookmark_id, bm_id);
            } else if (name == "wp:docPr" || name == "pic:cNvPr") {
                const std::size_t did = cur.attribute("id").as_ullong(0);
                advance_docpr_id_counter(m_next_docpr_id, did);
            } else if (name == "w:ins" || name == "w:del" || name == "w:moveFrom" || name == "w:moveTo" ||
                       name == "w:rPrChange" || name == "w:pPrChange") {
                advance_int_id_counter(m_next_revision_id, cur.attribute("w:id").as_int(0));
            } else if (name == "w:headerReference" || name == "w:footerReference") {
                std::string_view rid = cur.attribute("r:id").as_string();
                if (!rid.empty()) {
                    std::string_view t = cur.attribute("w:type").as_string();
                    HeaderFooterType hft = HeaderFooterType::Default;
                    if (t == "first") hft = HeaderFooterType::FirstPage;
                    else if (t == "even") hft = HeaderFooterType::EvenPages;
                    hf_type_by_rid[std::string(rid)] = hft;
                }
            } else if (name == "c:chart") {
                std::string_view rid = cur.attribute("r:id").as_string();
                if (!rid.empty() && !chart_size_by_rid.contains(rid)) {
                    pugi::xml_node parent_run = cur.parent();
                    while (parent_run && std::strcmp(parent_run.name(), "w:r") != 0) {
                        parent_run = parent_run.parent();
                    }
                    if (parent_run) {
                        TextRun tr(to_handle(parent_run), m_self->self_anchor());
                        ChartInfo ci = tr.chart_info();
                        if (ci.width_px > 0.0 && ci.height_px > 0.0) {
                            chart_size_by_rid[std::string(rid)] = {ci.width_px, ci.height_px};
                        }
                    }
                }
            }
        });
    };
    scan_ids_in_subtree(m_body);

    if (m_has_footnotes_doc) {
        for (pugi::xml_node fn : m_footnotes_doc.child("w:footnotes").children("w:footnote")) {
            const int id = fn.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_footnote_id, id);
        }
        scan_ids_in_subtree(m_footnotes_doc);
    }
    if (m_has_endnotes_doc) {
        for (pugi::xml_node en : m_endnotes_doc.child("w:endnotes").children("w:endnote")) {
            const int id = en.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_endnote_id, id);
        }
        scan_ids_in_subtree(m_endnotes_doc);
    }
    if (m_has_comments_doc) {
        for (pugi::xml_node cm : m_comments_doc.child("w:comments").children("w:comment")) {
            const int id = cm.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_comment_id, id);
        }
        scan_ids_in_subtree(m_comments_doc);
    }

    if (!try_load_optional_xml("word/_rels/document.xml.rels", m_rels_doc, m_has_rels_doc)) return false;
    if (m_has_rels_doc) {
        pugi::xml_node rels_root = find_child_by_local_name(m_rels_doc, "Relationships");
        for (pugi::xml_node rel : rels_root.children()) {
            if (local_name(rel.name()) != "Relationship") continue;
            std::string id = rel.attribute("Id").as_string();
            std::string type = rel.attribute("Type").as_string();
            std::string target = rel.attribute("Target").as_string();
            std::string mode = rel.attribute("TargetMode").as_string();

            std::string resolved_path;
            if (mode != "External") {
                if (!resolve_safe_opc_target(target, "word", resolved_path)) {
                    set_error(ErrorCode::SecurityViolation,
                              std::format("unsafe target path in OPC relationships: {}", target),
                              source_label);
                    return false;
                }
            }

            m_known_rels[make_scoped_rel_key(kMainDocPart, id)] = target;
            m_known_rels[id] = target;
            const std::size_t id_num = extract_max_numeric_id(id);
            advance_docpr_id_counter(m_next_docpr_id, id_num);
            const std::size_t tgt_num = extract_max_numeric_id(target);
            advance_docpr_id_counter(m_next_docpr_id, tgt_num);

            if (mode == "External" && type.ends_with("/hyperlink")) {
                m_hyperlinks.push_back({std::string(kMainDocPart), id, target, false});
            } else if (mode != "External" && type.ends_with("/image")) {
                // Dangling image relationship (the part is missing from the archive): do not
                // register the media as a lazy part, otherwise save() would fail with
                // MediaReadFailed on a file Word opens without complaints (M-2)
                if (reader.locate_file(resolved_path) >= 0) {
                    EmbeddedMedia m;
                    m.owner_part = std::string(kMainDocPart);
                    m.rel_id = id;
                    m.archive_path = resolved_path;
                    m.target_in_word = to_word_relative_target(resolved_path);
                    m.filename = path_to_utf8(std::filesystem::path(resolved_path).filename());
                    m.extension = sanitize_media_extension(path_to_utf8(std::filesystem::path(resolved_path).extension()));
                    m.content_type = mime_type_for_extension(m.extension);
                    m.is_lazy_in_source = true;
                    m_media.push_back(std::move(m));
                }
            } else if (type.ends_with("/header") || type.ends_with("/footer")) {
                HeaderFooterEntry hf;
                hf.is_header = type.ends_with("/header");
                hf.rel_id = id;
                hf.archive_path = resolved_path;
                hf.filename = to_word_relative_target(resolved_path);
                if (auto it = hf_type_by_rid.find(id); it != hf_type_by_rid.end()) {
                    hf.type = it->second;
                }

                // Several relationships (with different rIds) may legitimately point to the same
                // header/footer part. Such a record shares the DOM and .rels with the already loaded one: edits via
                // any of the relationships are visible to the others, and on save the part is written to the archive once
                // (duplicate entry names are treated as archive corruption by strict ZIP parsers)
                const HeaderFooterEntry* shared_entry = nullptr;
                for (const auto& existing : m_header_footers) {
                    if (existing.is_header == hf.is_header &&
                        existing.archive_path == resolved_path && existing.xml_doc) {
                        shared_entry = &existing;
                        break;
                    }
                }

                if (shared_entry) {
                    hf.xml_doc = shared_entry->xml_doc;
                    hf.rels_doc = shared_entry->rels_doc;
                    m_header_footers.push_back(std::move(hf));
                } else {
                    hf.xml_doc = std::make_shared<pugi::xml_document>();
                    int hf_idx = reader.locate_file(hf.archive_path);
                    if (hf_idx >= 0) {
                        if (!extract_xml_part(hf.archive_path.c_str(), *hf.xml_doc, /*mandatory=*/false)) {
                            return false;
                        }
                        if (!try_load_secondary_rels(hf.archive_path, hf.rels_doc)) {
                            return false;
                        }
                        scan_ids_in_subtree(*hf.xml_doc);
                        m_header_footers.push_back(std::move(hf));
                    }
                }
            } else if (type.ends_with("/chart")) {
                EmbeddedChart ch;
                ch.owner_part = std::string(kMainDocPart);
                ch.rel_id = id;
                ch.archive_path = resolved_path;
                ch.target_in_word = to_word_relative_target(resolved_path);
                int ch_idx = reader.locate_file(ch.archive_path);
                if (ch_idx >= 0) {
                    std::size_t ch_sz = 0;
                    ErrorCode err = ErrorCode::Success;
                    std::string err_msg;
                    ExtractedPartBuffer ch_buf = reader.extract_part_safe(ch_idx, m_security_limits, ch_sz, err, err_msg);
                    if (!ch_buf) {
                        set_error(err, err_msg, source_label);
                        return false;
                    }
                    std::string_view raw_chart_xml(static_cast<const char*>(ch_buf.get()), ch_sz);
                    if (is_valid_utf8_xml(raw_chart_xml)) {
                        ch.xml_content.assign(raw_chart_xml);
                    } else {
                        ch.xml_content = sanitize_utf8_xml(raw_chart_xml);
                    }
                    if (auto it = chart_size_by_rid.find(id); it != chart_size_by_rid.end()) {
                        ch.width_px = it->second.first;
                        ch.height_px = it->second.second;
                    }
                    ch.parsed = parse_chart_xml(ch.xml_content);
                    ch.parsed.width_px = ch.width_px;
                    ch.parsed.height_px = ch.height_px;
                    if (!load_chart_workbook(ch)) return false;
                    m_charts.push_back(std::move(ch));
                }
            }
        }
    }

    ensure_min_drawing_id(m_next_docpr_id);
    ensure_min_bookmark_id(m_next_bookmark_id);

    set_error(ErrorCode::Success, "");
    return true;
}

bool Document::open(const std::filesystem::path& file_path) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_memory_archive.clear();

    const std::string path_u8 = path_to_utf8(file_path);
    std::error_code fs_ec;
    if (!std::filesystem::exists(file_path, fs_ec)) {
        m_impl->set_error(ErrorCode::FileNotFound, "no such file", path_u8, ENOENT);
        return false;
    }

    // A directory is not a "corrupted archive" but a separate situation: a separate error code
    if (std::filesystem::is_directory(file_path, fs_ec)) {
        m_impl->set_error(ErrorCode::NotAFile, "path is a directory, not a docx file", path_u8, 0);
        return false;
    }

    ZipReaderGuard reader;
    // errno could remain from previous calls (e.g. from file_size inside open_file,
    // failing before fopen): without resetting, FileAccessDenied was set from a foreign error code
    errno = 0;
    if (!reader.open_file(file_path)) {
        // A file locked by another program (e.g. open in Word) gives EACCES/EBUSY —
        // this is a file access denial, not a corrupted ZIP archive.
        const int open_errno = errno;
        const bool access_problem = (open_errno == EACCES) ||
                                    (open_errno == EAGAIN) ||
                                    (open_errno == EWOULDBLOCK)
#if defined(EBUSY)
                                    || (open_errno == EBUSY)
#endif
            ;
        if (access_problem) {
            m_impl->set_error(ErrorCode::FileAccessDenied,
                              "failed to open docx file (access denied or file is in use by another program)",
                              path_u8,
                              open_errno);
            return false;
        }
        m_impl->set_error(ErrorCode::InvalidZipArchive,
                          "failed to open docx archive (file is corrupted or locked)",
                          path_u8,
                          open_errno);
        return false;
    }

    // Bind the save path only after the archive is loaded successfully: a failed open() must not
    // leave the target file bound, otherwise a subsequent save() without a path overwrites it
    if (!m_impl->load_from_zip_reader(reader, path_u8)) {
        return false;
    }
    m_impl->m_source_path = file_path;
    return true;
}

bool Document::open_from_memory(std::span<const std::byte> buffer) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive.assign(buffer.begin(), buffer.end());

    if (buffer.empty()) {
        m_impl->set_error(ErrorCode::InvalidZipArchive, "empty memory buffer provided to open docx", "<memory>");
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_memory(m_impl->m_source_memory_archive)) {
        m_impl->m_source_memory_archive.clear();
        m_impl->set_error(ErrorCode::InvalidZipArchive, "failed to initialize zip archive from memory buffer", "<memory>");
        return false;
    }

    return m_impl->load_from_zip_reader(reader, "<memory>");
}

bool Document::open_from_memory(std::span<const std::uint8_t> buffer) {
    return open_from_memory(std::as_bytes(buffer));
}

bool Document::open_from_memory(std::vector<std::byte>&& buffer) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive = std::move(buffer);

    if (m_impl->m_source_memory_archive.empty()) {
        m_impl->set_error(ErrorCode::InvalidZipArchive, "empty memory buffer provided to open docx", "<memory>");
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_memory(m_impl->m_source_memory_archive)) {
        m_impl->m_source_memory_archive.clear();
        m_impl->set_error(ErrorCode::InvalidZipArchive, "failed to initialize zip archive from memory buffer", "<memory>");
        return false;
    }

    return m_impl->load_from_zip_reader(reader, "<memory>");
}

void Document::create_empty() {
    if (!m_impl) return;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive.clear();

    pugi::xml_node decl = m_impl->m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc = m_impl->m_doc.append_child("w:document");
    m_impl->m_body = doc.append_child("w:body");

    pugi::xml_node sect = m_impl->m_body.append_child("w:sectPr");
    pugi::xml_node sz = sect.append_child("w:pgSz");
    ensure_attr(sz, "w:w") = "11906";
    ensure_attr(sz, "w:h") = "16838";
    ensure_attr(sz, "w:orient") = "portrait";

    pugi::xml_node mar = sect.append_child("w:pgMar");
    ensure_attr(mar, "w:top") = "1440";
    ensure_attr(mar, "w:right") = "1440";
    ensure_attr(mar, "w:bottom") = "1440";
    ensure_attr(mar, "w:left") = "1440";
    ensure_attr(mar, "w:header") = "720";
    ensure_attr(mar, "w:footer") = "720";
    ensure_attr(mar, "w:gutter") = "0";
    m_impl->ensure_namespaces();
    m_impl->set_error(ErrorCode::Success, "");
}

} // namespace ooxpress
