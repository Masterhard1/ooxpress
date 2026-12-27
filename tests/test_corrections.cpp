// Регрессионные тесты на исправления из CORRECTIONS.md.
// Каждый блок помечен номером правки, которую он защищает от регрессии.
#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
// shim переименовывает все символы miniz в docxlite_* (CORRECTIONS.md, пункт 8)
#include "docxlite_miniz_prefix.h"

#if defined(_WIN32)
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view expr, int line) noexcept {
    if (!condition) {
        std::string msg = std::format("[FAIL] Line {}: {}\n", line, expr);
        std::fwrite(msg.data(), 1, msg.size(), stderr);
        ++g_failures;
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)

// Минимальный валидный 1x1 PNG в памяти
constexpr std::uint8_t kMinimalPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
    0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
    0x42, 0x60, 0x82
};

// «Вторая» картинка: тот же PNG с испорченным байтом данных
std::vector<std::uint8_t> make_second_png() {
    std::vector<std::uint8_t> data(std::begin(kMinimalPng), std::end(kMinimalPng));
    data[40] ^= 0xFF;
    return data;
}

// ---- Хелперы сборки/разборки DOCX вручную (miniz) ----

std::vector<std::uint8_t> build_docx(const std::vector<std::pair<std::string, std::string>>& entries) {
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_heap(&zip, 0, 1024 * 1024)) return {};

    for (const auto& [name, content] : entries) {
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(),
                                   static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION))) {
            mz_zip_writer_end(&zip);
            return {};
        }
    }

    void* buf_ptr = nullptr;
    std::size_t buf_size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &buf_ptr, &buf_size)) {
        mz_zip_writer_end(&zip);
        return {};
    }
    const auto* bytes = static_cast<const std::uint8_t*>(buf_ptr);
    std::vector<std::uint8_t> result(bytes, bytes + buf_size);
    mz_zip_writer_end(&zip);
    free(buf_ptr);
    return result;
}

// Извлекает часть OPC-контейнера как строку (пустая строка = части нет или ошибка)
std::string extract_part(const std::vector<std::uint8_t>& docx, const char* part_name) {
    if (docx.empty()) return {};
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return {};

    std::string result;
    const int idx = mz_zip_reader_locate_file(&zip, part_name, nullptr, 0);
    if (idx >= 0) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, static_cast<mz_uint>(idx), &st)) {
            result.resize(static_cast<std::size_t>(st.m_uncomp_size));
            if (!mz_zip_reader_extract_to_mem(&zip, static_cast<mz_uint>(idx), result.data(), result.size(), 0)) {
                result.clear();
            }
        }
    }
    mz_zip_reader_end(&zip);
    return result;
}

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    if (!xml.empty()) {
        doc.load_string(xml.c_str(), pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single);
    }
    return doc;
}

// Первый потомок с заданным локальным именем (итеративно, без рекурсии)
pugi::xml_node find_desc(pugi::xml_node root, const char* tag) {
    if (!root) return {};
    std::vector<pugi::xml_node> stack;
    for (pugi::xml_node c = root.first_child(); c; c = c.next_sibling()) stack.push_back(c);
    while (!stack.empty()) {
        pugi::xml_node cur = stack.back();
        stack.pop_back();
        if (std::strcmp(cur.name(), tag) == 0) return cur;
        for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) stack.push_back(c);
    }
    return {};
}

// Проверка, что строка не содержит разрезанной UTF-8 кодовой точки:
// каждый байт-продолжение (0x80..0xBF) обязан идти за лидирующим байтом
bool is_balanced_utf8(std::string_view s) noexcept {
    bool in_sequence = false;
    std::size_t remaining = 0;
    for (const char c : s) {
        const auto uc = static_cast<unsigned char>(c);
        if (in_sequence) {
            if ((uc & 0xC0) != 0x80) return false;
            --remaining;
            if (remaining == 0) in_sequence = false;
        } else {
            if ((uc & 0xC0) == 0x80) return false; // продолжение без начала
            if ((uc & 0xE0) == 0xC0) { remaining = 1; in_sequence = true; }
            else if ((uc & 0xF0) == 0xE0) { remaining = 2; in_sequence = true; }
            else if ((uc & 0xF8) == 0xF0) { remaining = 3; in_sequence = true; }
        }
    }
    return !in_sequence;
}

std::string cyrillic(std::size_t chars) {
    std::string s;
    s.reserve(chars * 2);
    for (std::size_t i = 0; i < chars; ++i) s += "\xD0\xB0"; // U+0430, 2 байта UTF-8
    return s;
}

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" "
    "xmlns:v=\"urn:schemas-microsoft-com:vml\"";

std::string minimal_document_xml(const std::string& body) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>{}</w:body></w:document>",
        kWordNs, body);
}

std::string minimal_content_types() {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
           "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
           "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
           "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
           "<Override PartName=\"/word/document.xml\" "
           "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
           "</Types>";
}

std::string minimal_root_rels() {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
           "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
           "<Relationship Id=\"rId1\" "
           "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
           "Target=\"word/document.xml\"/>"
           "</Relationships>";
}

// Собирает номера страниц записей оглавления (последний текстовый прогон каждой записи)
std::vector<std::string> toc_entry_page_numbers(const pugi::xml_document& doc_xml) {
    std::vector<std::string> pages;
    pugi::xml_node body = find_desc(doc_xml, "w:body");
    for (pugi::xml_node sdt = find_desc(body, "w:sdt"); sdt; sdt = sdt.next_sibling("w:sdt")) {
        pugi::xml_node content = sdt.child("w:sdtContent");
        if (!content) continue;
        for (pugi::xml_node p : content.children("w:p")) {
            for (pugi::xml_node hl : p.children("w:hyperlink")) {
                std::string last_text;
                for (pugi::xml_node r : hl.children("w:r")) {
                    for (pugi::xml_node t : r.children("w:t")) {
                        last_text = t.text().as_string();
                    }
                }
                pages.push_back(std::move(last_text));
            }
        }
    }
    return pages;
}

} // namespace

int main() {
    // =========================================================================
    // Правка 1: sanitize_bookmark_name не разрезает многобайтовые UTF-8 символы
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();
        auto p = doc.add_paragraph();

        const std::string long_name = cyrillic(30); // 60 байт UTF-8
        TEST_CHECK(doc.add_bookmark(p, long_name) >= 0);
        pugi::xml_node bm = find_desc(p.raw_node(), "w:bookmarkStart");
        TEST_CHECK(static_cast<bool>(bm));
        const std::string sanitized = bm.attribute("w:name").as_string();
        TEST_CHECK(sanitized.size() <= 40);
        TEST_CHECK(sanitized.size() == 40); // 20 полных кириллических символов
        TEST_CHECK(is_balanced_utf8(sanitized));
        TEST_CHECK(sanitized == cyrillic(20)); // отрезано по границе кодовой точки

        // Имя, начинающееся с цифры: '_' вписывается в лимит без разреза UTF-8
        auto p2 = doc.add_paragraph();
        TEST_CHECK(doc.add_bookmark(p2, "1" + cyrillic(25)) >= 0);
        pugi::xml_node bm2 = find_desc(p2.raw_node(), "w:bookmarkStart");
        const std::string sanitized2 = bm2 ? bm2.attribute("w:name").as_string() : "";
        TEST_CHECK(sanitized2.size() <= 40);
        TEST_CHECK(sanitized2.starts_with("_1"));
        TEST_CHECK(is_balanced_utf8(sanitized2));
    }

    // =========================================================================
    // Правка 2: внешние изображения (TargetMode="External") не ломают save()
    // =========================================================================
    {
        const std::vector<std::uint8_t> src = build_docx({
            {"[Content_Types].xml", minimal_content_types()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>hello</w:t></w:r></w:p>")},
            {"word/_rels/document.xml.rels",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rId1\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
             "Target=\"https://example.com/remote.png\" TargetMode=\"External\"/>"
             "</Relationships>"},
        });
        TEST_CHECK(!src.empty());

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src));
        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out)); // до правки: MediaReadFailed
        TEST_CHECK(!out.empty());
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::Success);
    }

    // =========================================================================
    // Правка 3: add_table_of_contents() включает updateFields при открытии в Word
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();
        TEST_CHECK(!doc.update_fields_on_open());
        doc.add_table_of_contents("Оглавление", 3);
        TEST_CHECK(doc.update_fields_on_open());

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        const std::string settings = extract_part(out, "word/settings.xml");
        TEST_CHECK(settings.find("updateFields") != std::string::npos);

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.update_fields_on_open());
    }

    // =========================================================================
    // Правка 4: add_style() — XSD-порядок CT_Style, удаление устаревшего rPr,
    // отсутствие basedOn="Normal" у символьного стиля
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();

        docxlite::TextStyle ts;
        ts.bold = true;
        ts.font_size_pt = 14.0;

        docxlite::StyleDefinition def;
        def.style_id = "MyStyle";
        def.name = "My Style";
        def.based_on = "Normal";
        def.text_style = ts;
        doc.add_style(def);

        // Обновление того же стиля без text_style: старый rPr обязан исчезнуть
        docxlite::StyleDefinition def2 = def;
        def2.text_style = {};
        doc.add_style(def2);

        // Символьный стиль с дефолтным based_on="Normal": basedOn запрещён (ECMA-376 §17.7.4.3)
        docxlite::StyleDefinition char_def;
        char_def.style_id = "MyCharStyle";
        char_def.is_character_style = true;
        doc.add_style(char_def);

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        pugi::xml_document styles_xml = parse_xml(extract_part(out, "word/styles.xml"));

        auto rank_of = [](std::string_view name) {
            if (name == "w:name") return 1;
            if (name == "w:basedOn") return 2;
            if (name == "w:qFormat") return 3;
            if (name == "w:pPr") return 4;
            if (name == "w:rPr") return 5;
            return 99;
        };

        pugi::xml_node style_node;
        pugi::xml_node char_style_node;
        pugi::xml_node styles_root = find_desc(styles_xml, "w:styles");
        for (pugi::xml_node s : styles_root.children("w:style")) {
            if (std::strcmp(s.attribute("w:styleId").as_string(), "MyStyle") == 0) style_node = s;
            if (std::strcmp(s.attribute("w:styleId").as_string(), "MyCharStyle") == 0) char_style_node = s;
        }

        TEST_CHECK(static_cast<bool>(style_node));
        int prev_rank = 0;
        for (pugi::xml_node child : style_node.children()) {
            const int r = rank_of(child.name());
            TEST_CHECK(r != 99); // только элементы, разрешённые схемой для наших стилей
            TEST_CHECK(r > prev_rank); // строгий XSD-порядок
            prev_rank = r;
        }
        TEST_CHECK(!static_cast<bool>(style_node.child("w:rPr"))); // устаревший rPr удалён

        TEST_CHECK(static_cast<bool>(char_style_node));
        TEST_CHECK(!static_cast<bool>(char_style_node.child("w:basedOn")));
    }

    // =========================================================================
    // Правка 5: комментарии в колонтитулах не теряются; правки/комментарии
    // в сносках принимаются accept_all_revisions_and_strip_comments()
    // =========================================================================
    {
        // 5a. Комментарий, заякоренный в колонтитуле, должен пережить save()
        docxlite::Document doc;
        doc.create_empty();
        auto hdr = doc.sections().front().header(docxlite::HeaderFooterType::Default);
        docxlite::Paragraph hdr_para = hdr.add_paragraph("Текст в колонтитуле");
        TEST_CHECK(doc.add_comment(hdr_para, "Замечание рецензента", "Ревьюер") >= 0);

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.comments().size() == 1);
        TEST_CHECK(reopened.comments().front().text == "Замечание рецензента");
    }
    {
        // 5b. Непринятые правки и ссылки на комментарии внутри footnotes.xml
        const std::string footnotes_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
            "<w:footnote w:type=\"continuationSeparator\" w:id=\"0\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:footnote>"
            "<w:footnote w:id=\"1\"><w:p><w:r><w:ins><w:r><w:t>вставка</w:t></w:r></w:ins></w:r>"
            "<w:commentRangeStart w:id=\"5\"/><w:r><w:commentReference w:id=\"5\"/></w:r>"
            "<w:commentRangeEnd w:id=\"5\"/></w:p></w:footnote>"
            "</w:footnotes>";
        const std::string comments_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:comment w:id=\"5\" w:author=\"A\"><w:p><w:r><w:t>комментарий в сноске</w:t></w:r></w:p></w:comment>"
            "</w:comments>";

        const std::vector<std::uint8_t> src = build_docx({
            {"[Content_Types].xml", minimal_content_types()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml",
             minimal_document_xml("<w:p><w:r><w:t>тело</w:t></w:r>"
                                  "<w:r><w:footnoteReference w:id=\"1\"/></w:r></w:p>")},
            {"word/footnotes.xml", footnotes_xml},
            {"word/comments.xml", comments_xml},
        });

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src));
        TEST_CHECK(doc.footnotes().size() == 1);
        doc.accept_all_revisions_and_strip_comments();

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        const std::string saved_footnotes = extract_part(out, "word/footnotes.xml");
        TEST_CHECK(!saved_footnotes.empty());
        TEST_CHECK(saved_footnotes.find("w:ins") == std::string::npos);
        TEST_CHECK(saved_footnotes.find("commentReference") == std::string::npos);
        TEST_CHECK(saved_footnotes.find("commentRangeStart") == std::string::npos);
        TEST_CHECK(extract_part(out, "word/comments.xml").empty()); // comments.xml удалён
        TEST_CHECK(doc.comments().empty());
    }

    // =========================================================================
    // Правка 6: OpenXML toggle-флаги (w:val="0") корректно включаются сеттерами
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();

        auto p = doc.add_paragraph();
        auto r = p.add_run("текст");

        // Имитируем прогоны/абзацы из файлов Word с явно выключенными флагами
        pugi::xml_node r_node = r.raw_node();
        pugi::xml_node rPr = r_node.prepend_child("w:rPr");
        rPr.append_child("w:b").append_attribute("w:val") = "0";
        rPr.append_child("w:i").append_attribute("w:val") = "false";
        rPr.append_child("w:strike").append_attribute("w:val") = "off";

        TEST_CHECK(!r.is_bold() && !r.is_italic() && !r.is_strikethrough());
        r.set_bold(true);
        r.set_italic(true);
        r.set_strikethrough(true);
        TEST_CHECK(r.is_bold());
        TEST_CHECK(r.is_italic());
        TEST_CHECK(r.is_strikethrough());
        const std::string bv = r_node.child("w:rPr").child("w:b").attribute("w:val").as_string();
        TEST_CHECK(std::string_view(bv).empty() || (bv != "0" && bv != "false" && bv != "off"));
        r.set_bold(false);
        TEST_CHECK(!r.is_bold());

        pugi::xml_node p_node = p.raw_node();
        pugi::xml_node pPr = p_node.prepend_child("w:pPr");
        pPr.append_child("w:keepNext").append_attribute("w:val") = "0";
        pPr.append_child("w:pageBreakBefore").append_attribute("w:val") = "false";
        TEST_CHECK(!p.keep_with_next());
        p.set_keep_with_next(true);
        p.set_page_break_before(true);
        TEST_CHECK(p.keep_with_next());
        TEST_CHECK(p.page_break_before());

        auto tbl = doc.add_table(2, 2);
        auto row0 = tbl.rows().front();
        pugi::xml_node tr_node = row0.raw_node();
        pugi::xml_node trPr = tr_node.prepend_child("w:trPr");
        trPr.append_child("w:tblHeader").append_attribute("w:val") = "0";
        trPr.append_child("w:cantSplit").append_attribute("w:val") = "false";
        TEST_CHECK(!row0.is_header());
        row0.set_header(true);
        row0.set_cant_split(true);
        TEST_CHECK(row0.is_header());
        TEST_CHECK(row0.cant_split());

        auto cell = tbl.cell(0, 0);
        pugi::xml_node tc_node = cell.raw_node();
        pugi::xml_node tcPr = tc_node.prepend_child("w:tcPr");
        tcPr.append_child("w:noWrap").append_attribute("w:val") = "0";
        TEST_CHECK(!cell.no_wrap());
        cell.set_no_wrap(true);
        TEST_CHECK(cell.no_wrap());
    }
    {
        // Section: w:titlePg w:val="0" не считается включённым; set_columns сбрасывает equalWidth
        docxlite::Document doc;
        doc.create_empty();
        auto sect = doc.sections().front();
        pugi::xml_node sect_node = sect.raw_node();
        sect_node.append_child("w:titlePg").append_attribute("w:val") = "0";
        TEST_CHECK(!sect.different_first_page());
        sect.set_different_first_page(true);
        TEST_CHECK(sect.different_first_page());
        sect.set_different_first_page(false);
        TEST_CHECK(!sect.different_first_page());

        docxlite::ColumnsConfig cfg;
        cfg.count = 3;
        cfg.equal_width = true;
        sect.set_columns(cfg);
        pugi::xml_node cols = sect_node.child("w:cols");
        TEST_CHECK(static_cast<bool>(cols));
        TEST_CHECK(std::string_view(cols.attribute("w:equalWidth").as_string()) == "1");

        docxlite::ColumnsConfig cfg2 = cfg;
        cfg2.equal_width = false;
        sect.set_columns(cfg2);
        TEST_CHECK(!static_cast<bool>(cols.attribute("w:equalWidth"))); // сброшен, а не "0"

        // columns() понимает ST_OnOff в форматах "true"/"on"/"false"/"off"
        if (!cols.attribute("w:sep")) cols.append_attribute("w:sep");
        cols.attribute("w:sep") = "true";
        if (!cols.attribute("w:equalWidth")) cols.append_attribute("w:equalWidth");
        cols.attribute("w:equalWidth") = "on";
        auto read = sect.columns();
        TEST_CHECK(read.separator_line);
        TEST_CHECK(read.equal_width);
        cols.attribute("w:sep") = "off";
        cols.attribute("w:equalWidth") = "false";
        read = sect.columns();
        TEST_CHECK(!read.separator_line);
        TEST_CHECK(!read.equal_width);
        cols.remove_attribute("w:equalWidth");
        read = sect.columns();
        TEST_CHECK(read.equal_width); // отсутствует = true (дефолт ECMA-376)
    }

    // =========================================================================
    // Правка 8: пустой infix не приклеивает NUMPAGES к PAGE
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();

        auto p1 = doc.add_paragraph();
        p1.add_page_number_fields("Стр. ", "", ".");
        std::set<std::string> instrs1;
        for (pugi::xml_node fld : p1.raw_node().children("w:fldSimple")) {
            instrs1.insert(fld.attribute("w:instr").as_string());
        }
        TEST_CHECK(instrs1.count("PAGE") == 1);
        TEST_CHECK(!instrs1.contains("NUMPAGES"));

        auto p2 = doc.add_paragraph();
        p2.add_page_number_fields("Стр. ", " из ", "");
        std::set<std::string> instrs2;
        for (pugi::xml_node fld : p2.raw_node().children("w:fldSimple")) {
            instrs2.insert(fld.attribute("w:instr").as_string());
        }
        TEST_CHECK(instrs2.count("PAGE") == 1);
        TEST_CHECK(instrs2.count("NUMPAGES") == 1);
    }

    // =========================================================================
    // Правка 9: refresh_tables_of_contents()
    // =========================================================================
    {
        // 9a. Continuous-разрыв раздела не увеличивает номер страницы
        docxlite::Document doc_cont;
        doc_cont.create_empty();
        doc_cont.add_table_of_contents("", 3);
        auto h1 = doc_cont.add_paragraph("Глава один");
        h1.set_heading_level(1);
        doc_cont.add_section_break(docxlite::SectionBreakType::Continuous);
        auto h2 = doc_cont.add_paragraph("Глава два");
        h2.set_heading_level(1);
        doc_cont.refresh_table_of_contents();

        std::vector<std::uint8_t> out1;
        TEST_CHECK(doc_cont.save_to_memory(out1));
        pugi::xml_document doc_xml1 = parse_xml(extract_part(out1, "word/document.xml"));
        const auto pages_cont = toc_entry_page_numbers(doc_xml1);
        TEST_CHECK(pages_cont.size() == 2);
        if (pages_cont.size() == 2) {
            TEST_CHECK(pages_cont[0] == "1");
            TEST_CHECK(pages_cont[1] == "1"); // continuous: страница не выросла
        }

        docxlite::Document doc_next;
        doc_next.create_empty();
        doc_next.add_table_of_contents("", 3);
        auto n1 = doc_next.add_paragraph("Глава один");
        n1.set_heading_level(1);
        doc_next.add_section_break(); // nextPage по умолчанию
        auto n2 = doc_next.add_paragraph("Глава два");
        n2.set_heading_level(1);
        doc_next.refresh_table_of_contents();

        std::vector<std::uint8_t> out2;
        TEST_CHECK(doc_next.save_to_memory(out2));
        pugi::xml_document doc_xml2 = parse_xml(extract_part(out2, "word/document.xml"));
        const auto pages_next = toc_entry_page_numbers(doc_xml2);
        TEST_CHECK(pages_next.size() == 2);
        if (pages_next.size() == 2) {
            TEST_CHECK(pages_next[0] == "1");
            TEST_CHECK(pages_next[1] == "2");
        }
    }
    {
        // 9b. Удаление всех заголовков обновляет оглавление, а не оставляет устаревшие записи
        docxlite::Document doc;
        doc.create_empty();
        doc.add_table_of_contents("", 3);
        auto h1 = doc.add_paragraph("Первая глава");
        h1.set_heading_level(1);
        auto h2 = doc.add_paragraph("Вторая глава");
        h2.set_heading_level(1);

        std::vector<docxlite::Paragraph> headings;
        for (const auto& para : doc.paragraphs()) {
            if (para.heading_level() >= 1) headings.push_back(para);
        }
        for (const auto& para : headings) {
            TEST_CHECK(doc.remove_paragraph(para));
        }

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        pugi::xml_document doc_xml = parse_xml(extract_part(out, "word/document.xml"));
        const auto pages = toc_entry_page_numbers(doc_xml);
        TEST_CHECK(pages.empty()); // устаревших записей нет
        pugi::xml_node body = find_desc(doc_xml, "w:body");
        pugi::xml_node sdt_content = find_desc(find_desc(body, "w:sdt"), "w:sdtContent");
        TEST_CHECK(static_cast<bool>(sdt_content));
        // заглушка на месте записей (текст прогона внутри sdtContent)
        bool has_placeholder = false;
        std::vector<pugi::xml_node> stack;
        for (pugi::xml_node c = sdt_content.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            if (std::string_view(cur.name()) == "w:t" &&
                std::string_view(cur.text().as_string()).find("не найдены") != std::string_view::npos) {
                has_placeholder = true;
                break;
            }
            for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        }
        TEST_CHECK(has_placeholder);
    }
    {
        // 9c. Служебная закладка _GoBack не используется как якорь гиперссылки TOC
        docxlite::Document doc;
        doc.create_empty();
        doc.add_table_of_contents("", 3);
        auto h = doc.add_paragraph("Глава с GoBack");
        h.set_heading_level(1);
        pugi::xml_node p_node = h.raw_node();
        pugi::xml_node bm = p_node.append_child("w:bookmarkStart");
        bm.append_attribute("w:id") = "99";
        bm.append_attribute("w:name") = "_GoBack";
        p_node.append_child("w:bookmarkEnd").append_attribute("w:id") = "99";
        doc.refresh_table_of_contents();

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        pugi::xml_document doc_xml = parse_xml(extract_part(out, "word/document.xml"));
        pugi::xml_node sdt_content = find_desc(find_desc(find_desc(doc_xml, "w:body"), "w:sdt"), "w:sdtContent");
        bool go_back_used = false;
        for (pugi::xml_node hl = find_desc(sdt_content, "w:hyperlink"); hl; hl = hl.next_sibling("w:hyperlink")) {
            if (std::string_view(hl.attribute("w:anchor").as_string()) == "_GoBack") go_back_used = true;
        }
        TEST_CHECK(!go_back_used);
    }

    // =========================================================================
    // Правка 10: движок шаблонов (Mail Merge)
    // =========================================================================
    {
        // 10a. Клонирование строк перегенерирует wp:docPr/@id и пары закладок
        docxlite::Document doc;
        doc.create_empty();
        auto tbl = doc.add_table(3, 1);
        tbl.cell(0, 0).paragraphs().front().add_run("{{#items}}");
        auto content_para = tbl.cell(1, 0).paragraphs().front();
        content_para.add_run("Строка {{name}}");
        TEST_CHECK(doc.add_image_from_memory(content_para, kMinimalPng, sizeof(kMinimalPng), "png", 32.0, 32.0));
        TEST_CHECK(doc.add_bookmark(content_para, "bm_template") >= 0);
        tbl.cell(2, 0).paragraphs().front().add_run("{{/items}}");

        const std::vector<docxlite::TemplateRowData> rows = {
            {{"name", "Альфа"}},
            {{"name", "Бета"}},
        };
        const std::size_t ops = doc.render_template({}, {{"items", rows}});
        TEST_CHECK(ops > 0);

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        pugi::xml_document doc_xml = parse_xml(extract_part(out, "word/document.xml"));

        std::set<std::string> docpr_ids;
        std::size_t docpr_count = 0;
        std::multiset<std::string> bm_start_ids;
        std::multiset<std::string> bm_end_ids;
        std::vector<pugi::xml_node> stack;
        pugi::xml_node body = find_desc(doc_xml, "w:body");
        for (pugi::xml_node c = body.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            const std::string_view name = cur.name();
            if (name == "wp:docPr") {
                docpr_ids.insert(cur.attribute("id").as_string());
                ++docpr_count;
            } else if (name == "w:bookmarkStart") {
                bm_start_ids.insert(cur.attribute("w:id").as_string());
            } else if (name == "w:bookmarkEnd") {
                bm_end_ids.insert(cur.attribute("w:id").as_string());
            }
            for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        }
        TEST_CHECK(docpr_count == 2); // по картинке в каждой из двух клонированных строк
        TEST_CHECK(docpr_ids.size() == docpr_count); // все id уникальны
        TEST_CHECK(bm_start_ids.size() == 2);
        TEST_CHECK(bm_start_ids == bm_end_ids); // пары bookmarkStart/End согласованы
        TEST_CHECK(std::set<std::string>(bm_start_ids.begin(), bm_start_ids.end()).size() == 2);

        // Нет остатков тегов блока
        TEST_CHECK(extract_part(out, "word/document.xml").find("{{#items}}") == std::string::npos);
        TEST_CHECK(extract_part(out, "word/document.xml").find("{{name}}") == std::string::npos);
    }
    {
        // 10b. Fallback-ключи ($key) работают даже если {{key}} в абзаце уже сработал
        docxlite::Document doc;
        doc.create_empty();
        auto tbl = doc.add_table(3, 1);
        tbl.cell(0, 0).paragraphs().front().add_run("{{#b}}");
        tbl.cell(1, 0).paragraphs().front().add_run("{{name}} $total");
        tbl.cell(2, 0).paragraphs().front().add_run("{{/b}}");

        const std::vector<docxlite::TemplateRowData> rows = {
            {{"name", "X"}, {"$total", "100"}},
        };
        doc.render_template({}, {{"b", rows}});

        std::string merged;
        for (const auto& row : tbl.rows()) {
            for (const auto& cell : row.cells()) {
                for (const auto& para : cell.paragraphs()) {
                    merged += para.text();
                }
            }
        }
        TEST_CHECK(merged.find("X 100") != std::string::npos);
        TEST_CHECK(merged.find("$total") == std::string::npos);
        TEST_CHECK(merged.find("{{name}}") == std::string::npos);
    }
    {
        // 10c. Данные строки подставляются в VML (v:textpath/@string) клонированных строк
        docxlite::Document doc;
        doc.create_empty();
        auto tbl = doc.add_table(3, 1);
        tbl.cell(0, 0).paragraphs().front().add_run("{{#b}}");
        auto content_para = tbl.cell(1, 0).paragraphs().front();
        content_para.add_run("{{name}}");
        pugi::xml_node r_node = content_para.raw_node().append_child("w:r");
        pugi::xml_node pict = r_node.append_child("w:pict");
        pict.append_child("v:textpath").append_attribute("string") = "{{name}}";
        tbl.cell(2, 0).paragraphs().front().add_run("{{/b}}");

        const std::vector<docxlite::TemplateRowData> rows = {
            {{"name", "VML"}},
        };
        doc.render_template({}, {{"b", rows}});

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        pugi::xml_document doc_xml = parse_xml(extract_part(out, "word/document.xml"));
        bool vml_replaced = false;
        std::vector<pugi::xml_node> stack;
        pugi::xml_node body = find_desc(doc_xml, "w:body");
        for (pugi::xml_node c = body.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            if (std::string_view(cur.name()) == "v:textpath") {
                const std::string_view s = cur.attribute("string").as_string();
                TEST_CHECK(s == "VML"); // подставлены данные строки, а не глобальные/плейсхолдер
                if (s == "VML") vml_replaced = true;
            }
            for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) stack.push_back(c);
        }
        TEST_CHECK(vml_replaced);
        TEST_CHECK(extract_part(out, "word/document.xml").find("{{name}}") == std::string::npos);
    }

    // =========================================================================
    // Правка 11: геометрия сетки таблиц
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();

        // 11a. Вертикальное слияние отклоняет строки с разными gridSpan
        auto tbl = doc.add_table(2, 3);
        TEST_CHECK(tbl.merge_cells_horizontal(0, 0, 2)); // строка 0: [span2][1]
        TEST_CHECK(!tbl.merge_cells_vertical(0, 0, 2));  // span 2 vs span 1 — отказ
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(tbl.cell(0, 0).vertical_merge() == docxlite::VerticalMergeType::None);
        TEST_CHECK(tbl.cell(1, 0).vertical_merge() == docxlite::VerticalMergeType::None);

        // 11b. Отказ, когда покрывающая ячейка начинается раньше целевой колонки
        auto tbl2 = doc.add_table(2, 3);
        TEST_CHECK(tbl2.merge_cells_horizontal(0, 0, 2)); // строка 0: [span2][1][1]
        TEST_CHECK(!tbl2.merge_cells_vertical(1, 0, 2));  // колонка 1 в строке 0 «начинается» в 0
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidTableCoordinates);

        // 11c. merge_range транзакционен на невыровненной сетке
        auto tbl3 = doc.add_table(2, 3);
        TEST_CHECK(tbl3.merge_cells_horizontal(0, 0, 3)); // строка 0 целиком одной ячейкой
        TEST_CHECK(!tbl3.merge_range(0, 1, 1, 2));
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(tbl3.rows()[1].cells().size() == 3); // строка 1 не испорчена
        TEST_CHECK(tbl3.cell(1, 0).grid_span() == 1);

        // 11d. set_column_widths с коротким вектором не удаляет gridCol
        auto tbl4 = doc.add_table(2, 4);
        TEST_CHECK(tbl4.column_count() == 4);
        tbl4.set_column_widths({100.0});
        TEST_CHECK(tbl4.column_count() == 4); // сетка не съёжилась
        pugi::xml_node grid = find_desc(tbl4.raw_node(), "w:tblGrid");
        std::size_t grid_cols = 0;
        for ([[maybe_unused]] pugi::xml_node gc : grid.children("w:gridCol")) ++grid_cols;
        TEST_CHECK(grid_cols == 4);
        TEST_CHECK(tbl4.column_widths().size() == 4);
        TEST_CHECK(std::abs(tbl4.column_widths().front() - 100.0) < 0.1);
    }

    // =========================================================================
    // Правка 12a: списки на существующих файлах (numbering.xml с «перевёрнутыми» numId)
    // =========================================================================
    {
        // numId=1 -> decimal, numId=2 -> bullet (наоборот относительно дефолта DocxLite)
        const std::string numbering_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:abstractNum w:abstractNumId=\"0\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"
            "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
            "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/></w:lvl></w:abstractNum>"
            "<w:abstractNum w:abstractNumId=\"1\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"
            "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/>"
            "<w:lvlText w:val=\"&#8226;\"/><w:lvlJc w:val=\"left\"/></w:lvl></w:abstractNum>"
            "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"
            "<w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>"
            "</w:numbering>";

        const std::vector<std::uint8_t> src = build_docx({
            {"[Content_Types].xml", minimal_content_types()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml",
             minimal_document_xml("<w:p><w:r><w:t>абзац</w:t></w:r></w:p>")},
            {"word/numbering.xml", numbering_xml},
        });

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src));
        auto p_num = doc.paragraphs().front();
        p_num.set_list(docxlite::ListType::Numbered, 0);
        TEST_CHECK(p_num.list_type() == docxlite::ListType::Numbered);
        const int num_id_num = p_num.raw_node().child("w:pPr").child("w:numPr").child("w:numId").attribute("w:val").as_int(0);
        TEST_CHECK(num_id_num == 1); // существующее decimal-определение, а не зашитая 2

        auto p_bul = doc.add_paragraph("маркированный");
        p_bul.set_list(docxlite::ListType::Bulleted, 0);
        TEST_CHECK(p_bul.list_type() == docxlite::ListType::Bulleted);
        const int num_id_bul = p_bul.raw_node().child("w:pPr").child("w:numPr").child("w:numId").attribute("w:val").as_int(0);
        TEST_CHECK(num_id_bul == 2);

        // Round-Trip: обновлённый numbering.xml сохраняется и тип списка читается заново
        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));
        const std::string saved_numbering = extract_part(out, "word/numbering.xml");
        TEST_CHECK(saved_numbering.find("decimal") != std::string::npos);
        TEST_CHECK(saved_numbering.find("bullet") != std::string::npos);

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().front().list_type() == docxlite::ListType::Numbered);
    }

    // =========================================================================
    // Правка 12b: водяной знак ставится во ВСЕ секции
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();
        doc.add_section_break(); // две секции
        TEST_CHECK(doc.sections().size() == 2);
        doc.set_watermark("Конфиденциально");

        for (auto& sect : doc.sections()) {
            auto hdr = sect.header(docxlite::HeaderFooterType::Default);
            bool has_wm = false;
            std::vector<pugi::xml_node> stack;
            pugi::xml_node hdr_node = hdr.raw_node();
            for (pugi::xml_node c = hdr_node.first_child(); c; c = c.next_sibling()) stack.push_back(c);
            while (!stack.empty()) {
                pugi::xml_node cur = stack.back();
                stack.pop_back();
                if (std::string_view(cur.name()) == "v:shape" &&
                    std::string_view(cur.attribute("id").as_string()).starts_with("PowerPlusWatermark")) {
                    has_wm = true;
                    break;
                }
                for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) stack.push_back(c);
            }
            TEST_CHECK(has_wm);
        }
    }

    // =========================================================================
    // Правка 12c: rId коллизии между document.xml.rels и footnotes.xml.rels
    // =========================================================================
    {
        const std::vector<std::uint8_t> image_b = make_second_png();
        const std::string image_a_str(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
        const std::string image_b_str(reinterpret_cast<const char*>(image_b.data()), image_b.size());

        const std::vector<std::uint8_t> src = build_docx({
            {"[Content_Types].xml", minimal_content_types()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml",
             minimal_document_xml(
                 "<w:p><w:r><w:drawing><wp:inline>"
                 "<wp:extent cx=\"100\" cy=\"100\"/>"
                 "<wp:docPr id=\"10\" name=\"pic-main\"/>"
                 "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                 "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"10\" name=\"p\"/></pic:nvPicPr>"
                 "<pic:blipFill><a:blip r:embed=\"rId1\"/></pic:blipFill>"
                 "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"100\" cy=\"100\"/></a:xfrm>"
                 "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
                 "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>")},
            {"word/_rels/document.xml.rels",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rId1\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
             "Target=\"media/image1.png\"/>"
             "</Relationships>"},
            {"word/media/image1.png", image_a_str},
            {"word/footnotes.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
             "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
             "<w:footnote w:id=\"1\"><w:p><w:r><w:drawing><wp:inline>"
             "<wp:extent cx=\"100\" cy=\"100\"/>"
             "<wp:docPr id=\"11\" name=\"pic-fn\"/>"
             "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
             "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"11\" name=\"pf\"/></pic:nvPicPr>"
             "<pic:blipFill><a:blip r:embed=\"rId1\"/></pic:blipFill>"
             "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"100\" cy=\"100\"/></a:xfrm>"
             "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
             "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p></w:footnote>"
             "</w:footnotes>"},
            {"word/_rels/footnotes.xml.rels",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rId1\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
             "Target=\"media/image2.png\"/>"
             "</Relationships>"},
            {"word/media/image2.png", image_b_str},
        });

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src));

        // «rId1» обязан указывать на картинку из document.xml.rels, а не из footnotes.xml.rels
        const std::vector<std::uint8_t> via_rid = doc.extract_image_data("rId1");
        TEST_CHECK(via_rid.size() == sizeof(kMinimalPng));
        TEST_CHECK(std::equal(via_rid.begin(), via_rid.end(), kMinimalPng));

        // По полному архивному пути по-прежнему находит обе картинки
        const std::vector<std::uint8_t> via_path = doc.extract_image_data("word/media/image2.png");
        TEST_CHECK(via_path == image_b);
    }

    // =========================================================================
    // Правка 12d: метаданные не затираются дефолтами; связи docProps добавляются в _rels/.rels
    // =========================================================================
    {
        const std::vector<std::uint8_t> src = build_docx({
            {"[Content_Types].xml", minimal_content_types()},
            {"_rels/.rels",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rId1\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
             "Target=\"word/document.xml\"/>"
             "</Relationships>"},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>meta</w:t></w:r></w:p>")},
            {"docProps/core.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<cp:coreProperties "
             "xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
             "xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
             "<dc:subject>Только тема</dc:subject>"
             "</cp:coreProperties>"},
            {"docProps/app.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
             "<Application>SomeApp</Application>"
             "</Properties>"},
        });

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(src));

        // Отсутствующие поля не подменяются дефолтами "DocxLite"
        TEST_CHECK(doc.properties().title.empty());
        TEST_CHECK(doc.properties().author.empty());
        TEST_CHECK(doc.properties().company.empty());
        TEST_CHECK(doc.properties().subject == "Только тема");
        TEST_CHECK(doc.properties().application == "SomeApp");

        std::vector<std::uint8_t> out;
        TEST_CHECK(doc.save_to_memory(out));

        const std::string root_rels = extract_part(out, "_rels/.rels");
        TEST_CHECK(root_rels.find("metadata/core-properties") != std::string::npos);
        TEST_CHECK(root_rels.find("extended-properties") != std::string::npos);
        TEST_CHECK(root_rels.find("word/document.xml") != std::string::npos);

        const std::string core = extract_part(out, "docProps/core.xml");
        TEST_CHECK(core.find("DocxLite Document") == std::string::npos);
        pugi::xml_document core_xml = parse_xml(core);
        pugi::xml_node cp = core_xml.child("cp:coreProperties");
        TEST_CHECK(static_cast<bool>(cp));
        pugi::xml_node title_node = cp.child("dc:title");
        if (title_node) {
            TEST_CHECK(std::string_view(title_node.text().as_string()).empty());
        }
        TEST_CHECK(std::string_view(cp.child("dc:subject").text().as_string()) == "Только тема");

        const std::string app = extract_part(out, "docProps/app.xml");
        TEST_CHECK(app.find(">SomeApp<") != std::string::npos);
    }

    // =========================================================================
    // Правка 12e: insert_paragraph_before/after для абзаца не из body — ошибка, а не тихий сбой
    // =========================================================================
    {
        docxlite::Document doc;
        doc.create_empty();
        auto in_body = doc.add_paragraph("абзац в body");
        auto tbl = doc.add_table(1, 1);
        auto p_cell = tbl.cell(0, 0).paragraphs().front();

        auto before = doc.insert_paragraph_before(p_cell, "до");
        TEST_CHECK(!before.is_valid());
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

        auto after = doc.insert_paragraph_after(p_cell, "после");
        TEST_CHECK(!after.is_valid());
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

        // Для прямого потомка body вставка по-прежнему работает
        auto ok_para = doc.insert_paragraph_after(in_body, "нормальный");
        TEST_CHECK(ok_para.is_valid());
    }

    // =========================================================================
    // Правка 12f: файл, занятый другой программой (EACCES) -> FileAccessDenied
    // =========================================================================
#if defined(_WIN32)
    {
        const std::filesystem::path locked =
            std::filesystem::temp_directory_path() / "docxlite_corrections_locked.docx";
        {
            std::ofstream f(locked, std::ios::binary);
            f << "PK\x03\x04stub-not-a-real-zip";
        }

        // Открываем файл без разрешения совместного доступа (как это делает Word)
        HANDLE h = CreateFileW(locked.c_str(),
                               GENERIC_READ,
                               0, // dwShareMode = 0: никакой совместный доступ
                               nullptr,
                               OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL,
                               nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            docxlite::Document doc;
            TEST_CHECK(!doc.open(locked));
            TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::FileAccessDenied);
            CloseHandle(h);
        } else {
            // Не удалось заблокировать файл (нет прав) — тест пропускается без ошибки
        }

        std::error_code ec;
        std::filesystem::remove(locked, ec);
    }
#endif

    if (g_failures == 0) {
        const char* ok = "[PASS] test_corrections passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_corrections: %d failures\n", g_failures);
    return 1;
}
