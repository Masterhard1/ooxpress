// benchmark_docxlite.cpp — бенчмарки горячих путей библиотеки через публичный API.
// Не входит в ctest: инструмент для замеров производительности. Запуск:
//   benchmark_docxlite [reps]        (reps — прогонов на сценарий, по умолчанию 3;
//                                     выводится лучший результат)
//
// Сценарии подобраны под ключевые гарантии сложности:
//   - серийные insert_row / remove_row / add_row — амортизированное O(1) на операцию
//     (кэш списка строк в Document::Impl);
//   - заполнение ячеек cell(r, c) — линейно по числу ячеек (индекс ячеек строки с
//     префиксными суммами w:gridSpan, двоичный поиск);
//   - мелкие таблицы не платят за кэш: пока индекс строки < 8, разрешение координаты
//     идёт прямым обходом DOM.
// Замеры имеют смысл только в Release: в Debug-сборке кэш дополнительно сверяется с DOM.

#include <docxlite/docxlite.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <limits>
#include <random>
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

#define BENCH_CHECK(cond) check(static_cast<bool>(cond), #cond, __LINE__)

double min_ms(int reps, const std::function<void()>& fn) {
    double best = 1e300;
    for (int i = 0; i < reps; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        best = ms < best ? ms : best;
    }
    return best;
}

struct Result {
    std::string label;
    double ms = 0.0;
};

void report(const std::string& label, double ms) {
    std::printf("%-48s %10.2f ms\n", label.c_str(), ms);
}

// Заполнение ячеек по строкам или по столбцам (индекс ячеек и порядок обхода)
void bench_fill(int reps, std::size_t rows_n, std::size_t cols_n, bool col_major) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table t = d.add_table(rows_n, cols_n);
        BENCH_CHECK(t.is_valid());
        for (std::size_t i = 0; i < rows_n * cols_n; ++i) {
            const std::size_t r = col_major ? i % rows_n : i / cols_n;
            const std::size_t c = col_major ? i / rows_n : i % cols_n;
            t.cell(r, c).set_text("x");
        }
        BENCH_CHECK(t.row_count() == rows_n);
    });
    report(std::format("fill {}x{} ({})", rows_n, cols_n, col_major ? "col-major" : "row-major"), ms);
}

// Полное удаление таблицы по одной строке (с начала или с конца)
void bench_remove(int reps, std::size_t rows_n, bool from_back) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table t = d.add_table(rows_n, 2);
        BENCH_CHECK(t.is_valid());
        for (std::size_t i = 0; i < rows_n; ++i) {
            BENCH_CHECK(t.remove_row(from_back ? t.row_count() - 1 : 0));
        }
        // Единственная строка заменяется пустой: row_count() никогда не равен нулю
        BENCH_CHECK(t.row_count() == 1);
    });
    report(std::format("remove_row({}) x{}", from_back ? "last" : "0", rows_n), ms);
}

// Вставка строк одной точкой (в конец / в начало / в середину)
void bench_insert(int reps, std::size_t rows_n, int mode) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table t = d.add_table(1, 4);
        BENCH_CHECK(t.is_valid());
        const std::size_t kMax = std::numeric_limits<std::size_t>::max();
        for (std::size_t i = 0; i < rows_n; ++i) {
            docxlite::TableRow row = (mode == 0) ? t.add_row()
                                   : (mode == 1) ? t.insert_row(kMax)
                                                 : t.insert_row(t.row_count() / 2);
            BENCH_CHECK(row.is_valid());
        }
        BENCH_CHECK(t.row_count() == rows_n + 1);
    });
    const char* how = (mode == 0) ? "add_row()" : (mode == 1) ? "insert_row(0)" : "insert_row(mid)";
    report(std::format("{} x{}", how, rows_n), ms);
}

// Случайная смесь вставок и удалений по индексу против эталонной модели
void bench_storm(int reps, int steps) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table t = d.add_table(1, 2);
        t.cell(0, 0).set_text("s0");
        std::vector<std::string> model{"s0"};
        std::mt19937 rng(20261226u);
        std::size_t next_id = 0;
        const std::size_t kMax = std::numeric_limits<std::size_t>::max();
        for (int step = 0; step < steps; ++step) {
            if (model.size() < 2 || rng() % 3 != 0) {
                const std::size_t at = rng() % (model.size() + 1);
                const docxlite::TableRow row =
                    (at == model.size()) ? t.insert_row(kMax) : t.insert_row(at);
                BENCH_CHECK(row.is_valid());
                t.cell(at, 0).set_text(std::format("m{}", next_id));
                model.insert(model.begin() + static_cast<std::ptrdiff_t>(at),
                             std::format("m{}", next_id));
                ++next_id;
            } else {
                const std::size_t at = rng() % model.size();
                BENCH_CHECK(t.remove_row(at));
                model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
            }
        }
        BENCH_CHECK(t.row_count() == model.size());
    });
    report(std::format("mixed insert/remove storm, {} ops", steps), ms);
}

// Случайный доступ cell(r, c) по готовому индексу
void bench_cell_random(int reps, std::size_t rows_n, std::size_t cols_n, int lookups) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table t = d.add_table(rows_n, cols_n);
        BENCH_CHECK(t.is_valid());
        for (std::size_t r = 0; r < rows_n; ++r) t.cell(r, 0).set_text("x");
        std::mt19937 rng(20261226u);
        std::size_t hits = 0;
        for (int i = 0; i < lookups; ++i) {
            const std::size_t r = rng() % rows_n;
            const std::size_t c = rng() % cols_n;
            if (t.cell(r, c)) ++hits;
        }
        BENCH_CHECK(hits == static_cast<std::size_t>(lookups));
    });
    report(std::format("cell() x{} random on {}x{}", lookups, rows_n, cols_n), ms);
}

// Вложенные таблицы: внешняя таблица и таблицы в ячейках чередуются (два слота кэша)
void bench_nested(int reps) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        docxlite::Table outer = d.add_table(300, 5);
        BENCH_CHECK(outer.is_valid());
        std::size_t filled = 0;
        std::vector<docxlite::Table> inners;
        inners.reserve(300 * 5);
        for (std::size_t r = 0; r < 300; ++r) {
            for (std::size_t c = 0; c < 5; ++c) {
                docxlite::TableCell oc = outer.cell(r, c);
                BENCH_CHECK(oc.is_valid());
                docxlite::Table inner = oc.add_table(2, 2);
                BENCH_CHECK(inner.is_valid());
                inners.push_back(inner);
                for (std::size_t ir = 0; ir < 2; ++ir) {
                    for (std::size_t ic = 0; ic < 2; ++ic) {
                        inner.cell(ir, ic).set_text("n");
                        ++filled;
                    }
                }
            }
        }
        for (const docxlite::Table& inner : inners) {
            BENCH_CHECK(inner.cell(1, 1).text() == "n\n");
        }
        BENCH_CHECK(filled == 300 * 5 * 4);
    });
    report("nested: fill outer 300x5 + inner 2x2 each", ms);
}

// Конвейер документа: абзацы + массовое удаление + таблица + сохранение в память
void bench_document_pipeline(int reps, std::vector<std::byte>& out_archive) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        d.create_empty();
        std::vector<docxlite::Paragraph> created;
        created.reserve(1000);
        for (int i = 0; i < 1000; ++i) {
            created.push_back(d.add_paragraph(
                std::format("Абзац нагрузки №{} с форматированием", i),
                {.bold = (i % 5 == 0), .font_size_pt = 10.5, .color_hex = "1F4E79"}));
        }
        for (std::size_t i = 0; i < created.size(); i += 2) {
            BENCH_CHECK(d.remove_paragraph(created[i]));
        }
        BENCH_CHECK(d.paragraphs().size() == 500);
        docxlite::Table tbl = d.add_table(300, 8);
        for (std::size_t r = 0; r < 300; ++r) {
            for (std::size_t c = 0; c < 8; ++c) {
                tbl.cell(r, c).set_text(std::format("R{}C{}", r, c));
            }
        }
        BENCH_CHECK(d.save_to_memory(out_archive));
        BENCH_CHECK(!out_archive.empty());
    });
    report("document: 500 paras + fill 300x8 + save", ms);
}

// Повторное открытие сохранённого архива
void bench_open(int reps, const std::vector<std::byte>& archive) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        BENCH_CHECK(d.open_from_memory(std::span<const std::byte>(archive)));
        BENCH_CHECK(d.paragraphs().size() == 500);
        BENCH_CHECK(d.tables().size() == 1);
        BENCH_CHECK(d.tables()[0].row_count() == 300);
        BENCH_CHECK(d.tables()[0].cell(299, 7).text() == "R299C7\n");
    });
    report("document: reopen saved archive", ms);
}

// Табличный Mail Merge: клонирование блока на 400 строк данных + сохранение
void bench_mail_merge(int reps) {
    const double ms = min_ms(reps, [&] {
        docxlite::Document d;
        d.create_empty();
        for (int i = 0; i < 200; ++i) {
            d.add_paragraph(std::format("Статический абзац без плейсхолдеров №{}", i));
        }
        d.add_paragraph("Клиент: {{client}}, договор №{{doc_id}}");
        docxlite::Table tbl = d.add_table(2, 4);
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
            {"{{client}}", "Бенчмарк"},
            {"{{doc_id}}", "PERF-2026-01"}
        };
        const std::size_t ops = d.render_template(globals, {{"rows", rows}});
        BENCH_CHECK(ops >= 402);
        BENCH_CHECK(d.tables()[0].row_count() == 401);
        std::vector<std::byte> out;
        BENCH_CHECK(d.save_to_memory(out));
        BENCH_CHECK(!out.empty());
    });
    report("mail merge: 400-row table block + save", ms);
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int reps = 3;
    if (argc > 1) {
        reps = std::atoi(argv[1]);
        if (reps < 1) reps = 1;
    }

    std::printf("DocxLite benchmarks (public API), best of %d\n", reps);
#ifndef NDEBUG
    std::printf("[WARN] Debug build: timings are not representative; use -DCMAKE_BUILD_TYPE=Release\n");
#endif
    std::printf("----------------------------------------------------------------\n");

    for (const std::size_t rows_n : {std::size_t{500}, std::size_t{1000}, std::size_t{2000}, std::size_t{4000}}) {
        bench_fill(reps, rows_n, 40, /*col_major=*/false);
    }
    for (const std::size_t rows_n : {std::size_t{500}, std::size_t{1000}, std::size_t{2000}, std::size_t{4000}}) {
        bench_fill(reps, rows_n, 40, /*col_major=*/true);
    }
    for (const std::size_t rows_n : {std::size_t{1000}, std::size_t{2000}, std::size_t{4000}, std::size_t{8000}}) {
        bench_remove(reps, rows_n, /*from_back=*/false);
    }
    for (const std::size_t rows_n : {std::size_t{1000}, std::size_t{2000}, std::size_t{4000}, std::size_t{8000}}) {
        bench_remove(reps, rows_n, /*from_back=*/true);
    }
    bench_insert(reps, 8000, 0); // add_row()
    bench_insert(reps, 8000, 1); // insert_row(SIZE_MAX) -> в конец
    bench_insert(reps, 8000, 2); // insert_row(count/2)
    bench_storm(reps, 4000);
    bench_cell_random(reps, 800, 63, 100000);
    bench_nested(reps);

    std::vector<std::byte> archive;
    bench_document_pipeline(reps, archive);
    bench_open(reps, archive);
    bench_mail_merge(reps);

    std::printf("----------------------------------------------------------------\n");
    if (g_failures == 0) {
        std::printf("[PASS] all benchmark scenarios produced expected results\n");
        return 0;
    }
    std::printf("[FAIL] %d scenario checks failed: timings above are meaningless\n", g_failures);
    return 1;
}
