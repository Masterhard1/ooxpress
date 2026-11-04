#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include "pugixml.hpp"

namespace docxlite {

enum class Alignment {
    Left,
    Center,
    Right,
    Justify
};

struct TextStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    double font_size_pt = 0.0;   // Размер в пунктах (например, 14.0 -> в XML <w:sz w:val="28"/>)
    std::string color_hex;       // Цвет текста в HEX без '#', например "FF0000"
    std::string font_family;     // Имя шрифта, например "Times New Roman" или "Calibri"
    std::string highlight_color; // Цвет маркера Word: "yellow", "green", "cyan", "magenta"
};

// Легковесная обертка над узлом <w:r> (Run — фрагмент текста с единым стилем)
class TextRun {
    pugi::xml_node m_node;

public:
    explicit TextRun(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }

    [[nodiscard]] std::string_view text() const noexcept;
    void set_text(std::string_view new_text);

    [[nodiscard]] TextStyle style() const noexcept;
    void set_style(const TextStyle& style);

    [[nodiscard]] bool is_bold() const noexcept;
    void set_bold(bool enable);

    [[nodiscard]] bool is_italic() const noexcept;
    void set_italic(bool enable);

    [[nodiscard]] bool is_underline() const noexcept;
    void set_underline(bool enable);

    [[nodiscard]] bool is_strikethrough() const noexcept;
    void set_strikethrough(bool enable);

    [[nodiscard]] double font_size() const noexcept;
    void set_font_size(double size_pt);

    [[nodiscard]] std::string_view color() const noexcept;
    void set_color(std::string_view hex_rgb);

    [[nodiscard]] std::string_view font_family() const noexcept;
    void set_font_family(std::string_view font_name);

    [[nodiscard]] std::string_view highlight() const noexcept;
    void set_highlight(std::string_view highlight_name);

    void add_break();
    void add_tab();
};

// Легковесная обертка над узлом <w:p> (Paragraph — абзац документа)
class Paragraph {
    pugi::xml_node m_node;

public:
    explicit Paragraph(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }

    // Склеивает весь текст абзаца (включая переносы строк и табуляции)
    [[nodiscard]] std::string text() const;

    // Возвращает список всех форматированных фрагментов внутри абзаца
    [[nodiscard]] std::vector<TextRun> runs() const;

    // Добавляет новый фрагмент текста в конец абзаца
    TextRun add_run(std::string_view text = "", const TextStyle& style = {});

    // Удаляет указанный фрагмент из абзаца
    bool remove_run(const TextRun& run);

    // Полностью очищает содержимое абзаца и записывает новый текст
    void set_text(std::string_view text, const TextStyle& style = {});

    // Выравнивание абзаца (Left, Center, Right, Justify)
    [[nodiscard]] Alignment alignment() const noexcept;
    void set_alignment(Alignment align);

    // Уровень заголовка (0 = обычный текст, 1..6 = Heading 1..6)
    [[nodiscard]] int heading_level() const noexcept;
    void set_heading_level(int level);

    // Отступы до и после абзаца (в пунктах) и множитель межстрочного интервала (например, 1.15 или 1.5)
    void set_spacing(double before_pt, double after_pt, double line_multiplier = 1.15);

    // Отступы слева, справа и красной строки (в пунктах)
    void set_indent(double left_pt, double right_pt = 0.0, double first_line_pt = 0.0);
};

// Ячейка таблицы <w:tc>
class TableCell {
    pugi::xml_node m_node;

public:
    explicit TableCell(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] std::string text() const;
    void set_text(std::string_view text, const TextStyle& style = {});

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
};

// Строка таблицы <w:tr>
class TableRow {
    pugi::xml_node m_node;

public:
    explicit TableRow(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] std::vector<TableCell> cells() const;
    TableCell add_cell(std::string_view text = "", const TextStyle& style = {});
};

// Таблица документа <w:tbl>
class Table {
    pugi::xml_node m_node;

public:
    explicit Table(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }

    [[nodiscard]] std::vector<TableRow> rows() const;
    TableRow add_row();

    [[nodiscard]] size_t row_count() const noexcept;
    [[nodiscard]] TableCell cell(size_t row_idx, size_t col_idx) const;
};

class Document {
    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    std::filesystem::path m_source_path;

public:
    Document() = default;

    // Открывает существующий .docx или создает базовую структуру нового документа в памяти
    bool open(const std::filesystem::path& file_path);
    void create_empty();

    // Полностью очищает содержимое тела документа (оставляя настройки страницы)
    void clear();

    // Сохраняет документ в файл (перепаковывает архив)
    bool save(const std::filesystem::path& file_path = {}) const;

    // Быстрое извлечение всего сырого текста документа (включая таблицы)
    [[nodiscard]] std::string get_text() const;

    // Работа с абзацами
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
    Paragraph insert_paragraph_after(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    bool remove_paragraph(const Paragraph& target);

    // Работа с таблицами
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
    bool remove_table(const Table& target);
};

} // namespace docxlite