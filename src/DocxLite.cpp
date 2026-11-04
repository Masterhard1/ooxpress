#include "DocxLite.hpp"
#include "miniz.h"
#include <memory>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <system_error>

namespace docxlite {

namespace {

// Кастомный делетер для умного указателя std::unique_ptr, освобождающий память miniz
struct MzFreeDeleter {
    void operator()(void* ptr) const noexcept {
        if (ptr) {
            mz_free(ptr);
        }
    }
};

using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

// Конвертация std::filesystem::path в UTF-8 std::string для C-API miniz
std::string path_to_utf8(const std::filesystem::path& p) {
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

// RAII-обертка для безопасного чтения ZIP-архива
class ZipReaderGuard {
    mz_zip_archive m_archive{};
    bool m_initialized = false;

public:
    explicit ZipReaderGuard(const std::filesystem::path& path) noexcept {
        std::memset(&m_archive, 0, sizeof(m_archive));
        std::string utf8_path = path_to_utf8(path);
        m_initialized = mz_zip_reader_init_file(&m_archive, utf8_path.c_str(), 0) != 0;
        // Fallback на системную кодировку Windows (ANSI/CP1251), если путь содержит кириллицу
        if (!m_initialized) {
            std::string native_str = path.string();
            m_initialized = mz_zip_reader_init_file(&m_archive, native_str.c_str(), 0) != 0;
        }
    }

    ~ZipReaderGuard() noexcept {
        if (m_initialized) {
            mz_zip_reader_end(&m_archive);
        }
    }

    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;

    [[nodiscard]] bool is_valid() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* get() noexcept { return &m_archive; }
};

// RAII-обертка для безопасной записи ZIP-архива
class ZipWriterGuard {
    mz_zip_archive m_archive{};
    bool m_initialized = false;

public:
    explicit ZipWriterGuard(const std::filesystem::path& path) noexcept {
        std::memset(&m_archive, 0, sizeof(m_archive));
        std::string utf8_path = path_to_utf8(path);
        m_initialized = mz_zip_writer_init_file(&m_archive, utf8_path.c_str(), 0) != 0;
        if (!m_initialized) {
            std::string native_str = path.string();
            m_initialized = mz_zip_writer_init_file(&m_archive, native_str.c_str(), 0) != 0;
        }
    }

    ~ZipWriterGuard() noexcept {
        if (m_initialized) {
            mz_zip_writer_end(&m_archive);
        }
    }

    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;

    [[nodiscard]] bool is_valid() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* get() noexcept { return &m_archive; }

    bool finalize() noexcept {
        if (!m_initialized) return false;
        bool ok = mz_zip_writer_finalize_archive(&m_archive) != 0;
        mz_zip_writer_end(&m_archive);
        m_initialized = false;
        return ok;
    }
};

// Writer для сохранения XML-дерева pugixml напрямую в std::vector<char> без лишних аллокаций
struct XmlMemoryWriter : pugi::xml_writer {
    std::vector<char> buffer;

    void write(const void* data, size_t size) override {
        const auto* bytes = static_cast<const char*>(data);
        buffer.insert(buffer.end(), bytes, bytes + size);
    }
};

// Вспомогательная проверка булевых тегов OpenXML (<w:b/>, <w:b w:val="1"/>, <w:b w:val="false"/>)
bool check_openxml_toggle(pugi::xml_node rPr, const char* tag_name) noexcept {
    pugi::xml_node prop = rPr.child(tag_name);
    if (!prop) return false;

    pugi::xml_attribute val = prop.attribute("w:val");
    if (!val) return true; // Сам факт наличия <w:b/> означает true

    std::string_view v = val.value();
    return v != "0" && v != "false" && v != "none";
}

void set_openxml_toggle(pugi::xml_node rPr, const char* tag_name, bool enable) {
    pugi::xml_node prop = rPr.child(tag_name);
    if (enable) {
        if (!prop) {
            prop = rPr.append_child(tag_name);
        } else {
            prop.remove_attribute("w:val");
        }
    } else {
        if (prop) {
            rPr.remove_child(prop);
        }
    }
}

pugi::xml_node ensure_rPr(pugi::xml_node run_node) {
    pugi::xml_node rPr = run_node.child("w:rPr");
    if (!rPr) {
        rPr = run_node.prepend_child("w:rPr");
    }
    return rPr;
}

pugi::xml_node ensure_pPr(pugi::xml_node para_node) {
    pugi::xml_node pPr = para_node.child("w:pPr");
    if (!pPr) {
        pPr = para_node.prepend_child("w:pPr");
    }
    return pPr;
}

pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* attr_name) {
    pugi::xml_attribute attr = node.attribute(attr_name);
    if (!attr) {
        attr = node.append_attribute(attr_name);
    }
    return attr;
}

pugi::xml_node ensure_child(pugi::xml_node parent, const char* child_name) {
    pugi::xml_node child = parent.child(child_name);
    if (!child) {
        child = parent.append_child(child_name);
    }
    return child;
}

} // namespace

// ============================================================================
// Реализация TextRun
// ============================================================================

std::string_view TextRun::text() const noexcept {
    pugi::xml_node t = m_node.child("w:t");
    return t ? std::string_view(t.child_value()) : std::string_view{};
}

void TextRun::set_text(std::string_view new_text) {
    pugi::xml_node t = m_node.child("w:t");
    if (!t) {
        t = m_node.append_child("w:t");
    }
    // Сохраняем ведущие и замыкающие пробелы согласно стандарту OpenXML
    if (!new_text.empty() && (new_text.front() == ' ' || new_text.back() == ' ')) {
        pugi::xml_attribute space_attr = t.attribute("xml:space");
        if (!space_attr) {
            space_attr = t.append_attribute("xml:space");
        }
        space_attr.set_value("preserve");
    }
    t.text().set(std::string(new_text).c_str());
}

bool TextRun::is_bold() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:b");
}

void TextRun::set_bold(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:b", enable);
}

bool TextRun::is_italic() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:i");
}

void TextRun::set_italic(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:i", enable);
}

bool TextRun::is_underline() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:u");
}

void TextRun::set_underline(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    pugi::xml_node u = rPr.child("w:u");
    if (enable) {
        if (!u) {
            u = rPr.append_child("w:u");
        }
        pugi::xml_attribute val = u.attribute("w:val");
        if (!val) {
            val = u.append_attribute("w:val");
        }
        val.set_value("single");
    } else if (u) {
        rPr.remove_child(u);
    }
}

bool TextRun::is_strikethrough() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:strike");
}

void TextRun::set_strikethrough(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:strike", enable);
}

double TextRun::font_size() const noexcept {
    pugi::xml_node sz = m_node.child("w:rPr").child("w:sz");
    if (!sz) return 0.0;
    double half_points = sz.attribute("w:val").as_double(0.0);
    return half_points / 2.0;
}

void TextRun::set_font_size(double size_pt) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (size_pt <= 0.0) {
        rPr.remove_child("w:sz");
        rPr.remove_child("w:szCs");
        return;
    }
    int half_points = static_cast<int>(std::lround(size_pt * 2.0));
    std::string val_str = std::to_string(half_points);
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(val_str.c_str());
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(val_str.c_str());
}

std::string_view TextRun::color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return c ? std::string_view(c.attribute("w:val").value()) : std::string_view{};
}

void TextRun::set_color(std::string_view hex_rgb) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (hex_rgb.empty()) {
        rPr.remove_child("w:color");
        return;
    }
    if (hex_rgb.front() == '#') {
        hex_rgb.remove_prefix(1);
    }
    std::string val_str(hex_rgb);
    ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(val_str.c_str());
}

std::string_view TextRun::font_family() const noexcept {
    pugi::xml_node fonts = m_node.child("w:rPr").child("w:rFonts");
    return fonts ? std::string_view(fonts.attribute("w:ascii").value()) : std::string_view{};
}

void TextRun::set_font_family(std::string_view font_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (font_name.empty()) {
        rPr.remove_child("w:rFonts");
        return;
    }
    std::string name_str(font_name);
    pugi::xml_node fonts = ensure_child(rPr, "w:rFonts");
    ensure_attr(fonts, "w:ascii").set_value(name_str.c_str());
    ensure_attr(fonts, "w:hAnsi").set_value(name_str.c_str());
    ensure_attr(fonts, "w:cs").set_value(name_str.c_str());
}

std::string_view TextRun::highlight() const noexcept {
    pugi::xml_node hl = m_node.child("w:rPr").child("w:highlight");
    return hl ? std::string_view(hl.attribute("w:val").value()) : std::string_view{};
}

void TextRun::set_highlight(std::string_view highlight_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (highlight_name.empty()) {
        rPr.remove_child("w:highlight");
        return;
    }
    std::string hl_str(highlight_name);
    ensure_attr(ensure_child(rPr, "w:highlight"), "w:val").set_value(hl_str.c_str());
}

void TextRun::add_break() {
    m_node.append_child("w:br");
}

void TextRun::add_tab() {
    m_node.append_child("w:tab");
}

TextStyle TextRun::style() const noexcept {
    return TextStyle{
        .bold = is_bold(),
        .italic = is_italic(),
        .underline = is_underline(),
        .strikethrough = is_strikethrough(),
        .font_size_pt = font_size(),
        .color_hex = std::string(color()),
        .font_family = std::string(font_family()),
        .highlight_color = std::string(highlight())
    };
}

void TextRun::set_style(const TextStyle& style) {
    set_bold(style.bold);
    set_italic(style.italic);
    set_underline(style.underline);
    set_strikethrough(style.strikethrough);
    if (style.font_size_pt > 0.0) set_font_size(style.font_size_pt);
    if (!style.color_hex.empty()) set_color(style.color_hex);
    if (!style.font_family.empty()) set_font_family(style.font_family);
    if (!style.highlight_color.empty()) set_highlight(style.highlight_color);
}

// ============================================================================
// Реализация Paragraph
// ============================================================================

std::string Paragraph::text() const {
    std::string result;
    for (pugi::xml_node r : m_node.children("w:r")) {
        for (pugi::xml_node child : r.children()) {
            std::string_view name = child.name();
            if (name == "w:t") {
                result += child.child_value();
            } else if (name == "w:tab") {
                result += '\t';
            } else if (name == "w:br" || name == "w:cr") {
                result += '\n';
            }
        }
    }
    return result;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> result;
    for (pugi::xml_node r : m_node.children("w:r")) {
        result.emplace_back(r);
    }
    return result;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    pugi::xml_node r = m_node.append_child("w:r");
    TextRun run(r);
    run.set_style(style);
    if (!text.empty()) {
        run.set_text(text);
    }
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    return m_node.remove_child(run.raw_node());
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    // Удаляем все старые фрагменты <w:r>, сохраняя свойства самого абзаца <w:pPr>
    while (pugi::xml_node r = m_node.child("w:r")) {
        m_node.remove_child(r);
    }
    add_run(text, style);
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = m_node.child("w:pPr").child("w:jc");
    if (!jc) return Alignment::Left;

    std::string_view val = jc.attribute("w:val").value();
    if (val == "center") return Alignment::Center;
    if (val == "right" || val == "end") return Alignment::Right;
    if (val == "both" || val == "distribute") return Alignment::Justify;
    return Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node jc = ensure_child(pPr, "w:jc");
    const char* val = "left";
    switch (align) {
        case Alignment::Center:  val = "center"; break;
        case Alignment::Right:   val = "right"; break;
        case Alignment::Justify: val = "both"; break;
        case Alignment::Left:    val = "left"; break;
    }
    ensure_attr(jc, "w:val").set_value(val);
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node pStyle = m_node.child("w:pPr").child("w:pStyle");
    if (!pStyle) return 0;
    std::string_view val = pStyle.attribute("w:val").value();
    if (val.starts_with("Heading") && val.size() == 8) {
        char c = val.back();
        if (c >= '1' && c <= '6') return c - '0';
    }
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (level <= 0 || level > 6) {
        pPr.remove_child("w:pStyle");
        return;
    }
    std::string style_id = "Heading" + std::to_string(level);
    ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val").set_value(style_id.c_str());

    // Также задаем наглядный размер и жирность для существующих фрагментов, если документ создан без таблицы стилей
    static constexpr double heading_sizes[] = {0.0, 20.0, 16.0, 14.0, 12.0, 11.0, 10.0};
    for (auto& r : runs()) {
        r.set_bold(true);
        if (r.font_size() == 0.0) {
            r.set_font_size(heading_sizes[level]);
        }
    }
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node spacing = ensure_child(pPr, "w:spacing");

    // В OpenXML отступы измеряются в twips (1 пункт = 20 twips), а межстрочный интервал — в 240-х долях строки
    int before_twips = static_cast<int>(std::lround(before_pt * 20.0));
    int after_twips = static_cast<int>(std::lround(after_pt * 20.0));
    int line_val = static_cast<int>(std::lround(line_multiplier * 240.0));

    ensure_attr(spacing, "w:before").set_value(std::to_string(before_twips).c_str());
    ensure_attr(spacing, "w:after").set_value(std::to_string(after_twips).c_str());
    ensure_attr(spacing, "w:line").set_value(std::to_string(line_val).c_str());
    ensure_attr(spacing, "w:lineRule").set_value("auto");
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node ind = ensure_child(pPr, "w:ind");

    int left_twips = static_cast<int>(std::lround(left_pt * 20.0));
    int right_twips = static_cast<int>(std::lround(right_pt * 20.0));
    int first_twips = static_cast<int>(std::lround(first_line_pt * 20.0));

    ensure_attr(ind, "w:left").set_value(std::to_string(left_twips).c_str());
    ensure_attr(ind, "w:right").set_value(std::to_string(right_twips).c_str());
    ensure_attr(ind, "w:firstLine").set_value(std::to_string(first_twips).c_str());
}

// ============================================================================
// Реализация TableCell, TableRow, Table
// ============================================================================

std::string TableCell::text() const {
    std::string result;
    bool first = true;
    for (pugi::xml_node p : m_node.children("w:p")) {
        if (!first) result += '\n';
        result += Paragraph(p).text();
        first = false;
    }
    return result;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    while (pugi::xml_node p = m_node.child("w:p")) {
        m_node.remove_child(p);
    }
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> result;
    for (pugi::xml_node p : m_node.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

std::vector<TableCell> TableRow::cells() const {
    std::vector<TableCell> result;
    for (pugi::xml_node tc : m_node.children("w:tc")) {
        result.emplace_back(tc);
    }
    return result;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    pugi::xml_node tc = m_node.append_child("w:tc");
    pugi::xml_node tcPr = tc.append_child("w:tcPr");
    pugi::xml_node tcW = tcPr.append_child("w:tcW");
    tcW.append_attribute("w:w") = "2400";
    tcW.append_attribute("w:type") = "dxa";

    TableCell cell(tc);
    cell.add_paragraph(text, style);
    return cell;
}

std::vector<TableRow> Table::rows() const {
    std::vector<TableRow> result;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        result.emplace_back(tr);
    }
    return result;
}

TableRow Table::add_row() {
    return TableRow(m_node.append_child("w:tr"));
}

size_t Table::row_count() const noexcept {
    size_t count = 0;
    for (auto _ : m_node.children("w:tr")) {
        (void)_;
        ++count;
    }
    return count;
}

TableCell Table::cell(size_t row_idx, size_t col_idx) const {
    size_t r = 0;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        if (r == row_idx) {
            size_t c = 0;
            for (pugi::xml_node tc : tr.children("w:tc")) {
                if (c == col_idx) {
                    return TableCell(tc);
                }
                ++c;
            }
            break;
        }
        ++r;
    }
    return TableCell(pugi::xml_node{});
}

// ============================================================================
// Реализация Document
// ============================================================================

void Document::create_empty() {
    m_doc.reset();
    m_source_path.clear();

    auto decl = m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc_node = m_doc.append_child("w:document");
    doc_node.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    m_body = doc_node.append_child("w:body");
}

void Document::clear() {
    if (!m_body) return;
    // Удаляем все абзацы и таблицы, сохраняя <w:sectPr>
    for (pugi::xml_node child = m_body.first_child(); child; ) {
        pugi::xml_node next = child.next_sibling();
        if (std::strcmp(child.name(), "w:sectPr") != 0) {
            m_body.remove_child(child);
        }
        child = next;
    }
}

bool Document::open(const std::filesystem::path& file_path) {
    ZipReaderGuard reader(file_path);
    if (!reader.is_valid()) {
        return false;
    }

    int index = mz_zip_reader_locate_file(reader.get(), "word/document.xml", nullptr, 0);
    if (index < 0) {
        return false;
    }

    size_t uncompressed_size = 0;
    MzHeapBuffer buffer(mz_zip_reader_extract_to_heap(reader.get(), index, &uncompressed_size, 0));
    if (!buffer) {
        return false;
    }

    pugi::xml_parse_result result = m_doc.load_buffer(buffer.get(), uncompressed_size);
    if (!result) {
        return false;
    }

    m_body = m_doc.child("w:document").child("w:body");
    if (!m_body) {
        return false;
    }

    m_source_path = file_path;
    return true;
}

bool Document::save(const std::filesystem::path& file_path) const {
    if (!m_body) {
        return false;
    }

    std::filesystem::path target_path = file_path.empty() ? m_source_path : file_path;
    if (target_path.empty()) {
        return false;
    }

    // Сериализуем текущее XML-дерево в буфер в памяти
    XmlMemoryWriter xml_writer;
    xml_writer.buffer.reserve(16384); // Резервируем 16 КБ для минимизации реаллокаций
    m_doc.save(xml_writer, "", pugi::format_raw, pugi::encoding_utf8);

    std::error_code ec;
    const bool overwrite_same_file = (!m_source_path.empty() &&
        (target_path == m_source_path || std::filesystem::equivalent(target_path, m_source_path, ec)));

    std::filesystem::path write_path = overwrite_same_file
        ? std::filesystem::path(target_path).concat(".tmp")
        : target_path;

    {
        ZipWriterGuard writer(write_path);
        if (!writer.is_valid()) {
            return false;
        }

        if (!m_source_path.empty()) {
            // Копируем все остальные файлы (.rels, стили, шрифты) из исходного архива без распаковки
            ZipReaderGuard reader(m_source_path);
            if (!reader.is_valid()) {
                return false;
            }

            const mz_uint num_files = mz_zip_reader_get_num_files(reader.get());
            for (mz_uint i = 0; i < num_files; ++i) {
                mz_zip_archive_file_stat stat{};
                if (!mz_zip_reader_file_stat(reader.get(), i, &stat)) {
                    return false;
                }

                if (std::strcmp(stat.m_filename, "word/document.xml") == 0) {
                    continue; // Заменим нашим модифицированным XML
                }

                if (!mz_zip_writer_add_from_zip_reader(writer.get(), reader.get(), i)) {
                    return false;
                }
            }
        } else {
            // Если документ был создан с нуля через create_empty(), добавляем минимальный каркас OpenXML
            static constexpr std::string_view content_types_xml =
                R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
                R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">)"
                R"(<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>)"
                R"(<Default Extension="xml" ContentType="application/xml"/>)"
                R"(<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>)"
                R"(</Types>)";

            static constexpr std::string_view rels_xml =
                R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
                R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)"
                R"(<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>)"
                R"(</Relationships>)";

            if (!mz_zip_writer_add_mem(writer.get(), "[Content_Types].xml",
                                       content_types_xml.data(), content_types_xml.size(), MZ_DEFAULT_COMPRESSION)) {
                return false;
            }
            if (!mz_zip_writer_add_mem(writer.get(), "_rels/.rels",
                                       rels_xml.data(), rels_xml.size(), MZ_DEFAULT_COMPRESSION)) {
                return false;
            }
        }

        // Записываем обновленный word/document.xml
        if (!mz_zip_writer_add_mem(writer.get(), "word/document.xml",
                                   xml_writer.buffer.data(), xml_writer.buffer.size(), MZ_DEFAULT_COMPRESSION)) {
            return false;
        }

        if (!writer.finalize()) {
            return false;
        }
    }

    if (overwrite_same_file) {
        std::filesystem::remove(target_path, ec);
        std::filesystem::rename(write_path, target_path, ec);
        if (ec) {
            return false;
        }
    }

    return true;
}

std::string Document::get_text() const {
    std::string text;
    for (pugi::xml_node child : m_body.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            text += Paragraph(child).text();
            text += '\n';
        } else if (name == "w:tbl") {
            Table tbl(child);
            for (const auto& row : tbl.rows()) {
                bool first_cell = true;
                for (const auto& cell : row.cells()) {
                    if (!first_cell) text += '\t';
                    text += cell.text();
                    first_cell = false;
                }
                text += '\n';
            }
        }
    }
    return text;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> result;
    for (pugi::xml_node p : m_body.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    // В OpenXML узел <w:sectPr> (настройки страницы) всегда должен оставаться последним в <w:body>
    pugi::xml_node sect_pr = m_body.child("w:sectPr");
    pugi::xml_node p = sect_pr ? m_body.insert_child_before("w:p", sect_pr)
                               : m_body.append_child("w:p");

    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_body.insert_child_after("w:p", target.raw_node());
    if (!p) {
        return add_paragraph(text, style);
    }
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) {
    return m_body.remove_child(target.raw_node());
}

std::vector<Table> Document::tables() const {
    std::vector<Table> result;
    for (pugi::xml_node tbl : m_body.children("w:tbl")) {
        result.emplace_back(tbl);
    }
    return result;
}

Table Document::add_table(size_t rows, size_t cols) {
    pugi::xml_node sect_pr = m_body.child("w:sectPr");
    pugi::xml_node tbl_node = sect_pr ? m_body.insert_child_before("w:tbl", sect_pr)
                                      : m_body.append_child("w:tbl");

    // Добавляем стандартные видимые границы таблицы, чтобы она красиво отображалась в Word
    pugi::xml_node tblPr = tbl_node.append_child("w:tblPr");
    pugi::xml_node tblBorders = tblPr.append_child("w:tblBorders");
    for (const char* border_name : {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"}) {
        pugi::xml_node b = tblBorders.append_child(border_name);
        b.append_attribute("w:val") = "single";
        b.append_attribute("w:sz") = "4";
        b.append_attribute("w:space") = "0";
        b.append_attribute("w:color") = "auto";
    }

    Table tbl(tbl_node);
    for (size_t r = 0; r < rows; ++r) {
        TableRow row = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) {
            row.add_cell();
        }
    }
    return tbl;
}

bool Document::remove_table(const Table& target) {
    return m_body.remove_child(target.raw_node());
}

} // namespace docxlite