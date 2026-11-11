// Монолитный файл декомпозирован на модули:
// - src/detail/xml_utils.cpp
// - src/text_run.cpp
// - src/objects.cpp
// - src/paragraph.cpp
// - src/table.cpp
// - src/header_footer.cpp
// - src/document.cpp

namespace docxlite::detail {

    // Внутренний якорный символ, предотвращающий предупреждения архиваторов
    // (MSVC LNK4221 / macOS ranlib) о пустой единице трансляции
    void docxlite_translation_unit_anchor() noexcept {}

} // namespace docxlite::detail