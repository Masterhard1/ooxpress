#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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
    return 0;
}

#ifndef DOCXLITE_LIBFUZZER_BUILD
int main() {
    const char sample[] = "{{{{nested}}}} {{#items}} {{key}} {{/items}}";
    return LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(sample), sizeof(sample) - 1);
}
#endif