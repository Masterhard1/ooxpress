#include <docxlite/docxlite.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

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

std::atomic<int> g_failures{0};

void check(bool condition, std::string_view expr, int line) noexcept {
    if (!condition) {
        std::string msg = std::format("[FAIL] Line {}: {}\n", line, expr);
        std::fwrite(msg.data(), 1, msg.size(), stderr);
        g_failures.fetch_add(1, std::memory_order_relaxed);
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)

void worker_routine(int thread_id, int iterations) {
    for (int iter = 0; iter < iterations; ++iter) {
        std::vector<std::byte> archive;

        {
            docxlite::Document doc;
            doc.create_empty();
            doc.set_properties({
                .title = std::format("Worker {} Report {}", thread_id, iter),
                .author = std::format("Thread-{}", thread_id),
                .revision = iter + 1
            });

            auto h = doc.add_paragraph(std::format("Отчет потока {} / итерация {}", thread_id, iter));
            h.set_heading_level(1);
            doc.add_bookmark(h, std::format("bm_t{}_i{}", thread_id, iter));

            auto p = doc.add_paragraph("Статус: {{status}}, идентификатор: {{uid}}");
            p.add_footnote("Потокобезопасная сноска");
            p.add_comment("Комментарий с UTC-меткой времени", "Worker", "WK");

            doc.add_shape({
                .type = docxlite::ShapeType::Rectangle,
                .width_pt = 100.0,
                .height_pt = 40.0,
                .text = "{{uid}}"
            });

            auto p_img = doc.add_paragraph();
            TEST_CHECK(doc.add_image_from_memory(p_img, kTinyPng, sizeof(kTinyPng), "png", 16.0, 16.0));

            auto tbl = doc.add_table(2, 2);
            tbl.cell(0, 0).set_text("Key");
            tbl.cell(0, 1).set_text("Val");
            tbl.cell(1, 0).set_text("{{#items}}{{k}}");
            tbl.cell(1, 1).set_text("{{v}}{{/items}}");

            const std::string expected_uid = std::format("T{}-I{}", thread_id, iter);
            std::unordered_map<std::string, std::string> globals = {
                {"{{status}}", "OK"},
                {"{{uid}}", expected_uid}
            };
            std::vector<docxlite::TemplateRowData> rows = {
                {{"k", "A"}, {"v", expected_uid}},
                {{"k", "B"}, {"v", "42"}}
            };

            const std::size_t ops = doc.render_template(globals, {{"items", rows}});
            TEST_CHECK(ops > 0);
            TEST_CHECK(doc.save_to_memory(archive));
            TEST_CHECK(!archive.empty());
        }

        // Проверяем обратную десериализацию и целостность данных в том же потоке
        {
            docxlite::Document reloaded;
            TEST_CHECK(reloaded.open_from_memory(std::move(archive)));
            const std::string expected_uid = std::format("T{}-I{}", thread_id, iter);
            const std::string txt = reloaded.get_text();
            TEST_CHECK(txt.find(expected_uid) != std::string::npos);
            TEST_CHECK(reloaded.tables().size() == 1);
            TEST_CHECK(reloaded.tables()[0].row_count() == 3);
            TEST_CHECK(reloaded.footnotes().size() == 1);
            TEST_CHECK(reloaded.comments().size() == 1);

            bool found_img = false;
            for (const auto& para : reloaded.paragraphs()) {
                for (const auto& img : para.images()) {
                    auto bytes = reloaded.extract_image_data(img.relationship_id);
                    TEST_CHECK(bytes.size() == sizeof(kTinyPng));
                    TEST_CHECK(std::memcmp(bytes.data(), kTinyPng, sizeof(kTinyPng)) == 0);
                    found_img = true;
                }
            }
            TEST_CHECK(found_img);
        }
    }
}

} // namespace

int main() {
    constexpr int kThreads = 6;
    constexpr int kIterationsPerThread = 20;

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back(worker_routine, t, kIterationsPerThread);
    }
    for (auto& w : workers) {
        w.join();
    }

    if (g_failures.load(std::memory_order_relaxed) == 0) {
        std::string ok = std::format(
            "[PASS] test_concurrency: {} threads x {} iterations completed without races or errors.\n",
            kThreads, kIterationsPerThread
        );
        std::fwrite(ok.data(), 1, ok.size(), stdout);
        return 0;
    }
    return 1;
}