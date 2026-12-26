// Фаззер шаблонизатора с сериализацией (CORRECTIONS.md, блок D): после render_template
// документ обязан сохраняться и переоткрываться (roundtrip-инвариант правок 1-го раунда
// по табличному Mail Merge и текущего раунда по нормализации текста).
// main() принимает путь к корпусному файлу в argv[1].
#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

int g_violations = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "[fuzz-template] инвариант нарушен: %s\n", what);
        ++g_violations;
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;

    std::string input(reinterpret_cast<const char*>(data), size);

    docxlite::Document doc;
    doc.create_empty();

    auto p = doc.add_paragraph();
    const std::size_t third = input.size() / 3;
    p.add_run(std::string_view(input).substr(0, third), {.bold = true});
    p.add_run(std::string_view(input).substr(third, third), {.italic = true});
    p.add_run(std::string_view(input).substr(third * 2));

    auto tbl = doc.add_table(2, 2);
    tbl.cell(0, 0).set_text("{{#items}}" + input);
    tbl.cell(0, 1).set_text("{{key}}{{/items}}");

    std::unordered_map<std::string, std::string> globals = {
        {"{{key}}", "val\nline2"},
        {"{{{{nested}}}}", "{{key}}"}
    };
    if (third > 0 && third <= 32) {
        globals[input.substr(0, third)] = input.substr(third);
    }

    std::vector<docxlite::TemplateRowData> rows = {
        {{"key", "row1\nbreak"}},
        {{"key", "{{recursive}}"}}
    };

    (void)doc.render_template(globals, {{"items", rows}});

    // Сериализация после мутаций + roundtrip
    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "save_to_memory после render_template");
    if (!out.empty()) {
        docxlite::Document reopened;
        check(reopened.open_from_memory(out), "reopen после render_template");
        check(reopened.paragraphs().size() == doc.paragraphs().size(), "абзацы пережили roundtrip");
        check(reopened.tables().size() == 1, "таблица пережила roundtrip");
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
    const char* samples[] = {
        "{{{{nested}}}} {{#items}} {{key}} {{/items}}",
        "surrogate\xED\xA0\x80\xE2\x82 {{key}} {{#items}}",
        "ctrl\x01\x1F {{#items}} {{key}} {{/items}}",
    };
    for (const char* s : samples) {
        (void)LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(s), std::strlen(s));
    }
    return g_violations == 0 ? 0 : 1;
}
#endif
