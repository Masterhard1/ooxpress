// Compatibility of public headers with <windows.h> included BEFORE ooxpress.hpp — a typical
// configuration of a Windows application with a precompiled header.
//
// winspool.h from windows.h defines the macro DocumentProperties -> DocumentPropertiesA,
// because of which using the metadata structure with the old name failed to
// link. The structure was renamed to DocProperties (CORRECTIONS.md, A7 / P1-8).
//
// WIN32_LEAN_AND_MEAN is deliberately NOT defined: winspool.h is included by windows.h only without it
// (at least in MinGW-w64), otherwise the test would not reproduce the conflict.
#if defined(_WIN32)
#   if !defined(NOMINMAX)
#       define NOMINMAX
#   endif
#   include <windows.h>
#endif

#include <ooxpress/ooxpress.hpp>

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
    // The conflicting environment is reproduced: the winspool.h macro is defined, ooxpress headers
    // no longer depend on it
    std::printf("[INFO] test_windows_header: DocumentProperties macro defined (winspool.h)\n");
#endif

    // The type name is used explicitly: with the old name the macro would turn it into DocumentPropertiesA
    static_assert(std::is_same_v<decltype(std::declval<const ooxpress::Document&>().properties()),
                                  const ooxpress::DocProperties&>);

    ooxpress::Document doc;
    ooxpress::DocProperties props;
    props.title = "windows.h before ooxpress.hpp";
    props.author = "ooxpress";
    props.revision = 7;
    doc.set_properties(props);

    check(doc.properties().title == "windows.h before ooxpress.hpp", "properties().title");
    check(doc.properties().revision == 7, "properties().revision");

    std::vector<std::uint8_t> out;
    check(doc.save_to_memory(out), "save_to_memory");

    ooxpress::Document reopened;
    check(reopened.open_from_memory(out), "open_from_memory");
    check(reopened.properties().title == "windows.h before ooxpress.hpp", "roundtrip title");

    if (failures == 0) {
        const char* ok = "[PASS] test_windows_header passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}
