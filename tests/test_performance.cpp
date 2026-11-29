#include <docxlite/docxlite.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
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

double elapsed_ms(std::chrono::steady_clock::time_point start) noexcept {
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(now - start).count();
}

} // namespace

int main() {
    using clock = std::chrono::steady_clock;

    // 1. Стресс-тест жизненного цикла DocumentAnchor: 5000 созданий и разрушений
    // (под ASan/LSan подтверждает отсутствие утечек памяти, которые раньше были в g_anchor_pool)
    const auto t_anchor = clock::now();
    {
        for (int i = 0; i < 5000; ++i) {
            docxlite::Document doc;
            auto p = doc.add_paragraph("Anchor lifecycle check");
            auto r = p.runs().front();
            TEST_CHECK(p.is_valid() && r.is_valid());
        }
    }
    const double ms_anchor = elapsed_ms(t_anchor);

    // 2. Генерация крупного документа (1000 абзацев + таблица 300x8) и массовое удаление 500 абзацев
    // (проверяет O(N) поведение ленивого GC ресурсов вместо O(N^2))
    const auto t_dom = clock::now();
    std::vector<std::byte> archive_bytes;
    {
        docxlite::Document doc;
        doc.create_empty();

        std::vector<docxlite::Paragraph> created;
        created.reserve(1000);
        for (int i = 0; i < 1000; ++i) {
            created.push_back(doc.add_paragraph(
                std::format("Абзац нагрузки №{} с форматированием", i),
                {.bold = (i % 5 == 0), .font_size_pt = 10.5, .color_hex = "1F4E79"}
            ));
        }

        // Удаляем каждый второй абзац (500 удалений подряд)
        for (std::size_t i = 0; i < created.size(); i += 2) {
            TEST_CHECK(doc.remove_paragraph(created[i]));
        }
        TEST_CHECK(doc.paragraphs().size() == 500);

        auto tbl = doc.add_table(300, 8);
        tbl.set_column_widths({60.0, 80.0, 80.0, 60.0, 60.0, 60.0, 60.0, 60.0});
        for (std::size_t r = 0; r < 300; ++r) {
            for (std::size_t c = 0; c < 8; ++c) {
                tbl.cell(r, c).set_text(std::format("R{}C{}", r, c));
            }
        }

        TEST_CHECK(doc.save_to_memory(archive_bytes));
        TEST_CHECK(!archive_bytes.empty());
    }
    const double ms_dom_save = elapsed_ms(t_dom);

    // 3. Обратная загрузка крупного архива из памяти и проверка целостности
    const auto t_open = clock::now();
    {
        docxlite::Document doc;
        TEST_CHECK(doc.open_from_memory(std::move(archive_bytes)));
        TEST_CHECK(doc.paragraphs().size() == 500);
        TEST_CHECK(doc.tables().size() == 1);
        TEST_CHECK(doc.tables()[0].row_count() == 300);
        TEST_CHECK(doc.tables()[0].column_count() == 8);
        TEST_CHECK(doc.tables()[0].cell(299, 7).text() == "R299C7\n");
    }
    const double ms_open = elapsed_ms(t_open);

    // 4. Массовый табличный Mail Merge (400 строк) + глобальные замены в 200 абзацах без совпадений
    const auto t_merge = clock::now();
    {
        docxlite::Document doc;
        doc.create_empty();

        for (int i = 0; i < 200; ++i) {
            doc.add_paragraph(std::format("Статический абзац без плейсхолдеров №{}", i));
        }
        doc.add_paragraph("Клиент: {{client}}, договор №{{doc_id}}");

        auto tbl = doc.add_table(2, 4);
        tbl.cell(0, 0).set_text("ID", {.bold = true});
        tbl.cell(0, 1).set_text("Наименование", {.bold = true});
        tbl.cell(0, 2).set_text("Кол-во", {.bold = true});
        tbl.cell(0, 3).set_text("Сумма", {.bold = true});

        tbl.cell(1, 0).set_text("{{#rows}}{{id}}");
        tbl.cell(1, 1).set_text("{{name}}");
        tbl.cell(1, 2).set_text("{{qty}}");
        tbl.cell(1, 3).set_text("{{sum}}{{/rows}}");

        std::vector<docxlite::TemplateRowData> rows;
        rows.reserve(400);
        for (int i = 1; i <= 400; ++i) {
            rows.push_back({
                {"id", std::to_string(i)},
                {"name", std::format("Позиция спецификации #{}", i)},
                {"qty", std::to_string((i % 10) + 1)},
                {"sum", std::format("{}.00", i * 100)}
            });
        }

        std::unordered_map<std::string, std::string> globals = {
            {"{{client}}", "ООО «Бенчмарк»"},
            {"{{doc_id}}", "PERF-2026-01"}
        };

        const std::size_t ops = doc.render_template(globals, {{"rows", rows}});
        TEST_CHECK(ops >= 402);
        TEST_CHECK(doc.tables()[0].row_count() == 401);

        std::vector<std::byte> merged_buf;
        TEST_CHECK(doc.save_to_memory(merged_buf));
        TEST_CHECK(!merged_buf.empty());
    }
    const double ms_merge = elapsed_ms(t_merge);

    if (g_failures == 0) {
        std::string report = std::format(
            "[PASS] test_performance: 5k anchors={:.1f}ms | 1k paras+300x8 tbl+save={:.1f}ms | open={:.1f}ms | 400-row merge={:.1f}ms\n",
            ms_anchor, ms_dom_save, ms_open, ms_merge
        );
        std::fwrite(report.data(), 1, report.size(), stdout);
        return 0;
    }
    return 1;
}