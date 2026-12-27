// Фаззер табличных мутаций с инвариантами (CORRECTIONS.md, блок D):
//  - после произвольной последовательности merge/insert/remove не остаётся осиротевших
//    <w:vMerge/> (инварианты A3/B2: у каждого Continue есть начало выше);
//  - документ сериализуется (save_to_memory) и переоткрывается с сохранением числа строк.
// main() принимает путь к корпусному файлу в argv[1].
#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_violations = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "[fuzz-table] invariant violated: %s\n", what);
        ++g_violations;
    }
}

// Осиротевшее продолжение вертикального слияния: <w:vMerge/> (Continue), над которым в той же
// стартовой логической колонке ячейка не входит в вертикальное слияние
void check_no_orphan_vmerge(docxlite::Table& tbl) {
    const std::size_t rows = tbl.row_count();
    const std::size_t cols = tbl.column_count();
    for (std::size_t r = 1; r < rows; ++r) {
        for (std::size_t c = 0; c < cols; ++c) {
            const docxlite::TableCell cur = tbl.cell(r, c);
            if (!cur || cur.vertical_merge() != docxlite::VerticalMergeType::Continue) continue;
            std::size_t start = c;
            while (start > 0 && tbl.cell(r, start - 1).raw_handle() == cur.raw_handle()) --start;
            const docxlite::TableCell above = tbl.cell(r - 1, start);
            check(above && above.vertical_merge() != docxlite::VerticalMergeType::None,
                  "vMerge Continue without a start above");
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 6) return 0;

    const std::size_t rows = (data[0] % 8) + 1;
    const std::size_t cols = (data[1] % 8) + 1;

    docxlite::Document doc;
    doc.create_empty();
    auto tbl = doc.add_table(rows, cols);

    for (std::size_t i = 2; i + 4 < size; i += 5) {
        const std::uint8_t op = data[i] % 5;
        const std::size_t r1 = data[i + 1] % 10;
        const std::size_t c1 = data[i + 2] % 10;
        const std::size_t r2 = data[i + 3] % 10;
        const std::size_t c2 = data[i + 4] % 10;

        switch (op) {
            case 0:
                (void)tbl.merge_cells_horizontal(r1, c1, (c2 % 5) + 1);
                break;
            case 1:
                (void)tbl.merge_cells_vertical(c1, r1, (r2 % 5) + 1);
                break;
            case 2:
                (void)tbl.merge_range(r1, c1, r2, c2);
                break;
            case 3:
                (void)tbl.insert_row(r1);
                break;
            case 4:
                (void)tbl.remove_row(r1);
                break;
        }
        if (auto c = tbl.cell(r1, c1)) {
            c.set_text("Fuzz");
        }
    }

    // Инварианты слияний после произвольных мутаций
    check_no_orphan_vmerge(tbl);

    // Сериализация после мутаций + roundtrip с сохранением геометрии
    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "save_to_memory after mutations");
    if (!out.empty()) {
        docxlite::Document reopened;
        check(reopened.open_from_memory(out), "reopen after mutations");
        check(reopened.tables().size() == 1, "table preserved");
        if (reopened.tables().size() == 1) {
            check(reopened.tables()[0].row_count() == tbl.row_count(), "row_count survived roundtrip");
            check_no_orphan_vmerge(reopened.tables()[0]);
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
            std::fprintf(stderr, "failed to open input file: %s\n", argv[1]);
            return 2;
        }
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        (void)LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        return g_violations == 0 ? 0 : 1;
    }
    const std::uint8_t sample[] = {4, 4, 0, 0, 1, 2, 2, 2, 1, 1, 2, 2, 3, 1, 0, 0, 0, 4, 0, 0, 0, 0};
    (void)LLVMFuzzerTestOneInput(sample, sizeof(sample));
    return g_violations == 0 ? 0 : 1;
}
#endif
