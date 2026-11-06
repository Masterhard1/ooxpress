#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <cstdint>
#include <filesystem>
#include <unordered_map>
#include <memory>
#include "pugixml.hpp"

namespace docxlite {

// Детализированные коды ошибок для точной диагностики
enum class ErrorCode {
    Success = 0,
    FileNotFound,               // Файл не найден по указанному пути
    FileAccessDenied,           // Доступ запрещен (файл открыт в Word или нет прав)
    InvalidZipArchive,          // Файл поврежден или не является ZIP-контейнером
    MissingDocumentXml,         // В архиве отсутствует обязательный файл word/document.xml
    XmlParseError,              // Ошибка синтаксического разбора XML pugixml
    InvalidDocumentStructure,   // Отсутствует узел w:document/w:body
    ZipExtractionFailed,        // Ошибка распаковки потока данных miniz в память
    ZipCompressionFailed,       // Ошибка компрессии данных miniz при записи
    ZipFinalizationFailed,      // Ошибка закрытия центрального каталога ZIP
    TempFileRenameFailed,       // Не удалось переименовать временный .tmp в целевой файл
    RelationshipNotFound,       // Не найдена связь rId в word/_rels/document.xml.rels
    MediaReadFailed,            // Не удалось прочитать внешний файл картинки
    UnknownError                // Непредвиденная внутренняя ошибка
};

// Расширенная информация о возникшей ошибке
struct ErrorInfo {
    ErrorCode code = ErrorCode::Success;
    std::string message;
    std::string target_path;
    int system_code = 0; // Код ошибки операционной системы (errno / GetLastError)
};

// Набор типовых символов для математики, верстки и типографики
enum class Symbol {
    Degree,             // °
    PlusMinus,          // ±
    Micro,              // µ
    Multiplication,     // ×
    Division,           // ÷
    Infinity,           // ∞
    SquareRoot,         // √
    AlmostEqual,        // ≈
    NotEqual,           // ≠
    LessOrEqual,        // ≤
    GreaterOrEqual,     // ≥
    ArrowRight,         // →
    ArrowLeft,          // ←
    ArrowUpDown,        // ↕
    Checkmark,          // ✓
    BallotBoxCheck,     // ☑
    BallotBoxCross,     // ☒
    Copyright,          // ©
    Registered,         // ®
    Trademark,          // ™
    Euro,               // €
    Pound,              // £
    Yen,                // ¥
    Ruble,              // ₽
    EmDash,             // —
    EnDash,             // –
    NonBreakingSpace,   // Неразрывный пробел
    Pilcrow,            // ¶
    Section,            // §
    Bullet,             // •
    GreekAlpha,         // α
    GreekBeta,          // β
    GreekPi,            // π
    GreekDelta,         // Δ
    GreekSigma,         // Σ
    GreekOmega          // Ω
};

// Параметры внешнего вида текстового поля
struct TextBoxOptions {
    double width_pt = 220.0;                 // Ширина в пунктах
    double height_pt = 90.0;                 // Высота в пунктах
    std::string fill_color_hex = "F2F4F8";   // Фоновая заливка
    std::string border_color_hex = "1F4E79"; // Цвет границы
    double border_size_pt = 1.0;             // Толщина рамки в пунктах
    bool rounded_corners = false;            // Скругленные углы
    double internal_margin_pt = 7.2;         // Внутренний отступ текста от границ (в пт)
};

// Ориентация водяного знака (подложки)
enum class WatermarkLayout {
    Diagonal,   // По диагонали (под углом -45° / rotation 315)
    Horizontal  // Горизонтально по центру страницы
};

// Параметры текстовой подложки
struct WatermarkOptions {
    std::string text = "ЧЕРНОВИК";
    std::string font_family = "Calibri";
    std::string color_hex = "D9D9D9"; // Цвет подложки в HEX
    double opacity = 0.5;             // Прозрачность (0.0 .. 1.0)
    WatermarkLayout layout = WatermarkLayout::Diagonal;
    double width_pt = 480.0;          // Ширина надписи в пунктах
    double height_pt = 120.0;         // Высота надписи в пунктах
    double font_size_pt = 1.0;        // Размер шрифта для VML textpath (1.0 = авто-масштаб по длине пути)
};

// Типы разрывов внутри абзаца/прогона (<w:br w:type="..."/>)
enum class BreakType {
    Page,         // Принудительный разрыв страницы
    Column,       // Переход в следующую колонку многоколоночного текста
    TextWrapping  // Перенос строки (аналог Shift+Enter)
};

// Типы разрывов разделов (<w:sectPr><w:type w:val="..."/></w:sectPr>)
enum class SectionBreakType {
    NextPage,     // Новый раздел со следующей страницы (позволяет менять книжную/альбомную ориентацию)
    Continuous,   // Новый раздел на той же странице (позволяет менять число колонок посреди листа)
    EvenPage,     // Новый раздел со следующей четной страницы
    OddPage       // Новый раздел со следующей нечетной страницы
};

// Базовая точка отсчета отступа границ страницы
enum class PageBorderOffset {
    Page, // От края страницы
    Text  // От текста
};

// Ориентация страницы
enum class PageOrientation {
    Portrait,  // Книжная
    Landscape  // Альбомная
};

// Предустановленные форматы бумаги (холста)
enum class PageSizePreset {
    A4,        // 210 x 297 мм (595.3 x 841.9 пт)
    A3,        // 297 x 420 мм (841.9 x 1190.5 пт)
    A5,        // 148 x 210 мм (419.5 x 595.3 пт)
    Letter,    // 8.5 x 11 дюймов (612.0 x 792.0 пт)
    Legal,     // 8.5 x 14 дюймов (612.0 x 1008.0 пт)
    Executive, // 7.25 x 10.5 дюймов (522.0 x 756.0 пт)
    Custom     // Пользовательский размер
};

// Геометрические размеры страницы
struct PageSize {
    double width_pt = 595.3;
    double height_pt = 841.9;
    PageOrientation orientation = PageOrientation::Portrait;
};

// Предустановленные размеры полей страницы
enum class PageMarginPreset {
    Normal,   // Обычные: 25.4 мм (72 пт) со всех сторон
    Narrow,   // Узкие: 12.7 мм (36 пт)
    Moderate, // Средние: верх/низ 25.4 мм (72 пт), лево/право 19.05 мм (54 пт)
    Wide,     // Широкие: верх/низ 25.4 мм (72 пт), лево/право 50.8 мм (144 пт)
    Custom
};

// Поля документа в пунктах
struct PageMargins {
    double top_pt = 72.0;
    double bottom_pt = 72.0;
    double left_pt = 72.0;
    double right_pt = 72.0;
    double header_pt = 36.0;
    double footer_pt = 36.0;
    double gutter_pt = 0.0;
};

// Конфигурация многоколоночного макета
struct ColumnsConfig {
    int count = 1;               // Количество колонок (1, 2, 3 и т.д.)
    double spacing_pt = 36.0;    // Расстояние между колонками (в пт)
    bool separator_line = false; // Вертикальная разделительная линия между колонками
    bool equal_width = true;     // Колонки равной ширины
};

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

// Режимы расчета межстрочного интервала
enum class LineSpacingRule {
    Multiple, // Кратный (1.0, 1.15, 1.5, 2.0 строки)
    Exact,    // Точный в пунктах (например, ровно 18 пт)
    AtLeast   // Не менее указанного в пунктах
};

// Цвета системной темы Office/Word
enum class ThemeColor {
    None,
    Dark1,
    Light1,
    Dark2,
    Light2,
    Accent1,
    Accent2,
    Accent3,
    Accent4,
    Accent5,
    Accent6,
    Hyperlink,
    FollowedHyperlink
};

// Стиль отображения границы
enum class BorderStyle {
    None,
    Single,
    Double,
    Dotted,
    Dashed,
    Thick,
    Wave
};

// Позиция границы абзаца, ячейки или таблицы
enum class BorderPosition {
    Top,
    Bottom,
    Left,
    Right,
    Between
};

// Параметры линии границы
struct Border {
    BorderStyle style = BorderStyle::Single;
    double size_pt = 0.5;        // Толщина в пунктах (0.5, 1.0, 1.5, 2.0 и т.д.)
    std::string color_hex = "auto";
    double space_pt = 1.0;       // Отступ линии от текста в пунктах
};

// ============================================================================
// Типы и структуры для Таблиц Pro (ECMA-376 §17.4)
// ============================================================================

// Тип вертикального объединения ячеек (<w:vMerge>)
enum class VerticalMergeType {
    None,     // Без вертикального объединения
    Restart,  // Начало вертикально объединенного диапазона (<w:vMerge w:val="restart"/>)
    Continue  // Продолжение объединенного диапазона (<w:vMerge/>)
};

// Правило расчета высоты строки таблицы (<w:trHeight w:hRule="..."/>)
enum class RowHeightRule {
    Auto,     // Автоматически по высоте содержимого
    Exact,    // Точная фиксированная высота в пунктах ("exact")
    AtLeast   // Минимум указанная высота в пунктах ("atLeast")
};

// Вертикальное выравнивание содержимого внутри ячейки таблицы (<w:vAlign>)
enum class CellVerticalAlign {
    Top,
    Center,
    Bottom
};

// Единицы измерения ширины таблицы или ячейки (<w:tblW> / <w:tcW>)
enum class TableWidthType {
    Auto,     // Автоподбор ширины ("auto")
    Exact,    // Точная ширина в пунктах / twips ("dxa")
    Percent   // Ширина в процентах 0.0..100.0 от области печати ("pct")
};

// Внутренние поля (отступы) ячейки таблицы в пунктах (<w:tcMar> / <w:tblCellMar>)
struct CellMargins {
    double top_pt = 0.0;
    double bottom_pt = 0.0;
    double left_pt = 5.4;
    double right_pt = 5.4;
};

// Стили встроенных титульных страниц
enum class CoverPageStyle {
    Modern,      // Современный с геометрическим акцентом и контрастным заголовком
    Minimalist,  // Минималистичный с большим пространством и легкими шрифтами
    Corporate,   // Корпоративный со сводной таблицей реквизитов и статусом
    Elegant,     // Академический классический с засечками и двойными линиями
    Technical    // Технический для спецификаций и ТЗ с плашкой аннотации
};

// Данные для автоматической генерации титульной страницы
struct CoverPageData {
    std::string title;
    std::string subtitle;
    std::string author;
    std::string organization;
    std::string date;
    std::string abstract_text;
    CoverPageStyle style = CoverPageStyle::Modern;
};

// Информация о найденной гиперссылке
struct HyperlinkInfo {
    std::string text;
    std::string url;
    std::string relationship_id;
};

// Типы верхних и нижних колонтитулов
enum class HeaderFooterType {
    Default,   // Основной колонтитул для всех страниц
    FirstPage, // Особый колонтитул для первой страницы (титульного листа)
    EvenPages  // Колонтитул для четных страниц (при двусторонней печати)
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
    ThemeColor theme_color = ThemeColor::None; // Цвет из темы Office
    std::string theme_shade;     // Тень темы в HEX (например "BF")
    std::string theme_tint;      // Осветление темы в HEX (например "80")
    std::string font_family;     // Имя шрифта, например "Times New Roman" или "Calibri"
    std::string highlight_color; // Цвет маркера Word: "yellow", "green", "cyan", "magenta"
    std::string background_hex;  // Фоновая заливка символов текста в HEX (shading)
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
    TextRun() noexcept = default;
    explicit TextRun(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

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

    // Цвет темы и фоновая заливка фрагмента текста
    [[nodiscard]] ThemeColor theme_color() const noexcept;
    void set_theme_color(ThemeColor color, std::string_view shade = "", std::string_view tint = "");

    [[nodiscard]] std::string_view background() const noexcept;
    void set_background(std::string_view hex_rgb);

    void add_break();
    void add_tab();

    // Поддержка специальных символов шрифтов OpenXML (<w:sym>)
    [[nodiscard]] bool is_symbol() const noexcept;
    [[nodiscard]] std::string symbol_font() const noexcept;
    [[nodiscard]] std::string symbol_char() const noexcept;
    void set_symbol(std::string_view font_name, std::string_view char_hex);

    // Проверка и чтение картинки/фигуры внутри этого прогона <w:r>
    [[nodiscard]] bool has_image() const noexcept;
    [[nodiscard]] ImageInfo image_info() const noexcept;

    [[nodiscard]] bool has_shape() const noexcept;
    [[nodiscard]] ShapeInfo shape_info() const noexcept;

    // Проверка и метаданные диаграммы внутри прогона
    [[nodiscard]] bool has_chart() const noexcept;
    [[nodiscard]] ChartInfo chart_info() const noexcept;
};

class Paragraph;
class Table;

// Полноценный контейнер текстового поля (TextBox), внутри которого можно размещать
// форматированные абзацы, списки и таблицы
class TextBox {
    pugi::xml_node m_shape_node;
    pugi::xml_node m_content_node; // <w:txbxContent>

public:
    TextBox() noexcept = default;
    TextBox(pugi::xml_node shape, pugi::xml_node content) noexcept
        : m_shape_node(shape), m_content_node(content) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_shape_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_content_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
};

// Полноценная работа с математическими уравнениями Office Math ML (<m:oMath>)
class Equation {
    pugi::xml_node m_node; // <m:oMath>

public:
    Equation() noexcept = default;
    explicit Equation(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    // Добавление обычного математического текста/переменных (x, y, sin, cos)
    Equation& add_text(std::string_view text);

    // Дробь вида: числитель / знаменатель
    Equation& add_fraction(std::string_view numerator, std::string_view denominator);

    // Корень n-й степени (если degree пустое — квадратный корень)
    Equation& add_radical(std::string_view base, std::string_view degree = "");

    // Верхний индекс (степень: x^2)
    Equation& add_superscript(std::string_view base, std::string_view exponent);

    // Нижний индекс (x_i)
    Equation& add_subscript(std::string_view base, std::string_view subscript);

    // Одновременный нижний и верхний индексы (x_i^2)
    Equation& add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent);

    // Скобки вокруг выражения (автоматически растягиваются по высоте)
    Equation& add_parentheses(std::string_view expression);

    // Определенный интеграл от lower до upper
    Equation& add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand);

    // Сумма от lower до upper
    Equation& add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term);

    // Матрица размерности rows x cols
    Equation& add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells);

    // Текстовое представление формулы
    [[nodiscard]] std::string to_text() const;

    // Сырой XML-код уравнения
    [[nodiscard]] std::string raw_xml() const;
};

// Легковесная обертка над узлом <w:p> (Paragraph — абзац документа)
class Paragraph {
    pugi::xml_node m_node;

public:
    Paragraph() noexcept = default;
    explicit Paragraph(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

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

    // Вставка независимого текстового поля в абзац
    TextBox add_text_box(const TextBoxOptions& options = {});
    [[nodiscard]] std::vector<TextBox> text_boxes() const;

    // Вставка математического уравнения Office Math ML
    Equation add_equation();
    [[nodiscard]] std::vector<Equation> equations() const;

    // Вставка специального типографического или математического символа
    TextRun add_symbol(Symbol sym, const TextStyle& style = {});

    // Вставка символа из специфического шрифта OpenXML (Wingdings, Symbol, Webdings)
    TextRun add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style = {});

    // Возвращает все фигуры и изображения внутри абзаца
    [[nodiscard]] std::vector<ImageInfo> images() const;
    [[nodiscard]] std::vector<ShapeInfo> shapes() const;
    [[nodiscard]] std::vector<ChartInfo> charts() const;

    // Отступы до и после абзаца (в пунктах) и множитель межстрочного интервала (например, 1.15 или 1.5)
    void set_spacing(double before_pt, double after_pt, double line_multiplier = 1.15);

    // Управление межстрочным интервалом (кратный, точный в пунктах, или минимум)
    void set_line_spacing(double value, LineSpacingRule rule = LineSpacingRule::Multiple);

    // Фоновая заливка (shading) всего абзаца
    void set_shading(std::string_view hex_color, ThemeColor theme_color = ThemeColor::None);

    // Управление границами абзаца (верхняя, нижняя, левая, правая, междустрочная)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Управление разрывами страницы, колонок и контролем потока абзаца
    void add_page_break();
    void add_break(BreakType type);
    [[nodiscard]] bool has_page_break() const noexcept;

    // Принудительно начинать этот абзац с новой страницы (<w:pageBreakBefore/>)
    void set_page_break_before(bool enable = true);
    [[nodiscard]] bool page_break_before() const noexcept;

    // Не отрывать этот абзац от следующего (полезно для заголовков перед таблицами/текстом)
    void set_keep_with_next(bool enable = true);
    [[nodiscard]] bool keep_with_next() const noexcept;

    // Не разрывать строки внутри самого абзаца при переходе страницы
    void set_keep_lines_together(bool enable = true);
    [[nodiscard]] bool keep_lines_together() const noexcept;

    // Гиперссылки внутри абзаца
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Динамическая нумерация страниц (поля OpenXML PAGE и NUMPAGES)
    TextRun add_page_number(const TextStyle& style = {});
    TextRun add_total_pages(const TextStyle& style = {});
    void add_page_number_fields(std::string_view prefix = "",
                                std::string_view infix = "",
                                std::string_view suffix = "",
                                const TextStyle& style = {});

    // Отступы слева, справа и красной строки (в пунктах)
    void set_indent(double left_pt, double right_pt = 0.0, double first_line_pt = 0.0);
};

// Ячейка таблицы <w:tc> (с поддержкой функций Таблиц Pro)
class TableCell {
    pugi::xml_node m_node;

public:
    TableCell() noexcept = default;
    explicit TableCell(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;
    void set_text(std::string_view text, const TextStyle& style = {});

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    // Горизонтальное объединение ячеек (<w:gridSpan w:val="..."/>)
    void set_grid_span(int span);
    [[nodiscard]] int grid_span() const noexcept;

    // Вертикальное объединение ячеек (<w:vMerge/>)
    void set_vertical_merge(VerticalMergeType type);
    [[nodiscard]] VerticalMergeType vertical_merge() const noexcept;

    // Фоновая заливка ячейки (<w:shd w:val="clear" w:color="auto" w:fill="..."/>)
    void set_background_color(std::string_view hex_color, ThemeColor theme = ThemeColor::None);
    [[nodiscard]] std::string background_color() const;

    // Вертикальное выравнивание текста внутри ячейки (<w:vAlign w:val="..."/>)
    void set_vertical_alignment(CellVerticalAlign align);
    [[nodiscard]] CellVerticalAlign vertical_alignment() const noexcept;

    // Индивидуальные границы ячейки (<w:tcBorders>)
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Внутренние отступы ячейки (<w:tcMar>)
    void set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins margins() const noexcept;

    // Запрет переноса слов внутри ячейки (<w:noWrap/>)
    void set_no_wrap(bool no_wrap = true);
    [[nodiscard]] bool no_wrap() const noexcept;

    // Ширина ячейки (<w:tcW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] TableWidthType width_type() const noexcept;
};

// Строка таблицы <w:tr> (с поддержкой функций Таблиц Pro)
class TableRow {
    pugi::xml_node m_node;

public:
    TableRow() noexcept = default;
    explicit TableRow(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::vector<TableCell> cells() const;
    TableCell add_cell(std::string_view text = "", const TextStyle& style = {});

    // Повторять строку как заголовок таблицы на каждой новой странице (<w:tblHeader/>)
    void set_header(bool is_header = true);
    [[nodiscard]] bool is_header() const noexcept;

    // Запретить разрыв строки таблицы при переходе на следующую страницу (<w:cantSplit/>)
    void set_cant_split(bool cant_split = true);
    [[nodiscard]] bool cant_split() const noexcept;

    // Высота строки таблицы (<w:trHeight w:val="..." w:hRule="..."/>)
    void set_height(double height_pt, RowHeightRule rule = RowHeightRule::AtLeast);
    [[nodiscard]] double height() const noexcept;
    [[nodiscard]] RowHeightRule height_rule() const noexcept;
};

// Таблица документа <w:tbl> (с поддержкой <w:tblGrid> и функций Таблиц Pro)
class Table {
    pugi::xml_node m_node;

public:
    Table() noexcept = default;
    explicit Table(pugi::xml_node node) noexcept : m_node(node) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::vector<TableRow> rows() const;
    TableRow add_row();

    [[nodiscard]] size_t row_count() const noexcept;
    [[nodiscard]] size_t column_count() const noexcept;
    [[nodiscard]] TableCell cell(size_t row_idx, size_t col_idx) const;

    // Управление сеткой колонок <w:tblGrid><w:gridCol w:w="..."/></w:tblGrid> и шириной ячеек
    void set_column_widths(const std::vector<double>& widths_pt);
    [[nodiscard]] std::vector<double> column_widths() const;

    // Общая ширина таблицы (<w:tblW>)
    void set_width(double width_pt, TableWidthType type = TableWidthType::Exact);
    [[nodiscard]] double width() const noexcept;
    [[nodiscard]] TableWidthType width_type() const noexcept;

    // Горизонтальное выравнивание таблицы на странице (<w:jc>)
    void set_alignment(Alignment align);
    [[nodiscard]] Alignment alignment() const noexcept;

    // Отступ таблицы от левого поля страницы (<w:tblInd>)
    void set_indent(double indent_pt);
    [[nodiscard]] double indent() const noexcept;

    // Внутренние отступы всех ячеек таблицы по умолчанию (<w:tblCellMar>)
    void set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    void set_default_cell_margins(const CellMargins& margins);
    [[nodiscard]] CellMargins default_cell_margins() const noexcept;

    // Управление границами таблицы (<w:tblBorders>)
    void set_borders(const Border& border);
    void set_border(BorderPosition pos, const Border& border);
    void clear_borders();

    // Высокоуровневое объединение ячеек по горизонтали, вертикали и прямоугольному диапазону
    void merge_cells_horizontal(size_t row, size_t start_col, size_t span);
    void merge_cells_vertical(size_t col, size_t start_row, size_t count);
    void merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col);
};

class Document;

// Полноценный контейнер верхнего или нижнего колонтитула (<w:hdr> / <w:ftr>)
class HeaderFooter {
    pugi::xml_node m_node;
    Document* m_document = nullptr;

public:
    HeaderFooter() noexcept = default;
    explicit HeaderFooter(pugi::xml_node node, Document* doc = nullptr) noexcept
        : m_node(node), m_document(doc) {}

    [[nodiscard]] pugi::xml_node raw_node() const noexcept { return m_node; }
    [[nodiscard]] bool is_valid() const noexcept { return static_cast<bool>(m_node); }
    explicit operator bool() const noexcept { return is_valid(); }

    [[nodiscard]] std::string text() const;
    void clear();

    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});

    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);

    // Добавление абзаца с динамической нумерацией (например, "Страница " / " из ")
    Paragraph add_page_number(Alignment align = Alignment::Right,
                              std::string_view prefix = "",
                              std::string_view infix = "",
                              std::string_view suffix = "",
                              const TextStyle& style = {});
};

using Header = HeaderFooter;
using Footer = HeaderFooter;

class Document {
    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    std::filesystem::path m_source_path;
    mutable ErrorInfo m_last_error_info;

    // Сохраненные DOM-деревья служебных пакетов OPC для предотвращения потери связей при редактировании
    pugi::xml_document m_rels_doc;
    bool m_has_rels_doc = false;

    pugi::xml_document m_content_types_doc;
    bool m_has_content_types_doc = false;

    pugi::xml_document m_settings_doc;
    bool m_has_settings_doc = false;

    struct EmbeddedMedia {
        std::string rel_id;
        std::string filename;
        std::string target_in_word;
        std::string archive_path;
        std::string content_type;
        std::string extension;
        std::vector<std::uint8_t> data;
        bool is_lazy_in_source = false; // Флаг потокового хранения в исходном архиве без загрузки в RAM
    };

    struct EmbeddedChart {
        std::string rel_id;
        std::string target_in_word;
        std::string archive_path;
        std::string xml_content;
    };

    struct EmbeddedHyperlink {
        std::string rel_id;
        std::string url;
    };

    struct HeaderFooterEntry {
        bool is_header = true;
        HeaderFooterType type = HeaderFooterType::Default;
        std::string rel_id;
        std::string filename;
        std::string archive_path;
        std::shared_ptr<pugi::xml_document> xml_doc;
    };

    std::vector<EmbeddedMedia> m_media;
    std::vector<EmbeddedChart> m_charts;
    std::vector<EmbeddedHyperlink> m_hyperlinks;
    std::vector<HeaderFooterEntry> m_header_footers;
    std::unordered_map<std::string, std::string> m_known_rels;
    std::size_t m_next_docpr_id = 100;
    bool m_different_odd_even = false;

    void ensure_namespaces();
    void set_error(ErrorCode code, std::string_view msg, std::string_view target = "", int sys_code = 0) const;

public:
    Document() = default;

    // Генератор уникальных идентификаторов для графических объектов и рисунков
    [[nodiscard]] std::size_t next_docpr_id() noexcept { return ++m_next_docpr_id; }

    // Получение описания последней ошибки при открытии или сохранении
    [[nodiscard]] std::string last_error() const noexcept { return m_last_error_info.message; }
    [[nodiscard]] ErrorCode last_error_code() const noexcept { return m_last_error_info.code; }
    [[nodiscard]] const ErrorInfo& last_error_info() const noexcept { return m_last_error_info; }

    // Открывает существующий .docx или создает базовую структуру нового документа в памяти
    bool open(const std::filesystem::path& file_path);
    void create_empty();

    // Полностью очищает содержимое тела документа (оставляя настройки страницы)
    void clear();

    // Разрыв страницы, колонки и вставка полностью пустой страницы
    void add_page_break();
    void add_break(BreakType type);
    void add_empty_page();

    // Вставка разрыва раздела (позволяет менять ориентацию Portrait <-> Landscape или колонки прямо внутри документа)
    void add_section_break(SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);
    void add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type = SectionBreakType::NextPage);

    // Генерация встроенной титульной страницы с выбором стиля
    void add_cover_page(const CoverPageData& data);

    // Управление цветом фона страницы (Page Background)
    void set_page_color(std::string_view hex_color);
    [[nodiscard]] std::string page_color() const;
    void clear_page_color();

    // Управление границами всей страницы (Page Borders)
    void set_page_borders(const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset = PageBorderOffset::Page);
    void clear_page_borders();

    // Управление ориентацией страницы (Portrait = Книжная, Landscape = Альбомная)
    void set_page_orientation(PageOrientation orientation);
    void set_portrait() { set_page_orientation(PageOrientation::Portrait); }
    void set_landscape() { set_page_orientation(PageOrientation::Landscape); }
    [[nodiscard]] PageOrientation page_orientation() const;
    [[nodiscard]] bool is_landscape() const { return page_orientation() == PageOrientation::Landscape; }
    [[nodiscard]] bool is_portrait() const { return page_orientation() == PageOrientation::Portrait; }

    // Управление размером страницы (холста)
    void set_page_size(PageSizePreset preset, PageOrientation orientation = PageOrientation::Portrait);
    void set_page_size(double width_pt, double height_pt, PageOrientation orientation = PageOrientation::Portrait);
    [[nodiscard]] PageSize page_size() const;

    // Управление полями страницы (Margins)
    void set_page_margins(PageMarginPreset preset);
    void set_page_margins(const PageMargins& margins);
    void set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt);
    [[nodiscard]] PageMargins page_margins() const;

    // Управление многоколоночным макетом (колонки)
    void set_columns(int count, double spacing_pt = 36.0, bool separator_line = false);
    void set_columns(const ColumnsConfig& config);
    [[nodiscard]] ColumnsConfig columns() const;

    // Водяной знак (подложка / Watermark)
    void set_watermark(const WatermarkOptions& options);
    void set_watermark(std::string_view text, std::string_view color_hex = "D9D9D9",
                       WatermarkLayout layout = WatermarkLayout::Diagonal);
    void clear_watermark();
    [[nodiscard]] bool has_watermark() const;

    // Работа с верхними и нижними колонтитулами
    Header header(HeaderFooterType type = HeaderFooterType::Default);
    Footer footer(HeaderFooterType type = HeaderFooterType::Default);
    [[nodiscard]] bool has_header(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    [[nodiscard]] bool has_footer(HeaderFooterType type = HeaderFooterType::Default) const noexcept;
    bool remove_header(HeaderFooterType type = HeaderFooterType::Default);
    bool remove_footer(HeaderFooterType type = HeaderFooterType::Default);

    // Особый колонтитул для первой страницы (титульного листа) и четных/нечетных страниц
    void set_different_first_page(bool different = true);
    [[nodiscard]] bool different_first_page() const noexcept;
    void set_different_odd_even_pages(bool different = true);
    [[nodiscard]] bool different_odd_even_pages() const noexcept;

    // Сохраняет документ в файл (перепаковывает архив)
    bool save(const std::filesystem::path& file_path = {}) const;

    // Быстрое извлечение всего сырого текста документа (включая таблицы)
    [[nodiscard]] std::string get_text() const;

    // Работа с абзацами
    [[nodiscard]] std::vector<Paragraph> paragraphs() const;
    Paragraph add_paragraph(std::string_view text = "", const TextStyle& style = {});
    Paragraph insert_paragraph_after(const Paragraph& target, std::string_view text = "", const TextStyle& style = {});
    bool remove_paragraph(const Paragraph& target);

    // Работа с гиперссылками
    TextRun add_hyperlink(Paragraph target_paragraph, std::string_view text, std::string_view url, const TextStyle& style = {});
    Paragraph add_hyperlink(std::string_view text, std::string_view url, const TextStyle& style = {}, Alignment align = Alignment::Left);
    [[nodiscard]] std::vector<HyperlinkInfo> hyperlinks() const;

    // Работа с таблицами
    [[nodiscard]] std::vector<Table> tables() const;
    Table add_table(size_t rows, size_t cols);
    bool remove_table(const Table& target);

    // Работа с изображениями (поддерживаются PNG, JPEG, BMP, GIF)
    bool add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px);
    Paragraph add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align = Alignment::Center);

    // Вставка картинки из памяти
    bool add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                               std::string_view extension, double width_px, double height_px);

    // Извлечение бинарных данных картинки из документа
    [[nodiscard]] std::vector<std::uint8_t> extract_image_data(std::string_view rel_id_or_archive_path) const;

    // Добавление отдельного абзаца с векторной фигурой
    Paragraph add_shape(const ShapeInfo& shape, Alignment align = Alignment::Center);

    // Добавление текстового поля отдельным блоком
    TextBox add_text_box(const TextBoxOptions& options = {}, Alignment align = Alignment::Center);

    // Добавление математического уравнения в отдельный абзац
    Equation add_equation(Alignment align = Alignment::Center);

    // Быстрое добавление символа в новый абзац
    Paragraph add_symbol(Symbol sym, const TextStyle& style = {}, Alignment align = Alignment::Left);

    // Работа с диаграммами и графиками
    bool add_chart(Paragraph target_paragraph, const ChartData& chart);
    Paragraph add_chart(const ChartData& chart, Alignment align = Alignment::Center);
    [[nodiscard]] std::vector<ChartInfo> charts() const;
    [[nodiscard]] ChartData extract_chart_data(std::string_view rel_id_or_archive_path) const;
};

} // namespace docxlite