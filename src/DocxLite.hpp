#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <cstdint>
#include <filesystem>
#include "pugixml.hpp"

namespace docxlite {

enum class Alignment {
    Left,
    Center,
    Right,
    Justify
};

// Вертикальное позиционирование текста (обычный, степень/верхний индекс, нижний индекс)
enum class VerticalAlign {
    Baseline,
    Superscript, // Степень (вверху мелким шрифтом)
    Subscript    // Индекс (внизу мелким шрифтом)
};

// Тип списка для абзаца
enum class ListType {
    None = 0,
    Bulleted = 1, // Маркированный список (•)
    Numbered = 2  // Нумерованный список (1., 2., 3.)
};

// Тип векторной фигуры
enum class ShapeType {
    Rectangle,
    RoundedRectangle,
    Ellipse,
    Line
};

// Тип графика / диаграммы
enum class ChartType {
    Bar,  // Столбчатая диаграмма (колоночная)
    Line, // Линейный график
    Pie   // Круговая диаграмма
};

// Серия данных диаграммы (например, "2025 год" со значениями по категориям)
struct ChartSeries {
    std::string name;
    std::vector<double> values;
};

// Параметры для создания новой диаграммы
struct ChartData {
    std::string title;
    ChartType type = ChartType::Bar;
    std::vector<std::string> categories; // Метки по оси X: {"Q1", "Q2", "Q3", "Q4"}
    std::vector<ChartSeries> series;     // Наборы числовых данных
    double width_px = 480.0;
    double height_px = 280.0;
};

// Метаданные о найденной в документе диаграмме
struct ChartInfo {
    std::string relationship_id;
    std::string archive_path;
    std::string title;
    ChartType type = ChartType::Bar;
    double width_px = 0.0;
    double height_px = 0.0;
};

struct TextStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    VerticalAlign vert_align = VerticalAlign::Baseline;
    double font_size_pt = 0.0;   // Размер в пунктах (например, 14.0 -> в XML <w:sz w:val="28"/>)
    std::string color_hex;       // Цвет текста в HEX без '#', например "FF0000"
    std::string font_family;     // Имя шрифта, например "Times New Roman" или "Calibri"
    std::string highlight_color; // Цвет маркера Word: "yellow", "green", "cyan", "magenta"
};

// Описание встроенного в документ изображения
struct ImageInfo {
    std::string relationship_id; // Например, "rId10"
    std::string archive_path;    // Например, "word/media/image1.png"
    double width_px = 0.0;
    double height_px = 0.0;
};

// Описание векторной фигуры
struct ShapeInfo {
    ShapeType type = ShapeType::Rectangle;
    double width_pt = 120.0;
    double height_pt = 60.0;
    std::string fill_color_hex = "D9E1F2";   // Цвет заливки HEX
    std::string stroke_color_hex = "2F5597"; // Цвет контура HEX
    double stroke_weight_pt = 1.5;
    std::string text;                        // Текст внутри фигуры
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

    // Верхний индекс (степень) и нижний индекс
    [[nodiscard]] VerticalAlign vertical_align() const noexcept;
    void set_vertical_align(VerticalAlign align);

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

    // Проверка и чтение картинки/фигуры внутри этого прогона <w:r>
    [[nodiscard]] bool has_image() const noexcept;
    [[nodiscard]] ImageInfo image_info() const noexcept;

    [[nodiscard]] bool has_shape() const noexcept;
    [[nodiscard]] ShapeInfo shape_info() const noexcept;

    // Проверка и метаданные диаграммы внутри прогона
    [[nodiscard]] bool has_chart() const noexcept;
    [[nodiscard]] ChartInfo chart_info() const noexcept;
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

    // Маркированные и нумерованные списки (level: 0..8 — уровень вложенности списка)
    [[nodiscard]] ListType list_type() const noexcept;
    [[nodiscard]] int list_level() const noexcept;
    void set_list(ListType type, int level = 0);

    // Вставка векторной фигуры в абзац
    TextRun add_shape(const ShapeInfo& shape);

    // Возвращает все фигуры и изображения внутри абзаца
    [[nodiscard]] std::vector<ImageInfo> images() const;
    [[nodiscard]] std::vector<ShapeInfo> shapes() const;
    [[nodiscard]] std::vector<ChartInfo> charts() const;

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

    struct EmbeddedMedia {
        std::string rel_id;
        std::string target_in_word; // "media/image1.png"
        std::string archive_path;   // "word/media/image1.png"
        std::string content_type;   // "image/png"
        std::string extension;      // "png"
        std::vector<std::uint8_t> data;
    };

    struct EmbeddedChart {
        std::string rel_id;
        std::string target_in_word; // "charts/chart1.xml"
        std::string archive_path;   // "word/charts/chart1.xml"
        std::string xml_content;
    };

    std::vector<EmbeddedMedia> m_media;
    std::vector<EmbeddedChart> m_charts;
    std::size_t m_next_docpr_id = 100;

    void ensure_namespaces();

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

    // Работа с изображениями (поддерживаются PNG, JPEG, BMP, GIF)
    // Загружает картинку с диска и вставляет её в указанный абзац (или создает новый абзац)
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px);
    Paragraph add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align = Alignment::Center);

    // Вставка картинки из памяти (например, сгенерированной или скачанной в буфер)
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, double width_px, double height_px);

    // Извлечение бинарных данных картинки из документа по её relationship_id (например, "rId10") или пути в архиве
    [[nodiscard]] std::vector<std::uint8_t> extract_image_data(std::string_view rel_id_or_archive_path) const;

    // Добавление отдельного абзаца с векторной фигурой
    Paragraph add_shape(const ShapeInfo& shape, Alignment align = Alignment::Center);

    // Работа с диаграммами и графиками
    bool add_chart(Paragraph target_paragraph, const ChartData& chart);
    Paragraph add_chart(const ChartData& chart, Alignment align = Alignment::Center);
    [[nodiscard]] std::vector<ChartInfo> charts() const;
    [[nodiscard]] ChartData extract_chart_data(std::string_view rel_id_or_archive_path) const;
};

} // namespace docxlite