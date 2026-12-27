#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "docxlite/export.hpp"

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
    DecompressionLimitExceeded, // Превышен лимит распаковки или обнаружена ZIP-бомба (аномальный коэффициент сжатия)
    SecurityViolation,          // Обнаружена попытка Path Traversal (выход за пределы архива) в связях OPC
    InvalidTableCoordinates,    // Выход за границы сетки таблицы или поврежденная структура <w:tblGrid>
    InvalidArgument,            // Переданы некорректные параметры (например, таблица 0x0 или матрица 0x0)
    UnknownError,               // Непредвиденная внутренняя ошибка
    NotAFile                    // Указанный путь — каталог, а не файл документа
};

// Расширенная информация о возникшей ошибке
struct ErrorInfo {
    ErrorCode code = ErrorCode::Success;
    std::string message;
    std::string target_path;
    int system_code = 0; // Код ошибки операционной системы (errno / GetLastError)
};

// Настраиваемые лимиты безопасности при чтении внешних архивов (защита от ZIP-бомб и DoS)
struct SecurityLimits {
    std::size_t max_single_part_bytes = 64ULL * 1024ULL * 1024ULL;  // Макс. размер одной распакованной XML-части (64 МБ)
    // Суммарный лимит распаковки в RAM. Внимание: квота расходуется на ВСЕ части архива,
    // включая медиафайлы (word/media/*), несмотря на имя max_total_xml_bytes
    std::size_t max_total_xml_bytes = 256ULL * 1024ULL * 1024ULL;
    // Ранний отказ при подозрительной степени сжатия отдельной части (эвристика быстрого выхода).
    // Жёсткие границы памяти задают max_single_part_bytes / max_total_xml_bytes: превышение любого
    // из них останавливает распаковку независимо от этого лимита. Значение 1050 взято выше
    // физического потолка DEFLATE (~1032:1), поэтому собственный вывод библиотеки всегда
    // переоткрывается с настройками по умолчанию: валидные XML-части с большими объёмами
    // повторяющегося текста легально достигают ~1000:1, а бомба с ratio выше 1032:1 невозможна
    // (такая запись могла бы получиться только подделкой метаданных, отсекаемой потоковой проверкой)
    double max_compression_ratio = 1050.0;
    std::size_t max_archive_entries = 10000;                        // Макс. количество файлов внутри ZIP-контейнера
};

// Информация о сноске или концевой сноске (word/footnotes.xml, word/endnotes.xml)
struct NoteInfo {
    int id = 0;
    std::string text;
    bool is_endnote = false;
};

// Информация о комментарии рецензирования (word/comments.xml)
struct CommentInfo {
    int id = 0;
    std::string author;
    std::string initials;
    std::string date_iso8601;
    std::string text;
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

// Параметры форматирования текста (порядок полей фиксирован для C++20 Designated Initializers)
struct TextStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    VerticalAlign vert_align = VerticalAlign::Baseline;
    double font_size_pt = 0.0;                 // Размер в пунктах (например, 14.0 -> в XML <w:sz w:val="28"/>)
    std::string color_hex;                     // Цвет текста в HEX без '#', например "FF0000"
    ThemeColor theme_color = ThemeColor::None; // Цвет из темы Office
    std::string theme_shade;                   // Тень темы в HEX (например "BF")
    std::string theme_tint;                    // Осветление темы в HEX (например "80")
    std::string font_family;                   // Имя шрифта, например "Times New Roman" или "Calibri"
    std::string highlight_color;               // Цвет маркера Word: "yellow", "green", "cyan", "magenta" и т.д.
    std::string background_hex;                // Фоновая заливка символов текста в HEX (shading)
    std::string style_id;                      // Именованный символьный стиль (<w:rStyle w:val="..."/>)
};

// Описание пользовательского именованного стиля абзаца или символов для word/styles.xml.
// Повторный вызов Document::add_style() с тем же style_id полностью пересобирает содержимое <w:style>:
// прошлые w:pPr / w:rPr заменяются новыми (пустой text_style убирает w:rPr), дети записываются
// в порядке XSD-схемы CT_Style.
struct StyleDefinition {
    std::string style_id;
    std::string name;
    std::string based_on = "Normal";           // Базовый стиль; для is_character_style = true значение "Normal"
                                               // не записывается (ECMA-376 §17.7.4.3: символьный стиль может
                                               // наследоваться только от другого символьного стиля)
    bool is_character_style = false;
    Alignment alignment = Alignment::Left;
    double space_before_pt = 0.0;
    double space_after_pt = 0.0;
    double line_spacing_multiplier = 1.15;
    TextStyle text_style{};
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

// Режимы расчета межстрочного интервала
enum class LineSpacingRule {
    Multiple, // Кратный (1.0, 1.15, 1.5, 2.0 строки)
    Exact,    // Точный в пунктах (например, ровно 18 пт)
    AtLeast   // Не менее указанного в пунктах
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

// Метаданные пакета документа (docProps/core.xml и docProps/app.xml).
// Значения ниже — заполнение по умолчанию для НОВОГО документа. После Document::open() поля,
// которых не было в файле, остаются пустыми (значения по умолчанию не подставляются),
// поэтому set_properties(properties()) не «восстанавливает» чужие метаданные.
//
// Переименована из DocumentProperties: winspool.h (входит в windows.h) определяет макрос
// DocumentProperties -> DocumentPropertiesA, из-за чего использование старого имени в любой
// единице трансляции, включающей windows.h, завершалось ошибкой линковки. Старое имя удалено
// (совместимого псевдонима нет — макрос сломал бы и его)
struct DocProperties {
    std::string title = "DocxLite Document";
    std::string subject;
    std::string author = "DocxLite";
    std::string keywords;
    std::string description;
    std::string last_modified_by = "DocxLite";
    int revision = 1;
    std::string category;
    std::string company = "DocxLite";
    std::string application = "DocxLite";
    std::string app_version = "1.0";
    std::string created_iso8601;
    std::string modified_iso8601;
};

// Информация о найденной гиперссылке (внешней r:id или внутренней w:anchor)
struct HyperlinkInfo {
    std::string text;
    std::string url;
    std::string relationship_id;
    std::string anchor;
    std::string tooltip;
};

// Информация о закладке внутри документа (<w:bookmarkStart w:id="..." w:name="..."/>)
struct BookmarkInfo {
    int id = 0;
    std::string name;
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

} // namespace docxlite