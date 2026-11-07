#include <docxlite/docxlite.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    docxlite::Document doc;
    doc.set_security_limits({
        .max_single_part_bytes = 2ULL * 1024ULL * 1024ULL,
        .max_total_xml_bytes = 4ULL * 1024ULL * 1024ULL,
        .max_compression_ratio = 200.0,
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
    }
    return 0;
}

#ifndef DOCXLITE_LIBFUZZER_BUILD
int main() {
    const std::uint8_t dummy[] = {'P', 'K', 0x03, 0x04, 0x00, 0x00};
    return LLVMFuzzerTestOneInput(dummy, sizeof(dummy));
}
#endif