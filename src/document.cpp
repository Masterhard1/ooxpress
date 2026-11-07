#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"
#include "detail/zip_archive.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace docxlite {

using namespace detail;

namespace {

// Выполняет замену подстроки в std::string и возвращает количество произведенных замен
[[nodiscard]] std::size_t replace_all_in_string(std::string& str,
                                                std::string_view from,
                                                std::string_view to) {
    if (from.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
        ++count;
    }
    return count;
}

// Заменяет плейсхолдеры в специфических узлах DrawingML (<a:t>) и VML (<v:textpath string="..."/>),
// которые могут использоваться в подписях к фигурам и водяных знаках
[[nodiscard]] std::size_t replace_in_drawing_and_vml(
    pugi::xml_node root,
    const std::vector<std::pair<std::string_view, std::string_view>>& pairs) {
    if (!root || pairs.empty()) return 0;
    std::size_t count = 0;

    for (const pugi::xpath_node& xp : root.select_nodes(".//a:t")) {
        pugi::xml_node at = xp.node();
        std::string val = at.child_value();
        bool changed = false;
        for (const auto& [placeholder, replacement] : pairs) {
            const std::size_t c = replace_all_in_string(val, placeholder, replacement);
            if (c > 0) {
                count += c;
                changed = true;
            }
        }
        if (changed) {
            at.text().set(val.c_str());
        }
    }

    for (const pugi::xpath_node& xp : root.select_nodes(".//v:textpath[@string]")) {
        pugi::xml_attribute attr = xp.node().attribute("string");
        std::string val = attr.as_string();
        bool changed = false;
        for (const auto& [placeholder, replacement] : pairs) {
            const std::size_t c = replace_all_in_string(val, placeholder, replacement);
            if (c > 0) {
                count += c;
                changed = true;
            }
        }
        if (changed) {
            attr.set_value(val.c_str());
        }
    }

    return count;
}

// Склеивает разорванные раны во всех абзацах строки <w:tr> и собирает полный текст строки
[[nodiscard]] std::string coalesce_and_extract_row_text(pugi::xml_node tr) {
    std::string result;
    for (pugi::xml_node tc : tr.children("w:tc")) {
        for (pugi::xml_node p : tc.children("w:p")) {
            Paragraph para(p);
            para.coalesce_runs();
            result += para.text();
            result += '\n';
        }
    }
    return result;
}

// Заменяет плейсхолдеры во всех абзацах внутри заданного диапазона строк <w:tr>
[[nodiscard]] std::size_t replace_in_table_rows(
    std::span<const pugi::xml_node> rows,
    std::string_view open_tag,
    std::string_view close_tag,
    const TemplateRowData& row_data) {
    std::size_t count = 0;
    for (pugi::xml_node tr : rows) {
        for (const pugi::xpath_node& xp : tr.select_nodes(".//w:p")) {
            Paragraph para(xp.node());
            if (!open_tag.empty()) {
                para.replace_text(open_tag, "");
            }
            if (!close_tag.empty()) {
                para.replace_text(close_tag, "");
            }
            for (const auto& [key, val] : row_data) {
                if (key.empty()) continue;
                if (key.starts_with("{{") && key.ends_with("}}")) {
                    count += para.replace_text(key, val);
                } else {
                    const std::string braced = std::format("{{{{{}}}}}", key);
                    count += para.replace_text(braced, val);
                    count += para.replace_text(key, val);
                }
            }
        }

        // Гарантируем соблюдение ECMA-376 для каждой ячейки клонированной строки:
        // отсортированный <w:tcPr> и обязательный финальный <w:p>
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

// Обрабатывает табличный Mail Merge ({{#block}} ... {{/block}}) во всех таблицах внутри root
[[nodiscard]] std::size_t process_table_mail_merge_in_root(
    pugi::xml_node root,
    std::string_view open_tag,
    std::string_view close_tag,
    std::span<const TemplateRowData> rows_data) {
    if (!root) return 0;

    std::size_t total_cloned_rows = 0;

    for (const pugi::xpath_node& xp : root.select_nodes(".//w:tbl")) {
        pugi::xml_node tbl = xp.node();

        for (pugi::xml_node tr = tbl.child("w:tr"); tr;) {
            const std::string row_text = coalesce_and_extract_row_text(tr);
            const std::size_t open_pos = row_text.find(open_tag);
            if (open_pos == std::string::npos) {
                tr = tr.next_sibling("w:tr");
                continue;
            }

            // Ищем закрывающий маркер {{/block}} в этой же строке или в последующих строках таблицы
            pugi::xml_node end_tr;
            if (row_text.find(close_tag, open_pos + open_tag.size()) != std::string::npos) {
                end_tr = tr;
            } else {
                for (pugi::xml_node scan = tr.next_sibling("w:tr"); scan; scan = scan.next_sibling("w:tr")) {
                    const std::string scan_text = coalesce_and_extract_row_text(scan);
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

            // Клонируем шаблонный диапазон строк для каждого элемента массива данных
            for (const auto& item_map : rows_data) {
                std::vector<pugi::xml_node> cloned_group;
                cloned_group.reserve(template_rows.size());

                for (pugi::xml_node tmpl_tr : template_rows) {
                    pugi::xml_node cloned_tr = tbl.insert_copy_before(tmpl_tr, tr);
                    cloned_group.push_back(cloned_tr);
                }

                replace_in_table_rows(cloned_group, open_tag, close_tag, item_map);
                total_cloned_rows += cloned_group.size();
            }

            // Удаляем исходные шаблонные строки из таблицы
            for (pugi::xml_node tmpl_tr : template_rows) {
                tbl.remove_child(tmpl_tr);
            }

            // Согласно ECMA-376 таблица не должна оставаться без единой строки <w:tr>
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

    return total_cloned_rows;
}

} // namespace

void Document::ensure_namespaces() {
    pugi::xml_node root = m_doc.child("w:document");
    if (!root) return;
    auto add_ns = [&](const char* name, const char* val) {
        if (!root.attribute(name)) root.append_attribute(name) = val;
    };
    add_ns("xmlns:w", "http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    add_ns("xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    add_ns("xmlns:m", "http://schemas.openxmlformats.org/officeDocument/2006/math");
    add_ns("xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    add_ns("xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    add_ns("xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    add_ns("xmlns:wps", "http://schemas.microsoft.com/office/word/2010/wordprocessingShape");
    add_ns("xmlns:v", "urn:schemas-microsoft-com:vml");
    add_ns("xmlns:o", "urn:schemas-microsoft-com:office:office");
    add_ns("xmlns:c", "http://schemas.openxmlformats.org/drawingml/2006/chart");
}

void Document::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    m_last_error_info.code = code;
    m_last_error_info.message = msg;
    m_last_error_info.target_path = target;
    m_last_error_info.system_code = sys_code;
}

bool Document::open(const std::filesystem::path& file_path) {
    m_source_path = file_path;
    m_header_footers.clear();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_core_props_doc.reset();
    m_has_core_props_doc = false;
    m_app_props_doc.reset();
    m_has_app_props_doc = false;
    m_properties = DocumentProperties{};
    m_update_fields_on_open = false;
    m_different_odd_even = false;

    if (!std::filesystem::exists(file_path)) {
        set_error(ErrorCode::FileNotFound, "Файл не найден по указанному пути", file_path.string(), ENOENT);
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_file(file_path)) {
        set_error(ErrorCode::InvalidZipArchive, "Не удалось открыть DOCX архив (файл поврежден или заблокирован)", file_path.string(), errno);
        return false;
    }

    int index = mz_zip_reader_locate_file(reader.ptr(), "word/document.xml", nullptr, 0);
    if (index == -1) {
        set_error(ErrorCode::MissingDocumentXml, "В архиве отсутствует обязательный файл word/document.xml", file_path.string());
        return false;
    }

    size_t size = 0;
    MzHeapBuffer buffer(mz_zip_reader_extract_to_heap(reader.ptr(), index, &size, 0));
    if (!buffer) {
        set_error(ErrorCode::ZipExtractionFailed, "Не удалось распаковать word/document.xml", file_path.string());
        return false;
    }

    pugi::xml_parse_result res = m_doc.load_buffer(buffer.get(), size);
    if (!res) {
        set_error(ErrorCode::XmlParseError, res.description(), file_path.string());
        return false;
    }

    m_body = m_doc.child("w:document").child("w:body");
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "Тег w:document/w:body отсутствует", file_path.string());
        return false;
    }
    ensure_namespaces();

    int ct_idx = mz_zip_reader_locate_file(reader.ptr(), "[Content_Types].xml", nullptr, 0);
    if (ct_idx >= 0) {
        size_t ct_sz = 0;
        MzHeapBuffer ct_buf(mz_zip_reader_extract_to_heap(reader.ptr(), ct_idx, &ct_sz, 0));
        if (ct_buf && m_content_types_doc.load_buffer(ct_buf.get(), ct_sz)) {
            m_has_content_types_doc = true;
        }
    }

    int set_idx = mz_zip_reader_locate_file(reader.ptr(), "word/settings.xml", nullptr, 0);
    if (set_idx >= 0) {
        size_t set_sz = 0;
        MzHeapBuffer set_buf(mz_zip_reader_extract_to_heap(reader.ptr(), set_idx, &set_sz, 0));
        if (set_buf && m_settings_doc.load_buffer(set_buf.get(), set_sz)) {
            m_has_settings_doc = true;
            pugi::xml_node settings_root = m_settings_doc.child("w:settings");
            if (settings_root) {
                if (check_openxml_toggle(settings_root.child("w:evenAndOddHeaders"))) {
                    m_different_odd_even = true;
                }
                if (check_openxml_toggle(settings_root.child("w:updateFields"))) {
                    m_update_fields_on_open = true;
                }
            }
        }
    }

    int core_idx = mz_zip_reader_locate_file(reader.ptr(), "docProps/core.xml", nullptr, 0);
    if (core_idx >= 0) {
        size_t core_sz = 0;
        MzHeapBuffer core_buf(mz_zip_reader_extract_to_heap(reader.ptr(), core_idx, &core_sz, 0));
        if (core_buf && m_core_props_doc.load_buffer(core_buf.get(), core_sz)) {
            m_has_core_props_doc = true;
            pugi::xml_node cp = m_core_props_doc.child("cp:coreProperties");
            if (cp) {
                if (pugi::xml_node n = cp.child("dc:title"))          m_properties.title = n.child_value();
                if (pugi::xml_node n = cp.child("dc:subject"))        m_properties.subject = n.child_value();
                if (pugi::xml_node n = cp.child("dc:creator"))        m_properties.author = n.child_value();
                if (pugi::xml_node n = cp.child("cp:keywords"))       m_properties.keywords = n.child_value();
                if (pugi::xml_node n = cp.child("dc:description"))    m_properties.description = n.child_value();
                if (pugi::xml_node n = cp.child("cp:lastModifiedBy")) m_properties.last_modified_by = n.child_value();
                if (pugi::xml_node n = cp.child("cp:revision"))       m_properties.revision = n.text().as_int(1);
                if (pugi::xml_node n = cp.child("cp:category"))       m_properties.category = n.child_value();
                if (pugi::xml_node n = cp.child("dcterms:created"))   m_properties.created_iso8601 = n.child_value();
                if (pugi::xml_node n = cp.child("dcterms:modified"))  m_properties.modified_iso8601 = n.child_value();
            }
        }
    }

    int app_idx = mz_zip_reader_locate_file(reader.ptr(), "docProps/app.xml", nullptr, 0);
    if (app_idx >= 0) {
        size_t app_sz = 0;
        MzHeapBuffer app_buf(mz_zip_reader_extract_to_heap(reader.ptr(), app_idx, &app_sz, 0));
        if (app_buf && m_app_props_doc.load_buffer(app_buf.get(), app_sz)) {
            m_has_app_props_doc = true;
            pugi::xml_node ap = m_app_props_doc.child("Properties");
            if (ap) {
                if (pugi::xml_node n = ap.child("Company"))     m_properties.company = n.child_value();
                if (pugi::xml_node n = ap.child("Application")) m_properties.application = n.child_value();
                if (pugi::xml_node n = ap.child("AppVersion"))  m_properties.app_version = n.child_value();
            }
        }
    }

    // Синхронизируем счетчик закладок с уже имеющимися в документе
    for (const pugi::xpath_node& xp : m_body.select_nodes(".//w:bookmarkStart[@w:id]")) {
        const int bm_id = xp.node().attribute("w:id").as_int(0);
        if (bm_id >= m_next_bookmark_id) {
            m_next_bookmark_id = bm_id + 1;
        }
    }

    int rels_idx = mz_zip_reader_locate_file(reader.ptr(), "word/_rels/document.xml.rels", nullptr, 0);
    if (rels_idx >= 0) {
        size_t rels_sz = 0;
        MzHeapBuffer rels_buf(mz_zip_reader_extract_to_heap(reader.ptr(), rels_idx, &rels_sz, 0));
        if (rels_buf && m_rels_doc.load_buffer(rels_buf.get(), rels_sz)) {
            m_has_rels_doc = true;
            for (pugi::xml_node rel : m_rels_doc.child("Relationships").children("Relationship")) {
                std::string id = rel.attribute("Id").as_string();
                std::string type = rel.attribute("Type").as_string();
                std::string target = rel.attribute("Target").as_string();
                std::string mode = rel.attribute("TargetMode").as_string();

                m_known_rels[id] = target;
                ++m_next_docpr_id;

                if (mode == "External" && type.ends_with("/hyperlink")) {
                    m_hyperlinks.push_back({id, target});
                } else if (type.ends_with("/image")) {
                    EmbeddedMedia m;
                    m.rel_id = id;
                    m.target_in_word = target;
                    m.archive_path = target.starts_with("word/") ? target : std::format("word/{}", target);
                    m.filename = std::filesystem::path(target).filename().string();
                    m.extension = std::filesystem::path(target).extension().string();
                    if (!m.extension.empty() && m.extension.front() == '.') m.extension.erase(0, 1);
                    m.is_lazy_in_source = true;
                    m_media.push_back(std::move(m));
                } else if (type.ends_with("/header") || type.ends_with("/footer")) {
                    HeaderFooterEntry hf;
                    hf.is_header = type.ends_with("/header");
                    hf.rel_id = id;
                    hf.filename = target;
                    hf.archive_path = target.starts_with("word/") ? target : std::format("word/{}", target);

                    pugi::xml_node sect = m_body.child("w:sectPr");
                    if (sect) {
                        const char* ref_tag = hf.is_header ? "w:headerReference" : "w:footerReference";
                        for (pugi::xml_node ref : sect.children(ref_tag)) {
                            if (ref.attribute("r:id").as_string() == id) {
                                std::string_view t = ref.attribute("w:type").as_string();
                                if (t == "first") hf.type = HeaderFooterType::FirstPage;
                                else if (t == "even") hf.type = HeaderFooterType::EvenPages;
                                else hf.type = HeaderFooterType::Default;
                                break;
                            }
                        }
                    }

                    int hf_idx = mz_zip_reader_locate_file(reader.ptr(), hf.archive_path.c_str(), nullptr, 0);
                    if (hf_idx >= 0) {
                        size_t hf_sz = 0;
                        MzHeapBuffer hf_buf(mz_zip_reader_extract_to_heap(reader.ptr(), hf_idx, &hf_sz, 0));
                        if (hf_buf) {
                            hf.xml_doc = std::make_shared<pugi::xml_document>();
                            if (hf.xml_doc->load_buffer(hf_buf.get(), hf_sz)) {
                                m_header_footers.push_back(std::move(hf));
                            }
                        }
                    }
                } else if (type.ends_with("/chart")) {
                    EmbeddedChart ch;
                    ch.rel_id = id;
                    ch.target_in_word = target;
                    ch.archive_path = target.starts_with("word/") ? target : std::format("word/{}", target);
                    int ch_idx = mz_zip_reader_locate_file(reader.ptr(), ch.archive_path.c_str(), nullptr, 0);
                    if (ch_idx >= 0) {
                        size_t ch_sz = 0;
                        MzHeapBuffer ch_buf(mz_zip_reader_extract_to_heap(reader.ptr(), ch_idx, &ch_sz, 0));
                        if (ch_buf) {
                            ch.xml_content.assign(static_cast<const char*>(ch_buf.get()), ch_sz);
                            m_charts.push_back(std::move(ch));
                        }
                    }
                }
            }
        }
    }

    set_error(ErrorCode::Success, "");
    return true;
}

void Document::create_empty() {
    m_source_path.clear();
    m_doc.reset();
    m_header_footers.clear();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_core_props_doc.reset();
    m_has_core_props_doc = false;
    m_app_props_doc.reset();
    m_has_app_props_doc = false;
    m_properties = DocumentProperties{};
    m_update_fields_on_open = false;
    m_next_bookmark_id = 1;
    m_different_odd_even = false;

    pugi::xml_node decl = m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc = m_doc.append_child("w:document");
    m_body = doc.append_child("w:body");

    pugi::xml_node sect = m_body.append_child("w:sectPr");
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
    ensure_namespaces();
    set_error(ErrorCode::Success, "");
}

void Document::clear() {
    if (!m_body) return;
    pugi::xml_node sect = m_body.child("w:sectPr");
    for (pugi::xml_node c = m_body.first_child(); c;) {
        pugi::xml_node next = c.next_sibling();
        if (c != sect) m_body.remove_child(c);
        c = next;
    }
}

void Document::add_page_break() {
    Paragraph p = add_paragraph();
    p.add_page_break();
}

void Document::add_break(BreakType type) {
    Paragraph p = add_paragraph();
    p.add_break(type);
}

void Document::add_empty_page() {
    add_page_break();
    add_paragraph();
}

void Document::add_section_break(SectionBreakType type) {
    if (!m_body) return;
    pugi::xml_node body_sect = ensure_child(m_body, "w:sectPr");

    Paragraph p = add_paragraph();
    pugi::xml_node pPr = ensure_pPr(p.raw_node());
    pugi::xml_node prev_sect = pPr.append_copy(body_sect);
    sort_sect_pr(prev_sect);
    sort_pPr(pPr);

    ensure_attr(ensure_child(body_sect, "w:type"), "w:val") = section_break_to_string(type);
    sort_sect_pr(body_sect);
}

void Document::add_section_break(PageOrientation new_orientation, SectionBreakType type) {
    add_section_break(type);
    set_page_orientation(new_orientation);
}

void Document::add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type) {
    add_section_break(type);
    set_page_size(new_preset, new_orientation);
}

void Document::add_cover_page(const CoverPageData& data) {
    set_different_first_page(true);
    Header h = header(HeaderFooterType::FirstPage);
    h.clear();

    switch (data.style) {
        case CoverPageStyle::Modern: {
            auto p1 = add_paragraph();
            p1.set_spacing(100.0, 16.0);
            p1.set_alignment(Alignment::Left);
            p1.add_run(data.title, {.bold = true, .font_size_pt = 32.0, .color_hex = "1F4E79"});
            if (!data.subtitle.empty()) {
                auto p2 = add_paragraph(data.subtitle, {.font_size_pt = 16.0, .color_hex = "595959"});
                p2.set_spacing(0.0, 30.0);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.italic = true, .color_hex = "262626"});
                p_abs.set_border(BorderPosition::Left, {.style = BorderStyle::Single, .size_pt = 3.0, .color_hex = "2E75B5", .space_pt = 6.0});
                p_abs.set_indent(12.0);
                p_abs.set_spacing(16.0, 40.0);
            }
            auto p_info = add_paragraph();
            p_info.set_spacing(120.0, 4.0);
            if (!data.author.empty()) p_info.add_run(std::format("Автор: {}\n", data.author), {.bold = true});
            if (!data.organization.empty()) p_info.add_run(std::format("Организация: {}\n", data.organization));
            if (!data.date.empty()) p_info.add_run(std::format("Дата: {}", data.date));
            break;
        }
        case CoverPageStyle::Corporate: {
            auto p_org = add_paragraph(data.organization, {.bold = true, .font_size_pt = 12.0, .color_hex = "1F4E79"});
            p_org.set_alignment(Alignment::Right);
            p_org.set_spacing(20.0, 120.0);
            auto p_title = add_paragraph(data.title, {.bold = true, .font_size_pt = 28.0, .color_hex = "000000"});
            p_title.set_alignment(Alignment::Center);
            p_title.set_spacing(0.0, 12.0);
            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 40.0);
            }
            Table tbl = add_table(3, 2);
            tbl.cell(0, 0).set_text("Автор:", {.bold = true});
            tbl.cell(0, 1).set_text(data.author);
            tbl.cell(1, 0).set_text("Дата выпуска:", {.bold = true});
            tbl.cell(1, 1).set_text(data.date);
            tbl.cell(2, 0).set_text("Статус:", {.bold = true});
            tbl.cell(2, 1).set_text("Утверждено");
            break;
        }
        default: {
            auto p1 = add_paragraph(data.title, {.bold = true, .font_size_pt = 26.0, .color_hex = "2E75B5"});
            p1.set_spacing(140.0, 16.0);
            p1.set_alignment(Alignment::Center);
            if (!data.subtitle.empty()) {
                auto p2 = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p2.set_spacing(0.0, 40.0);
                p2.set_alignment(Alignment::Center);
            }
            if (!data.author.empty() || !data.date.empty()) {
                auto p3 = add_paragraph();
                p3.set_spacing(100.0, 0.0);
                p3.set_alignment(Alignment::Center);
                if (!data.author.empty()) p3.add_run(std::format("{}\n", data.author), {.bold = true});
                if (!data.date.empty()) p3.add_run(data.date);
            }
            break;
        }
    }
    add_page_break();
}

void Document::add_table_of_contents(std::string_view title, int max_level, const TextStyle& title_style) {
    if (!m_body) return;
    const int clamped_level = std::clamp(max_level, 1, 9);

    pugi::xml_node sect = m_body.child("w:sectPr");
    pugi::xml_node sdt = sect ? m_body.insert_child_before("w:sdt", sect) : m_body.append_child("w:sdt");

    pugi::xml_node sdtPr = sdt.append_child("w:sdtPr");
    pugi::xml_node docPartObj = sdtPr.append_child("w:docPartObj");
    ensure_attr(docPartObj.append_child("w:docPartGallery"), "w:val") = "Table of Contents";
    docPartObj.append_child("w:docPartUnique");

    pugi::xml_node sdtContent = sdt.append_child("w:sdtContent");

    if (!title.empty()) {
        pugi::xml_node title_p = sdtContent.append_child("w:p");
        Paragraph title_para(title_p);
        title_para.set_spacing(12.0, 6.0);
        title_para.set_keep_with_next(true);
        title_para.add_run(title, title_style);
    }

    pugi::xml_node toc_p = sdtContent.append_child("w:p");

    pugi::xml_node r_begin = toc_p.append_child("w:r");
    ensure_attr(r_begin.append_child("w:fldChar"), "w:fldCharType") = "begin";

    pugi::xml_node r_instr = toc_p.append_child("w:r");
    pugi::xml_node instr = r_instr.append_child("w:instrText");
    ensure_attr(instr, "xml:space") = "preserve";
    const std::string instr_str = std::format(" TOC \\o \"1-{}\" \\h \\z \\u ", clamped_level);
    instr.text().set(instr_str.c_str());

    pugi::xml_node r_sep = toc_p.append_child("w:r");
    ensure_attr(r_sep.append_child("w:fldChar"), "w:fldCharType") = "separate";

    pugi::xml_node r_placeholder = toc_p.append_child("w:r");
    TextRun placeholder_run(r_placeholder);
    placeholder_run.set_text("Оглавление будет автоматически сформировано при открытии документа.");
    placeholder_run.set_italic(true);
    placeholder_run.set_color("595959");

    pugi::xml_node r_end = toc_p.append_child("w:r");
    ensure_attr(r_end.append_child("w:fldChar"), "w:fldCharType") = "end";

    m_update_fields_on_open = true;
}

void Document::set_properties(const DocumentProperties& props) {
    m_properties = props;
}

void Document::set_page_color(std::string_view hex_color) {
    pugi::xml_node root = m_doc.child("w:document");
    if (!root) return;
    pugi::xml_node bg = root.child("w:background");
    if (!bg) bg = root.insert_child_before("w:background", root.child("w:body"));
    auto clean = clean_hex(hex_color);
    ensure_attr(bg, "w:color").set_value(clean.data(), clean.size());
}

std::string Document::page_color() const {
    pugi::xml_node bg = m_doc.child("w:document").child("w:background");
    return bg ? bg.attribute("w:color").as_string() : "";
}

void Document::clear_page_color() {
    pugi::xml_node root = m_doc.child("w:document");
    if (root) root.remove_child("w:background");
}

void Document::set_page_borders(const Border& border, PageBorderOffset offset) {
    set_page_border(BorderPosition::Top, border, offset);
    set_page_border(BorderPosition::Bottom, border, offset);
    set_page_border(BorderPosition::Left, border, offset);
    set_page_border(BorderPosition::Right, border, offset);
}

void Document::set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node pbdr = ensure_child(sect, "w:pgBorders");
    ensure_attr(pbdr, "w:offsetFrom") = (offset == PageBorderOffset::Page) ? "page" : "text";
    const char* tag = "w:top";
    switch (pos) {
        case BorderPosition::Top:     tag = "w:top"; break;
        case BorderPosition::Left:    tag = "w:left"; break;
        case BorderPosition::Bottom:  tag = "w:bottom"; break;
        case BorderPosition::Right:   tag = "w:right"; break;
        case BorderPosition::Between: return;
    }
    pugi::xml_node b = ensure_child(pbdr, tag);
    write_border_node(b, border, /*include_space=*/true);
    sort_pg_borders(pbdr);
    sort_sect_pr(sect);
}

void Document::clear_page_borders() {
    if (!m_body) return;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) {
        sect.remove_child("w:pgBorders");
        sort_sect_pr(sect);
    }
}

void Document::set_page_orientation(PageOrientation orientation) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node sz = ensure_child(sect, "w:pgSz");
    long long w = sz.attribute("w:w").as_llong(11906);
    long long h = sz.attribute("w:h").as_llong(16838);
    if (orientation == PageOrientation::Landscape) {
        if (w < h) std::swap(w, h);
        ensure_attr(sz, "w:orient") = "landscape";
    } else {
        if (w > h) std::swap(w, h);
        ensure_attr(sz, "w:orient") = "portrait";
    }
    ensure_attr(sz, "w:w").set_value(w);
    ensure_attr(sz, "w:h").set_value(h);
    sort_sect_pr(sect);
}

PageOrientation Document::page_orientation() const {
    if (!m_body) return PageOrientation::Portrait;
    pugi::xml_node sz = m_body.child("w:sectPr").child("w:pgSz");
    if (!sz) return PageOrientation::Portrait;
    return (sz.attribute("w:orient").as_string("portrait") == std::string_view("landscape"))
        ? PageOrientation::Landscape
        : PageOrientation::Portrait;
}

void Document::set_page_size(PageSizePreset preset, PageOrientation orientation) {
    double w = 595.3, h = 841.9;
    switch (preset) {
        case PageSizePreset::A4:        w = 595.3;  h = 841.9;   break;
        case PageSizePreset::A3:        w = 841.9;  h = 1190.55; break;
        case PageSizePreset::A5:        w = 419.5;  h = 595.3;   break;
        case PageSizePreset::Letter:    w = 612.0;  h = 792.0;   break;
        case PageSizePreset::Legal:     w = 612.0;  h = 1008.0;  break;
        case PageSizePreset::Executive: w = 522.0;  h = 756.0;   break;
        case PageSizePreset::Custom:    return;
    }
    set_page_size(w, h, orientation);
}

void Document::set_page_size(double width_pt, double height_pt, PageOrientation orientation) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node sz = ensure_child(sect, "w:pgSz");
    if (orientation == PageOrientation::Landscape) {
        if (width_pt < height_pt) std::swap(width_pt, height_pt);
        ensure_attr(sz, "w:orient") = "landscape";
    } else {
        if (width_pt > height_pt) std::swap(width_pt, height_pt);
        ensure_attr(sz, "w:orient") = "portrait";
    }
    ensure_attr(sz, "w:w").set_value(pt_to_twip(width_pt));
    ensure_attr(sz, "w:h").set_value(pt_to_twip(height_pt));
    sort_sect_pr(sect);
}

PageSize Document::page_size() const {
    PageSize res;
    if (!m_body) return res;
    pugi::xml_node sz = m_body.child("w:sectPr").child("w:pgSz");
    if (!sz) return res;
    res.width_pt = twip_to_pt(sz.attribute("w:w").as_llong(11906));
    res.height_pt = twip_to_pt(sz.attribute("w:h").as_llong(16838));
    res.orientation = (sz.attribute("w:orient").as_string("portrait") == std::string_view("landscape"))
        ? PageOrientation::Landscape
        : PageOrientation::Portrait;
    return res;
}

void Document::set_page_margins(PageMarginPreset preset) {
    PageMargins m;
    switch (preset) {
        case PageMarginPreset::Normal:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 72.0, .right_pt = 72.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Narrow:
            m = {.top_pt = 36.0, .bottom_pt = 36.0, .left_pt = 36.0, .right_pt = 36.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Moderate:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 54.0, .right_pt = 54.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Wide:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 144.0, .right_pt = 144.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Custom:
            return;
    }
    set_page_margins(m);
}

void Document::set_page_margins(const PageMargins& margins) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node mar = ensure_child(sect, "w:pgMar");
    ensure_attr(mar, "w:top").set_value(pt_to_twip(margins.top_pt));
    ensure_attr(mar, "w:bottom").set_value(pt_to_twip(margins.bottom_pt));
    ensure_attr(mar, "w:left").set_value(pt_to_twip(margins.left_pt));
    ensure_attr(mar, "w:right").set_value(pt_to_twip(margins.right_pt));
    ensure_attr(mar, "w:header").set_value(pt_to_twip(margins.header_pt));
    ensure_attr(mar, "w:footer").set_value(pt_to_twip(margins.footer_pt));
    ensure_attr(mar, "w:gutter").set_value(pt_to_twip(margins.gutter_pt));
    sort_sect_pr(sect);
}

void Document::set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    PageMargins m = page_margins();
    m.top_pt = top_pt;
    m.bottom_pt = bottom_pt;
    m.left_pt = left_pt;
    m.right_pt = right_pt;
    set_page_margins(m);
}

PageMargins Document::page_margins() const {
    PageMargins res;
    if (!m_body) return res;
    pugi::xml_node mar = m_body.child("w:sectPr").child("w:pgMar");
    if (!mar) return res;
    res.top_pt = twip_to_pt(mar.attribute("w:top").as_llong(1440));
    res.bottom_pt = twip_to_pt(mar.attribute("w:bottom").as_llong(1440));
    res.left_pt = twip_to_pt(mar.attribute("w:left").as_llong(1440));
    res.right_pt = twip_to_pt(mar.attribute("w:right").as_llong(1440));
    res.header_pt = twip_to_pt(mar.attribute("w:header").as_llong(720));
    res.footer_pt = twip_to_pt(mar.attribute("w:footer").as_llong(720));
    res.gutter_pt = twip_to_pt(mar.attribute("w:gutter").as_llong(0));
    return res;
}

void Document::set_columns(int count, double spacing_pt, bool separator_line) {
    ColumnsConfig cfg{
        .count = std::max(1, count),
        .spacing_pt = spacing_pt,
        .separator_line = separator_line
    };
    set_columns(cfg);
}

void Document::set_columns(const ColumnsConfig& config) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node cols = ensure_child(sect, "w:cols");
    ensure_attr(cols, "w:num").set_value(std::max(1, config.count));
    ensure_attr(cols, "w:space").set_value(pt_to_twip(config.spacing_pt));
    if (config.separator_line) ensure_attr(cols, "w:sep") = "1";
    else cols.remove_attribute("w:sep");
    if (config.equal_width) ensure_attr(cols, "w:equalWidth") = "1";
    sort_sect_pr(sect);
}

ColumnsConfig Document::columns() const {
    ColumnsConfig res;
    if (!m_body) return res;
    pugi::xml_node cols = m_body.child("w:sectPr").child("w:cols");
    if (!cols) return res;
    res.count = cols.attribute("w:num").as_int(1);
    res.spacing_pt = twip_to_pt(cols.attribute("w:space").as_llong(720));
    res.separator_line = (cols.attribute("w:sep").as_int(0) == 1);
    res.equal_width = (cols.attribute("w:equalWidth").as_int(1) == 1);
    return res;
}

void Document::clear_watermark() {
    for (auto& entry : m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            for (const pugi::xpath_node& xp : entry.xml_doc->select_nodes(".//w:pict")) {
                pugi::xml_node pict = xp.node();
                pugi::xml_node r = pict.parent();
                pugi::xml_node p = r ? r.parent() : pugi::xml_node();
                pict.parent().remove_child(pict);
                if (r && !r.first_child() && p) {
                    p.remove_child(r);
                    if (!p.first_child() || (p.first_child() == p.child("w:pPr") && !p.first_child().next_sibling())) {
                        p.parent().remove_child(p);
                    }
                }
            }
        }
    }
}

bool Document::has_watermark() const {
    for (const auto& entry : m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            for (const pugi::xpath_node& xp : entry.xml_doc->select_nodes(".//v:shape")) {
                std::string_view id = xp.node().attribute("id").as_string();
                if (id.starts_with("PowerPlusWatermark")) return true;
            }
        }
    }
    return false;
}

void Document::set_watermark(std::string_view text, std::string_view color_hex, WatermarkLayout layout) {
    WatermarkOptions opt;
    opt.text = text;
    opt.color_hex = color_hex;
    opt.layout = layout;
    set_watermark(opt);
}

void Document::set_watermark(const WatermarkOptions& opt) {
    clear_watermark();

    auto inject_into_header = [&](Header h) {
        Paragraph p = h.add_paragraph();
        p.set_spacing(0.0, 0.0);

        pugi::xml_node r = p.add_run().raw_node();
        ensure_child(r, "w:rPr").append_child("w:noProof");
        pugi::xml_node pict = r.append_child("w:pict");

        if (!h.raw_node().select_node(".//v:shapetype[@id='_x0000_t136']")) {
            pugi::xml_node shapetype = pict.append_child("v:shapetype");
            ensure_attr(shapetype, "id") = "_x0000_t136";
            ensure_attr(shapetype, "coordsize") = "21600,21600";
            ensure_attr(shapetype, "o:spt") = "136";
            ensure_attr(shapetype, "adj") = "10800";
            ensure_attr(shapetype, "path") = "m@7,l@8,m@5,21600l@11,21600e";

            pugi::xml_node formulas = shapetype.append_child("v:formulas");
            const char* eqns[] = {
                "sum #0 0 10800", "prod #0 2 1", "sum 21600 0 @1", "sum 0 0 @2", "sum 21600 0 @3",
                "if @0 @3 0", "if @0 21600 @1", "if @0 0 @2", "if @0 @4 21600", "mid @5 @6",
                "mid @8 @5", "mid @7 @8", "mid @6 @7", "sum @6 0 @5"
            };
            for (const char* eq : eqns) {
                formulas.append_child("v:f").append_attribute("eqn") = eq;
            }

            pugi::xml_node path = shapetype.append_child("v:path");
            path.append_attribute("textpathok") = "t";
            path.append_attribute("o:connecttype") = "custom";
            path.append_attribute("o:connectlocs") = "@9,0;@10,10800;@11,21600;@12,10800";
            path.append_attribute("o:connectangles") = "270,180,90,0";

            pugi::xml_node textpath_el = shapetype.append_child("v:textpath");
            textpath_el.append_attribute("on") = "t";
            textpath_el.append_attribute("fitpath") = "t";

            pugi::xml_node handles = shapetype.append_child("v:handles");
            pugi::xml_node vh = handles.append_child("v:h");
            vh.append_attribute("position") = "#0,bottomRight";
            vh.append_attribute("xrange") = "6629,14971";

            pugi::xml_node lock = shapetype.append_child("o:lock");
            lock.append_attribute("v:ext") = "edit";
            lock.append_attribute("text") = "t";
            lock.append_attribute("shapetype") = "t";
        }

        pugi::xml_node shape = pict.append_child("v:shape");
        const std::string shape_id = std::format("PowerPlusWatermarkObject{}", next_docpr_id());
        ensure_attr(shape, "id") = shape_id.c_str();
        ensure_attr(shape, "o:spid") = "_x0000_s2049";
        ensure_attr(shape, "type") = "#_x0000_t136";
        ensure_attr(shape, "o:allowincell") = "f";
        ensure_attr(shape, "stroked") = "f";

        const std::string style_str = std::format(
            "position:absolute;margin-left:0;margin-top:0;"
            "width:{}pt;height:{}pt;"
            "z-index:-251657216;"
            "mso-position-horizontal:center;mso-position-horizontal-relative:margin;"
            "mso-position-vertical:center;mso-position-vertical-relative:margin;{}",
            opt.width_pt,
            opt.height_pt,
            opt.layout == WatermarkLayout::Diagonal ? "rotation:315;" : ""
        );
        ensure_attr(shape, "style") = style_str.c_str();

        std::string_view clean_col = clean_hex(opt.color_hex);
        const std::string color = clean_col.empty() ? "#C0C0C0" : std::format("#{}", clean_col);
        ensure_attr(shape, "fillcolor") = color.c_str();

        pugi::xml_node fill = shape.append_child("v:fill");
        const int pct = std::clamp(static_cast<int>(std::round(opt.opacity * 100.0)), 5, 100);
        const std::string opacity_str = std::format("{}%", pct);
        ensure_attr(fill, "opacity") = opacity_str.c_str();

        pugi::xml_node textpath = shape.append_child("v:textpath");
        const double fsize = (opt.font_size_pt > 0.0) ? opt.font_size_pt : 1.0;
        const std::string tp_style = std::format("font-family:\"{}\";font-size:{}pt", opt.font_family, fsize);
        ensure_attr(textpath, "style") = tp_style.c_str();
        ensure_attr(textpath, "string") = opt.text.c_str();

        pugi::xml_node wrap = shape.append_child("w10:wrap");
        ensure_attr(wrap, "anchorx") = "margin";
        ensure_attr(wrap, "anchory") = "margin";
    };

    inject_into_header(header(HeaderFooterType::Default));
    if (different_first_page() || has_header(HeaderFooterType::FirstPage)) {
        inject_into_header(header(HeaderFooterType::FirstPage));
    }
    if (different_odd_even_pages() || has_header(HeaderFooterType::EvenPages)) {
        inject_into_header(header(HeaderFooterType::EvenPages));
    }
}

Header Document::header(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (entry.is_header && entry.type == type) {
            return Header(entry.xml_doc->child("w:hdr"), this);
        }
    }
    const std::size_t uid = next_docpr_id();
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
    hdr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    hdr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    hdr.append_attribute("xmlns:v") = "urn:schemas-microsoft-com:vml";
    hdr.append_attribute("xmlns:o") = "urn:schemas-microsoft-com:office:office";
    hdr.append_attribute("xmlns:w10") = "urn:schemas-microsoft-com:office:word";

    m_header_footers.push_back(entry);

    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node ref = sect.append_child("w:headerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);
    return Header(hdr, this);
}

Footer Document::footer(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (!entry.is_header && entry.type == type) {
            return Footer(entry.xml_doc->child("w:ftr"), this);
        }
    }
    const std::size_t uid = next_docpr_id();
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
    ftr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    ftr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

    m_header_footers.push_back(entry);

    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node ref = sect.append_child("w:footerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);
    return Footer(ftr, this);
}

bool Document::has_header(HeaderFooterType type) const noexcept {
    return std::any_of(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) {
        return e.is_header && e.type == type;
    });
}

bool Document::has_footer(HeaderFooterType type) const noexcept {
    return std::any_of(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) {
        return !e.is_header && e.type == type;
    });
}

bool Document::remove_header(HeaderFooterType type) {
    auto it = std::find_if(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) {
        return e.is_header && e.type == type;
    });
    if (it == m_header_footers.end()) return false;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) {
        for (pugi::xml_node ref = sect.child("w:headerReference"); ref; ref = ref.next_sibling("w:headerReference")) {
            if (ref.attribute("r:id").as_string() == it->rel_id) {
                sect.remove_child(ref);
                break;
            }
        }
    }
    if (m_has_rels_doc) {
        pugi::xml_node rels = m_rels_doc.child("Relationships");
        for (pugi::xml_node r = rels.child("Relationship"); r; r = r.next_sibling("Relationship")) {
            if (r.attribute("Id").as_string() == it->rel_id) {
                rels.remove_child(r);
                break;
            }
        }
    }
    m_header_footers.erase(it);
    return true;
}

bool Document::remove_footer(HeaderFooterType type) {
    auto it = std::find_if(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) {
        return !e.is_header && e.type == type;
    });
    if (it == m_header_footers.end()) return false;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) {
        for (pugi::xml_node ref = sect.child("w:footerReference"); ref; ref = ref.next_sibling("w:footerReference")) {
            if (ref.attribute("r:id").as_string() == it->rel_id) {
                sect.remove_child(ref);
                break;
            }
        }
    }
    if (m_has_rels_doc) {
        pugi::xml_node rels = m_rels_doc.child("Relationships");
        for (pugi::xml_node r = rels.child("Relationship"); r; r = r.next_sibling("Relationship")) {
            if (r.attribute("Id").as_string() == it->rel_id) {
                rels.remove_child(r);
                break;
            }
        }
    }
    m_header_footers.erase(it);
    return true;
}

void Document::set_different_first_page(bool different) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    if (different) ensure_child(sect, "w:titlePg");
    else sect.remove_child("w:titlePg");
    sort_sect_pr(sect);
}

bool Document::different_first_page() const noexcept {
    return m_body && static_cast<bool>(m_body.child("w:sectPr").child("w:titlePg"));
}

void Document::set_different_odd_even_pages(bool different) {
    m_different_odd_even = different;
    if (m_body) {
        pugi::xml_node sect = m_body.child("w:sectPr");
        if (sect) sect.remove_child("w:evenAndOddHeaders");
    }
}

bool Document::different_odd_even_pages() const noexcept {
    return m_different_odd_even;
}

std::string Document::get_text() const {
    std::string text;
    if (!m_body) return text;
    for (pugi::xml_node child : m_body.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            text += Paragraph(child).text();
            text += '\n';
        } else if (name == "w:tbl") {
            for (const auto& row : Table(child).rows()) {
                for (const auto& cell : row.cells()) {
                    text += cell.text();
                }
            }
        }
    }
    return text;
}

std::size_t Document::replace_text(std::string_view placeholder, std::string_view replacement) {
    if (placeholder.empty()) return 0;

    std::size_t total_replaced = 0;
    const std::vector<std::pair<std::string_view, std::string_view>> single_pair = {
        {placeholder, replacement}
    };

    // 1. Замена во всех абзацах, таблицах, TextBox (<wps:txbx>), подписях фигур и VML тела документа
    if (m_body) {
        for (const pugi::xpath_node& xp : m_body.select_nodes(".//w:p")) {
            total_replaced += Paragraph(xp.node()).replace_text(placeholder, replacement);
        }
        total_replaced += replace_in_drawing_and_vml(m_body, single_pair);
    }

    // 2. Замена во всех подключенных колонтитулах (включая таблицы, TextBox, VML-водяные знаки и фигуры)
    for (auto& entry : m_header_footers) {
        if (!entry.xml_doc) continue;
        for (const pugi::xpath_node& xp : entry.xml_doc->select_nodes(".//w:p")) {
            total_replaced += Paragraph(xp.node()).replace_text(placeholder, replacement);
        }
        total_replaced += replace_in_drawing_and_vml(*entry.xml_doc, single_pair);
    }

    return total_replaced;
}

std::size_t Document::replace_all(const std::unordered_map<std::string, std::string>& replacements) {
    if (replacements.empty()) return 0;

    std::size_t total_replaced = 0;
    std::vector<std::pair<std::string_view, std::string_view>> pairs;
    pairs.reserve(replacements.size());
    for (const auto& [k, v] : replacements) {
        if (!k.empty()) pairs.emplace_back(k, v);
    }
    if (pairs.empty()) return 0;

    auto process_root = [&](pugi::xml_node root) {
        if (!root) return;
        for (const pugi::xpath_node& xp : root.select_nodes(".//w:p")) {
            Paragraph para(xp.node());
            for (const auto& [placeholder, replacement] : pairs) {
                total_replaced += para.replace_text(placeholder, replacement);
            }
        }
        total_replaced += replace_in_drawing_and_vml(root, pairs);
    };

    process_root(m_body);

    for (auto& entry : m_header_footers) {
        if (entry.xml_doc) {
            process_root(*entry.xml_doc);
        }
    }

    return total_replaced;
}

std::size_t Document::merge_table_rows(std::string_view block_name,
                                       std::span<const TemplateRowData> rows_data) {
    if (block_name.empty()) return 0;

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
    if (m_body) {
        total_cloned += process_table_mail_merge_in_root(m_body, open_tag, close_tag, rows_data);
    }
    for (auto& entry : m_header_footers) {
        if (entry.xml_doc) {
            total_cloned += process_table_mail_merge_in_root(*entry.xml_doc, open_tag, close_tag, rows_data);
        }
    }
    return total_cloned;
}

std::size_t Document::render_template(
    const std::unordered_map<std::string, std::string>& global_replacements,
    const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks) {
    std::size_t total_ops = 0;
    for (const auto& [block_name, rows] : table_blocks) {
        total_ops += merge_table_rows(block_name, rows);
    }
    total_ops += replace_all(global_replacements);
    return total_ops;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_body.children("w:p")) {
        res.emplace_back(p);
    }
    return res;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node sect = m_body.child("w:sectPr");
    pugi::xml_node p = sect ? m_body.insert_child_before("w:p", sect) : m_body.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_body.insert_child_after("w:p", target.raw_node());
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) {
    return m_body.remove_child(target.raw_node());
}

TextRun Document::add_hyperlink(Paragraph target_paragraph,
                                std::string_view text,
                                std::string_view url,
                                const TextStyle& style,
                                std::string_view tooltip) {
    if (!url.empty() && url.front() == '#') {
        return add_internal_hyperlink(target_paragraph, text, url.substr(1), style, tooltip);
    }

    const std::size_t uid = next_docpr_id();
    EmbeddedHyperlink hl;
    hl.rel_id = std::format("rIdHl{}", uid);
    hl.url = std::string(url);
    m_known_rels[hl.rel_id] = hl.url;
    m_hyperlinks.push_back(hl);

    return target_paragraph.add_external_hyperlink_with_rel(hl.rel_id, text, style, tooltip);
}

Paragraph Document::add_hyperlink(std::string_view text,
                                  std::string_view url,
                                  const TextStyle& style,
                                  Alignment align,
                                  std::string_view tooltip) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_hyperlink(p, text, url, style, tooltip);
    return p;
}

TextRun Document::add_internal_hyperlink(Paragraph target_paragraph,
                                         std::string_view text,
                                         std::string_view anchor,
                                         const TextStyle& style,
                                         std::string_view tooltip) {
    return target_paragraph.add_internal_hyperlink(anchor, text, style, tooltip);
}

Paragraph Document::add_internal_hyperlink(std::string_view text,
                                           std::string_view anchor,
                                           const TextStyle& style,
                                           Alignment align,
                                           std::string_view tooltip) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_internal_hyperlink(anchor, text, style, tooltip);
    return p;
}

int Document::add_bookmark(Paragraph target_paragraph, std::string_view bookmark_name) {
    const int id = next_bookmark_id();
    return target_paragraph.add_bookmark(bookmark_name, id);
}

std::vector<BookmarkInfo> Document::bookmarks() const {
    std::vector<BookmarkInfo> all;
    if (!m_body) return all;
    for (const pugi::xpath_node& xp : m_body.select_nodes(".//w:bookmarkStart")) {
        pugi::xml_node bm = xp.node();
        BookmarkInfo info;
        info.id = bm.attribute("w:id").as_int(0);
        info.name = bm.attribute("w:name").as_string();
        if (!info.name.empty()) {
            all.push_back(std::move(info));
        }
    }
    return all;
}

std::vector<HyperlinkInfo> Document::hyperlinks() const {
    std::vector<HyperlinkInfo> all;
    if (!m_body) return all;
    for (const pugi::xpath_node& xp : m_body.select_nodes(".//w:p")) {
        auto hls = Paragraph(xp.node()).hyperlinks();
        for (auto& info : hls) {
            if (!info.relationship_id.empty()) {
                for (const auto& emb : m_hyperlinks) {
                    if (emb.rel_id == info.relationship_id) {
                        info.url = emb.url;
                        break;
                    }
                }
                if (info.url.empty()) {
                    if (auto it = m_known_rels.find(info.relationship_id); it != m_known_rels.end()) {
                        info.url = it->second;
                    }
                }
            }
            all.push_back(std::move(info));
        }
    }
    return all;
}

std::vector<Table> Document::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_body.children("w:tbl")) {
        res.emplace_back(tbl);
    }
    return res;
}

Table Document::add_table(size_t rows, size_t cols) {
    pugi::xml_node sect = m_body.child("w:sectPr");
    pugi::xml_node t = sect ? m_body.insert_child_before("w:tbl", sect) : m_body.append_child("w:tbl");
    init_table_structure(t, rows, cols);
    return Table(t);
}

bool Document::remove_table(const Table& target) {
    return m_body.remove_child(target.raw_node());
}

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px) {
    std::ifstream f(image_path, std::ios::binary | std::ios::ate);
    if (!f) {
        set_error(ErrorCode::MediaReadFailed, "Не удалось открыть изображение", image_path.string(), errno);
        return false;
    }
    std::streamsize sz = f.tellg();
    if (sz <= 0) {
        set_error(ErrorCode::MediaReadFailed, "Файл изображения пуст", image_path.string());
        return false;
    }
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(data.data()), sz)) {
        set_error(ErrorCode::MediaReadFailed, "Ошибка чтения файла изображения", image_path.string(), errno);
        return false;
    }
    return add_image_from_memory(target_paragraph, data.data(), data.size(), image_path.extension().string(), width_px, height_px);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_image(p, image_path, width_px, height_px);
    return p;
}

bool Document::add_image_from_memory(Paragraph target_paragraph,
                                     const void* data,
                                     size_t size_bytes,
                                     std::string_view extension,
                                     double width_px,
                                     double height_px) {
    if (!data || size_bytes == 0) return false;
    const std::size_t uid = next_docpr_id();
    EmbeddedMedia m;
    m.rel_id = std::format("rIdImg{}", uid);
    std::string ext(extension);
    if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    m.extension = ext;
    m.filename = std::format("image{}.{}", uid, ext);
    m.target_in_word = std::format("media/{}", m.filename);
    m.archive_path = std::format("word/{}", m.target_in_word);
    m.is_lazy_in_source = false;

    if (ext == "png") m.content_type = "image/png";
    else if (ext == "bmp") m.content_type = "image/bmp";
    else if (ext == "gif") m.content_type = "image/gif";
    else m.content_type = "image/jpeg";

    const auto* pbytes = static_cast<const std::uint8_t*>(data);
    m.data.assign(pbytes, pbytes + size_bytes);
    m_known_rels[m.rel_id] = m.target_in_word;
    m_media.push_back(m);

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(height_px));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(uid));
    ensure_attr(docPr, "name") = m.filename.c_str();

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node pic = graphicData.append_child("pic:pic");
    ensure_attr(pic, "xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node nvPicPr = pic.append_child("pic:nvPicPr");
    pugi::xml_node cNvPr = nvPicPr.append_child("pic:cNvPr");
    ensure_attr(cNvPr, "id") = "0";
    ensure_attr(cNvPr, "name") = m.filename.c_str();
    nvPicPr.append_child("pic:cNvPicPr");

    pugi::xml_node blipFill = pic.append_child("pic:blipFill");
    pugi::xml_node blip = blipFill.append_child("a:blip");
    ensure_attr(blip, "r:embed") = m.rel_id.c_str();
    blipFill.append_child("a:stretch").append_child("a:fillRect");

    pugi::xml_node spPr = pic.append_child("pic:spPr");
    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    ensure_attr(xfrm.append_child("a:off"), "x") = "0";
    ensure_attr(xfrm.child("a:off"), "y") = "0";
    pugi::xml_node ext_node = xfrm.append_child("a:ext");
    ensure_attr(ext_node, "cx").set_value(px_to_emu(width_px));
    ensure_attr(ext_node, "cy").set_value(px_to_emu(height_px));
    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    prstGeom.append_attribute("prst") = "rect";
    prstGeom.append_child("a:avLst");

    return true;
}

std::vector<std::uint8_t> Document::extract_image_data(std::string_view rel_id_or_archive_path) const {
    for (const auto& m : m_media) {
        if (m.rel_id == rel_id_or_archive_path ||
            m.archive_path == rel_id_or_archive_path ||
            m.target_in_word == rel_id_or_archive_path) {
            if (!m.is_lazy_in_source && !m.data.empty()) {
                return m.data;
            }
            break;
        }
    }
    if (!m_source_path.empty()) {
        std::string path(rel_id_or_archive_path);
        if (auto it = m_known_rels.find(path); it != m_known_rels.end()) {
            path = it->second;
        }
        if (!path.starts_with("word/")) path = std::format("word/{}", path);
        ZipReaderGuard reader;
        if (reader.open_file(m_source_path)) {
            int idx = mz_zip_reader_locate_file(reader.ptr(), path.c_str(), nullptr, 0);
            if (idx >= 0) {
                size_t sz = 0;
                MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.ptr(), idx, &sz, 0));
                if (buf) {
                    const auto* p = static_cast<const std::uint8_t*>(buf.get());
                    return std::vector<std::uint8_t>(p, p + sz);
                }
            }
        }
    }
    return {};
}

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    const std::size_t uid = next_docpr_id();
    EmbeddedChart c;
    c.rel_id = std::format("rIdChart{}", uid);
    std::string fname = std::format("chart{}.xml", uid);
    c.target_in_word = std::format("charts/{}", fname);
    c.archive_path = std::format("word/{}", c.target_in_word);

    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">\n"
        "  <c:chart>\n";

    if (!chart.title.empty()) {
        xml += std::format(
            "    <c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>{}</a:t></a:r></a:p></c:rich></c:tx></c:title>\n",
            escape_xml(chart.title)
        );
    }

    xml += "    <c:plotArea>\n      <c:layout/>\n";

    if (chart.type == ChartType::Bar) {
        xml += "      <c:barChart>\n        <c:barDir val=\"col\"/><c:grouping val=\"clustered\"/>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "      <c:lineChart>\n        <c:grouping val=\"standard\"/>\n";
    } else {
        xml += "      <c:pieChart>\n        <c:firstSliceAng val=\"0\"/>\n";
    }

    for (size_t s_idx = 0; s_idx < chart.series.size(); ++s_idx) {
        const auto& s = chart.series[s_idx];
        xml += std::format(
            "        <c:ser>\n"
            "          <c:idx val=\"{}\"/><c:order val=\"{}\"/>\n"
            "          <c:tx><c:v>{}</c:v></c:tx>\n"
            "          <c:cat><c:strLit><c:ptCount val=\"{}\"/>\n",
            s_idx, s_idx, escape_xml(s.name), chart.categories.size()
        );
        for (size_t i = 0; i < chart.categories.size(); ++i) {
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, escape_xml(chart.categories[i]));
        }
        xml += std::format(
            "          </c:strLit></c:cat>\n"
            "          <c:val><c:numLit><c:ptCount val=\"{}\"/>\n",
            s.values.size()
        );
        for (size_t i = 0; i < s.values.size(); ++i) {
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, s.values[i]);
        }
        xml += "          </c:numLit></c:val>\n        </c:ser>\n";
    }

    if (chart.type == ChartType::Bar) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:barChart>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:lineChart>\n";
    } else {
        xml += "      </c:pieChart>\n";
    }

    if (chart.type != ChartType::Pie) {
        xml +=
            "      <c:catAx><c:axId val=\"1\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"b\"/><c:crossAx val=\"2\"/><c:crosses val=\"autoZero\"/></c:catAx>\n"
            "      <c:valAx><c:axId val=\"2\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"l\"/><c:crossAx val=\"1\"/><c:crosses val=\"autoZero\"/></c:valAx>\n";
    }

    xml +=
        "    </c:plotArea>\n"
        "    <c:legend><c:legendPos val=\"r\"/><c:layout/></c:legend>\n"
        "    <c:plotVisOnly val=\"1\"/>\n"
        "    <c:dispBlanksAs val=\"gap\"/>\n"
        "  </c:chart>\n"
        "</c:chartSpace>\n";

    c.xml_content = std::move(xml);
    m_known_rels[c.rel_id] = c.target_in_word;
    m_charts.push_back(c);

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(chart.width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(chart.height_px));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(uid));
    ensure_attr(docPr, "name") = "Chart";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/chart";

    pugi::xml_node chartNode = graphicData.append_child("c:chart");
    ensure_attr(chartNode, "xmlns:c") = "http://schemas.openxmlformats.org/drawingml/2006/chart";
    ensure_attr(chartNode, "xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ensure_attr(chartNode, "r:id") = c.rel_id.c_str();

    return true;
}

Paragraph Document::add_chart(const ChartData& chart, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_chart(p, chart);
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> all;
    for (const auto& p : paragraphs()) {
        auto cs = p.charts();
        all.insert(all.end(), cs.begin(), cs.end());
    }
    return all;
}

ChartData Document::extract_chart_data(std::string_view rel_id_or_archive_path) const {
    ChartData cd;
    for (const auto& c : m_charts) {
        if (c.rel_id == rel_id_or_archive_path ||
            c.archive_path == rel_id_or_archive_path ||
            c.target_in_word == rel_id_or_archive_path) {
            pugi::xml_document doc;
            if (doc.load_string(c.xml_content.c_str())) {
                cd.title = doc.select_node(".//c:title//a:t").node().child_value();
                if (doc.select_node(".//c:lineChart")) cd.type = ChartType::Line;
                else if (doc.select_node(".//c:pieChart")) cd.type = ChartType::Pie;
                else cd.type = ChartType::Bar;
                bool cats_loaded = false;
                for (const auto& ser : doc.select_nodes(".//c:ser")) {
                    if (!cats_loaded) {
                        for (const auto& pt : ser.node().select_nodes(".//c:cat//c:v")) {
                            cd.categories.push_back(pt.node().child_value());
                        }
                        cats_loaded = true;
                    }
                    ChartSeries cs;
                    cs.name = ser.node().select_node(".//c:tx//c:v").node().child_value();
                    for (const auto& val : ser.node().select_nodes(".//c:val//c:v")) {
                        cs.values.push_back(val.node().text().as_double());
                    }
                    cd.series.push_back(std::move(cs));
                }
            }
            break;
        }
    }
    return cd;
}

TextBox Document::add_text_box(const TextBoxOptions& options, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_text_box(options);
}

Equation Document::add_equation(Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_equation();
}

Paragraph Document::add_symbol(Symbol sym, const TextStyle& style, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_symbol(sym, style);
    return p;
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
}

bool Document::save(const std::filesystem::path& file_path) const {
    std::filesystem::path target = file_path.empty() ? m_source_path : file_path;
    if (target.empty()) {
        set_error(ErrorCode::FileNotFound, "Целевой путь для сохранения не указан");
        return false;
    }

    std::filesystem::path tmp_path = target;
    tmp_path += ".tmp";

    ZipWriterGuard writer;
    if (!writer.open_file(tmp_path)) {
        set_error(ErrorCode::FileAccessDenied, "Не удалось открыть временный файл для записи", tmp_path.string(), errno);
        return false;
    }

    const bool has_source_archive = !m_source_path.empty() && std::filesystem::exists(m_source_path);
    ZipReaderGuard source_reader;
    const bool source_opened = has_source_archive && source_reader.open_file(m_source_path);

    auto source_has_file = [&](const char* archive_entry) noexcept -> bool {
        if (!source_opened) return false;
        return mz_zip_reader_locate_file(source_reader.ptr(), archive_entry, nullptr, 0) >= 0;
    };

    std::unordered_set<std::string> written_files;
    written_files.reserve(48);

    const bool has_lists = uses_list_numbering(m_doc);
    bool has_fields = m_update_fields_on_open || uses_dynamic_fields(m_doc);
    if (!has_fields) {
        for (const auto& hf : m_header_footers) {
            if (hf.xml_doc && uses_dynamic_fields(*hf.xml_doc)) {
                has_fields = true;
                break;
            }
        }
    }

    std::string doc_xml = serialize_xml_doc(m_doc, 16384);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/document.xml", doc_xml.data(), doc_xml.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/document.xml", target.string());
        return false;
    }
    written_files.insert("word/document.xml");

    for (const auto& entry : m_header_footers) {
        if (!entry.xml_doc) continue;
        std::string xml = serialize_xml_doc(*entry.xml_doc, 2048);
        if (!mz_zip_writer_add_mem(writer.ptr(), entry.archive_path.c_str(), xml.data(), xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать колонтитул: {}", entry.archive_path), target.string());
            return false;
        }
        written_files.insert(entry.archive_path);
    }

    for (const auto& m : m_media) {
        if (m.is_lazy_in_source && source_has_file(m.archive_path.c_str())) {
            continue;
        }
        if (!mz_zip_writer_add_mem(writer.ptr(), m.archive_path.c_str(), m.data.data(), m.data.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать изображение: {}", m.archive_path), target.string());
            return false;
        }
        written_files.insert(m.archive_path);
    }

    for (const auto& c : m_charts) {
        if (!mz_zip_writer_add_mem(writer.ptr(), c.archive_path.c_str(), c.xml_content.data(), c.xml_content.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать график: {}", c.archive_path), target.string());
            return false;
        }
        written_files.insert(c.archive_path);
    }

    // Сохранение docProps/core.xml с поддержкой Round-Trip существующего XML-дерева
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
        pugi::xml_node cp = ensure_child(core_doc, "cp:coreProperties");
        ensure_attr(cp, "xmlns:cp") = "http://schemas.openxmlformats.org/package/2006/metadata/core-properties";
        ensure_attr(cp, "xmlns:dc") = "http://purl.org/dc/elements/1.1/";
        ensure_attr(cp, "xmlns:dcterms") = "http://purl.org/dc/terms/";
        ensure_attr(cp, "xmlns:dcmitype") = "http://purl.org/dc/dcmitype/";
        ensure_attr(cp, "xmlns:xsi") = "http://www.w3.org/2001/XMLSchema-instance";

        ensure_child(cp, "dc:title").text().set(m_properties.title.c_str());
        ensure_child(cp, "dc:subject").text().set(m_properties.subject.c_str());
        ensure_child(cp, "dc:creator").text().set(m_properties.author.c_str());
        ensure_child(cp, "cp:keywords").text().set(m_properties.keywords.c_str());
        ensure_child(cp, "dc:description").text().set(m_properties.description.c_str());
        ensure_child(cp, "cp:lastModifiedBy").text().set(m_properties.last_modified_by.c_str());
        ensure_child(cp, "cp:revision").text().set(std::max(1, m_properties.revision));
        if (!m_properties.category.empty() || cp.child("cp:category")) {
            ensure_child(cp, "cp:category").text().set(m_properties.category.c_str());
        }

        pugi::xml_node created = ensure_child(cp, "dcterms:created");
        ensure_attr(created, "xsi:type") = "dcterms:W3CDTF";
        created.text().set(m_properties.created_iso8601.empty() ? "2026-11-07T00:00:00Z" : m_properties.created_iso8601.c_str());

        pugi::xml_node modified = ensure_child(cp, "dcterms:modified");
        ensure_attr(modified, "xsi:type") = "dcterms:W3CDTF";
        modified.text().set(m_properties.modified_iso8601.empty() ? "2026-11-07T00:00:00Z" : m_properties.modified_iso8601.c_str());

        std::string core_str = serialize_xml_doc(core_doc, 1024);
        mz_zip_writer_add_mem(writer.ptr(), "docProps/core.xml", core_str.data(), core_str.size(), kZipCompression);
        written_files.insert("docProps/core.xml");
    }

    // Сохранение docProps/app.xml с поддержкой Round-Trip существующего XML-дерева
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
        pugi::xml_node props_node = ensure_child(app_doc, "Properties");
        ensure_attr(props_node, "xmlns") = "http://schemas.openxmlformats.org/officeDocument/2006/extended-properties";
        ensure_attr(props_node, "xmlns:vt") = "http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes";

        ensure_child(props_node, "Application").text().set(m_properties.application.empty() ? "DocxLite" : m_properties.application.c_str());
        if (!props_node.child("DocSecurity")) {
            props_node.append_child("DocSecurity").text().set(0);
        }
        if (!props_node.child("ScaleCrop")) {
            props_node.append_child("ScaleCrop").text().set("false");
        }
        ensure_child(props_node, "Company").text().set(m_properties.company.c_str());
        ensure_child(props_node, "AppVersion").text().set(m_properties.app_version.empty() ? "1.0" : m_properties.app_version.c_str());

        std::string app_str = serialize_xml_doc(app_doc, 1024);
        mz_zip_writer_add_mem(writer.ptr(), "docProps/app.xml", app_str.data(), app_str.size(), kZipCompression);
        written_files.insert("docProps/app.xml");
    }

    if (!source_has_file("_rels/.rels")) {
        pugi::xml_document root_rels_doc;
        pugi::xml_node rrels_decl = root_rels_doc.prepend_child(pugi::node_declaration);
        rrels_decl.append_attribute("version") = "1.0";
        rrels_decl.append_attribute("encoding") = "UTF-8";
        rrels_decl.append_attribute("standalone") = "yes";

        pugi::xml_node rrels = root_rels_doc.append_child("Relationships");
        rrels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";

        auto add_root_rel = [&](const char* id, const char* type, const char* tgt) {
            pugi::xml_node r = rrels.append_child("Relationship");
            r.append_attribute("Id") = id;
            r.append_attribute("Type") = type;
            r.append_attribute("Target") = tgt;
        };
        add_root_rel("rId1", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument", "word/document.xml");
        add_root_rel("rId2", "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties", "docProps/core.xml");
        add_root_rel("rId3", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties", "docProps/app.xml");

        std::string rrels_str = serialize_xml_doc(root_rels_doc, 1024);
        mz_zip_writer_add_mem(writer.ptr(), "_rels/.rels", rrels_str.data(), rrels_str.size(), kZipCompression);
        written_files.insert("_rels/.rels");
    }

    if (m_has_settings_doc) {
        pugi::xml_document settings_copy;
        settings_copy.reset(m_settings_doc);
        pugi::xml_node sroot = ensure_child(settings_copy, "w:settings");
        ensure_child(sroot, "w:displayBackgroundShape");
        if (m_different_odd_even) {
            ensure_child(sroot, "w:evenAndOddHeaders");
        } else {
            sroot.remove_child("w:evenAndOddHeaders");
        }
        if (has_fields) {
            ensure_attr(ensure_child(sroot, "w:updateFields"), "w:val") = "true";
        } else if (!m_update_fields_on_open) {
            sroot.remove_child("w:updateFields");
        }
        std::string settings_str = serialize_xml_doc(settings_copy, 2048);
        mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings_str.data(), settings_str.size(), kZipCompression);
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
        mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings.data(), settings.size(), kZipCompression);
        written_files.insert("word/settings.xml");
    }

    if (!source_has_file("word/styles.xml")) {
        const char* default_styles =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading1\">\n"
            "    <w:name w:val=\"heading 1\"/>\n"
            "    <w:pPr><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"40\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading2\">\n"
            "    <w:name w:val=\"heading 2\"/>\n"
            "    <w:pPr><w:spacing w:before=\"160\" w:after=\"80\"/><w:outlineLvl w:val=\"1\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"32\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading3\">\n"
            "    <w:name w:val=\"heading 3\"/>\n"
            "    <w:pPr><w:spacing w:before=\"120\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"1F3763\"/><w:sz w:val=\"28\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading4\">\n"
            "    <w:name w:val=\"heading 4\"/>\n"
            "    <w:pPr><w:spacing w:before=\"100\" w:after=\"40\"/><w:outlineLvl w:val=\"3\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:i/><w:color w:val=\"2F5496\"/><w:sz w:val=\"24\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading5\">\n"
            "    <w:name w:val=\"heading 5\"/>\n"
            "    <w:pPr><w:spacing w:before=\"80\" w:after=\"40\"/><w:outlineLvl w:val=\"4\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:color w:val=\"2F5496\"/><w:sz w:val=\"22\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading6\">\n"
            "    <w:name w:val=\"heading 6\"/>\n"
            "    <w:pPr><w:spacing w:before=\"60\" w:after=\"40\"/><w:outlineLvl w:val=\"5\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:i/><w:color w:val=\"1F3763\"/><w:sz w:val=\"20\"/></w:rPr>\n"
            "  </w:style>\n"
            "</w:styles>";
        mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", default_styles, std::strlen(default_styles), kZipCompression);
        written_files.insert("word/styles.xml");
    }

    if (has_lists && !source_has_file("word/numbering.xml")) {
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
            num_str += std::format(
                "    <w:lvl w:ilvl=\"{}\">\n"
                "      <w:start w:val=\"1\"/>\n"
                "      <w:numFmt w:val=\"decimal\"/>\n"
                "      <w:lvlText w:val=\"%{}.\"/>\n"
                "      <w:lvlJc w:val=\"left\"/>\n"
                "      <w:pPr><w:ind w:left=\"{}\" w:hanging=\"360\"/></w:pPr>\n"
                "    </w:lvl>\n",
                lvl, lvl + 1, 720 * (lvl + 1)
            );
        }
        num_str +=
            "  </w:abstractNum>\n"
            "  <w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>\n"
            "  <w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>\n"
            "</w:numbering>";
        mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression);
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
        pugi::xml_node drels_root = drels_doc.append_child("Relationships");
        drels_root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }
    pugi::xml_node drels = ensure_child(drels_doc, "Relationships");
    if (!drels.attribute("xmlns")) {
        drels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }

    auto upsert_doc_rel = [&](const char* id, const char* type, const char* tgt, const char* mode = nullptr) {
        for (pugi::xml_node r : drels.children("Relationship")) {
            if (std::strcmp(r.attribute("Id").as_string(), id) == 0) {
                ensure_attr(r, "Type") = type;
                ensure_attr(r, "Target") = tgt;
                if (mode) ensure_attr(r, "TargetMode") = mode;
                return;
            }
        }
        pugi::xml_node r = drels.append_child("Relationship");
        r.append_attribute("Id") = id;
        r.append_attribute("Type") = type;
        r.append_attribute("Target") = tgt;
        if (mode) r.append_attribute("TargetMode") = mode;
    };

    auto has_rel_by_type_suffix = [&](std::string_view suffix) noexcept -> bool {
        for (pugi::xml_node r : drels.children("Relationship")) {
            std::string_view t = r.attribute("Type").as_string();
            if (t.ends_with(suffix)) return true;
        }
        return false;
    };

    if (!has_rel_by_type_suffix("/styles")) {
        upsert_doc_rel("rIdStyles", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles", "styles.xml");
    }
    if (!has_rel_by_type_suffix("/settings")) {
        upsert_doc_rel("rIdSettings", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings", "settings.xml");
    }
    if (has_lists && !has_rel_by_type_suffix("/numbering")) {
        upsert_doc_rel("rIdNumbering", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering", "numbering.xml");
    }

    for (const auto& entry : m_header_footers) {
        const char* type = entry.is_header
            ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"
            : "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer";
        upsert_doc_rel(entry.rel_id.c_str(), type, entry.filename.c_str());
    }

    for (const auto& m : m_media) {
        upsert_doc_rel(m.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", m.target_in_word.c_str());
    }

    for (const auto& c : m_charts) {
        upsert_doc_rel(c.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart", c.target_in_word.c_str());
    }

    for (const auto& hl : m_hyperlinks) {
        upsert_doc_rel(hl.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink", hl.url.c_str(), "External");
    }

    std::string drels_str = serialize_xml_doc(drels_doc, 2048);
    mz_zip_writer_add_mem(writer.ptr(), "word/_rels/document.xml.rels", drels_str.data(), drels_str.size(), kZipCompression);
    written_files.insert("word/_rels/document.xml.rels");

    pugi::xml_document ct_doc;
    if (m_has_content_types_doc) {
        ct_doc.reset(m_content_types_doc);
    } else {
        pugi::xml_node ct_decl = ct_doc.prepend_child(pugi::node_declaration);
        ct_decl.append_attribute("version") = "1.0";
        ct_decl.append_attribute("encoding") = "UTF-8";
        ct_decl.append_attribute("standalone") = "yes";
        pugi::xml_node types_root = ct_doc.append_child("Types");
        types_root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }
    pugi::xml_node types = ensure_child(ct_doc, "Types");
    if (!types.attribute("xmlns")) {
        types.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }

    auto upsert_def = [&](const char* ext, const char* ct) {
        for (pugi::xml_node d : types.children("Default")) {
            if (std::strcmp(d.attribute("Extension").as_string(), ext) == 0) {
                ensure_attr(d, "ContentType") = ct;
                return;
            }
        }
        pugi::xml_node d = types.prepend_child("Default");
        d.append_attribute("Extension") = ext;
        d.append_attribute("ContentType") = ct;
    };
    upsert_def("rels", "application/vnd.openxmlformats-package.relationships+xml");
    upsert_def("xml", "application/xml");
    upsert_def("png", "image/png");
    upsert_def("jpeg", "image/jpeg");
    upsert_def("jpg", "image/jpeg");
    upsert_def("bmp", "image/bmp");
    upsert_def("gif", "image/gif");

    auto upsert_over = [&](const char* part, const char* ct) {
        for (pugi::xml_node o : types.children("Override")) {
            if (std::strcmp(o.attribute("PartName").as_string(), part) == 0) {
                ensure_attr(o, "ContentType") = ct;
                return;
            }
        }
        pugi::xml_node o = types.append_child("Override");
        o.append_attribute("PartName") = part;
        o.append_attribute("ContentType") = ct;
    };
    upsert_over("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    upsert_over("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
    upsert_over("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
    if (has_lists || source_has_file("word/numbering.xml")) {
        upsert_over("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
    }
    upsert_over("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
    upsert_over("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");

    for (const auto& entry : m_header_footers) {
        std::string part = std::format("/{}", entry.archive_path);
        const char* ct = entry.is_header
            ? "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"
            : "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml";
        upsert_over(part.c_str(), ct);
    }

    for (const auto& c : m_charts) {
        std::string part = std::format("/{}", c.archive_path);
        upsert_over(part.c_str(), "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
    }

    std::string ct_str = serialize_xml_doc(ct_doc, 2048);
    mz_zip_writer_add_mem(writer.ptr(), "[Content_Types].xml", ct_str.data(), ct_str.size(), kZipCompression);
    written_files.insert("[Content_Types].xml");

    if (source_opened) {
        mz_uint num_files = mz_zip_reader_get_num_files(source_reader.ptr());
        for (mz_uint i = 0; i < num_files; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(source_reader.ptr(), i, &stat)) {
                if (!written_files.contains(stat.m_filename)) {
                    mz_zip_writer_add_from_zip_reader(writer.ptr(), source_reader.ptr(), i);
                }
            }
        }
        source_reader.close();
    }

    if (!writer.finalize()) {
        set_error(ErrorCode::ZipFinalizationFailed, "Не удалось финализировать ZIP-архив", tmp_path.string());
        return false;
    }
    writer.close();

    std::error_code ec;
    std::filesystem::rename(tmp_path, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        if (!ec) {
            std::filesystem::rename(tmp_path, target, ec);
        }
        if (ec) {
            set_error(
                ErrorCode::TempFileRenameFailed,
                std::format("Не удалось заменить целевой файл (возможно, он заблокирован Microsoft Word). Временная копия сохранена: {}", tmp_path.string()),
                target.string(),
                ec.value()
            );
            return false;
        }
    }

    set_error(ErrorCode::Success, "");
    return true;
}

} // namespace docxlite