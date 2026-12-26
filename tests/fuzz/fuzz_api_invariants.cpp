// Фаззер инвариантов публичного API (CORRECTIONS.md, пункты 2-6):
//   - режим 0 (P1-A): граничные и враждебные размеры add_table во всех 4 перегрузках;
//   - режим 1 (P1-B): произвольные вызовы API на перемещённом (moved-from) Document;
//   - режим 2 (P2-C): враждебные ID (INT_MAX, SIZE_MAX, UINT32_MAX, отрицательные) при загрузке + генерация новых ID;
//   - режим 3 (P2-D): невалидный UTF-8, суррогаты, усечённые последовательности, C0 и NUL во всех текстовых/атрибутных входах;
//   - режим 4 (P2-E): add_image(path, ...) на несуществующих, пустых и валидных файлах.
//
// Работает в трёх режимах:
//   - с -DDOCXLITE_LIBFUZZER_BUILD=1 (Clang libFuzzer);
//   - с путём к файлу корпуса в argv[1] (или несколькими файлами argv[1..N]);
//   - без аргументов — встроенный детерминированный smoke-набор (64 итерации по всем 5 режимам) в ctest.
#include <docxlite/docxlite.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

int g_violations = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "[fuzz-api-invariants] инвариант нарушен: %s\n", what);
        ++g_violations;
    }
}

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

// Независимая строгая проверка UTF-8 (RFC 3629) + XML 1.0 Char
bool is_strict_valid_utf8(std::string_view s) noexcept {
    auto is_cont = [](unsigned char b) noexcept { return b >= 0x80 && b <= 0xBF; };
    for (std::size_t i = 0; i < s.size(); ) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 <= 0x7F) {
            if (!(b0 == 0x09 || b0 == 0x0A || b0 == 0x0D || b0 >= 0x20)) return false;
            ++i;
        } else if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (i + 1 >= s.size() || !is_cont(static_cast<unsigned char>(s[i + 1]))) return false;
            i += 2;
        } else if (b0 == 0xE0) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0xA0 || b1 > 0xBF || !is_cont(b2)) return false;
            i += 3;
        } else if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (!is_cont(b1) || !is_cont(b2)) return false;
            if (b0 == 0xEF && b1 == 0xBF && (b2 == 0xBE || b2 == 0xBF)) return false;
            i += 3;
        } else if (b0 == 0xED) {
            if (i + 2 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0x80 || b1 > 0x9F || !is_cont(b2)) return false;
            i += 3;
        } else if (b0 == 0xF0) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x90 || b1 > 0xBF || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else if (b0 >= 0xF1 && b0 <= 0xF3) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (!is_cont(b1) || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else if (b0 == 0xF4) {
            if (i + 3 >= s.size()) return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x80 || b1 > 0x8F || !is_cont(b2) || !is_cont(b3)) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::uint16_t read_u16(const std::uint8_t* data, std::size_t size, std::size_t off) noexcept {
    if (off + 2 > size) return 0;
    return static_cast<std::uint16_t>(data[off] | (static_cast<std::uint16_t>(data[off + 1]) << 8));
}

std::uint64_t read_u64(const std::uint8_t* data, std::size_t size, std::size_t off) noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < 8 && off + i < size; ++i) {
        v |= static_cast<std::uint64_t>(data[off + i]) << (i * 8);
    }
    return v;
}

// Минимальный сборщик несжатого ZIP (метод 0 = STORE) без внешних зависимостей
// для фаззинга open_from_memory на произвольных XML-мутациях (ID, битый UTF-8)
std::vector<std::uint8_t> build_stored_zip(const std::vector<std::pair<std::string, std::string>>& files) {
    auto push_u16 = [](std::vector<std::uint8_t>& dst, std::uint16_t v) {
        dst.push_back(static_cast<std::uint8_t>(v & 0xFF));
        dst.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    };
    auto push_u32 = [](std::vector<std::uint8_t>& dst, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) dst.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    };
    auto crc32 = [](const std::uint8_t* p, std::size_t n) -> std::uint32_t {
        std::uint32_t crc = 0xFFFFFFFFU;
        for (std::size_t i = 0; i < n; ++i) {
            crc ^= p[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
            }
        }
        return crc ^ 0xFFFFFFFFU;
    };

    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> cd;
    for (const auto& [name, body] : files) {
        const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        const std::uint32_t sz = static_cast<std::uint32_t>(body.size());
        const std::uint32_t crc = crc32(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());

        // Local file header
        push_u32(out, 0x04034B50U);
        push_u16(out, 20);
        push_u16(out, 0);
        push_u16(out, 0); // STORE
        push_u16(out, 0);
        push_u16(out, 0);
        push_u32(out, crc);
        push_u32(out, sz);
        push_u32(out, sz);
        push_u16(out, static_cast<std::uint16_t>(name.size()));
        push_u16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), body.begin(), body.end());

        // Central directory entry
        push_u32(cd, 0x02014B50U);
        push_u16(cd, 20);
        push_u16(cd, 20);
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u32(cd, crc);
        push_u32(cd, sz);
        push_u32(cd, sz);
        push_u16(cd, static_cast<std::uint16_t>(name.size()));
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u16(cd, 0);
        push_u32(cd, 0);
        push_u32(cd, offset);
        cd.insert(cd.end(), name.begin(), name.end());
    }
    const std::uint32_t cd_offset = static_cast<std::uint32_t>(out.size());
    const std::uint32_t cd_size = static_cast<std::uint32_t>(cd.size());
    out.insert(out.end(), cd.begin(), cd.end());

    // End of central directory
    push_u32(out, 0x06054B50U);
    push_u16(out, 0);
    push_u16(out, 0);
    push_u16(out, static_cast<std::uint16_t>(files.size()));
    push_u16(out, static_cast<std::uint16_t>(files.size()));
    push_u32(out, cd_size);
    push_u32(out, cd_offset);
    push_u16(out, 0);
    return out;
}

std::size_t pick_table_dim(std::uint64_t raw, std::uint8_t sel) noexcept {
    switch (sel % 10) {
        case 0: return 0;
        case 1: return 1;
        case 2: return 63;
        case 3: return 64;
        case 4: return 100000;
        case 5: return 100001;
        case 6: return 4294967295ULL;
        case 7: return std::numeric_limits<std::size_t>::max();
        case 8: return static_cast<std::size_t>(raw % 6);
        default: return static_cast<std::size_t>(raw % 80);
    }
}

void fuzz_table_bounds(const std::uint8_t* data, std::size_t size) {
    const std::uint64_t r_raw = read_u64(data, size, 1);
    const std::uint64_t c_raw = read_u64(data, size, 9);
    const std::uint8_t r_sel = size > 17 ? data[17] : 0;
    const std::uint8_t c_sel = size > 18 ? data[18] : 0;
    const std::size_t rows = pick_table_dim(r_raw, r_sel);
    const std::size_t cols = pick_table_dim(c_raw, c_sel);

    docxlite::Document doc;
    docxlite::Table tbl = doc.add_table(rows, cols);
    if (rows == 0 || cols == 0 || cols > 63 || rows > 100000 || rows > 1000000 / cols) {
        check(!tbl, "P1-A: недопустимые размеры add_table должны отклоняться");
        check(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument,
              "P1-A: код ошибки InvalidArgument при отказе add_table");
    } else {
        check(tbl.is_valid(), "P1-A: допустимые размеры add_table должны приниматься");
        check(tbl.row_count() == rows && tbl.column_count() == cols, "P1-A: геометрия таблицы");
    }

    // Проверяем вложенные перегрузки на тех же границах
    docxlite::Table host = doc.add_table(1, 1);
    docxlite::Table nested = host.cell(0, 0).add_table(rows, cols);
    docxlite::Table hdr_tbl = doc.header().add_table(rows, cols);
    docxlite::Table tb_tbl = doc.add_text_box().add_table(rows, cols);
    if (rows == 0 || cols == 0 || cols > 63 || rows > 100000 || rows > 1000000 / cols) {
        check(!nested && !hdr_tbl && !tb_tbl, "P1-A: все перегрузки add_table отклоняют запредельные размеры");
    }

    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "P1-A: save после отказа add_table");
    docxlite::Document reopened;
    check(reopened.open_from_memory(out), "P1-A: reopen после отказа add_table");
}

void fuzz_moved_from_document(const std::uint8_t* data, std::size_t size) {
    docxlite::Document a;
    a.add_paragraph("moved-source");
    docxlite::Document b(std::move(a));

    const std::uint8_t ops = size > 1 ? data[1] : 0xFF;
    const docxlite::Document& ca = a;
    check(a.last_error_code() == docxlite::ErrorCode::InvalidArgument, "P1-B: last_error_code moved-from");
    (void)a.last_error();
    (void)a.last_error_info();
    (void)a.paragraphs();
    (void)ca.paragraphs();
    (void)ca.get_text();
    (void)a.section_count();
    (void)ca.properties();
    (void)ca.security_limits();
    (void)ca.bookmarks();
    (void)ca.hyperlinks();
    (void)ca.footnotes();
    (void)ca.endnotes();
    (void)ca.comments();
    (void)ca.charts();

    std::vector<std::uint8_t> out;
    check(!a.save_to_memory(out), "P1-B: save_to_memory на moved-from возвращает false");
    check(!a.add_paragraph("never"), "P1-B: add_paragraph на moved-from невалиден");
    check(!a.add_table(2, 2), "P1-B: add_table на moved-from невалиден");

    if (ops & 0x01) { a.create_empty(); a.clear(); }
    if (ops & 0x02) { a.add_section_break(); a.add_page_break(); }
    if (ops & 0x04) { a.set_watermark("wm"); a.clear_watermark(); }
    if (ops & 0x08) { a.add_table_of_contents(); a.refresh_table_of_contents(); }
    if (ops & 0x10) { a.accept_all_revisions_and_strip_comments(); }
    if (ops & 0x20) { a = std::move(a); } // self-move-assign
    if (ops & 0x40) { check(!a.add_image("no_such_file.png", 10.0, 10.0), "P1-B: add_image на moved-from"); }

    // Приёмник b остался полностью работоспособным
    check(b.paragraphs().size() == 1, "P1-B: приёмник move сохранил содержимое");
    check(b.save_to_memory(out), "P1-B: приёмник move сохраняется");

    // Повторная инициализация перемещённого объекта
    a = std::move(b);
    check(a.paragraphs().size() == 1, "P1-B: повторная инициализация через move-assign");
    check(b.last_error_code() == docxlite::ErrorCode::InvalidArgument, "P1-B: старый приёмник стал moved-from");
}

void fuzz_hostile_ids(const std::uint8_t* data, std::size_t size) {
    static constexpr const char* kHostileIds[] = {
        "2147483647",          // INT_MAX
        "2147483645",          // INT_MAX - 2 (граница насыщения)
        "18446744073709551615",// SIZE_MAX
        "4294967295",          // UINT32_MAX
        "4294967296",          // UINT32_MAX + 1
        "-2147483648",         // INT_MIN
        "-1",
        "0",
        "1"
    };
    const std::string bm_id = kHostileIds[(size > 1 ? data[1] : 0) % (sizeof(kHostileIds) / sizeof(kHostileIds[0]))];
    const std::string dp_id = kHostileIds[(size > 2 ? data[2] : 1) % (sizeof(kHostileIds) / sizeof(kHostileIds[0]))];

    const std::string ct =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" "
        "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "</Types>";
    const std::string rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
        "Target=\"word/document.xml\"/>"
        "</Relationships>";
    const std::string body = std::format(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
        "<w:body>"
        "<w:p><w:bookmarkStart w:id=\"{}\" w:name=\"hostile\"/><w:bookmarkEnd w:id=\"{}\"/></w:p>"
        "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"1\" cy=\"1\"/>"
        "<wp:docPr id=\"{}\" name=\"hostile\"/>"
        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"/></a:graphic>"
        "</wp:inline></w:drawing></w:r></w:p>"
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:body></w:document>",
        bm_id, bm_id, dp_id);

    const std::vector<std::uint8_t> zip = build_stored_zip({
        {"[Content_Types].xml", ct},
        {"_rels/.rels", rels},
        {"word/document.xml", body},
    });

    docxlite::Document doc;
    if (!doc.open_from_memory(zip)) return;

    std::set<int> used_bm;
    for (const auto& b : doc.bookmarks()) used_bm.insert(b.id);

    const int count = 3 + static_cast<int>(size > 3 ? (data[3] % 4) : 0);
    for (int i = 0; i < count; ++i) {
        docxlite::Paragraph p = doc.add_paragraph("item");
        const int nid = doc.add_bookmark(p, std::format("nbm_{}", i));
        check(nid > 0, "P2-C: новый bookmark id положителен");
        check(used_bm.insert(nid).second, "P2-C: новый bookmark id уникален");
        check(doc.add_image_from_memory(p, kMinimalPng, sizeof(kMinimalPng), "png", 10.0, 10.0),
              "P2-C: add_image_from_memory после враждебного docPr id");
        check(doc.add_text_box().is_valid(), "P2-C: add_text_box после враждебного docPr id");
    }

    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "P2-C: save после генерации ID");
    docxlite::Document reopened;
    check(reopened.open_from_memory(out), "P2-C: reopen после генерации ID");
}

void fuzz_invalid_utf8_and_text(const std::uint8_t* data, std::size_t size) {
    // Комбинируем полезную нагрузку фаззера со специальными битыми UTF-8 последовательностями
    std::string payload;
    if (size > 1) {
        const std::size_t cap = std::min<std::size_t>(size - 1, 2048);
        payload.assign(reinterpret_cast<const char*>(data + 1), cap);
    }
    if (size > 2 && (data[2] & 1)) {
        payload += "\xED\xA0\x80\xE2\x82\xC0\xAF\xF4\x90\x80\x80\xEF\xBF\xBE\xEF\xBF\xBF Привет \xF0\x9F\x9A\x80";
    }

    docxlite::Document doc;
    (void)doc.add_paragraph(std::string_view(payload));
    auto tbl = doc.add_table(1, 1);
    tbl.cell(0, 0).set_text(std::string_view(payload));

    docxlite::Paragraph p = doc.add_paragraph("anchor");
    const int bm_id = doc.add_bookmark(p, std::string_view(payload));
    if (bm_id > 0) {
        for (const auto& bm : doc.bookmarks()) {
            check(is_strict_valid_utf8(bm.name), "P2-D: имя закладки валидный UTF-8");
        }
    }
    (void)doc.add_hyperlink(p, std::string_view(payload), std::string_view(payload), {}, std::string_view(payload));
    (void)doc.add_internal_hyperlink(p, std::string_view(payload), "anc_" + payload.substr(0, 8), {}, std::string_view(payload));

    docxlite::DocProperties props = doc.properties();
    props.title = payload;
    props.author = payload;
    doc.set_properties(props);
    check(is_strict_valid_utf8(doc.properties().title), "P2-D: properties.title валидный UTF-8");
    check(is_strict_valid_utf8(doc.properties().author), "P2-D: properties.author валидный UTF-8");

    (void)doc.add_comment(p, std::string_view(payload), std::string_view(payload), std::string_view(payload));
    (void)doc.add_footnote(p, std::string_view(payload));

    docxlite::ChartData chart;
    chart.title = payload;
    chart.categories = {payload, "ok"};
    chart.series.push_back({payload, {1.0}});
    (void)doc.add_chart(chart);

    docxlite::WatermarkOptions wm;
    wm.text = payload;
    wm.font_family = payload;
    doc.set_watermark(wm);

    doc.header().add_paragraph().add_run(std::string_view(payload));

    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "P2-D: save_to_memory после битого UTF-8");
    if (!out.empty()) {
        docxlite::Document reopened;
        check(reopened.open_from_memory(out), "P2-D: reopen после санитизации UTF-8");
        check(is_strict_valid_utf8(reopened.get_text()), "P2-D: get_text валидный UTF-8");
    }
}

void fuzz_add_image_paths(const std::uint8_t* data, std::size_t size) {
    const std::uint8_t mode = size > 1 ? data[1] : 0;
    const auto suffix = static_cast<long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / std::format("docxlite_fuzz_img_{}", suffix);
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);

    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code e;
            std::filesystem::remove_all(dir, e);
        }
    } cleanup{tmp_dir};

    std::filesystem::path target;
    bool expect_valid = false;
    if (mode % 3 == 0) {
        target = tmp_dir / "missing.png";
    } else if (mode % 3 == 1) {
        target = tmp_dir / "empty.png";
        std::ofstream f(target, std::ios::binary);
    } else {
        target = tmp_dir / "valid.png";
        std::ofstream f(target, std::ios::binary);
        f.write(reinterpret_cast<const char*>(kMinimalPng), sizeof(kMinimalPng));
        expect_valid = true;
    }

    docxlite::Document doc;
    doc.add_paragraph("base");
    const std::size_t before = doc.paragraphs().size();
    docxlite::Paragraph p = doc.add_image(target, 64.0, 64.0);
    if (expect_valid) {
        check(p.is_valid(), "P2-E: валидный файл -> валидный Paragraph");
        check(doc.paragraphs().size() == before + 1, "P2-E: валидный файл добавил ровно 1 абзац");
    } else {
        check(!p, "P2-E: отсутствующий/пустой файл -> невалидный Paragraph");
        check(doc.last_error_code() == docxlite::ErrorCode::MediaReadFailed, "P2-E: MediaReadFailed");
        check(doc.paragraphs().size() == before, "P2-E: при ошибке чтения нет лишнего пустого абзаца");
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    switch (data[0] % 5) {
        case 0: fuzz_table_bounds(data, size); break;
        case 1: fuzz_moved_from_document(data, size); break;
        case 2: fuzz_hostile_ids(data, size); break;
        case 3: fuzz_invalid_utf8_and_text(data, size); break;
        case 4: fuzz_add_image_paths(data, size); break;
    }
    return 0;
}

#ifndef DOCXLITE_LIBFUZZER_BUILD
int main(int argc, char** argv) {
    if (argc > 1) {
        for (int i = 1; i < argc; ++i) {
            std::ifstream in(argv[i], std::ios::binary);
            if (!in) {
                std::fprintf(stderr, "[fuzz-api-invariants] не удалось открыть входной файл: %s\n", argv[i]);
                return 2;
            }
            const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            (void)LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        }
        return g_violations == 0 ? 0 : 1;
    }

    // Детерминированный smoke-прогон: 5 шаблонов × все ключевые граничные комбинации
    const std::uint8_t table_cases[][19] = {
        {0, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 3,0,0,0,0,0,0,0, 6, 2}, // SIZE_MAX x 3
        {0, 1,0,0,0,0,0,0,0, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 1, 7}, // 1 x SIZE_MAX
        {0, 1,0,0,0,0,0,0,0, 64,0,0,0,0,0,0,0, 1, 3},                        // 1 x 64 (предел Word)
        {0, 1,0,0,0,0,0,0,0, 63,0,0,0,0,0,0,0, 1, 2},                        // 1 x 63 (граница OK)
        {0, 0xFF,0xFF,0xFF,0xFF,0,0,0,0, 3,0,0,0,0,0,0,0, 6, 2},             // UINT32_MAX x 3
        {0, 0xA1,0x86,0x01,0,0,0,0,0, 1,0,0,0,0,0,0,0, 5, 1},                // 100001 x 1
        {0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0, 1},                         // 0 x 1
    };
    for (const auto& tc : table_cases) {
        (void)LLVMFuzzerTestOneInput(tc, sizeof(tc));
    }

    for (std::uint8_t mask = 0; mask < 8; ++mask) {
        const std::uint8_t mv[] = {1, mask};
        (void)LLVMFuzzerTestOneInput(mv, sizeof(mv));
    }

    const std::uint8_t n_ids = 9;
    for (std::uint8_t b = 0; b < n_ids; ++b) {
        for (std::uint8_t d = 0; d < 6; ++d) {
            const std::uint8_t id_in[] = {2, b, d, 5};
            (void)LLVMFuzzerTestOneInput(id_in, sizeof(id_in));
        }
    }

    const char* utf8_samples[] = {
        "plain ascii",
        "\xED\xA0\x80\xED\xBF\xBF",
        "trunc\xE2\x82",
        "overlong\xC0\xAF\xE0\x80\xAF\xF0\x80\x80\xAF",
        "nonchar\xEF\xBF\xBE\xEF\xBF\xBF",
        "nul\0inside\x01\x1F\xED\xA0\x80",
    };
    std::size_t idx = 0;
    for (const char* s : utf8_samples) {
        std::vector<std::uint8_t> buf;
        buf.push_back(3);
        buf.push_back(static_cast<std::uint8_t>(idx++));
        buf.push_back(1);
        const std::size_t len = (idx == 6) ? 30 : std::strlen(s);
        buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(s),
                   reinterpret_cast<const std::uint8_t*>(s) + len);
        (void)LLVMFuzzerTestOneInput(buf.data(), buf.size());
    }

    for (std::uint8_t m = 0; m < 3; ++m) {
        const std::uint8_t img_in[] = {4, m};
        (void)LLVMFuzzerTestOneInput(img_in, sizeof(img_in));
    }

    if (g_violations == 0) {
        std::printf("[PASS] fuzz_api_invariants smoke passed (all 5 invariant modes).\n");
        return 0;
    }
    return 1;
}
#endif
