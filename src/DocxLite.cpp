#include "DocxLite.hpp"
#include "miniz.h"

bool Document::open(std::string_view file_path) {
    mz_zip_archive zip_archive = {0};

    if (!mz_zip_reader_init_file(&zip_archive, file_path.data(), 0)) {
        return false;
    }

    int index = mz_zip_reader_locate_file(&zip_archive, "word/document.xml", nullptr, 0);

    if (index == -1) {
        return false;
    }

    size_t uncompressed_size = 0;

    void *ptr = mz_zip_reader_extract_to_heap(&zip_archive, index, &uncompressed_size, 0);
    if (!ptr) {
        mz_zip_reader_end(&zip_archive);
        return false;
    }

    pugi::xml_parse_result result = m_doc.load_buffer(ptr, uncompressed_size);

    mz_free(ptr);

    mz_zip_reader_end(&zip_archive);
    if (!result) {
        return false;
    }
    m_body = m_doc.child("w:document").child("w:body");
    return true;
}

std::string Document::get_text() const {
    std::string text;

    // Обходим абзацы документа <w:p>
    for (auto p : m_body.children("w:p")) {
        // Внутри абзаца обходим текстовые фрагменты <w:r>
        for (auto r : p.children("w:r")) {
            pugi::xml_node t = r.child("w:t");
            if (t) {
                text += t.child_value();
            }
        }
        text += "\n"; // Добавляем перенос строки между абзацами
    }

    return text;
}