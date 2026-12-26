// Совместимость публичных заголовков с <windows.h>, включённым ДО docxlite.hpp — типичная
// конфигурация Windows-приложения с предкомпилированным заголовком.
//
// winspool.h из состава windows.h определяет макрос DocumentProperties -> DocumentPropertiesA,
// из-за которого использование структуры метаданных со старым именем завершалось ошибкой
// линковки. Структура переименована в DocProperties (CORRECTIONS.md, A7 / P1-8).
//
// WIN32_LEAN_AND_MEAN намеренно НЕ определяется: winspool.h включается в windows.h только без него
// (по крайней мере в MinGW-w64), иначе тест не воспроизводил бы конфликт.
#if defined(_WIN32)
#   if !defined(NOMINMAX)
#       define NOMINMAX
#   endif
#   include <windows.h>
#endif

#include <docxlite/docxlite.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <vector>

int main() {
    int failures = 0;
    const auto check = [&](bool condition, const char* what) {
        if (!condition) {
            std::fprintf(stderr, "[FAIL] test_windows_header: %s\n", what);
            ++failures;
        }
    };

#if defined(_WIN32) && defined(DocumentProperties)
    // Конфликтующая среда воспроизведена: макрос winspool.h определён, заголовки DocxLite
    // больше от него не зависят
    std::printf("[INFO] test_windows_header: макрос DocumentProperties определён (winspool.h)\n");
#endif

    // Имя типа используется явно: со старым именем макрос превратил бы его в DocumentPropertiesA
    static_assert(std::is_same_v<decltype(std::declval<const docxlite::Document&>().properties()),
                                  const docxlite::DocProperties&>);

    docxlite::Document doc;
    docxlite::DocProperties props;
    props.title = "windows.h before docxlite.hpp";
    props.author = "DocxLite";
    props.revision = 7;
    doc.set_properties(props);

    check(doc.properties().title == "windows.h before docxlite.hpp", "properties().title");
    check(doc.properties().revision == 7, "properties().revision");

    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "save_to_memory");

    docxlite::Document reopened;
    check(reopened.open_from_memory(out), "open_from_memory");
    check(reopened.properties().title == "windows.h before docxlite.hpp", "roundtrip title");

    if (failures == 0) {
        const char* ok = "[PASS] test_windows_header passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
