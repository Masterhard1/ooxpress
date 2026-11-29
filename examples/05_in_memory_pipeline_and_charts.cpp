#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

namespace {

// Генерирует валидный 16x16 PNG-индикатор с заливкой #1F4E79 и честными контрольными суммами CRC32/Adler32
std::vector<std::uint8_t> make_solid_png_16x16(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    auto append_be32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    };

    auto crc32 = [](const std::uint8_t* data, std::size_t len) -> std::uint32_t {
        std::uint32_t crc = 0xFFFFFFFFU;
        for (std::size_t i = 0; i < len; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
            }
        }
        return ~crc;
    };

    auto adler32 = [](const std::uint8_t* data, std::size_t len) -> std::uint32_t {
        std::uint32_t s1 = 1;
        std::uint32_t s2 = 0;
        for (std::size_t i = 0; i < len; ++i) {
            s1 = (s1 + data[i]) % 65521U;
            s2 = (s2 + s1) % 65521U;
        }
        return (s2 << 16) | s1;
    };

    auto append_chunk = [&](std::vector<std::uint8_t>& out, const char type[4], const std::vector<std::uint8_t>& payload) {
        append_be32(out, static_cast<std::uint32_t>(payload.size()));
        const std::size_t type_offset = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        const std::uint32_t c = crc32(out.data() + type_offset, 4 + payload.size());
        append_be32(out, c);
    };

    constexpr std::uint32_t kSize = 16;
    std::vector<std::uint8_t> raw_scanlines;
    raw_scanlines.reserve(kSize * (1 + kSize * 3));
    for (std::uint32_t y = 0; y < kSize; ++y) {
        raw_scanlines.push_back(0); // Filter type: None
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const bool border = (x == 0 || y == 0 || x == kSize - 1 || y == kSize - 1);
            raw_scanlines.push_back(border ? static_cast<std::uint8_t>(r / 2) : r);
            raw_scanlines.push_back(border ? static_cast<std::uint8_t>(g / 2) : g);
            raw_scanlines.push_back(border ? static_cast<std::uint8_t>(b / 2) : b);
        }
    }

    // Zlib-контейнер с одним несжатым DEFLATE-блоком (stored)
    std::vector<std::uint8_t> zlib_data;
    zlib_data.push_back(0x78);
    zlib_data.push_back(0x01);
    zlib_data.push_back(0x01); // BFINAL=1, BTYPE=00 (stored)
    const auto raw_len = static_cast<std::uint16_t>(raw_scanlines.size());
    const auto raw_nlen = static_cast<std::uint16_t>(~raw_len);
    zlib_data.push_back(static_cast<std::uint8_t>(raw_len & 0xFF));
    zlib_data.push_back(static_cast<std::uint8_t>((raw_len >> 8) & 0xFF));
    zlib_data.push_back(static_cast<std::uint8_t>(raw_nlen & 0xFF));
    zlib_data.push_back(static_cast<std::uint8_t>((raw_nlen >> 8) & 0xFF));
    zlib_data.insert(zlib_data.end(), raw_scanlines.begin(), raw_scanlines.end());
    append_be32(zlib_data, adler32(raw_scanlines.data(), raw_scanlines.size()));

    std::vector<std::uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::uint8_t> ihdr;
    append_be32(ihdr, kSize);
    append_be32(ihdr, kSize);
    ihdr.push_back(8); // 8-bit
    ihdr.push_back(2); // RGB
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    append_chunk(png, "IHDR", ihdr);
    append_chunk(png, "IDAT", zlib_data);
    append_chunk(png, "IEND", {});
    return png;
}

} // namespace

int main() {
    const std::vector<std::uint8_t> status_icon_png = make_solid_png_16x16(0x1F, 0x4E, 0x79);
    std::vector<std::byte> in_memory_docx;

    // 1. Генерация отчета целиком в оперативной памяти (типичный сценарий HTTP-микросервиса)
    {
        docxlite::Document doc;
        doc.create_empty();
        doc.set_properties({
            .title = "In-Memory Telemetry Digest",
            .author = "DocxLite Microservice",
            .company = "DocxLite Engineering"
        });

        auto hdr = doc.header(docxlite::HeaderFooterType::Default);
        auto hdr_p = hdr.add_paragraph("Telemetry Service  ");
        doc.add_image_from_memory(hdr_p, status_icon_png.data(), status_icon_png.size(), "png", 14.0, 14.0);

        auto h1 = doc.add_paragraph("Отчет телеметрии (Zero-Disk RAM Pipeline)");
        h1.set_heading_level(1);

        auto p_logo = doc.add_paragraph("Встроенный индикатор статуса из буфера памяти: ");
        doc.add_image_from_memory(p_logo, status_icon_png.data(), status_icon_png.size(), "png", 16.0, 16.0);

        // Круговая диаграмма (ECMA-376 CT_PieChart)
        docxlite::ChartData pie;
        pie.title = "Распределение времени обработки запроса (%)";
        pie.type = docxlite::ChartType::Pie;
        pie.categories = {"Сериализация XML", "ZIP DEFLATE", "Сетевой I/O"};
        pie.series.push_back({.name = "Доля", .values = {42.0, 38.0, 20.0}});
        doc.add_chart(pie, docxlite::Alignment::Center);

        // Линейный график
        docxlite::ChartData line;
        line.title = "Средняя задержка генерации (мс)";
        line.type = docxlite::ChartType::Line;
        line.categories = {"Пн", "Вт", "Ср", "Чт", "Пт"};
        line.series.push_back({.name = "p50", .values = {3.2, 3.0, 2.9, 3.1, 2.8}});
        line.series.push_back({.name = "p99", .values = {11.4, 10.8, 10.2, 11.0, 9.7}});
        doc.add_chart(line, docxlite::Alignment::Center);

        if (!doc.save_to_memory(in_memory_docx)) {
            std::string err = std::format("Ошибка save_to_memory: {}\n", doc.last_error());
            std::fwrite(err.data(), 1, err.size(), stderr);
            return 1;
        }
    }

    // 2. Открытие из RAM с жесткими SecurityLimits, интроспекция и финальная выгрузка в файл
    {
        docxlite::Document reader;
        reader.set_security_limits({
            .max_single_part_bytes = 8ULL * 1024ULL * 1024ULL,
            .max_total_xml_bytes = 32ULL * 1024ULL * 1024ULL,
            .max_compression_ratio = 150.0,
            .max_archive_entries = 512
        });

        if (!reader.open_from_memory(std::move(in_memory_docx))) {
            std::string err = std::format("Ошибка open_from_memory: {}\n", reader.last_error());
            std::fwrite(err.data(), 1, err.size(), stderr);
            return 1;
        }

        const auto charts = reader.charts();
        std::size_t extracted_img_bytes = 0;
        for (const auto& p : reader.paragraphs()) {
            for (const auto& img : p.images()) {
                extracted_img_bytes = reader.extract_image_data(img.relationship_id).size();
            }
        }

        if (!reader.save("05_in_memory_pipeline_and_charts.docx")) {
            std::string err = std::format("Ошибка save: {}\n", reader.last_error());
            std::fwrite(err.data(), 1, err.size(), stderr);
            return 1;
        }

        std::string summary = std::format(
            "Файл 05_in_memory_pipeline_and_charts.docx создан (графиков: {}, байт PNG: {}).\n",
            charts.size(), extracted_img_bytes
        );
        std::fwrite(summary.data(), 1, summary.size(), stdout);
    }

    return 0;
}