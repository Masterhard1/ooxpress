// Регрессионные тесты на исправления второго раунда аудита (CORRECTIONS.md, коммит d177c9b).
// Каждый блок помечен номером правки (A1..A7, B1..B10, C*, D*), которую он защищает от регрессии.
#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
// shim переименовывает все символы miniz в docxlite_* (CORRECTIONS.md, пункт 8)
#include "docxlite_miniz_prefix.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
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

std::string minimal_png_string() {
    return std::string(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
}

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"";

constexpr std::string_view kRelNs = "http://schemas.openxmlformats.org/package/2006/relationships";
constexpr std::string_view kHeaderRelType =
    "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header";

constexpr auto kParseFlags = pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single;

std::string minimal_root_rels() {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "</Relationships>",
        kRelNs);
}

std::string minimal_document_xml(const std::string& body) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>{}</w:body></w:document>",
        kWordNs, body);
}

// [Content_Types].xml: обязательные записи для word/document.xml плюс дополнительные Default/Override
std::string content_types_xml(std::string_view extra = {}) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "{}</Types>",
        extra);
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
    std::free(buf_ptr);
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

// Прямой родитель абзаца тела — <w:body> (инспекция порядка прямых детей body; save_to_memory не-const)
pugi::xml_node body_of(const docxlite::Paragraph& paragraph) {
    return static_cast<pugi::xml_node>(paragraph.raw_node()).parent();
}

std::vector<std::uint8_t> save_to_u8(docxlite::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

// Имена записей ZIP в порядке центрального каталога (с повторами, если архив содержит дубликаты)
std::vector<std::string> list_zip_entries(const std::vector<std::uint8_t>& docx) {
    std::vector<std::string> names;
    if (docx.empty()) return names;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return names;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    names.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, i, &st)) {
            names.emplace_back(st.m_filename);
        }
    }
    mz_zip_reader_end(&zip);
    return names;
}

std::size_t count_entry(const std::vector<std::string>& names, std::string_view name) {
    return static_cast<std::size_t>(std::count(names.begin(), names.end(), std::string(name)));
}

std::size_t count_duplicates(const std::vector<std::string>& names) {
    const std::set<std::string> unique(names.begin(), names.end());
    return names.size() - unique.size();
}

std::size_t count_parts_matching(const std::vector<std::string>& names, std::string_view needle) {
    return static_cast<std::size_t>(std::count_if(names.begin(), names.end(), [needle](const std::string& n) {
        return n.find(needle) != std::string::npos;
    }));
}

pugi::xml_document parse_xml(const std::string& xml) {
    pugi::xml_document doc;
    if (!xml.empty()) {
        doc.load_string(xml.c_str(), kParseFlags);
    }
    return doc;
}

// Все XML- и .rels-части архива разбираются pugixml без ошибок
bool all_xml_parts_are_well_formed(const std::vector<std::uint8_t>& docx) {
    for (const std::string& name : list_zip_entries(docx)) {
        if (!name.ends_with(".xml") && !name.ends_with(".rels")) continue;
        const std::string xml = extract_part(docx, name.c_str());
        pugi::xml_document parsed;
        const pugi::xml_parse_result res = parsed.load_string(xml.c_str(), kParseFlags);
        if (!res) {
            std::fprintf(stderr, "[INFO] invalid XML part %s: %s\n", name.c_str(), res.description());
            return false;
        }
    }
    return true;
}

// В тексте есть сырой C0-байт, недопустимый в XML 1.0 (кроме \t, \n, \r), либо ссылка на него (&#11; и т.п.)
bool has_invalid_xml_control_chars(const std::string& xml) {
    for (const char c : xml) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r') return true;
    }
    for (int code = 1; code <= 31; ++code) {
        if (code == 9 || code == 10 || code == 13) continue;
        if (xml.find(std::format("&#{};", code)) != std::string::npos) return true;
    }
    return false;
}

// Последовательность детей <w:numbering>: A = w:abstractNum, N = w:num, C = w:numIdMacAtCleanup
std::string numbering_order(const std::vector<std::uint8_t>& docx) {
    pugi::xml_document numbering = parse_xml(extract_part(docx, "word/numbering.xml"));
    std::string order;
    for (pugi::xml_node c = numbering.child("w:numbering").first_child(); c; c = c.next_sibling()) {
        if (c.type() != pugi::node_element) continue;
        const std::string_view name = c.name();
        if (name == "w:abstractNum") order += 'A';
        else if (name == "w:num") order += 'N';
        else if (name == "w:numIdMacAtCleanup") order += 'C';
        else order += '?';
    }
    return order;
}

// Осиротевшее продолжение вертикального слияния: <w:vMerge/> (Continue), над которым в той же
// логической колонке предыдущей строки нет ячейки, входящей в вертикальное слияние
bool has_orphan_vmerge(const docxlite::Table& table) {
    const std::size_t rows = table.row_count();
    const std::size_t cols = table.column_count();
    for (std::size_t r = 1; r < rows; ++r) {
        for (std::size_t c = 0; c < cols; ++c) {
            const docxlite::TableCell cur = table.cell(r, c);
            if (!cur || cur.vertical_merge() != docxlite::VerticalMergeType::Continue) continue;
            std::size_t start = c;
            while (start > 0 && table.cell(r, start - 1).raw_handle() == cur.raw_handle()) --start;
            const docxlite::TableCell above = table.cell(r - 1, start);
            if (!above || above.vertical_merge() == docxlite::VerticalMergeType::None) return true;
        }
    }
    return false;
}

bool table_has_no_vmerge(const docxlite::Table& table) {
    for (std::size_t r = 0; r < table.row_count(); ++r) {
        for (std::size_t c = 0; c < table.column_count(); ++c) {
            const docxlite::TableCell cell = table.cell(r, c);
            if (cell && cell.vertical_merge() != docxlite::VerticalMergeType::None) return false;
        }
    }
    return true;
}

// ---- Фикстура A5: numbering.xml только с нумерованным определением и numIdMacAtCleanup в конце ----

std::vector<std::uint8_t> build_decimal_only_numbering_docx() {
    const std::string numbering =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:abstractNum w:abstractNumId=\"0\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"
        "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
        "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/></w:lvl></w:abstractNum>"
        "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"
        "<w:numIdMacAtCleanup w:val=\"99\"/>"
        "</w:numbering>";
    const std::string body =
        "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr>"
        "<w:r><w:t>numbered</w:t></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";
    const std::string doc_rels = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rIdNum\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" "
        "Target=\"numbering.xml\"/>"
        "</Relationships>",
        kRelNs);
    return build_docx({
        {"[Content_Types].xml",
         content_types_xml(
             "<Override PartName=\"/word/numbering.xml\" "
             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>")},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", minimal_document_xml(body)},
        {"word/_rels/document.xml.rels", doc_rels},
        {"word/numbering.xml", numbering},
    });
}

// ---- Фикстуры A6: несколько связей на одну часть колонтитула ----

std::string header_with_image_xml() {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:hdr {}>"
        "<w:p><w:r><w:t>Common header</w:t></w:r></w:p>"
        "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"304800\" cy=\"304800\"/>"
        "<wp:docPr id=\"901\" name=\"hdr-img\"/>"
        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"901\" name=\"hdr-img\"/><pic:cNvPicPr/></pic:nvPicPr>"
        "<pic:blipFill><a:blip r:embed=\"rIdImg\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
        "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"304800\" cy=\"304800\"/></a:xfrm>"
        "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>"
        "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>"
        "</w:hdr>",
        kWordNs);
}

// Два раздела; ссылки колонтитула типа default в них — first_ref и second_ref (пустая строка = нет ссылки)
std::string two_sections_xml(const std::string& first_ref, const std::string& second_ref) {
    const auto reference = [](const std::string& rid) {
        return rid.empty()
            ? std::string{}
            : std::format("<w:headerReference w:type=\"default\" r:id=\"{}\"/>", rid);
    };
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>"
        "<w:p><w:pPr><w:sectPr>{}<w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:pPr></w:p>"
        "<w:p><w:r><w:t>second section body</w:t></w:r></w:p>"
        "<w:sectPr>{}<w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"
        "</w:body></w:document>",
        kWordNs, reference(first_ref), reference(second_ref));
}

// Документ с одной частью word/header1.xml (текст + картинка через rIdImg), на которую ссылаются
// связи first_ref и second_ref
std::vector<std::uint8_t> build_shared_header_docx(const std::string& first_ref, const std::string& second_ref) {
    std::string relationships;
    for (const std::string& rid : {first_ref, second_ref}) {
        if (rid.empty()) continue;
        relationships += std::format("<Relationship Id=\"{}\" Type=\"{}\" Target=\"header1.xml\"/>", rid, kHeaderRelType);
    }
    return build_docx({
        {"[Content_Types].xml",
         content_types_xml(
             "<Default Extension=\"png\" ContentType=\"image/png\"/>"
             "<Override PartName=\"/word/header1.xml\" "
             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>")},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", two_sections_xml(first_ref, second_ref)},
        {"word/_rels/document.xml.rels",
         std::format(
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"{}\">{}</Relationships>",
             kRelNs, relationships)},
        {"word/header1.xml", header_with_image_xml()},
        {"word/_rels/header1.xml.rels",
         std::format(
             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"{}\">"
             "<Relationship Id=\"rIdImg\" "
             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
             "Target=\"media/image1.png\"/>"
             "</Relationships>",
             kRelNs)},
        {"word/media/image1.png", minimal_png_string()},
    });
}

// Число элементов Relationship в .rels-части; при непустом type_suffix учитываются только связи,
// чей Type заканчивается этим суффиксом (например, "/header")
std::size_t count_relationships(const std::string& rels_xml, std::string_view type_suffix = {}) {
    pugi::xml_document rels = parse_xml(rels_xml);
    std::size_t n = 0;
    for (pugi::xml_node r = rels.child("Relationships").first_child(); r; r = r.next_sibling()) {
        if (std::strcmp(r.name(), "Relationship") != 0) continue;
        if (!type_suffix.empty() && !std::string_view(r.attribute("Type").as_string()).ends_with(type_suffix)) {
            continue;
        }
        ++n;
    }
    return n;
}

} // namespace

int main() {
    using docxlite::ErrorCode;
    using docxlite::VerticalMergeType;

    // =========================================================================
    // A1 (P1-1): Document::add_paragraph — вставка перед завершающей sectPr за O(1); кэш sectPr
    // =========================================================================
    {
        docxlite::Document doc;
        doc.add_table(1, 1);
        doc.add_table_of_contents();
        auto p1 = doc.add_paragraph("первый");
        auto p2 = doc.add_paragraph("второй");

        // Абзацы, таблицы и оглавление вставляются перед sectPr; она остаётся последним ребёнком body
        pugi::xml_node body = body_of(p1);
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
        TEST_CHECK(std::strcmp(body.first_child().name(), "w:tbl") == 0);
        TEST_CHECK(doc.paragraphs().size() == 2);
        TEST_CHECK(doc.tables().size() == 1);
        TEST_CHECK(doc.section_count() == 1);
        TEST_CHECK(doc.sections().size() == 1);
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.last_section().is_portrait());
        TEST_CHECK(p2.text() == "второй");

        // clear() сохраняет завершающую sectPr
        doc.clear();
        TEST_CHECK(doc.paragraphs().empty());
        TEST_CHECK(doc.tables().empty());
        TEST_CHECK(doc.section_count() == 1);
        TEST_CHECK(doc.add_paragraph("после clear").is_valid());

        // Разрыв раздела не нарушает кэш: завершающая sectPr по-прежнему находится
        doc.add_section_break();
        TEST_CHECK(doc.section_count() == 2);
        doc.set_landscape();
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.sections()[0].is_portrait());
        body = body_of(doc.paragraphs().back());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
    }
    // Линейность: до исправления линейный поиск sectPr на каждой вставке давал O(N^2)
    // (80 000 абзацев с текстом — 121 с в Release). Порог с ~100-кратным запасом над линейным случаем
    {
        constexpr int kParagraphs = 80000;
        const auto t0 = std::chrono::steady_clock::now();
        docxlite::Document big;
        for (int i = 0; i < kParagraphs; ++i) {
            big.add_paragraph(std::format("Абзац {}", i), {.bold = (i % 2 == 0)});
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        TEST_CHECK(big.paragraphs().size() == std::size_t{80000});
        TEST_CHECK(big.section_count() == 1);
        TEST_CHECK(ms < 10000.0);
        std::printf("[INFO] A1: %d text paragraphs added in %.1f ms\n", kParagraphs, ms);
    }
    // Инвалидация кэша: дескриптор узла sectPr можно передать в remove_paragraph / remove_table
    // (обёртка Paragraph/Table вокруг произвольного узла); без сброса кэша следующая вставка
    // обратилась бы к разрушенному узлу
    {
        docxlite::Document doc;
        doc.add_paragraph("a");
        docxlite::Section last = doc.last_section();
        docxlite::Paragraph sect_as_paragraph(last.raw_handle(), doc.self_anchor());
        TEST_CHECK(doc.remove_paragraph(sect_as_paragraph));
        TEST_CHECK(doc.section_count() == 0);

        auto p = doc.add_paragraph("после удаления");
        TEST_CHECK(p.is_valid());
        TEST_CHECK(doc.paragraphs().size() == 2);
        TEST_CHECK(doc.section_count() == 0);

        // last_section() (не-const) восстанавливает завершающую sectPr в конец body
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(p);
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == 2);
        TEST_CHECK(reopened.section_count() == 1);
    }
    {
        docxlite::Document doc;
        doc.add_paragraph("a");
        docxlite::Table sect_as_table(doc.last_section().raw_handle(), &doc);
        TEST_CHECK(doc.remove_table(sect_as_table));
        doc.add_table(1, 1);
        TEST_CHECK(doc.section_count() == 0);
        TEST_CHECK(doc.last_section().is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(doc.paragraphs().front());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
    }
    // Открытый документ без завершающей sectPr: «отсутствие» кэшируется, вставка идёт в конец
    {
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml("<w:p><w:r><w:t>без sectPr</w:t></w:r></w:p>")},
        });
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.section_count() == 0);
        TEST_CHECK(doc.sections().empty());

        for (int i = 0; i < 4000; ++i) {
            doc.add_paragraph();
        }
        TEST_CHECK(doc.paragraphs().size() == std::size_t{4001});
        TEST_CHECK(doc.section_count() == 0);

        docxlite::Section section = doc.last_section();
        TEST_CHECK(section.is_valid());
        TEST_CHECK(doc.section_count() == 1);
        pugi::xml_node body = body_of(doc.paragraphs().back());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);

        section.set_page_orientation(docxlite::PageOrientation::Landscape);
        TEST_CHECK(doc.is_landscape());
        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.section_count() == 1);
        TEST_CHECK(reopened.is_landscape());
    }
    // После open() кэш указывает на sectPr нового DOM
    {
        std::vector<std::uint8_t> out;
        {
            docxlite::Document doc;
            doc.set_landscape();
            doc.add_paragraph("landscape source");
            out = save_to_u8(doc);
        }
        docxlite::Document doc;
        doc.set_portrait();
        doc.add_paragraph("portrait draft");
        TEST_CHECK(doc.is_portrait());
        TEST_CHECK(doc.open_from_memory(out));
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.paragraphs().size() == 1);
        doc.add_paragraph("added after open");
        pugi::xml_node body = body_of(doc.paragraphs().front());
        TEST_CHECK(std::strcmp(body.last_child().name(), "w:sectPr") == 0);
        doc.set_portrait();
        std::vector<std::uint8_t> out2 = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out2));
        TEST_CHECK(reopened.is_portrait());
    }

    // =========================================================================
    // A2 (P1-2, P1-3): управляющие символы C0 и встроенный NUL в тексте
    // =========================================================================
    {
        docxlite::Document doc;
        auto p = doc.add_paragraph();

        // Невалидные для XML 1.0 C0 удаляются; \t и \n сохраняются как <w:tab/> и <w:br/>, \r отбрасывается
        auto run_vt = p.add_run("A\x0B B\x1F");
        TEST_CHECK(run_vt.text() == "A B");
        auto run_all = p.add_run(
            "x\ty\nz\r\nq\x01\x02\x03\x04\x05\x06\x07\x08\x0C\x0E\x0F"
            "\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1A\x1B\x1C\x1D\x1E\x1F");
        TEST_CHECK(run_all.text() == "x\ty\nz\nq");
        // 0x7F (DEL) и многобайтовый UTF-8 допустимы в XML 1.0 и сохраняются
        auto run_del = p.add_run("del\x7F! \xD0\xB0\xF0\x9F\x8E\x89");
        TEST_CHECK(run_del.text() == "del\x7F! \xD0\xB0\xF0\x9F\x8E\x89");

        // set_text заменяет содержимое с той же нормализацией (литералы разнесены: иначе \x0Bb
        // разбирается как шестнадцатеричная escape-последовательность 0x0BB)
        auto run_set = p.add_run("старое");
        run_set.set_text("a\x0B" "b\tc\nd");
        TEST_CHECK(run_set.text() == "ab\tc\nd");

        // Уровень 2 (сериализация пакета): C0 в метаданных тоже не попадает в файл
        docxlite::DocProperties props;
        props.title = std::string("Заголовок\x0B с \x1F управлением");
        props.author = std::string("Автор\x01\x02");
        doc.set_properties(props);
        auto header = doc.header();
        header.add_paragraph(std::string("шапка \x0B\x1F"));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::string document_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(!document_xml.empty());
        TEST_CHECK(!has_invalid_xml_control_chars(document_xml));
        TEST_CHECK(document_xml.find("&#11;") == std::string::npos);
        TEST_CHECK(document_xml.find("&#31;") == std::string::npos);
        TEST_CHECK(document_xml.find("<w:br/>") != std::string::npos);
        TEST_CHECK(document_xml.find("<w:tab/>") != std::string::npos);
        TEST_CHECK(!has_invalid_xml_control_chars(extract_part(out, "docProps/core.xml")));
        TEST_CHECK(!has_invalid_xml_control_chars(extract_part(out, "docProps/app.xml")));
        // Колонтитул DocxLite создаёт как word/header{uid}.xml
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_parts_matching(names, "word/header") == 1);
        for (const std::string& name : names) {
            if (name.find("word/header") == std::string::npos) continue;
            const std::string header_xml = extract_part(out, name.c_str());
            TEST_CHECK(!has_invalid_xml_control_chars(header_xml));
            TEST_CHECK(header_xml.find("шапка ") != std::string::npos);
        }
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs().size() == 1);
        TEST_CHECK(reopened.paragraphs()[0].runs().size() == 4);
        TEST_CHECK(reopened.paragraphs()[0].runs()[0].text() == "A B");
        TEST_CHECK(reopened.properties().title == "Заголовок с  управлением");
        TEST_CHECK(reopened.properties().author == "Автор");
    }
    // Встроенный NUL: ErrorCode::InvalidArgument вместо молчаливого обрезания до "BEFORE"
    {
        const std::string with_nul = std::string("BEFORE") + '\0' + std::string("AFTER");

        docxlite::Document doc;
        auto p = doc.add_paragraph();
        auto run = p.add_run("прежний текст");
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
        run.set_text(with_nul);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(run.text() == "прежний текст");

        docxlite::Document doc_add;
        auto p_add = doc_add.add_paragraph();
        auto bad_run = p_add.add_run(with_nul);
        TEST_CHECK(!bad_run.is_valid());
        TEST_CHECK(doc_add.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p_add.runs().empty());

        // Paragraph::set_text и TableCell::set_text отклоняют вызов, не опустошая содержимое
        docxlite::Document doc_sets;
        auto p_set = doc_sets.add_paragraph("не трогать");
        p_set.set_text(with_nul);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p_set.text() == "не трогать");

        auto tbl = doc_sets.add_table(1, 1);
        tbl.cell(0, 0).set_text("ячейка");
        tbl.cell(0, 0).set_text(with_nul);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(tbl.cell(0, 0).text() == "ячейка\n");

        // Фабрики абзацев (Document / TableCell) отклоняют вызов целиком: абзац не создаётся
        auto p_empty = doc_sets.add_paragraph(with_nul);
        TEST_CHECK(!p_empty.is_valid());
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(doc_sets.paragraphs().size() == 1);
        TEST_CHECK(tbl.cell(0, 0).add_paragraph(with_nul).text().empty());
        TEST_CHECK(tbl.cell(0, 0).paragraphs().size() == 1);
        TEST_CHECK(doc_sets.last_error_code() == ErrorCode::InvalidArgument);

        std::vector<std::uint8_t> out = save_to_u8(doc_sets);
        TEST_CHECK(!out.empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.paragraphs()[0].text() == "не трогать");
        TEST_CHECK(reopened.tables()[0].cell(0, 0).text() == "ячейка\n");
    }
    // Значение замены со встроенным NUL не записывается (Mail Merge)
    {
        docxlite::Document doc;
        auto p = doc.add_paragraph("Привет, {{name}}!");
        const std::string nul_value = std::string("Иван") + '\0' + std::string("ов");
        TEST_CHECK(nul_value.size() == std::size_t{13});
        const std::size_t replaced = p.replace_text("{{name}}", nul_value);
        TEST_CHECK(replaced == 0);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p.text() == "Привет, {{name}}!");

        // Остальные пары заменяются, даже если среди них есть невалидная
        docxlite::Document doc2;
        auto p2 = doc2.add_paragraph("{{a}} и {{b}}");
        const std::pair<std::string_view, std::string_view> pairs[] = {
            {"{{a}}", std::string_view("A\0A", 3)},
            {"{{b}}", "B"},
        };
        TEST_CHECK(p2.replace_all(pairs) == 1);
        TEST_CHECK(doc2.last_error_code() == ErrorCode::InvalidArgument);
        TEST_CHECK(p2.text() == "{{a}} и B");
    }
    // escape_xml (данные диаграмм собираются в XML вручную, минуя DOM-сериализацию)
    {
        docxlite::Document doc;
        docxlite::ChartData chart;
        chart.title = std::string("Заголовок\x0B диаграммы & < co>\x1F");
        chart.categories = {std::string("A\x01"), std::string("B\x1F&"), "C"};
        docxlite::ChartSeries series;
        series.name = std::string("Серия\x11");
        series.values = {1.0, 2.0, 3.0};
        chart.series.push_back(series);
        TEST_CHECK(doc.add_chart(chart, docxlite::Alignment::Center).is_valid());

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_parts_matching(names, "charts/chart") == 1);
        TEST_CHECK(count_duplicates(names) == 0);
        for (const std::string& name : names) {
            if (name.find("charts/chart") == std::string::npos) continue;
            const std::string xml = extract_part(out, name.c_str());
            TEST_CHECK(!has_invalid_xml_control_chars(xml));
            TEST_CHECK(xml.find("Заголовок диаграммы &amp; &lt; co&gt;") != std::string::npos);
            TEST_CHECK(xml.find("B&amp;") != std::string::npos);
        }
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.charts().size() == 1);
        TEST_CHECK(reopened.extract_chart_data(reopened.charts()[0].relationship_id).title ==
                   "Заголовок диаграммы & < co>");
    }

    // =========================================================================
    // A3 (P1-4): merge_cells_horizontal не оставляет осиротевших vMerge Continue
    // =========================================================================
    {
        // Вертикальное слияние колонки 1 в строках 0..2; в строке 1 обе ячейки сливаются по горизонтали
        docxlite::Document doc;
        auto t = doc.add_table(3, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);

        TEST_CHECK(t.merge_cells_horizontal(1, 0, 2));
        TEST_CHECK(t.rows()[1].cells().size() == 1);
        TEST_CHECK(t.rows()[1].cells()[0].grid_span() == 2);
        TEST_CHECK(t.cell(0, 1).vertical_merge() == VerticalMergeType::Restart);
        // Ячейка ниже удалённого Continue получает собственное начало слияния
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(t));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(all_xml_parts_are_well_formed(out));
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const docxlite::Table rt = reopened.tables()[0];
        TEST_CHECK(rt.rows()[1].cells().size() == 1);
        TEST_CHECK(rt.rows()[1].cells()[0].grid_span() == 2);
        TEST_CHECK(rt.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(rt));
    }
    // Цепочка из нескольких Continue ниже удалённого: начало получает только первая
    {
        docxlite::Document doc;
        auto t = doc.add_table(4, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        for (std::size_t r = 1; r < 4; ++r) {
            t.cell(r, 1).set_vertical_merge(VerticalMergeType::Continue);
        }
        TEST_CHECK(t.merge_cells_horizontal(1, 0, 2));
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(3, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t));

        // Ниже удалённого Continue нет продолжения — менять нечего
        docxlite::Document doc2;
        auto t2 = doc2.add_table(3, 2);
        t2.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t2.merge_cells_horizontal(2, 0, 2));
        TEST_CHECK(t2.cell(1, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t2));
    }
    // Удаление Restart (прежнее поведение сохранено) и отказ по невалидному диапазону
    {
        docxlite::Document doc;
        auto t = doc.add_table(3, 2);
        t.cell(0, 1).set_vertical_merge(VerticalMergeType::Restart);
        t.cell(1, 1).set_vertical_merge(VerticalMergeType::Continue);
        t.cell(2, 1).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t.merge_cells_horizontal(0, 0, 2));
        TEST_CHECK(t.rows()[0].cells().size() == 1);
        TEST_CHECK(t.cell(1, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(2, 1).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t));

        docxlite::Document doc2;
        auto t2 = doc2.add_table(2, 2);
        TEST_CHECK(!t2.merge_cells_horizontal(1, 1, 2));
        TEST_CHECK(doc2.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(t2.rows()[1].cells().size() == 2);
    }

    // =========================================================================
    // A4 (P1-5): merge_cells_vertical(..., SIZE_MAX) возвращает false, а не бросает исключение
    // =========================================================================
    {
        const std::size_t max_size = std::numeric_limits<std::size_t>::max();

        docxlite::Document doc;
        auto t = doc.add_table(4, 4);

        bool threw = false;
        bool ok = true;
        try {
            ok = t.merge_cells_vertical(0, 0, max_size);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(table_has_no_vmerge(t));

        threw = false;
        try {
            ok = t.merge_cells_vertical(0, max_size, 2);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(doc.last_error_code() == ErrorCode::InvalidTableCoordinates);

        threw = false;
        try {
            ok = t.merge_range(0, 0, max_size, max_size);
        } catch (...) {
            threw = true;
        }
        TEST_CHECK(!threw);
        TEST_CHECK(!ok);
        TEST_CHECK(table_has_no_vmerge(t));

        // count больше числа строк, но без переполнения — тот же отказ
        TEST_CHECK(!t.merge_cells_vertical(0, 0, t.row_count() + 1));
        TEST_CHECK(table_has_no_vmerge(t));

        // Корректные диапазоны по-прежнему работают, в том числе на все строки таблицы
        TEST_CHECK(t.merge_cells_vertical(1, 1, 3));
        TEST_CHECK(t.cell(1, 1).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t.cell(3, 1).vertical_merge() == VerticalMergeType::Continue);
        auto t2 = doc.add_table(3, 1);
        TEST_CHECK(t2.merge_cells_vertical(0, 0, t2.row_count()));
        TEST_CHECK(t2.cell(2, 0).vertical_merge() == VerticalMergeType::Continue);
    }

    // =========================================================================
    // A5 (P1-6): порядок abstractNum / num в numbering.xml (CT_Numbering)
    // =========================================================================
    // В numbering.xml открытого документа нет определения нужного типа: новое definition
    // вставляется перед первым w:num, а новый w:num — перед замыкающим numIdMacAtCleanup
    {
        const std::vector<std::uint8_t> archive = build_decimal_only_numbering_docx();
        TEST_CHECK(numbering_order(archive) == "ANC");

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.list_numid_is_numbered(1));
        auto bulleted = doc.add_paragraph("маркированный");
        bulleted.set_list(docxlite::ListType::Bulleted);
        const int bullet_numid =
            bulleted.raw_node().child("w:pPr").child("w:numPr").child("w:numId").attribute("w:val").as_int(0);
        TEST_CHECK(bullet_numid > 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(numbering_order(out) == "AANNC");
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.list_numid_is_numbered(1));
        TEST_CHECK(!reopened.list_numid_is_numbered(bullet_numid));
        TEST_CHECK(reopened.paragraphs().size() == 2);
        TEST_CHECK(reopened.paragraphs()[0].list_type() == docxlite::ListType::Numbered);
        TEST_CHECK(reopened.paragraphs()[1].list_type() == docxlite::ListType::Bulleted);
    }
    // Сценарий из аудита: маркированный -> save -> open -> нумерованный. Оба типа уже определены
    // в дефолтном numbering.xml, порядок элементов не нарушается
    {
        std::vector<std::uint8_t> first;
        {
            docxlite::Document doc;
            doc.add_paragraph("марки").set_list(docxlite::ListType::Bulleted);
            first = save_to_u8(doc);
        }
        TEST_CHECK(!first.empty());
        TEST_CHECK(numbering_order(first) == "AANN");

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(first));
        doc.add_paragraph("номера").set_list(docxlite::ListType::Numbered);
        doc.add_paragraph("ещё марки").set_list(docxlite::ListType::Bulleted);
        std::vector<std::uint8_t> second = save_to_u8(doc);
        TEST_CHECK(!second.empty());
        TEST_CHECK(numbering_order(second) == "AANN");

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(second));
        TEST_CHECK(reopened.paragraphs().size() == 3);
        TEST_CHECK(reopened.paragraphs()[0].list_type() == docxlite::ListType::Bulleted);
        TEST_CHECK(reopened.paragraphs()[1].list_type() == docxlite::ListType::Numbered);
        TEST_CHECK(reopened.paragraphs()[2].list_type() == docxlite::ListType::Bulleted);
    }

    // =========================================================================
    // A6 (P1-7): несколько связей на одну часть колонтитула — без дублей ZIP-записей
    // =========================================================================
    {
        const std::vector<std::uint8_t> archive = build_shared_header_docx("rId4", "rId5");
        TEST_CHECK(!archive.empty());
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.sections().size() == 2);
        TEST_CHECK(doc.sections()[0].has_header());
        TEST_CHECK(doc.sections()[1].has_header());

        // Обе связи указывают на одну часть: правка через вторую связь видна в общем DOM
        docxlite::Header via_rid4 = doc.sections()[0].header();
        docxlite::Header via_rid5 = doc.sections()[1].header();
        TEST_CHECK(via_rid4.is_valid() && via_rid5.is_valid());
        TEST_CHECK(via_rid4.raw_handle() == via_rid5.raw_handle());
        via_rid5.add_paragraph("Edited via rId5");
        TEST_CHECK(via_rid4.text().find("Edited via rId5") != std::string::npos);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_duplicates(names) == 0);
        TEST_CHECK(count_entry(names, "word/header1.xml") == 1);
        TEST_CHECK(count_entry(names, "word/_rels/header1.xml.rels") == 1);
        TEST_CHECK(count_entry(names, "word/media/image1.png") == 1);
        const std::string header_xml = extract_part(out, "word/header1.xml");
        TEST_CHECK(header_xml.find("Common header") != std::string::npos);
        TEST_CHECK(header_xml.find("Edited via rId5") != std::string::npos);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/document.xml.rels"), "/header") == 2);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/header1.xml.rels")) == 1);
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.sections().size() == 2);
        TEST_CHECK(reopened.header().text().find("Edited via rId5") != std::string::npos);
        TEST_CHECK(!reopened.extract_image_data("rIdImg").empty());
        std::vector<std::uint8_t> again = save_to_u8(reopened);
        TEST_CHECK(count_duplicates(list_zip_entries(again)) == 0);
    }
    // Связь первой записи удаляется из раздела: накопленные связи части (новая картинка в колонтитуле)
    // передаются выживающей записи с общим DOM, иначе rels части потеряются при save
    {
        const std::vector<std::uint8_t> archive = build_shared_header_docx("rId4", "rId5");
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.sections()[0].remove_header());
        TEST_CHECK(!doc.sections()[0].has_header());
        TEST_CHECK(doc.sections()[1].has_header());

        docxlite::Header header = doc.sections()[1].header();
        std::vector<docxlite::Paragraph> paragraphs = header.paragraphs();
        TEST_CHECK(!paragraphs.empty());
        TEST_CHECK(doc.add_image_from_memory(paragraphs.front(), kMinimalPng, sizeof(kMinimalPng), "png", 16.0, 16.0));

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        const std::vector<std::string> names = list_zip_entries(out);
        TEST_CHECK(count_duplicates(names) == 0);
        TEST_CHECK(count_entry(names, "word/header1.xml") == 1);
        TEST_CHECK(count_parts_matching(names, "word/media/") == 2);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/document.xml.rels"), "/header") == 1);
        TEST_CHECK(count_relationships(extract_part(out, "word/_rels/header1.xml.rels")) == 2);
        TEST_CHECK(all_xml_parts_are_well_formed(out));

        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(!reopened.sections()[0].has_header());
        TEST_CHECK(reopened.sections()[1].has_header());
        TEST_CHECK(!reopened.extract_image_data("rIdImg").empty());
    }

    // =========================================================================
    // A7 (P1-8): структура метаданных называется DocProperties (конфликт с макросом windows.h);
    // проверка самого конфликта с включённым windows.h — в test_windows_header
    // =========================================================================
    {
        static_assert(std::is_same_v<decltype(std::declval<const docxlite::Document&>().properties()),
                                       const docxlite::DocProperties&>);
        docxlite::Document doc;
        docxlite::DocProperties props;
        props.title = "DocProperties by name";
        props.author = "Author";
        props.revision = 7;
        doc.set_properties(props);
        TEST_CHECK(doc.properties().title == "DocProperties by name");
        TEST_CHECK(doc.properties().revision == 7);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.properties().title == "DocProperties by name");
        TEST_CHECK(reopened.properties().author == "Author");
    }

    // =========================================================================
    // B1 (P2-9): собственный вывод с высоким коэффициентом сжатия переоткрывается с лимитами по умолчанию
    // =========================================================================
    {
        for (const std::size_t repeat : {std::size_t{100000}, std::size_t{1000000}}) {
            docxlite::Document doc;
            const std::string payload(repeat, '&');
            doc.add_paragraph(payload);
            std::vector<std::uint8_t> out = save_to_u8(doc);
            TEST_CHECK(!out.empty());

            docxlite::Document reopened;
            TEST_CHECK(reopened.open_from_memory(out));
            TEST_CHECK(reopened.paragraphs().size() == 1);
            TEST_CHECK(reopened.paragraphs()[0].runs().size() == 1);
            TEST_CHECK(reopened.paragraphs()[0].runs()[0].text() == payload);

            // Повторное сохранение и переоткрытие (пересохранение) тоже проходят
            std::vector<std::uint8_t> again = save_to_u8(reopened);
            docxlite::Document once_more;
            TEST_CHECK(once_more.open_from_memory(again));
        }
    }

    // =========================================================================
    // B2 (P2-13): заполнение большой таблицы и remove_row без квадратичности; корректность vMerge
    // =========================================================================
    {
        // 36 000 ячеек: раньше 717 мс в Release (квадратичный поиск колонки на каждый cell(r,c))
        docxlite::Document doc;
        auto t = doc.add_table(600, 60);
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t r = 0; r < 600; ++r) {
            for (std::size_t c = 0; c < 60; ++c) {
                t.cell(r, c).set_text(std::format("R{}C{}", r, c));
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("[INFO] B2: 36000 cells filled in %.1f ms\n", ms);
        TEST_CHECK(ms < 8000.0);
        TEST_CHECK(t.cell(599, 59).text() == "R599C59\n");

        // remove_row с пересекающимися вертикальными слияниями: сирот не остаётся.
        // col0: Restart, Continue, Continue; col2: Restart, Continue (цепочки валидны до удаления)
        auto t2 = doc.add_table(3, 3);
        t2.cell(0, 0).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 0).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(2, 0).set_vertical_merge(VerticalMergeType::Continue);
        t2.cell(0, 2).set_vertical_merge(VerticalMergeType::Restart);
        t2.cell(1, 2).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t2));
        TEST_CHECK(t2.remove_row(0));
        TEST_CHECK(t2.cell(0, 0).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t2.cell(1, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(t2.cell(0, 2).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t2.cell(2, 2).vertical_merge() == VerticalMergeType::None);
        TEST_CHECK(!has_orphan_vmerge(t2));

        // Случай, найденный фаззингом инвариантов: удаляемая строка — МОСТ (Continue) цепочки.
        // ряд 2: Restart(col1); ряд 3: Continue(span 1..5); ряд 4: Continue(col4).
        // Удаление ряда 3 снимает мост продолжения col4: оно получает собственный Restart.
        auto t3 = doc.add_table(5, 6);
        t3.cell(2, 1).set_vertical_merge(VerticalMergeType::Restart);
        {
            docxlite::TableCell bridge = t3.cell(3, 1);
            bridge.set_grid_span(5);
            bridge.set_vertical_merge(VerticalMergeType::Continue);
        }
        t3.cell(4, 4).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t3));

        TEST_CHECK(t3.remove_row(3));
        TEST_CHECK(t3.row_count() == 4);
        TEST_CHECK(t3.cell(2, 1).vertical_merge() == VerticalMergeType::Restart);
        // Мост удалён: продолжение col4 замыкается на строке выше без vMerge -> своё начало
        TEST_CHECK(t3.cell(3, 4).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(!has_orphan_vmerge(t3));

        // Действующий мост сохраняет Continue: удаление среднего Continue не разрывает цепочку
        auto t4 = doc.add_table(4, 1);
        t4.cell(0, 0).set_vertical_merge(VerticalMergeType::Restart);
        t4.cell(1, 0).set_vertical_merge(VerticalMergeType::Continue);
        t4.cell(2, 0).set_vertical_merge(VerticalMergeType::Continue);
        t4.cell(3, 0).set_vertical_merge(VerticalMergeType::Continue);
        TEST_CHECK(t4.remove_row(1));
        TEST_CHECK(t4.cell(0, 0).vertical_merge() == VerticalMergeType::Restart);
        TEST_CHECK(t4.cell(1, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(t4.cell(2, 0).vertical_merge() == VerticalMergeType::Continue);
        TEST_CHECK(!has_orphan_vmerge(t4));
    }

    // =========================================================================
    // B3 (P2-10): ориентация по w>h, когда атрибут w:orient отсутствует
    // =========================================================================
    {
        const auto landscape_without_orient = minimal_document_xml(
            "<w:p><w:r><w:t>альбомная страница без w:orient</w:t></w:r></w:p>"
            "<w:sectPr><w:pgSz w:w=\"16838\" w:h=\"11906\"/></w:sectPr>");
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", landscape_without_orient},
        });

        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.is_landscape());
        TEST_CHECK(doc.page_size().width_pt > doc.page_size().height_pt);
        TEST_CHECK(doc.sections()[0].is_landscape());

        // set_portrait() корректирует геометрию вместо порчи w/h
        doc.set_portrait();
        TEST_CHECK(doc.is_portrait());
        TEST_CHECK(doc.page_size().width_pt < doc.page_size().height_pt);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.is_portrait());
        TEST_CHECK(reopened.page_size().width_pt < reopened.page_size().height_pt);

        // Явный w:orient="portrait" при w>h (странность чужого файла) имеет приоритет над соотношением сторон
        const std::vector<std::uint8_t> odd = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p/><w:sectPr><w:pgSz w:w=\"16838\" w:h=\"11906\" w:orient=\"portrait\"/></w:sectPr>")},
        });
        docxlite::Document odd_doc;
        TEST_CHECK(odd_doc.open_from_memory(odd));
        TEST_CHECK(odd_doc.is_portrait());
        odd_doc.set_landscape();
        TEST_CHECK(odd_doc.is_landscape());
        TEST_CHECK(odd_doc.page_size().width_pt > odd_doc.page_size().height_pt);
    }

    // =========================================================================
    // B4 (P2-18): insert_row создаёт отсутствующий <w:tblGrid>
    // =========================================================================
    {
        const std::string table_without_grid =
            "<w:tbl>"
            "<w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/></w:tblPr>"
            "<w:tr><w:tc><w:p/></w:tc><w:tc><w:p/></w:tc><w:tc><w:p/></w:tc></w:tr>"
            "</w:tbl>"
            "<w:p/><w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(table_without_grid)},
        });
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        TEST_CHECK(doc.tables().size() == 1);
        docxlite::Table t = doc.tables()[0];
        TEST_CHECK(t.column_widths().empty()); // сетки не было

        TEST_CHECK(t.insert_row(1).is_valid());
        TEST_CHECK(t.column_widths().size() == 3);
        TEST_CHECK(t.row_count() == 2);
        TEST_CHECK(t.column_count() == 3);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.tables()[0].row_count() == 2);
        TEST_CHECK(reopened.tables()[0].column_widths().size() == 3);
    }

    // =========================================================================
    // B5 (P2-11): контракт сносок/комментариев задокументирован; сноска на абзац ячейки
    // работает и очищается purge_unused_resources после удаления таблицы (правка №5 первого раунда)
    // =========================================================================
    {
        docxlite::Document doc;
        auto tbl = doc.add_table(2, 2);
        auto cell_para = tbl.cell(1, 1).add_paragraph("абзац внутри ячейки");
        TEST_CHECK(cell_para.is_valid());

        const int fn_id = doc.add_footnote(cell_para, "сноска в ячейке");
        TEST_CHECK(fn_id > 0);
        TEST_CHECK(doc.last_error_code() == ErrorCode::Success);
        TEST_CHECK(doc.footnotes().size() == 1);
        TEST_CHECK(doc.footnotes()[0].id == fn_id);
        TEST_CHECK(doc.footnotes()[0].text == "сноска в ячейке");

        const int en_id = doc.add_endnote(cell_para, "концевая в ячейке");
        TEST_CHECK(en_id > 0);
        TEST_CHECK(doc.endnotes().size() == 1);

        const int cm_id = doc.add_comment(cell_para, "комментарий в ячейке", "Рец");
        TEST_CHECK(cm_id > 0);
        TEST_CHECK(doc.comments().size() == 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.footnotes().size() == 1);
        TEST_CHECK(reopened.footnotes()[0].text == "сноска в ячейке");
        TEST_CHECK(reopened.endnotes().size() == 1);
        TEST_CHECK(reopened.comments().size() == 1);

        // Перекрёстная проверка с правкой №5 первого раунда: удаление таблицы снимает ссылки,
        // save() (purge_unused_resources) удаляет осиротевшие сноски/концевые сноски/комментарии
        TEST_CHECK(doc.remove_table(tbl));
        TEST_CHECK(doc.tables().empty());
        std::vector<std::uint8_t> purged = save_to_u8(doc);
        TEST_CHECK(!purged.empty());
        TEST_CHECK(doc.footnotes().empty());
        TEST_CHECK(doc.endnotes().empty());
        TEST_CHECK(doc.comments().empty());
        docxlite::Document repened2;
        TEST_CHECK(repened2.open_from_memory(purged));
        TEST_CHECK(repened2.footnotes().empty());
        TEST_CHECK(repened2.endnotes().empty());
        TEST_CHECK(repened2.comments().empty());
    }

    // =========================================================================
    // B6 (P2-12): remove_row единственной строки оставляет одну пустую строку (задокументировано)
    // =========================================================================
    {
        docxlite::Document doc;
        auto t = doc.add_table(1, 2);
        t.cell(0, 0).set_text("A");
        t.cell(0, 1).set_text("B");
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.row_count() == 1);
        TEST_CHECK(t.rows()[0].cells().size() == 2);
        TEST_CHECK(t.cell(0, 0).text() == "\n"); // пустая ячейка: контракт text() добавляет '\n'
        // Повторные удаления не ломают таблицу и не дают row_count == 0
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.remove_row(0));
        TEST_CHECK(t.row_count() == 1);

        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.tables()[0].row_count() == 1);
    }

    // =========================================================================
    // B9 (P2-16): charts()/extract_chart_data() без повторного разбора — данные переживают roundtrip
    // =========================================================================
    {
        docxlite::Document doc;
        docxlite::ChartData chart;
        chart.title = "Квартальные показатели";
        chart.type = docxlite::ChartType::Line;
        chart.categories = {"Q1", "Q2", "Q3", "Q4"};
        docxlite::ChartSeries s1;
        s1.name = "Выручка";
        s1.values = {10.5, 20.0, 30.25, 40.0};
        docxlite::ChartSeries s2;
        s2.name = "Затраты";
        s2.values = {5.0, 8.0, 12.0, 15.0};
        chart.series = {s1, s2};
        chart.width_px = 640.0;
        chart.height_px = 360.0;
        TEST_CHECK(doc.add_chart(chart, docxlite::Alignment::Center).is_valid());

        // Первый вызов: данные из кэша, созданного при add_chart
        const std::vector<docxlite::ChartInfo> infos = doc.charts();
        TEST_CHECK(infos.size() == 1);
        TEST_CHECK(infos[0].title == "Квартальные показатели");
        TEST_CHECK(infos[0].type == docxlite::ChartType::Line);
        TEST_CHECK(infos[0].archive_path.starts_with("word/charts/chart"));
        TEST_CHECK(infos[0].archive_path.ends_with(".xml"));
        const std::string expected_chart_path = infos[0].archive_path;

        const docxlite::ChartData cd = doc.extract_chart_data(infos[0].relationship_id);
        TEST_CHECK(cd.title == "Квартальные показатели");
        TEST_CHECK(cd.type == docxlite::ChartType::Line);
        TEST_CHECK(cd.categories.size() == 4);
        TEST_CHECK(cd.series.size() == 2);
        TEST_CHECK(cd.series[0].name == "Выручка");
        TEST_CHECK(cd.series[0].values.size() == 4);
        TEST_CHECK(std::abs(cd.series[0].values[2] - 30.25) < 1e-9);
        TEST_CHECK(std::abs(cd.width_px - 640.0) < 1e-9);

        // Roundtrip: после open() данные разобраны один раз из сохранённого XML
        std::vector<std::uint8_t> out = save_to_u8(doc);
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        const std::vector<docxlite::ChartInfo> rinfo = reopened.charts();
        TEST_CHECK(rinfo.size() == 1);
        TEST_CHECK(rinfo[0].title == "Квартальные показатели");
        TEST_CHECK(rinfo[0].type == docxlite::ChartType::Line);
        TEST_CHECK(rinfo[0].archive_path == expected_chart_path);
        const docxlite::ChartData rcd = reopened.extract_chart_data(rinfo[0].relationship_id);
        TEST_CHECK(rcd.categories.size() == 4);
        TEST_CHECK(rcd.series.size() == 2);
        TEST_CHECK(rcd.series[1].name == "Затраты");
        TEST_CHECK(rcd.series[1].values.size() == 4);
        TEST_CHECK(std::abs(rcd.series[1].values[3] - 15.0) < 1e-9);
        TEST_CHECK(std::abs(rcd.height_px - 360.0) < 1e-9);
        // Поиск по archive_path и target тоже работает
        TEST_CHECK(reopened.extract_chart_data(expected_chart_path).title == "Квартальные показатели");
        TEST_CHECK(reopened.extract_chart_data("нет такой диаграммы").title.empty());
    }

    // =========================================================================
    // Перекрёстная проверка раундов: A1 (кэш sectPr) не ломает правку №3 первого раунда
    // (TOC с <w:updateFields/>), а правка №9 первого раунда (пересборка TOC при save)
    // работает поверх множества вставок абзацев с кэшированной sectPr
    // =========================================================================
    {
        docxlite::Document doc;
        doc.add_table_of_contents();
        for (int i = 1; i <= 5; ++i) {
            auto h = doc.add_paragraph(std::format("Заголовок {}", i));
            h.set_heading_level((i % 3) + 1);
        }
        auto tail = doc.add_paragraph("обычный текст");
        TEST_CHECK(doc.update_fields_on_open());

        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.update_fields_on_open());
        const std::string document_xml = extract_part(out, "word/document.xml");
        TEST_CHECK(document_xml.find("PAGEREF") != std::string::npos);
        TEST_CHECK(document_xml.find("TOC \\o") != std::string::npos);
        TEST_CHECK(!reopened.bookmarks().empty());
        TEST_CHECK(tail.is_valid());
    }

    // =========================================================================
    // Блок C (P3-быстрые): насыщение ID-счётчиков на враждебном входе, чистка m_known_rels в purge,
    // санитизация w:char у <w:sym>, ширина колонок при cols >= 26
    // =========================================================================
    {
        // w:id = INT_MAX не переполняет счётчики закладок (UB при +1) и не вызывает застревания/дубликатов
        const std::vector<std::uint8_t> archive = build_docx({
            {"[Content_Types].xml", content_types_xml()},
            {"_rels/.rels", minimal_root_rels()},
            {"word/document.xml", minimal_document_xml(
                "<w:p><w:bookmarkStart w:id=\"2147483647\" w:name=\"_GoBack\"/>"
                "<w:bookmarkEnd w:id=\"2147483647\"/><w:r><w:t>x</w:t></w:r></w:p>"
                "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>")},
        });
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(archive));
        const int bm1 = doc.next_bookmark_id();
        const int bm2 = doc.next_bookmark_id();
        // повторные вызовы возвращают уникальные положительные ID и не дублируют INT_MAX
        TEST_CHECK(bm1 > 0 && bm2 > 0);
        TEST_CHECK(bm1 != std::numeric_limits<int>::max());
        TEST_CHECK(bm2 != std::numeric_limits<int>::max());
        TEST_CHECK(bm1 != bm2);
        TEST_CHECK(doc.add_bookmark(doc.paragraphs().front(), "после насыщения") > 0);
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
    }
    {
        // purge_unused_resources чистит m_known_rels: после удаления абзаца с картинкой
        // и save() связь больше не разрешается через extract_image_data
        docxlite::Document doc;
        doc.add_paragraph("заголовок");
        auto p = doc.add_paragraph("с картинкой");
        TEST_CHECK(doc.add_image_from_memory(p, kMinimalPng, sizeof(kMinimalPng), "png", 16.0, 16.0));
        const std::vector<docxlite::ImageInfo> imgs = p.images();
        TEST_CHECK(imgs.size() == 1);
        TEST_CHECK(doc.extract_image_data(imgs[0].relationship_id).size() == sizeof(kMinimalPng));

        TEST_CHECK(doc.remove_paragraph(p));
        std::vector<std::uint8_t> out = save_to_u8(doc);
        TEST_CHECK(!out.empty());
        TEST_CHECK(doc.extract_image_data(imgs[0].relationship_id).empty());
        docxlite::Document reopened;
        TEST_CHECK(reopened.open_from_memory(out));
        TEST_CHECK(reopened.extract_image_data(imgs[0].relationship_id).empty());
    }
    {
        // set_symbol: нешестнадцатеричные символы отбрасываются, регистр нормализуется,
        // длина ограничена 4 цифрами; "#F0FC" остаётся "F0FC"
        docxlite::Document doc;
        auto p = doc.add_paragraph();
        p.add_symbol("Wingdings", "#F0FC");
        p.add_symbol("Wingdings", "f0fc");
        p.add_symbol("Wingdings", "XYZ!");
        p.add_symbol("Wingdings", "1234567890abcdef");
        std::vector<std::string> chars;
        for (const auto& r : p.runs()) {
            chars.push_back(r.symbol_char());
        }
        TEST_CHECK(chars.size() == 4);
        TEST_CHECK(chars[0] == "F0FC");
        TEST_CHECK(chars[1] == "F0FC");
        TEST_CHECK(chars[2] == "0020"); // нешестнадцатеричный вход -> обязательный по схеме пробел
        TEST_CHECK(chars[3] == "1234"); // длина ограничена 4 цифрами
    }
    {
        // Ширина таблицы по умолчанию при большом числе колонок не превышает страницу
        docxlite::Document doc;
        for (const std::size_t cols : {std::size_t{26}, std::size_t{40}, std::size_t{60}}) {
            auto t = doc.add_table(1, cols);
            const std::vector<double> widths = t.column_widths();
            TEST_CHECK(widths.size() == cols);
            double total_twips = 0.0;
            for (const double w : widths) total_twips += w * 20.0;
            TEST_CHECK(total_twips <= 11906.0 + 1e-6);
        }
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_audit_fixes passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_audit_fixes: %d failures\n", g_failures);
    return 1;
}
