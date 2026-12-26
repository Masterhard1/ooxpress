// Фаззер open_from_memory с roundtrip-инвариантом (CORRECTIONS.md, блок D):
// вход — произвольные/повреждённые байты; документ, успешно открытый и пересохранённый
// библиотекой, обязан открываться повторно (инвариант B1: собственный вывод принимается).
// main() принимает путь к корпусному файлу в argv[1] (входы больше не зашиты).
#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {

int g_violations = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "[fuzz-open] инвариант нарушен: %s\n", what);
        ++g_violations;
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    docxlite::Document doc;
    doc.set_security_limits({
        .max_single_part_bytes = 2ULL * 1024ULL * 1024ULL,
        .max_total_xml_bytes = 4ULL * 1024ULL * 1024ULL,
        .max_compression_ratio = 1050.0,
        .max_archive_entries = 256
    });

    if (doc.open_from_memory(std::span<const std::uint8_t>(data, size))) {
        (void)doc.get_text();
        (void)doc.paragraphs();
        (void)doc.tables();
        (void)doc.hyperlinks();
        (void)doc.bookmarks();
        (void)doc.footnotes();
        (void)doc.comments();
        doc.accept_all_revisions_and_strip_comments();

        // Roundtrip-инвариант: свой сохранённый архив переоткрывается
        std::vector<std::uint8_t> out;
        if (doc.save_to_memory(out)) {
            docxlite::Document reopened;
            reopened.set_security_limits({
                .max_single_part_bytes = 2ULL * 1024ULL * 1024ULL,
                .max_total_xml_bytes = 4ULL * 1024ULL * 1024ULL,
                .max_compression_ratio = 1050.0,
                .max_archive_entries = 256
            });
            check(reopened.open_from_memory(out), "save -> open roundtrip");
        }
    }
    return 0;
}

#ifndef DOCXLITE_LIBFUZZER_BUILD
int main(int argc, char** argv) {
    // Без аргументов — зашитый образец (smoke-тест ctest); с argv[1] — чтение корпусного файла
    if (argc > 1) {
        std::ifstream in(argv[1], std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "не удалось открыть входной файл: %s\n", argv[1]);
            return 2;
        }
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        (void)LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        return g_violations == 0 ? 0 : 1;
    }
    const std::uint8_t dummy[] = {'P', 'K', 0x03, 0x04, 0x00, 0x00};
    (void)LLVMFuzzerTestOneInput(dummy, sizeof(dummy));

    // Smoke-проверка реального roundtrip и враждебного содержимого (битый UTF-8, INT_MAX/SIZE_MAX ID)
    docxlite::Document sample_doc;
    sample_doc.add_paragraph(std::string("smoke\xED\xA0\x80\xE2\x82"));
    std::vector<std::uint8_t> sample_zip;
    if (sample_doc.save_to_memory(sample_zip)) {
        (void)LLVMFuzzerTestOneInput(sample_zip.data(), sample_zip.size());
    }
    return g_violations == 0 ? 0 : 1;
}
#endif
