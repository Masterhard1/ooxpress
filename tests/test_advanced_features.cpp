#include "docxlite/docxlite.hpp"
#include "pugixml.hpp"
#include "miniz.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <cstring>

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

constexpr std::uint8_t kTinyPng[] = {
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

// Вспомогательная сборка кастомного ZIP-буфера в памяти для проверки защиты от ZIP-бомб и Path Traversal
std::vector<std::byte> build_malicious_zip(const char* rel_target, std::size_t doc_xml_padding_bytes) {
    mz_zip_archive zip{};
    mz_zip_writer_init_heap(&zip, 0, 8192);

    std::string doc_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:body><w:p><w:r><w:t>";
    doc_xml.append(doc_xml_padding_bytes, 'A');
    doc_xml += "</w:t></w:r></w:p></w:body></w:document>";

    mz_zip_writer_add_mem(&zip, "word/document.xml", doc_xml.data(), doc_xml.size(), 9);

    if (rel_target) {
        std::string rels_xml = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rIdEvil\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"{}\"/>"
            "</Relationships>",
            rel_target
        );
        mz_zip_writer_add_mem(&zip, "word/_rels/document.xml.rels", rels_xml.data(), rels_xml.size(), 6);
    }

    void* buf = nullptr;
    size_t sz = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &buf, &sz);
    mz_zip_writer_end(&zip);

    std::vector<std::byte> res;
    if (buf && sz > 0) {
        const auto* p = static_cast<const std::byte*>(buf);
        res.assign(p, p + sz);
        mz_free(buf);
    }
    return res;
}

} // namespace

int main() {
    // 1. Тестирование Bidirectional DOM (insert_paragraph_before/after, Table::insert_row/remove_row с пересчетом vMerge)
    std::vector<std::byte> mem_archive_step1;
    {
        docxlite::Document doc;
        doc.create_empty();

        // 2.3. Настройка глобального шрифта ГОСТ (Times New Roman 14pt) и пользовательского стиля
        doc.set_default_font("Times New Roman", 14.0, "000000");
        doc.add_style({
            .style_id = "GOSTQuote",
            .name = "GOST Quote",
            .based_on = "Normal",
            .alignment = docxlite::Alignment::Justify,
            .space_before_pt = 6.0,
            .space_after_pt = 6.0,
            .text_style = {.italic = true, .font_size_pt = 12.0, .color_hex = "1F4E79"}
        });
        TEST_CHECK(doc.has_style("GOSTQuote"));

        auto p1 = doc.add_paragraph("Абзац 1");
        p1.set_alignment(docxlite::Alignment::Center);
        p1.set_style_id("GOSTQuote");
        auto p2 = doc.add_paragraph("Абзац 2");
        auto p0 = doc.insert_paragraph_before(p1, "Абзац 0 (вставлен перед 1)", {.bold = true, .color_hex = "C00000"});
        auto p1_5 = doc.insert_paragraph_after(p1, "Абзац 1.5 (вставлен после 1)");
        (void)p0;
        (void)p1_5;
        TEST_CHECK(doc.remove_paragraph(p2));

        // Сноски, концевые сноски, комментарии и ревизии
        const int fn_id = p1.add_footnote("Текст постраничной сноски");
        const int en_id = p1.add_endnote("Текст концевой сноски");
        const int cm_id = p1.add_comment("Замечание рецензента", "Архитектор", "АР");
        TEST_CHECK(fn_id == 1);
        TEST_CHECK(en_id == 1);
        TEST_CHECK(cm_id == 1);

        // Имитация тегов отслеживания исправлений <w:ins> и <w:del>
        pugi::xml_node ins_node = p1.raw_node().append_child("w:ins");
        ins_node.append_child("w:r").append_child("w:t").text().set(" [Добавлено в ревизии]");
        pugi::xml_node del_node = p1.raw_node().append_child("w:del");
        del_node.append_child("w:r").append_child("w:delText").text().set(" [Удаленный текст]");

        // Динамическая модификация таблиц и пересчет <w:vMerge>
        auto tbl = doc.add_table(3, 2);
        tbl.set_column_widths({150.0, 200.0});
        tbl.merge_cells_vertical(/*col=*/0, /*start_row=*/0, /*count=*/3);

        // Вставляем новую строку внутрь вертикально объединенного диапазона (между строками 0 и 1)
        tbl.insert_row(1);
        TEST_CHECK(tbl.row_count() == 4);
        TEST_CHECK(tbl.cell(1, 0).get_vertical_merge() == docxlite::VerticalMergeType::Continue);

        // Удаляем самую верхнюю строку (индекс 0), содержащую Restart -> строка 1 должна автоматически стать Restart
        TEST_CHECK(tbl.remove_row(0));
        TEST_CHECK(tbl.row_count() == 3);
        TEST_CHECK(tbl.cell(0, 0).get_vertical_merge() == docxlite::VerticalMergeType::Restart);
        TEST_CHECK(tbl.cell(1, 0).get_vertical_merge() == docxlite::VerticalMergeType::Continue);

        // Добавляем изображение в память для проверки ленивого стриминга из буфера в буфер
        auto p_img = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(p_img, kTinyPng, sizeof(kTinyPng), "png", 32.0, 32.0));

        // 2.2. Сохранение напрямую в оперативную память без обращения к диску
        TEST_CHECK(doc.save_to_memory(mem_archive_step1));
        TEST_CHECK(!mem_archive_step1.empty());
    }

    // 2. Открытие из оперативной памяти, интроспекция геттеров, санитизация ревизий и пересохранение в память
    std::vector<std::byte> mem_archive_step2;
    {
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(mem_archive_step1));

        const auto def_font = doc.default_font();
        TEST_CHECK(def_font.font_family == "Times New Roman");
        TEST_CHECK(std::abs(def_font.font_size_pt - 14.0) < 0.01);
        TEST_CHECK(doc.has_style("GOSTQuote"));

        auto paras = doc.paragraphs();
        TEST_CHECK(paras.size() == 4);
        TEST_CHECK(paras[0].get_text() == "Абзац 0 (вставлен перед 1)");
        TEST_CHECK(paras[0].runs().front().get_style().bold);
        TEST_CHECK(paras[0].runs().front().get_style().color_hex == "C00000");
        TEST_CHECK(paras[1].get_alignment() == docxlite::Alignment::Center);
        TEST_CHECK(paras[1].style_id() == "GOSTQuote");

        auto fns = doc.footnotes();
        TEST_CHECK(fns.size() == 1);
        TEST_CHECK(fns[0].text == "Текст постраничной сноски");

        auto ens = doc.endnotes();
        TEST_CHECK(ens.size() == 1);
        TEST_CHECK(ens[0].text == "Текст концевой сноски");

        auto cms = doc.comments();
        TEST_CHECK(cms.size() == 1);
        TEST_CHECK(cms[0].author == "Архитектор");
        TEST_CHECK(cms[0].text == "Замечание рецензента");

        // Санитизация: принимаем <w:ins>, удаляем <w:del> и вычищаем комментарии
        doc.accept_all_revisions_and_strip_comments();
        TEST_CHECK(doc.comments().empty());
        TEST_CHECK( doc.paragraphs()[1].get_text().find("[Добавлено в ревизии]") != std::string::npos);
        TEST_CHECK( doc.paragraphs()[1].get_text().find("[Удаленный текст]") == std::string::npos);

        // Проверяем устойчивость Tables Pro при выходе за границы сетки
        auto tbl = doc.tables().front();
        auto bad_cell = tbl.cell(99, 99);
        TEST_CHECK(!bad_cell.is_valid());
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidTableCoordinates);
        TEST_CHECK(!tbl.merge_range(0, 0, 50, 50));
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidTableCoordinates);

        TEST_CHECK(doc.save_to_memory(mem_archive_step2));
        TEST_CHECK(!mem_archive_step2.empty());
    }

    // 3. Проверка сохранности ленивого медиа-стриминга после цепочки RAM -> RAM -> RAM
    {
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(mem_archive_step2));
        TEST_CHECK(doc.comments().empty());

        bool img_verified = false;
        for (const auto& p : doc.paragraphs()) {
            for (const auto& img : p.images()) {
                auto bytes = doc.extract_image_data(img.relationship_id);
                TEST_CHECK(bytes.size() == sizeof(kTinyPng));
                TEST_CHECK(std::memcmp(bytes.data(), kTinyPng, sizeof(kTinyPng)) == 0);
                img_verified = true;
            }
        }
        TEST_CHECK(img_verified);
    }

    // 4. Security Hardening: проверка блокировки Path Traversal и ZIP-бомб
    {
        auto traversal_zip = build_malicious_zip("../../etc/passwd", 32);
        docxlite::Document doc;
        TEST_CHECK(!doc.open_from_memory(traversal_zip));
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::SecurityViolation);
    }
    {
        // Создаем XML из 200 КБ повторяющихся символов 'A' (сжимается в ~300 байт, коэффициент > 500:1)
        auto bomb_zip = build_malicious_zip(nullptr, 200 * 1024);
        docxlite::Document doc;
        doc.set_security_limits({
            .max_single_part_bytes = 64 * 1024 * 1024,
            .max_total_xml_bytes = 256 * 1024 * 1024,
            .max_compression_ratio = 50.0, // Жесткий порог коэффициента сжатия 50:1
            .max_archive_entries = 100
        });
        TEST_CHECK(!doc.open_from_memory(bomb_zip));
        TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::DecompressionLimitExceeded);
    }

    if (g_failures == 0) {
        const char* ok = "[PASS] test_advanced_features passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}