#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>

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
    return 0;
}

#ifndef DOCXLITE_LIBFUZZER_BUILD
int main() {
    const std::uint8_t sample[] = {4, 4, 0, 0, 1, 2, 2, 2, 1, 1, 2, 2, 3, 1, 0, 0, 0, 4, 0, 0, 0, 0};
    return LLVMFuzzerTestOneInput(sample, sizeof(sample));
}
#endif