// Saving DOCX: Document::Impl::write_to_zip_writer (serialization of all OPC parts)
// and Document::save / save_to_memory (atomic write to disk and to memory).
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
#include <string_view>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace ooxpress {

using namespace detail;

// L-10: restore the document state captured by SaveSnapshot when a save fails. Only the pieces
// that were actually captured before their first mutation are restored; the DOM
// documents and the package part lists are rebuilt from the snapshot; tombstoned wrapper handles
// stay invalid (retirement is one-way and safe), caches are rebuilt lazily
void Document::Impl::SaveSnapshot::rollback() noexcept {
    if (committed) return;
    committed = true;
    try {
        if (toc_journal_active) {
            // Remove the service bookmarks inserted into heading paragraphs by the TOC refresh
            for (pugi::xml_node bm : toc_inserted_bookmarks) {
                if (pugi::xml_node parent = bm.parent()) parent.remove_child(bm);
            }
            // Restore the contents of every rebuilt TOC content control
            for (auto& entry : toc_content_snaps) {
                pugi::xml_node content = entry.sdt_content;
                if (!content) continue;
                while (pugi::xml_node c = content.first_child()) content.remove_child(c);
                for (pugi::xml_node c = entry.children.first_child(); c; c = c.next_sibling()) {
                    content.append_copy(c);
                }
            }
            impl.m_next_bookmark_id = toc_next_bookmark_id_snap;
        }
        if (rels_captured) copy_document(impl.m_rels_doc, rels_snap);
        if (content_types_captured) copy_document(impl.m_content_types_doc, content_types_snap);
        if (footnotes_captured) copy_document(impl.m_footnotes_doc, footnotes_snap);
        if (endnotes_captured)  copy_document(impl.m_endnotes_doc, endnotes_snap);
        if (comments_captured)  copy_document(impl.m_comments_doc, comments_snap);
        if (comments_extended_captured) copy_document(impl.m_comments_extended_doc, comments_extended_snap);
        for (auto& [live, snap_doc] : shared_doc_snaps) {
            if (live) copy_document(*live, snap_doc);
        }
        impl.m_header_footers = std::move(header_footers);
        impl.m_footnotes_rels = std::move(footnotes_rels);
        impl.m_endnotes_rels = std::move(endnotes_rels);
        impl.m_comments_rels = std::move(comments_rels);
        impl.m_removed_archive_files = std::move(removed_archive_files);
        impl.m_known_rels = std::move(known_rels);
        if (media_captured) impl.m_media = std::move(media);
        if (charts_captured) impl.m_charts = std::move(charts);
        if (hyperlinks_captured) impl.m_hyperlinks = std::move(hyperlinks);
        // The restored DOM documents hold fresh node copies: every pointer into the old DOMs —
        // m_body, the sectPr cache, all outstanding wrapper handles — must be dropped, otherwise
        // they would reference the memory freed by copy_document() above. Rotating the anchor
        // invalidates every existing wrapper in one step (the same reset as on reload/reopen)
        impl.m_body = pugi::xml_node{};
        impl.rotate_anchor();
        impl.ensure_body_initialized();
        impl.invalidate_dom_caches();
    } catch (...) {
        // Rollback allocations failed (OOM): the archive write failed as well — leave the state
        // as is rather than throwing out of a save failure path
    }
    impl.m_table_cache.clear();
    impl.invalidate_dom_caches();
}

bool Document::Impl::write_to_zip_writer(ZipWriterGuard& writer,
                                         std::string_view target_label,
                                         SaveSnapshot& snapshot) {
    std::lock_guard<std::mutex> io_lock(m_io_mutex);
    refresh_tables_of_contents(&snapshot);
    purge_unused_resources(&snapshot);

    ZipReaderGuard source_reader;
    bool source_opened = false;
    std::error_code fs_ec;
    if (!m_source_path.empty() && std::filesystem::exists(m_source_path, fs_ec)) {
        source_opened = source_reader.open_file(m_source_path);
    } else if (!m_source_memory_archive.empty()) {
        source_opened = source_reader.open_memory(m_source_memory_archive);
    }

    auto source_has_file = [&](const char* archive_entry) noexcept -> bool {
        if (!source_opened) return false;
        return source_reader.locate_file(archive_entry) >= 0;
    };

    // Names of already written/forbidden OPC parts. Part names are case-insensitive (ECMA-376
    // Part 2), so keys are stored via ascii_lower_key(...) — otherwise a part from the source
    // archive differing only in case would leak into the "cleaned" archive (leak of removed
    // comments) or create a duplicate part
    StringSet written_files;
    written_files.reserve(64);
    for (const auto& rem_path : m_removed_archive_files) {
        written_files.insert(ascii_lower_key(rem_path));
    }

    bool has_lists = uses_list_numbering(m_doc);
    // Enable <w:updateFields w:val="true"/> only when explicitly requested (e.g. for TOC),
    // since Word computes ordinary PAGE / NUMPAGES header fields itself without a popup
    const bool has_fields = m_update_fields_on_open;
    for (const auto& hf : m_header_footers) {
        if (hf.xml_doc && !has_lists && uses_list_numbering(*hf.xml_doc)) {
            has_lists = true;
        }
    }
    if (!has_lists && m_has_footnotes_doc) has_lists = uses_list_numbering(m_footnotes_doc);
    if (!has_lists && m_has_endnotes_doc)  has_lists = uses_list_numbering(m_endnotes_doc);
    if (!has_lists && m_has_comments_doc)  has_lists = uses_list_numbering(m_comments_doc);

    const bool pretty = m_pretty_print_xml;

    std::string doc_xml = serialize_xml_doc(m_doc, 16384, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/document.xml", doc_xml.data(), doc_xml.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "failed to compress word/document.xml", target_label);
        return false;
    }
    written_files.insert("word/document.xml");

    auto write_secondary_part_rels = [&](std::string_view rels_archive_path,
                                         const std::shared_ptr<pugi::xml_document>& base_rels_doc,
                                         const std::vector<PartRelationship>& extra_rels) -> bool {
        if (extra_rels.empty() && !base_rels_doc) return true;
        pugi::xml_document part_rels_doc;
        if (base_rels_doc) {
            part_rels_doc.reset(*base_rels_doc);
        } else {
            pugi::xml_node decl = part_rels_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node root = ensure_root_element(part_rels_doc, "Relationships", "Relationships");
        if (!root.attribute("xmlns")) {
            root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
        }
        for (const auto& pr : extra_rels) {
            bool updated = false;
            for (pugi::xml_node r : root.children()) {
                if (local_name(r.name()) == "Relationship" && r.attribute("Id").as_string() == pr.rel_id) {
                    ensure_attr(r, "Type") = pr.type.c_str();
                    ensure_attr(r, "Target") = pr.target.c_str();
                    if (!pr.target_mode.empty()) ensure_attr(r, "TargetMode") = pr.target_mode.c_str();
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                pugi::xml_node r = root.append_child("Relationship");
                r.append_attribute("Id") = pr.rel_id.c_str();
                r.append_attribute("Type") = pr.type.c_str();
                r.append_attribute("Target") = pr.target.c_str();
                if (!pr.target_mode.empty()) {
                    r.append_attribute("TargetMode") = pr.target_mode.c_str();
                }
            }
        }
        std::string rels_str = serialize_xml_doc(part_rels_doc, 1024, pretty);
        std::string path_str(rels_archive_path);
        if (!mz_zip_writer_add_mem(writer.ptr(), path_str.c_str(), rels_str.data(), rels_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("failed to write part relationships: {}", path_str), target_label);
            return false;
        }
        written_files.insert(ascii_lower_key(path_str));
        return true;
    };

    for (const auto& entry : m_header_footers) {
        if (!entry.xml_doc) continue;
        // A part referenced by several relationships (a common xml_doc) is written to the archive once:
        // duplicate entry names are treated as archive corruption by strict ZIP parsers
        if (!written_files.insert(ascii_lower_key(entry.archive_path)).second) {
            continue;
        }
        pugi::xml_node hf_root = entry.xml_doc->first_child();
        while (hf_root && hf_root.type() != pugi::node_element) {
            hf_root = hf_root.next_sibling();
        }
        if (hf_root && !hf_root.child("w:p") && !hf_root.child("w:tbl")) {
            // The written header/footer part is the live shared document: capture it so a failed
            // save does not leave the injected empty paragraph behind
            snapshot.capture_shared_doc(entry.xml_doc);
            hf_root.append_child("w:p");
        }

        std::string xml = serialize_xml_doc(*entry.xml_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), entry.archive_path.c_str(), xml.data(), xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("failed to write header/footer: {}", entry.archive_path), target_label);
            return false;
        }

        // The .rels path is built from the actual part directory: word/headers/header1.xml ->
        // word/headers/_rels/header1.xml.rels (headers/footers in subdirectories)
        const std::filesystem::path hf_part_fs_path(entry.archive_path);
        const std::string hf_rels_path = std::format(
            "{}/_rels/{}.rels",
            hf_part_fs_path.parent_path().empty() ? std::string("word") : path_to_utf8(hf_part_fs_path.parent_path()),
            path_to_utf8(hf_part_fs_path.filename()));
        if (!write_secondary_part_rels(hf_rels_path, entry.rels_doc, entry.part_rels)) {
            return false;
        }
    }

    for (const auto& m : m_media) {
        if (written_files.contains(ascii_lower_key(m.archive_path))) {
            continue;
        }
        if (m.is_lazy_in_source) {
            if (source_has_file(m.archive_path.c_str())) {
                continue;
            }
            if (m.data.empty()) {
                set_error(ErrorCode::MediaReadFailed,
                          std::format("source archive unavailable for lazy copy of media resource: {}", m.archive_path),
                          target_label);
                return false;
            }
        }
        const mz_uint media_comp = choose_media_compression(m.extension);
        if (!mz_zip_writer_add_mem(writer.ptr(), m.archive_path.c_str(), m.data.data(), m.data.size(), media_comp)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("failed to write image: {}", m.archive_path), target_label);
            return false;
        }
        written_files.insert(ascii_lower_key(m.archive_path));
    }

    for (const auto& c : m_charts) {
        if (!written_files.contains(ascii_lower_key(c.archive_path))) {
            if (!mz_zip_writer_add_mem(writer.ptr(), c.archive_path.c_str(), c.xml_content.data(), c.xml_content.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, std::format("failed to write chart: {}", c.archive_path), target_label);
                return false;
            }
            written_files.insert(ascii_lower_key(c.archive_path));
        }
        if (!c.workbook_archive_path.empty() && !c.workbook_data.empty() &&
            !written_files.contains(ascii_lower_key(c.workbook_archive_path))) {
            if (!mz_zip_writer_add_mem(writer.ptr(), c.workbook_archive_path.c_str(),
                                       c.workbook_data.data(), c.workbook_data.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed,
                          std::format("failed to write chart workbook: {}", c.workbook_archive_path), target_label);
                return false;
            }
            written_files.insert(ascii_lower_key(c.workbook_archive_path));
        }
        if ((!c.workbook_rel_id.empty() && !c.workbook_target.empty()) || !c.rels_xml.empty()) {
            const std::filesystem::path chart_path(c.archive_path);
            const std::string chart_rels_path = std::format(
                "{}/_rels/{}.rels",
                path_to_utf8(chart_path.parent_path()),
                path_to_utf8(chart_path.filename()));
            if (!written_files.contains(ascii_lower_key(chart_rels_path))) {
                const std::string generated_rels =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                    "<Relationship Id=\"" + c.workbook_rel_id +
                    "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/package\" "
                    "Target=\"" + escape_xml(c.workbook_target) + "\"/>"
                    "</Relationships>";
                const std::string& chart_rels = c.rels_xml.empty() ? generated_rels : c.rels_xml;
                if (!mz_zip_writer_add_mem(writer.ptr(), chart_rels_path.c_str(),
                                           chart_rels.data(), chart_rels.size(), kZipCompression)) {
                    set_error(ErrorCode::ZipCompressionFailed,
                              std::format("failed to write chart relationships: {}", chart_rels_path), target_label);
                    return false;
                }
                written_files.insert(ascii_lower_key(chart_rels_path));
            }
        }
    }

    if (m_has_footnotes_doc) {
        std::string fn_xml = serialize_xml_doc(m_footnotes_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/footnotes.xml", fn_xml.data(), fn_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to compress word/footnotes.xml", target_label);
            return false;
        }
        written_files.insert("word/footnotes.xml");
        if (!write_secondary_part_rels("word/_rels/footnotes.xml.rels", m_footnotes_rels_doc, m_footnotes_rels)) {
            return false;
        }
    }

    if (m_has_endnotes_doc) {
        std::string en_xml = serialize_xml_doc(m_endnotes_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/endnotes.xml", en_xml.data(), en_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to compress word/endnotes.xml", target_label);
            return false;
        }
        written_files.insert("word/endnotes.xml");
        if (!write_secondary_part_rels("word/_rels/endnotes.xml.rels", m_endnotes_rels_doc, m_endnotes_rels)) {
            return false;
        }
    }

    if (m_has_comments_doc) {
        std::string cm_xml = serialize_xml_doc(m_comments_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/comments.xml", cm_xml.data(), cm_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to compress word/comments.xml", target_label);
            return false;
        }
        written_files.insert("word/comments.xml");
        if (!write_secondary_part_rels("word/_rels/comments.xml.rels", m_comments_rels_doc, m_comments_rels)) {
            return false;
        }
    }

    if (m_has_comments_doc && m_has_comments_extended_doc) {
        std::string cx_xml = serialize_xml_doc(m_comments_extended_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/commentsExtended.xml", cx_xml.data(), cx_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to compress word/commentsExtended.xml", target_label);
            return false;
        }
        written_files.insert(ascii_lower_key("word/commentsExtended.xml"));
    }

    // docProps/core.xml
    {
        pugi::xml_document core_doc;
        if (m_has_core_props_doc) {
            core_doc.reset(m_core_props_doc);
        } else {
            pugi::xml_node decl = core_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node cp = ensure_root_element(core_doc, "cp:coreProperties", "coreProperties");
        ensure_attr(cp, "xmlns:cp") = "http://schemas.openxmlformats.org/package/2006/metadata/core-properties";
        ensure_attr(cp, "xmlns:dc") = "http://purl.org/dc/elements/1.1/";
        ensure_attr(cp, "xmlns:dcterms") = "http://purl.org/dc/terms/";
        ensure_attr(cp, "xmlns:dcmitype") = "http://purl.org/dc/dcmitype/";
        ensure_attr(cp, "xmlns:xsi") = "http://www.w3.org/2001/XMLSchema-instance";

        auto upsert_core_el = [&](const char* qname, std::string_view loc) -> pugi::xml_node {
            if (pugi::xml_node existing = find_child_by_local_name(cp, loc)) return existing;
            return cp.append_child(qname);
        };

        upsert_core_el("dc:title", "title").text().set(m_properties.title.c_str());
        upsert_core_el("dc:subject", "subject").text().set(m_properties.subject.c_str());
        upsert_core_el("dc:creator", "creator").text().set(m_properties.author.c_str());
        upsert_core_el("cp:keywords", "keywords").text().set(m_properties.keywords.c_str());
        upsert_core_el("dc:description", "description").text().set(m_properties.description.c_str());
        upsert_core_el("cp:lastModifiedBy", "lastModifiedBy").text().set(m_properties.last_modified_by.c_str());
        upsert_core_el("cp:revision", "revision").text().set(std::max(1, m_properties.revision));
        if (!m_properties.category.empty() || find_child_by_local_name(cp, "category")) {
            upsert_core_el("cp:category", "category").text().set(m_properties.category.c_str());
        }

        const std::string now_iso = current_iso8601_utc();
        pugi::xml_node created = upsert_core_el("dcterms:created", "created");
        ensure_attr(created, "xsi:type") = "dcterms:W3CDTF";
        created.text().set(m_properties.created_iso8601.empty() ? now_iso.c_str() : m_properties.created_iso8601.c_str());

        pugi::xml_node modified = upsert_core_el("dcterms:modified", "modified");
        ensure_attr(modified, "xsi:type") = "dcterms:W3CDTF";
        modified.text().set(m_properties.modified_iso8601.empty() ? now_iso.c_str() : m_properties.modified_iso8601.c_str());

        std::string core_str = serialize_xml_doc(core_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "docProps/core.xml", core_str.data(), core_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write docProps/core.xml", target_label);
            return false;
        }
        written_files.insert(ascii_lower_key("docProps/core.xml"));
    }

    // docProps/app.xml (strict CT_Properties ordering per shared-documentPropertiesExtended.xsd)
    {
        pugi::xml_document app_doc;
        if (m_has_app_props_doc) {
            app_doc.reset(m_app_props_doc);
        } else {
            pugi::xml_node decl = app_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node props_node = ensure_root_element(app_doc, "Properties", "Properties");
        ensure_attr(props_node, "xmlns") = "http://schemas.openxmlformats.org/officeDocument/2006/extended-properties";
        ensure_attr(props_node, "xmlns:vt") = "http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes";

        auto upsert_app_el = [&](const char* name) -> pugi::xml_node {
            if (pugi::xml_node existing = find_child_by_local_name(props_node, name)) return existing;
            return props_node.append_child(name);
        };

        upsert_app_el("Company").text().set(m_properties.company.c_str());
        if (!find_child_by_local_name(props_node, "ScaleCrop")) {
            props_node.append_child("ScaleCrop").text().set("false");
        }
        // An empty Application/AppVersion means "absent in the source file": do not inject the
        // ooxpress defaults back on save (round-trip contract, L-1). New documents have non-empty
        // defaults in DocProperties and are still written with Application/AppVersion.
        if (!m_properties.application.empty()) {
            upsert_app_el("Application").text().set(m_properties.application.c_str());
        }
        // Desktop Word requires the "NN.NNNN" format for AppVersion (MS-OI29500) and refuses to open
        // documents whose AppVersion does not match it (e.g. a semver string "0.1.0")
        const auto is_word_app_version = [](std::string_view v) {
            const std::size_t dot = v.find('.');
            if (dot == std::string_view::npos || dot == 0 || dot + 1 + 4 != v.size()) return false;
            const auto is_digits = [](std::string_view s) {
                return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
            };
            return is_digits(v.substr(0, dot)) && is_digits(v.substr(dot + 1));
        };
        if (!m_properties.app_version.empty()) {
            const std::string_view app_version = m_properties.app_version;
            upsert_app_el("AppVersion").text().set(is_word_app_version(app_version) ? app_version : std::string_view("00.0000"));
        }
        if (!find_child_by_local_name(props_node, "DocSecurity")) {
            props_node.append_child("DocSecurity").text().set(0);
        }
        sort_app_props(props_node);

        std::string app_str = serialize_xml_doc(app_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "docProps/app.xml", app_str.data(), app_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write docProps/app.xml", target_label);
            return false;
        }
        written_files.insert(ascii_lower_key("docProps/app.xml"));
    }

    // _rels/.rels: ooxpress always writes docProps/core.xml and docProps/app.xml, so
    // the relationships to them must be present in the existing _rels/.rels of the source archive as well —
    // otherwise Word will not see the document metadata.
    {
        pugi::xml_document root_rels_doc;
        bool have_root_rels = false;
        if (source_opened) {
            const int rrels_idx = source_reader.locate_file("_rels/.rels");
            if (rrels_idx >= 0) {
                std::size_t rrels_sz = 0;
                ErrorCode rrels_err = ErrorCode::Success;
                std::string rrels_err_msg;
                ExtractedPartBuffer rrels_buf = source_reader.extract_part_safe(
                    rrels_idx, m_security_limits, rrels_sz, rrels_err, rrels_err_msg);
                if (rrels_buf) {
                    have_root_rels = root_rels_doc.load_buffer(
                        rrels_buf.get(),
                        rrels_sz,
                        pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single);
                }
            }
        }
        if (!have_root_rels) {
            pugi::xml_node rrels_decl = root_rels_doc.prepend_child(pugi::node_declaration);
            rrels_decl.append_attribute("version") = "1.0";
            rrels_decl.append_attribute("encoding") = "UTF-8";
            rrels_decl.append_attribute("standalone") = "yes";

            root_rels_doc.append_child("Relationships");
        }

        pugi::xml_node rrels = ensure_root_element(root_rels_doc, "Relationships", "Relationships");
        if (!rrels.attribute("xmlns")) {
            ensure_attr(rrels, "xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
        }

        constexpr std::string_view kOfficeDocumentRelType =
            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument";
        constexpr std::string_view kCorePropertiesRelType =
            "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties";
        constexpr std::string_view kExtendedPropertiesRelType =
            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties";

        auto root_has_rel_of_type = [&](std::string_view type) {
            for (pugi::xml_node r : rrels.children("Relationship")) {
                if (r.attribute("Type").as_string() == type) return true;
            }
            return false;
        };
        // Next free rId among existing root relationships
        std::size_t next_root_rid = 1;
        for (pugi::xml_node r : rrels.children("Relationship")) {
            const std::size_t n = extract_max_numeric_id(r.attribute("Id").as_string());
            if (n >= next_root_rid) next_root_rid = n + 1;
        }
        auto add_root_rel = [&](const char* type, const char* tgt) {
            pugi::xml_node r = rrels.append_child("Relationship");
            ensure_attr(r, "Id") = std::format("rId{}", next_root_rid++).c_str();
            ensure_attr(r, "Type") = type;
            ensure_attr(r, "Target") = tgt;
        };
        if (!root_has_rel_of_type(kOfficeDocumentRelType)) {
            add_root_rel(kOfficeDocumentRelType.data(), "word/document.xml");
        }
        if (!root_has_rel_of_type(kCorePropertiesRelType)) {
            add_root_rel(kCorePropertiesRelType.data(), "docProps/core.xml");
        }
        if (!root_has_rel_of_type(kExtendedPropertiesRelType)) {
            add_root_rel(kExtendedPropertiesRelType.data(), "docProps/app.xml");
        }

        std::string rrels_str = serialize_xml_doc(root_rels_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "_rels/.rels", rrels_str.data(), rrels_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write _rels/.rels", target_label);
            return false;
        }
        written_files.insert("_rels/.rels");
    }

    // word/settings.xml (strict CT_Settings ordering per wml.xsd)
    if (m_has_settings_doc) {
        pugi::xml_document settings_copy;
        settings_copy.reset(m_settings_doc);
        pugi::xml_node sroot = ensure_root_element(settings_copy, "w:settings", "settings");
        ensure_child(sroot, "w:displayBackgroundShape");
        if (m_different_odd_even) {
            ensure_child(sroot, "w:evenAndOddHeaders");
        } else {
            sroot.remove_child("w:evenAndOddHeaders");
        }
        if (has_fields) {
            ensure_attr(ensure_child(sroot, "w:updateFields"), "w:val") = "true";
        } else {
            sroot.remove_child("w:updateFields");
        }
        sort_settings(sroot);

        std::string settings_str = serialize_xml_doc(settings_copy, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings_str.data(), settings_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write word/settings.xml", target_label);
            return false;
        }
        written_files.insert("word/settings.xml");
    } else {
        std::string settings = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:displayBackgroundShape/>\n"
            "{}"
            "{}"
            "</w:settings>",
            m_different_odd_even ? "  <w:evenAndOddHeaders/>\n" : "",
            has_fields ? "  <w:updateFields w:val=\"true\"/>\n" : ""
        );
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings.data(), settings.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write word/settings.xml", target_label);
            return false;
        }
        written_files.insert("word/settings.xml");
    }

    if (m_has_styles_doc) {
        std::string styles_str = serialize_xml_doc(m_styles_doc, 4096, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", styles_str.data(), styles_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write word/styles.xml", target_label);
            return false;
        }
        written_files.insert("word/styles.xml");
    } else if (!source_has_file("word/styles.xml")) {
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", kDefaultStylesXml, std::strlen(kDefaultStylesXml), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write default word/styles.xml", target_label);
            return false;
        }
        written_files.insert("word/styles.xml");
    }

    if (m_has_numbering_doc) {
        // numbering.xml loaded from the source file (and augmented by ensure_list_definition()
        // on set_list()) is saved instead of a verbatim copy from the source archive
        std::string num_str = serialize_xml_doc(m_numbering_doc, 4096, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write word/numbering.xml", target_label);
            return false;
        }
        written_files.insert("word/numbering.xml");
    } else if (has_lists && !source_has_file("word/numbering.xml")) {
        std::string num_str =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:abstractNum w:abstractNumId=\"0\">\n"
            "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            num_str += std::format(
                "    <w:lvl w:ilvl=\"{}\">\n"
                "      <w:start w:val=\"1\"/>\n"
                "      <w:numFmt w:val=\"bullet\"/>\n"
                "      <w:lvlText w:val=\"•\"/>\n"
                "      <w:lvlJc w:val=\"left\"/>\n"
                "      <w:pPr><w:ind w:left=\"{}\" w:hanging=\"360\"/></w:pPr>\n"
                "    </w:lvl>\n",
                lvl, 720 * (lvl + 1)
            );
        }
        num_str +=
            "  </w:abstractNum>\n"
            "  <w:abstractNum w:abstractNumId=\"1\">\n"
            "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            std::string level_text;
            for (int i = 0; i <= lvl; ++i) {
                if (i > 0) level_text.push_back('.');
                level_text += std::format("%{}", i + 1);
            }
            level_text.push_back('.');
            num_str += std::format(
                "    <w:lvl w:ilvl=\"{}\">\n"
                "      <w:start w:val=\"1\"/>\n"
                "      <w:numFmt w:val=\"decimal\"/>\n"
                "      <w:lvlText w:val=\"{}\"/>\n"
                "      <w:lvlJc w:val=\"left\"/>\n"
                "      <w:pPr><w:ind w:left=\"{}\" w:hanging=\"360\"/></w:pPr>\n"
                "    </w:lvl>\n",
                lvl, level_text, 720 * (lvl + 1)
            );
        }
        num_str +=
            "  </w:abstractNum>\n"
            "  <w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>\n"
            "  <w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>\n"
            "</w:numbering>";
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "failed to write word/numbering.xml", target_label);
            return false;
        }
        written_files.insert("word/numbering.xml");
    }

    pugi::xml_document drels_doc;
    if (m_has_rels_doc) {
        drels_doc.reset(m_rels_doc);
    } else {
        pugi::xml_node drels_decl = drels_doc.prepend_child(pugi::node_declaration);
        drels_decl.append_attribute("version") = "1.0";
        drels_decl.append_attribute("encoding") = "UTF-8";
        drels_decl.append_attribute("standalone") = "yes";
    }
    pugi::xml_node drels = ensure_root_element(drels_doc, "Relationships", "Relationships");
    if (!drels.attribute("xmlns")) {
        drels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }

    // Hash index of existing relationships: one pass instead of a linear scan for every upsert
    // (hundreds of images/links without the index give O(n^2) string comparisons on every save)
    StringMap<pugi::xml_node> drels_by_id;
    drels_by_id.reserve(64);
    for (pugi::xml_node r : drels.children()) {
        if (local_name(r.name()) == "Relationship") {
            drels_by_id.emplace(r.attribute("Id").as_string(), r);
        }
    }

    auto upsert_doc_rel = [&](const char* id, const char* type, const char* tgt, const char* mode = nullptr) {
        if (auto it = drels_by_id.find(id); it != drels_by_id.end()) {
            ensure_attr(it->second, "Type") = type;
            ensure_attr(it->second, "Target") = tgt;
            if (mode) ensure_attr(it->second, "TargetMode") = mode;
            return;
        }
        pugi::xml_node r = drels.append_child("Relationship");
        r.append_attribute("Id") = id;
        r.append_attribute("Type") = type;
        r.append_attribute("Target") = tgt;
        if (mode) r.append_attribute("TargetMode") = mode;
        drels_by_id.emplace(id, r);
    };

    auto has_rel_by_type_suffix = [&](std::string_view suffix) noexcept -> bool {
        for (pugi::xml_node r : drels.children()) {
            if (local_name(r.name()) != "Relationship") continue;
            std::string_view t = r.attribute("Type").as_string();
            if (t.ends_with(suffix)) return true;
        }
        return false;
    };

    // The preferred IDs (rIdStyles etc.) are only taken if they are free: a document may already
    // contain a relationship with that Id of another type (for example a hyperlink "rIdStyles").
    // Overwriting it broke the package (styles.xml without a /styles relationship, or a hyperlink
    // rewritten into styles) — L-2. A free ID is generated instead, as for images/hyperlinks.
    auto add_doc_rel_unique = [&](std::string_view preferred_id, const char* type, const char* tgt) {
        std::string rel_id(preferred_id);
        if (drels_by_id.contains(rel_id)) {
            for (std::size_t n = 2;; ++n) {
                rel_id = std::format("{}{}", preferred_id, n);
                if (!drels_by_id.contains(rel_id)) break;
            }
        }
        upsert_doc_rel(rel_id.c_str(), type, tgt);
    };

    if (!has_rel_by_type_suffix("/styles")) {
        add_doc_rel_unique("rIdStyles", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles", "styles.xml");
    }
    if (!has_rel_by_type_suffix("/settings")) {
        add_doc_rel_unique("rIdSettings", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings", "settings.xml");
    }
    if ((has_lists || m_has_numbering_doc) && !has_rel_by_type_suffix("/numbering")) {
        add_doc_rel_unique("rIdNumbering", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering", "numbering.xml");
    }
    if (m_has_footnotes_doc && !has_rel_by_type_suffix("/footnotes")) {
        add_doc_rel_unique("rIdFootnotes", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes", "footnotes.xml");
    }
    if (m_has_endnotes_doc && !has_rel_by_type_suffix("/endnotes")) {
        add_doc_rel_unique("rIdEndnotes", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/endnotes", "endnotes.xml");
    }
    if (m_has_comments_doc && !has_rel_by_type_suffix("/comments")) {
        add_doc_rel_unique("rIdComments", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments", "comments.xml");
    }
    if (m_has_comments_doc && m_has_comments_extended_doc && !has_rel_by_type_suffix("/commentsExtended")) {
        add_doc_rel_unique("rIdCommentsExtended",
                           "http://schemas.microsoft.com/office/2011/relationships/commentsExtended",
                           "commentsExtended.xml");
    }

    for (const auto& entry : m_header_footers) {
        const char* type = entry.is_header
            ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"
            : "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer";
        upsert_doc_rel(entry.rel_id.c_str(), type, entry.filename.c_str());
    }

    for (const auto& m : m_media) {
        if (!m.in_secondary_part) {
            upsert_doc_rel(m.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", m.target_in_word.c_str());
        }
    }

    for (const auto& c : m_charts) {
        if (!c.in_secondary_part) {
            upsert_doc_rel(c.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart", c.target_in_word.c_str());
        }
    }

    for (const auto& hl : m_hyperlinks) {
        if (!hl.in_secondary_part) {
            upsert_doc_rel(hl.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink", hl.url.c_str(), "External");
        }
    }

    std::string drels_str = serialize_xml_doc(drels_doc, 2048, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/_rels/document.xml.rels", drels_str.data(), drels_str.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "failed to write word/_rels/document.xml.rels", target_label);
        return false;
    }
    written_files.insert("word/_rels/document.xml.rels");

    pugi::xml_document ct_doc;
    if (m_has_content_types_doc) {
        ct_doc.reset(m_content_types_doc);
    } else {
        pugi::xml_node ct_decl = ct_doc.prepend_child(pugi::node_declaration);
        ct_decl.append_attribute("version") = "1.0";
        ct_decl.append_attribute("encoding") = "UTF-8";
        ct_decl.append_attribute("standalone") = "yes";
    }
    pugi::xml_node types = ensure_root_element(ct_doc, "Types", "Types");
    if (!types.attribute("xmlns")) {
        types.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }

    // Hash indices of Default/Override in [Content_Types].xml (lowercase keys — see ascii_lower_key):
    // one pass instead of a linear scan for every upsert
    StringMap<pugi::xml_node> defaults_by_ext;
    StringMap<pugi::xml_node> overrides_by_part;
    defaults_by_ext.reserve(32);
    overrides_by_part.reserve(64);
    for (pugi::xml_node d : types.children()) {
        if (local_name(d.name()) == "Default") {
            defaults_by_ext.emplace(ascii_lower_key(d.attribute("Extension").as_string()), d);
        } else if (local_name(d.name()) == "Override") {
            overrides_by_part.emplace(ascii_lower_key(d.attribute("PartName").as_string()), d);
        }
    }

    auto upsert_def = [&](std::string_view ext, std::string_view ct) {
        if (ext.empty() || ct.empty()) return;
        if (auto it = defaults_by_ext.find(ascii_lower_key(ext)); it != defaults_by_ext.end()) {
            ensure_attr(it->second, "ContentType").set_value(ct.data(), ct.size());
            return;
        }
        pugi::xml_node d = types.prepend_child("Default");
        d.append_attribute("Extension").set_value(ext.data(), ext.size());
        d.append_attribute("ContentType").set_value(ct.data(), ct.size());
        defaults_by_ext.emplace(ascii_lower_key(ext), d);
    };
    upsert_def("rels", "application/vnd.openxmlformats-package.relationships+xml");
    upsert_def("xml", "application/xml");
    upsert_def("png", "image/png");
    upsert_def("jpeg", "image/jpeg");
    upsert_def("jpg", "image/jpeg");
    upsert_def("bmp", "image/bmp");
    upsert_def("gif", "image/gif");

    for (const auto& m : m_media) {
        if (!m.extension.empty() && !m.content_type.empty()) {
            upsert_def(m.extension, m.content_type);
        }
    }
    for (const auto& c : m_charts) {
        if (!c.workbook_archive_path.empty()) {
            upsert_def("xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet");
            break;
        }
    }

    auto upsert_over = [&](std::string_view part, std::string_view ct) {
        if (auto it = overrides_by_part.find(ascii_lower_key(part)); it != overrides_by_part.end()) {
            ensure_attr(it->second, "ContentType").set_value(ct.data(), ct.size());
            return;
        }
        pugi::xml_node o = types.append_child("Override");
        o.append_attribute("PartName").set_value(part.data(), part.size());
        o.append_attribute("ContentType").set_value(ct.data(), ct.size());
        overrides_by_part.emplace(ascii_lower_key(part), o);
    };
    upsert_over("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    upsert_over("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
    upsert_over("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
    if (has_lists || source_has_file("word/numbering.xml") || m_has_numbering_doc) {
        upsert_over("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
    }
    if (m_has_footnotes_doc) {
        upsert_over("/word/footnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml");
    }
    if (m_has_endnotes_doc) {
        upsert_over("/word/endnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml");
    }
    if (m_has_comments_doc) {
        upsert_over("/word/comments.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml");
    }
    if (m_has_comments_doc && m_has_comments_extended_doc) {
        upsert_over("/word/commentsExtended.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.commentsExtended+xml");
    }
    upsert_over("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
    upsert_over("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");

    for (const auto& entry : m_header_footers) {
        std::string part = std::format("/{}", entry.archive_path);
        const char* ct = entry.is_header
            ? "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"
            : "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml";
        upsert_over(part, ct);
    }

    for (const auto& c : m_charts) {
        std::string part = std::format("/{}", c.archive_path);
        upsert_over(part, "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
    }

    std::string ct_str = serialize_xml_doc(ct_doc, 2048, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "[Content_Types].xml", ct_str.data(), ct_str.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "failed to write [Content_Types].xml", target_label);
        return false;
    }
    written_files.insert(ascii_lower_key("[Content_Types].xml"));

    if (source_opened) {
        mz_uint num_files = mz_zip_reader_get_num_files(source_reader.ptr());
        for (mz_uint i = 0; i < num_files; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(source_reader.ptr(), i, &stat)) {
                std::string_view fname_sv(stat.m_filename);
                // OPC part names inside a ZIP archive are relative: unknown entries with a leading
                // slash are not copied into the output package
                if (!fname_sv.empty() && fname_sv.front() != '/' &&
                    !written_files.contains(ascii_lower_key(fname_sv)) && is_safe_opc_path(fname_sv)) {
                    if (!mz_zip_writer_add_from_zip_reader(writer.ptr(), source_reader.ptr(), i)) {
                        set_error(ErrorCode::ZipCompressionFailed,
                                  std::format("failed to copy file from source archive: {}", stat.m_filename),
                                  target_label);
                        return false;
                    }
                    written_files.insert(ascii_lower_key(fname_sv));
                }
            }
        }
        source_reader.close();
    }

    return true;
}

bool Document::save(const std::filesystem::path& file_path) {
    if (!m_impl) return false;
    std::filesystem::path target = file_path.empty() ? m_impl->m_source_path : file_path;
    if (target.empty()) {
        m_impl->set_error(ErrorCode::FileNotFound, "target save path is not specified");
        return false;
    }

    const std::string target_u8 = path_to_utf8(target);
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path tmp_path = target;
    tmp_path += std::format(".tmp_{}_{}", static_cast<long long>(timestamp), reinterpret_cast<std::uintptr_t>(this));
    const std::string tmp_u8 = path_to_utf8(tmp_path);

    struct TmpFileGuard {
        std::filesystem::path path;
        bool released = false;
        ~TmpFileGuard() {
            if (!released) {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
        }
    } tmp_guard{tmp_path, false};

    ZipWriterGuard writer;
    if (!writer.open_file(tmp_path)) {
        m_impl->set_error(ErrorCode::FileAccessDenied, "failed to open temporary file for writing", tmp_u8, errno);
        return false;
    }

    // L-10: transactional save. write_to_zip_writer() mutates the document (TOC refresh, purge of
    // unused resources) before the archive bytes are written; every failure path below (compression,
    // flush, atomic rename over a locked target) rolls the document back to the pre-save state
    Impl::SaveSnapshot save_snapshot(*m_impl);

    if (!m_impl->write_to_zip_writer(writer, target_u8, save_snapshot)) {
        return false;
    }

    if (!writer.finalize()) {
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "failed to finalize zip archive", tmp_u8);
        return false;
    }
    // Buffer flush error (ENOSPC, etc.) — the archive is truncated; do not rename the file over the target
    if (!writer.close()) {
        m_impl->set_error(ErrorCode::ZipFinalizationFailed,
                          "failed to write archive to disk (file flush error)",
                          tmp_u8,
                          errno);
        return false;
    }

    // Atomic replacement of the target file without a window of data loss
#ifdef _WIN32
    if (!MoveFileExW(tmp_path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD win_err = GetLastError();
        // The message is chosen by error code: an unconditional hint about Word was misleading
        // on access-denied failures
        const char* rename_hint;
        switch (win_err) {
            case ERROR_ACCESS_DENIED:
                rename_hint = "access denied to target file";
                break;
            case ERROR_SHARING_VIOLATION:
            case ERROR_LOCK_VIOLATION:
                rename_hint = "target file is locked (it may be open in another program, e.g. Microsoft Word)";
                break;
            default:
                rename_hint = "failed to atomically replace target file";
                break;
        }
        m_impl->set_error(
            ErrorCode::TempFileRenameFailed,
            (std::string(rename_hint) + "; temporary file removed"),
            target_u8,
            static_cast<int>(win_err)
        );
        return false;
    }
#else
    std::error_code ec;
    std::filesystem::rename(tmp_path, target, ec);
    if (ec) {
        m_impl->set_error(
            ErrorCode::TempFileRenameFailed,
            "failed to atomically replace target file (check access permissions); temporary file removed",
            target_u8,
            ec.value()
        );
        return false;
    }
#endif

    tmp_guard.released = true;
    save_snapshot.commit();
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

bool Document::save_to_memory(std::vector<std::byte>& out_buffer) {
    if (!m_impl) return false;
    ZipWriterGuard writer;
    if (!writer.open_vector(out_buffer, 32768)) {
        m_impl->set_error(ErrorCode::ZipCompressionFailed, "failed to initialize memory stream buffer for zip writing", "<memory>");
        return false;
    }

    // L-10: transactional save (see Document::save)
    Impl::SaveSnapshot save_snapshot(*m_impl);

    if (!m_impl->write_to_zip_writer(writer, "<memory>", save_snapshot)) {
        out_buffer.clear();
        return false;
    }

    if (!writer.finalize()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "failed to finalize zip archive in memory", "<memory>");
        return false;
    }
    if (!writer.close()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "failed to close zip archive in memory cleanly", "<memory>");
        return false;
    }

    save_snapshot.commit();
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

bool Document::save_to_memory(std::vector<std::uint8_t>& out_buffer) {
    if (!m_impl) return false;
    ZipWriterGuard writer;
    if (!writer.open_vector(out_buffer, 32768)) {
        m_impl->set_error(ErrorCode::ZipCompressionFailed, "failed to initialize memory stream buffer for zip writing", "<memory>");
        return false;
    }

    // L-10: transactional save (see Document::save)
    Impl::SaveSnapshot save_snapshot(*m_impl);

    if (!m_impl->write_to_zip_writer(writer, "<memory>", save_snapshot)) {
        out_buffer.clear();
        return false;
    }

    if (!writer.finalize()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "failed to finalize zip archive in memory", "<memory>");
        return false;
    }
    if (!writer.close()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "failed to close zip archive in memory cleanly", "<memory>");
        return false;
    }

    save_snapshot.commit();
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

} // namespace ooxpress
