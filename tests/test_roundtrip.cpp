#include <docxlite/docxlite.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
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

} // namespace

int main() {
    const std::filesystem::path path1 = std::filesystem::temp_directory_path() / "docxlite_rt_step1.docx";
    const std::filesystem::path path2 = std::filesystem::temp_directory_path() / "docxlite_rt_step2.docx";

    {
        docxlite::Document doc;
        doc.create_empty();

        doc.set_properties({
            .title = "Round-Trip Specification",
            .subject = "ISO/IEC 29500 Compliance",
            .author = "DocxLite Architect",
            .keywords = "C++20, OpenXML, DOCX",
            .description = "Automated round-trip verification package",
            .last_modified_by = "CTest Runner",
            .revision = 7,
            .category = "Engineering",
            .company = "DocxLite Labs"
        });

        // По умолчанию update_fields_on_open == false, но add_table_of_contents() обязан
        // включать <w:updateFields w:val="true"/> в settings.xml (контракт document.hpp/README)
        TEST_CHECK(!doc.update_fields_on_open());
        doc.add_table_of_contents("Содержание документа", 3);
        TEST_CHECK(doc.update_fields_on_open());
        doc.set_update_fields_on_open(true);
        TEST_CHECK(doc.update_fields_on_open());

        auto h1 = doc.add_paragraph("1. Введение");
        h1.set_heading_level(1);
        doc.add_bookmark(h1, "intro_anchor");

        doc.add_internal_hyperlink("Ссылка на введение", "intro_anchor");
        doc.add_hyperlink("Внешний портал", "https://example.com/spec");

        auto p_img = doc.add_paragraph();
        TEST_CHECK(doc.add_image_from_memory(p_img, kMinimalPng, sizeof(kMinimalPng), "png", 64.0, 64.0));

        docxlite::ChartData chart;
        chart.title = "Нагрузка узлов";
        chart.type = docxlite::ChartType::Line;
        chart.categories = {"Янв", "Фев", "Мар"};
        chart.series.push_back({.name = "Сервер А", .values = {42.5, 58.0, 71.2}});
        doc.add_chart(chart);

        TEST_CHECK(doc.save(path1));
    }

    // Этап 2: Открываем сохраненный архив, проверяем все сущности, модифицируем и пересохраняем (Zero-RAM Media Streaming)
    {
        docxlite::Document doc;
        TEST_CHECK(doc.open(path1));
        TEST_CHECK(doc.update_fields_on_open());

        const auto& props = doc.properties();
        TEST_CHECK(props.title == "Round-Trip Specification");
        TEST_CHECK(props.subject == "ISO/IEC 29500 Compliance");
        TEST_CHECK(props.author == "DocxLite Architect");
        TEST_CHECK(props.keywords == "C++20, OpenXML, DOCX");
        TEST_CHECK(props.revision == 7);
        TEST_CHECK(props.company == "DocxLite Labs");

        auto bms = doc.bookmarks();
        TEST_CHECK(bms.size() == 1);
        TEST_CHECK(bms[0].name == "intro_anchor");

        auto hls = doc.hyperlinks();
        TEST_CHECK(hls.size() == 2);
        TEST_CHECK(hls[0].anchor == "intro_anchor");
        TEST_CHECK(hls[1].url == "https://example.com/spec");

        auto charts = doc.charts();
        TEST_CHECK(charts.size() == 1);
        auto cd = doc.extract_chart_data(charts[0].relationship_id);
        TEST_CHECK(cd.title == "Нагрузка узлов");
        TEST_CHECK(cd.type == docxlite::ChartType::Line);
        TEST_CHECK(cd.series.size() == 1);
        TEST_CHECK(cd.series[0].values.size() == 3);

        doc.add_paragraph("Дополнительная запись после первого цикла Round-Trip.");
        TEST_CHECK(doc.save(path2));
    }

    // Этап 3: Проверяем, что лениво перенесенное изображение и диаграмма остались целыми во втором архиве
    {
        docxlite::Document doc2;
        TEST_CHECK(doc2.open(path2));

        bool found_image = false;
        for (const auto& p : doc2.paragraphs()) {
            for (const auto& img : p.images()) {
                auto bytes = doc2.extract_image_data(img.relationship_id);
                TEST_CHECK(bytes.size() == sizeof(kMinimalPng));
                TEST_CHECK(std::memcmp(bytes.data(), kMinimalPng, sizeof(kMinimalPng)) == 0);
                found_image = true;
            }
        }
        TEST_CHECK(found_image);
    }

    std::error_code ec;
    std::filesystem::remove(path1, ec);
    std::filesystem::remove(path2, ec);

    if (g_failures == 0) {
        const char* ok = "[PASS] test_roundtrip passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}