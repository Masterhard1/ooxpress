#include "docxlite/docxlite.hpp"

#include <cassert>
#include <iostream>
#include <type_traits>
#include <utility>
#include <vector>

// ============================================================================
// Проверка на этапе компиляции: ни pugixml, ни miniz не должны попадать
// в пользовательское пространство при подключении <docxlite/docxlite.hpp>
// ============================================================================
#if defined(HEADER_PUGIXML_HPP) || defined(PUGIXML_VERSION)
#  error "ABI Violation: pugixml.hpp leaked into public headers!"
#endif

#if defined(MINIZ_HEADER_INCLUDED) || defined(MZ_VERSION)
#  error "ABI Violation: miniz.h leaked into public headers!"
#endif

int main() {
    using namespace docxlite;

    // 1. Проверка стандартного layout и размера легковесных оберток
    static_assert(sizeof(detail::XmlNodeHandle) == sizeof(void*), "XmlNodeHandle must be pointer-sized");
    static_assert(sizeof(detail::DocumentAnchor) == sizeof(void*), "DocumentAnchor must be pointer-sized");
    static_assert(sizeof(TextRun) == 2 * sizeof(void*), "TextRun must hold XmlNodeHandle + DocumentAnchor");
    static_assert(sizeof(Paragraph) == 2 * sizeof(void*), "Paragraph must hold XmlNodeHandle + DocumentAnchor");
    static_assert(sizeof(Table) == 2 * sizeof(void*), "Table must hold XmlNodeHandle + DocumentAnchor");
    static_assert(sizeof(Section) == 2 * sizeof(void*), "Section must hold XmlNodeHandle + DocumentAnchor");
    static_assert(std::is_nothrow_move_constructible_v<Document>, "Document must be nothrow move-constructible");
    static_assert(std::is_nothrow_move_assignable_v<Document>, "Document must be nothrow move-assignable");
    static_assert(!std::is_copy_constructible_v<Document>, "Document must not be copy-constructible");

    // 2. Проверка работы PIMPL, Move-семантики Document и сохранения валидности оберток после std::move
    Document doc1;
    doc1.create_empty();
    Paragraph p = doc1.add_paragraph("Проверка PIMPL и чистоты ABI", {.bold = true, .font_size_pt = 14.0});
    TextRun r = p.runs().front();
    assert(p.is_valid());
    assert(r.is_valid());
    assert(p.raw_handle().is_valid());

    Table tbl = doc1.add_table(2, 2);
    tbl.cell(0, 0).set_text("A1");
    tbl.cell(1, 1).set_text("B2");
    assert(tbl.raw_handle().is_valid());

    // Перемещение документа в новый объект — все обертки (включая TextRun) остаются валидными и указывают на doc2
    Document doc2 = std::move(doc1);
    assert(p.is_valid());
    assert(r.is_valid());
    assert(p.document() == &doc2);
    assert(r.document() == &doc2);

    std::vector<std::byte> mem_buf;
    assert(doc2.save_to_memory(mem_buf));
    assert(!mem_buf.empty());

    // Открытие из памяти в третий документ
    Document doc3;
    assert(doc3.open_from_memory(mem_buf));
    assert(doc3.paragraphs().size() == 1);
    assert(doc3.paragraphs()[0].text() == "Проверка PIMPL и чистоты ABI");
    assert(doc3.tables().size() == 1);
    assert(doc3.tables()[0].cell(1, 1).text().starts_with("B2"));

    // Переоткрытие doc2 должно автоматически инвалидировать старые обертки p и r
    doc2.create_empty();
    assert(!p.is_valid());
    assert(!r.is_valid());
    assert(r.text().empty());

    std::cout << "[PASS] test_abi_isolation: Public headers are clean, PIMPL, DocumentAnchor & XmlNodeHandle work as expected.\n";
    return 0;
}