// Регрессионные тесты на исправления 4-го раунда аудита (CORRECTIONS.md, пункты 4-8):
//   - Пункт 4: Second-Order Template Injection в табличном Mail Merge (fallback-ключи)
//     и в DrawingML/VML (однопроходный матчинг по непересекающимся позициям);
//   - Пункт 5: кросс-документный Paragraph — все методы Document возвращают ошибку
//     и не мутируют чужой DOM;
//   - Пункт 6: uid-счётчик учитывает числовой индекс Target вторичных .rels; диаграммы
//     колонтитулов переживают round-trip; .rels колонтитула в подкаталоге находятся;
//   - Пункт 7: вложенная таблица ≥8 строк + set_text — без UAF; is_valid() обёрток
//     удалённых узлов — false, чужие обёртки остаются валидными;
//   - Пункт 8: ODR-изоляция pugixml/miniz — проверки линковки (см. tmp-проект consumer),
//     здесь не тестируется.
#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
#include "docxlite_miniz_prefix.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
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

constexpr const char* kWordNs =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"";

constexpr std::string_view kRelNs = "http://schemas.openxmlformats.org/package/2006/relationships";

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

std::string content_types_xml(std::string_view extra = {}) {
    return std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "{}</Types>",
        extra);
}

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

std::vector<std::string> list_entries(const std::vector<std::uint8_t>& docx) {
    std::vector<std::string> entries;
    if (docx.empty()) return entries;
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, docx.data(), docx.size(), 0)) return entries;

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&zip, i, &st)) {
            entries.emplace_back(st.m_filename);
        }
    }
    mz_zip_reader_end(&zip);
    return entries;
}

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

bool has_entry(const std::vector<std::string>& entries, std::string_view name) {
    for (const auto& e : entries) {
        if (e == name) return true;
    }
    return false;
}

std::size_t count_entries_named(const std::vector<std::string>& entries, std::string_view name) {
    std::size_t n = 0;
    for (const auto& e : entries) {
        if (e == name) ++n;
    }
    return n;
}

std::vector<std::uint8_t> save_to_u8(docxlite::Document& doc) {
    std::vector<std::uint8_t> out;
    return doc.save_to_memory(out) ? out : std::vector<std::uint8_t>{};
}

// ——— Пункт 4a: fallback-ключи Mail Merge не прогоняются повторно по подставленным значениям ———

void run_mail_merge_no_second_order() {
    std::printf("-- mail merge: no second-order injection via fallback keys\n");
    docxlite::Document doc;
    docxlite::Table t = doc.add_table(3, 2);
    t.cell(0, 0).set_text("{{#items}}");
    t.cell(1, 0).set_text("{{email}}");
    t.cell(1, 1).set_text("@domain");
    t.cell(2, 0).set_text("{{/items}}");

    std::unordered_map<std::string, std::vector<docxlite::TemplateRowData>> blocks;
    blocks["items"] = std::vector<docxlite::TemplateRowData>{
        docxlite::TemplateRowData{
            {"email", "ceo@domain.com"},
            {"@domain", "INJECTED"},
        }
    };
    const std::size_t ops = doc.render_template({}, blocks);
    TEST_CHECK(ops > 0);

    const std::string email_text = t.cell(1, 0).text();
    const std::string domain_text = t.cell(1, 1).text();
    // Значение подстановки не пересканируется: «ceo@domain.com» не превращается в «ceoINJECTED.com»
    TEST_CHECK(email_text.find("ceo@domain.com") != std::string::npos);
    TEST_CHECK(email_text.find("ceoINJECTED.com") == std::string::npos);
    // Литеральный fallback-ключ в соседней ячейке по-прежнему заменяется независимо
    TEST_CHECK(domain_text.find("INJECTED") != std::string::npos);
}

// ——— Пункт 4b: DrawingML/VML — однопроходный матчинг, значение не раскрывается повторно ———

void run_drawing_vml_no_second_order() {
    std::printf("-- drawing/vml: single-pass replacement, no chained expansion\n");
    docxlite::Document doc;
    docxlite::Paragraph p = doc.add_paragraph("body");

    // White-box: добавляем в тело минимальный DrawingML с <a:t> и VML <v:textpath>
    pugi::xml_node body = doc.paragraphs().empty()
        ? pugi::xml_node{}
        : pugi::xml_node{static_cast<pugi::xml_node_struct*>(p.raw_handle().internal_ptr)}.parent();

    TEST_CHECK(static_cast<bool>(body));

    pugi::xml_node drawing_p = body.append_child("w:p");
    pugi::xml_node r = drawing_p.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node graphic = drawing.append_child("a:graphic");
    pugi::xml_node tx_body = graphic.append_child("a:txBody");
    pugi::xml_node a_p = tx_body.append_child("a:p");
    pugi::xml_node a_r = a_p.append_child("a:r");
    pugi::xml_node a_t = a_r.append_child("a:t");
    a_t.text().set("shape:{{k1}}");

    pugi::xml_node v_p = body.append_child("w:p");
    pugi::xml_node v_shape = v_p.append_child("w:r").append_child("w:pict").append_child("v:shape");
    pugi::xml_node v_textpath = v_shape.append_child("v:textpath");
    v_textpath.append_attribute("string").set_value("watermark:{{k1}}");

    const std::size_t ops = doc.replace_all({
        {"{{k1}}", "value-with-{{k2}}"},
        {"{{k2}}", "XX"},
    });
    TEST_CHECK(ops >= 2);

    // Значение {{k1}} содержит {{k2}} — повторного раскрытия быть не должно
    const std::string a_text = a_t.text().as_string();
    TEST_CHECK(a_text == "shape:value-with-{{k2}}");
    const std::string tp_text = v_textpath.attribute("string").as_string();
    TEST_CHECK(tp_text == "watermark:value-with-{{k2}}");
}

// ——— Пункт 5: кросс-документный Paragraph отклоняется, чужой DOM не мутируется ———

void run_cross_document_paragraph_rejected() {
    std::printf("-- cross-document paragraph is rejected with InvalidArgument\n");
    docxlite::Document doc1;
    doc1.add_paragraph("doc1-p");
    docxlite::Document doc2;
    doc2.add_paragraph("doc2-p");

    docxlite::Paragraph p2 = doc2.paragraphs().front();
    const std::size_t runs_before = p2.runs().size();

    TEST_CHECK(doc1.add_footnote(p2, "note") == -1);
    TEST_CHECK(doc1.add_endnote(p2, "note") == -1);
    TEST_CHECK(doc1.add_comment(p2, "note") == -1);
    TEST_CHECK(doc1.add_bookmark(p2, "bm") == -1);
    TEST_CHECK(!doc1.add_hyperlink(p2, "text", "https://example.com").is_valid());
    TEST_CHECK(!doc1.add_image_from_memory(p2, kMinimalPng, sizeof(kMinimalPng), "png", 32.0, 32.0));
    TEST_CHECK(!doc1.add_chart(p2, docxlite::ChartData{}));

    TEST_CHECK(doc1.last_error_code() == docxlite::ErrorCode::InvalidArgument);
    TEST_CHECK(doc2.last_error_code() == docxlite::ErrorCode::Success);

    // Чужой DOM не изменился
    const docxlite::Paragraph p2_after = doc2.paragraphs().front();
    TEST_CHECK(p2_after.text() == "doc2-p");
    TEST_CHECK(p2_after.runs().size() == runs_before);

    // Чужой документ сохраняется без висячих ссылок
    TEST_CHECK(!save_to_u8(doc2).empty());
}

// ——— Пункт 6: колонтитул в подкаталоге, uid по Target, диаграмма вторичной части ———

void run_secondary_parts_load_save() {
    std::printf("-- subdir header rels, uid from Target index, chart round-trip\n");

    // Колонтитул лежит в word/headers/, его .rels — в word/headers/_rels/,
    // связи: rId1 -> media/image100.png, rId2 -> ../charts/chart1.xml
    const std::string header_rels = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
        "Target=\"media/image100.png\"/>"
        "<Relationship Id=\"rId2\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart\" "
        "Target=\"../charts/chart1.xml\"/>"
        "</Relationships>",
        kRelNs);

    const std::string header_xml = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:hdr {0}>"
        "<w:p><w:r><w:t>SubDirHeader</w:t></w:r></w:p>"
        "<w:p><w:r>"
        "<w:drawing>"
        "<wp:inline xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">"
        "<wp:extent cx=\"1905000\" cy=\"952500\"/>"
        "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
        "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\">"
        "<c:chart xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:id=\"rId2\"/>"
        "</a:graphicData>"
        "</a:graphic>"
        "</wp:inline>"
        "</w:drawing>"
        "</w:r></w:p>"
        "</w:hdr>",
        kWordNs);

    const std::string chart_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\">"
        "<c:chart><c:title><c:tx><c:rich><a:bodyPr xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"/>"
        "<a:p xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"><a:r><a:t>ChartTitle</a:t></a:r></a:p>"
        "</c:rich></c:tx></c:title><c:plotArea><c:barChart>"
        "<c:ser><c:tx><c:strRef><c:strCache><c:pt idx=\"0\"><c:v>Series1</c:v></c:pt></c:strCache></c:strRef></c:tx>"
        "</c:ser></c:barChart></c:plotArea></c:chart></c:chartSpace>";

    const std::string doc_rels = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"{}\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "<Relationship Id=\"rIdH1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" "
        "Target=\"headers/header1.xml\"/>"
        "</Relationships>",
        kRelNs);

    const std::string document_xml = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document {}><w:body>"
        "<w:p><w:r><w:t>BodyText</w:t></w:r></w:p>"
        "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rIdH1\"/></w:sectPr>"
        "</w:body></w:document>",
        kWordNs);

    const std::string content_types = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/headers/header1.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>"
        "<Override PartName=\"/word/charts/chart1.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.drawingml.chart+xml\"/>"
        "</Types>");

    const std::string png_bytes(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
    const auto archive = build_docx({
        {"[Content_Types].xml", content_types},
        {"_rels/.rels", minimal_root_rels()},
        {"word/document.xml", document_xml},
        {"word/_rels/document.xml.rels", doc_rels},
        {"word/headers/header1.xml", header_xml},
        {"word/headers/_rels/header1.xml.rels", header_rels},
        {"word/media/image100.png", png_bytes},
        {"word/charts/chart1.xml", chart_xml},
    });
    TEST_CHECK(!archive.empty());

    docxlite::Document doc;
    TEST_CHECK(doc.open_from_memory(archive));
    TEST_CHECK(doc.header().text().find("SubDirHeader") != std::string::npos);

    // uid-счётчик продвинут числовым индексом Target (image100): новая картинка
    // получает image101, а не затирает word/media/image100.png колонтитула
    const auto paras = doc.paragraphs();
    TEST_CHECK(!paras.empty());
    TEST_CHECK(doc.add_image_from_memory(paras.front(), kMinimalPng, sizeof(kMinimalPng), "png", 32.0, 32.0));

    const auto out = save_to_u8(doc);
    TEST_CHECK(!out.empty());
    const auto entries = list_entries(out);

    // .rels колонтитула в подкаталоге найдены и сохранены
    TEST_CHECK(has_entry(entries, "word/headers/_rels/header1.xml.rels"));
    TEST_CHECK(count_entries_named(entries, "word/media/image100.png") == 1);
    TEST_CHECK(has_entry(entries, "word/media/image101.png"));

    // Картинка колонтитула не перезаписана
    const std::string image100 = extract_part(out, "word/media/image100.png");
    TEST_CHECK(image100 == png_bytes);

    // Диаграмма вторичной части пережила round-trip: часть, Override и связь на месте
    TEST_CHECK(has_entry(entries, "word/charts/chart1.xml"));
    const std::string ct = extract_part(out, "[Content_Types].xml");
    TEST_CHECK(ct.find("/word/charts/chart1.xml") != std::string::npos);
    const std::string out_header_rels = extract_part(out, "word/headers/_rels/header1.xml.rels");
    TEST_CHECK(out_header_rels.find("chart1.xml") != std::string::npos);
    const std::string out_header = extract_part(out, "word/headers/header1.xml");
    TEST_CHECK(out_header.find("SubDirHeader") != std::string::npos);
}

// ——— Пункт 7a: вложенная таблица ≥8 строк + set_text — без UAF, кэш сброшен ———

void run_nested_table_set_text_no_uaf() {
    std::printf("-- nested table >=8 rows + cell set_text: no UAF, cache invalidated\n");
    docxlite::Document doc;
    doc.add_paragraph("before");
    docxlite::Table outer = doc.add_table(1, 1);
    docxlite::Table inner = outer.cell(0, 0).add_table(8, 1);
    for (std::size_t r = 0; r < 8; ++r) {
        inner.cell(r, 0).set_text(std::format("inner-row-{}", r));
    }
    // Прогрев кэша структуры таблиц (порог 8 строк)
    TEST_CHECK(inner.cell(7, 0).text().find("inner-row-7") != std::string::npos);
    TEST_CHECK(inner.cell(3, 0).text().find("inner-row-3") != std::string::npos);

    // Удаление поддерева с закэшированной вложенной таблицей
    outer.cell(0, 0).set_text("replaced");

    // Кэш сброшен: обращения идут по DOM и не падают, содержимое корректно
    TEST_CHECK(outer.cell(0, 0).text().find("replaced") != std::string::npos);
    TEST_CHECK(doc.tables().size() == 1);
    TEST_CHECK(doc.tables().front().cell(0, 0).text().find("replaced") != std::string::npos);
    TEST_CHECK(doc.paragraphs().front().text() == "before");
}

// ——— Пункт 7b: is_valid() обёрток удалённых узлов — false, чужие обёртки валидны ———

void run_wrapper_validity_after_removals() {
    std::printf("-- wrapper validity: removed nodes invalid, unrelated wrappers valid\n");
    docxlite::Document doc;
    doc.add_paragraph("keep-me");
    docxlite::Paragraph p_removed = doc.add_paragraph("remove-me");
    docxlite::Paragraph p_keep = doc.paragraphs().front();
    TEST_CHECK(p_removed.is_valid() && p_keep.is_valid());

    TEST_CHECK(doc.remove_paragraph(p_removed));
    TEST_CHECK(!p_removed.is_valid());   // обёртка удалённого узла
    TEST_CHECK(p_keep.is_valid());       // чужая обёртка не задета

    // Таблица: строка и вся таблица
    docxlite::Table t = doc.add_table(3, 1);
    for (std::size_t r = 0; r < 3; ++r) {
        t.cell(r, 0).set_text(std::format("row{}", r));
    }
    docxlite::TableRow row0 = t.rows().front();
    TEST_CHECK(row0.is_valid());
    TEST_CHECK(t.remove_row(0));
    TEST_CHECK(!row0.is_valid());        // обёртка удалённой строки

    TEST_CHECK(doc.remove_table(t));
    TEST_CHECK(!t.is_valid());           // обёртка удалённой таблицы

    // clear(): все обёртки тела инвалидируются
    docxlite::Paragraph before_clear = doc.paragraphs().front();
    TEST_CHECK(before_clear.is_valid());
    doc.clear();
    TEST_CHECK(!before_clear.is_valid());

    // Обёртки, созданные после удаления, валидны
    docxlite::Paragraph fresh = doc.add_paragraph("fresh");
    TEST_CHECK(fresh.is_valid());
    TEST_CHECK(fresh.text() == "fresh");

    // Document::clear не затронул новый документ и его обёртки
    docxlite::Document other;
    docxlite::Paragraph other_p = other.add_paragraph("other");
    TEST_CHECK(other_p.is_valid());
}

} // namespace

int main() {
    run_mail_merge_no_second_order();
    run_drawing_vml_no_second_order();
    run_cross_document_paragraph_rejected();
    run_secondary_parts_load_save();
    run_nested_table_set_text_no_uaf();
    run_wrapper_validity_after_removals();

    if (g_failures == 0) {
        std::printf("All tests passed.\n");
        return 0;
    }
    std::printf("%d check(s) failed.\n", g_failures);
    return 1;
}
