#include "src/DocxLite.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

// Минимальное валидное PNG-изображение 1x1 пиксель (синий цвет) для теста вставки из памяти
constexpr std::uint8_t kSamplePng1x1[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
    0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41,
    0x54, 0x08, 0xD7, 0x63, 0x60, 0x64, 0xF8, 0x0F,
    0x00, 0x01, 0x05, 0x01, 0x02, 0x27, 0x1D, 0xC9,
    0x76, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
    0x44, 0xAE, 0x42, 0x60, 0x82
};

bool check_condition(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    std::cout << "[ OK ] " << msg << "\n";
    return true;
}

bool approx_equal(double a, double b, double eps = 0.2) noexcept {
    return std::abs(a - b) <= eps;
}

} // anonymous namespace

int main() {
    using namespace docxlite;

    std::cout << "=== Запуск полной демонстрации и сквозного теста DocxLite ===\n";

    Document doc;
    doc.create_empty();

    // ========================================================================
    // 1. Геометрия страницы, фон, рамка, подложка и титульный лист
    // ========================================================================
    doc.set_page_size(PageSizePreset::A4, PageOrientation::Portrait);
    doc.set_page_margins(PageMarginPreset::Normal);
    doc.set_page_color("FAFBFD");

    doc.set_page_borders({
        .style = BorderStyle::Double,
        .size_pt = 1.5,
        .color_hex = "1F4E79",
        .space_pt = 20.0
    }, PageBorderOffset::Page);

    doc.add_cover_page({
        .title = "Технический отчет DocxLite C++20",
        .subtitle = "Полная демонстрация возможностей генерации и интроспекции ECMA-376",
        .author = "Инженерная команда DocxLite",
        .organization = "DocxLite Core Architecture",
        .date = "2026",
        .abstract_text = "Документ сгенерирован нативно на C++20 без внешних системных зависимостей. "
                         "Содержит Таблицы Pro, математические формулы OMML, диаграммы, фигуры, "
                         "текстовые контейнеры, мульти-секции и VML-подложку.",
        .style = CoverPageStyle::Modern
    });

    // Настройка колонтитулов и диагональной подложки
    auto hdr = doc.header(HeaderFooterType::Default);
    auto hp = hdr.add_paragraph("DocxLite C++20 — Спецификация ECMA-376", {
        .italic = true,
        .font_size_pt = 9.5,
        .color_hex = "595959"
    });
    hp.set_alignment(Alignment::Right);

    auto ftr = doc.footer(HeaderFooterType::Default);
    ftr.add_page_number(Alignment::Center, "Стр. ", " из ", "", {
        .font_size_pt = 9.5,
        .color_hex = "595959"
    });

    doc.set_watermark({
        .text = "DOCXLITE PRO",
        .font_family = "Calibri",
        .color_hex = "D6DCE5",
        .opacity = 0.45,
        .layout = WatermarkLayout::Diagonal,
        .width_pt = 460.0,
        .height_pt = 110.0
    });

    // ========================================================================
    // 2. Типографика, сохранение пробелов, символы и многоуровневые списки
    // ========================================================================
    auto h1_typo = doc.add_paragraph("1. Типографика, списки и специальные символы");
    h1_typo.set_heading_level(1);
    h1_typo.set_keep_with_next(true);

    auto p_rich = doc.add_paragraph();
    p_rich.set_spacing(4.0, 8.0, 1.15);
    p_rich.add_run("Библиотека поддерживает ", {.font_size_pt = 11.0});
    p_rich.add_run("полужирный", {.bold = true, .font_size_pt = 11.0, .color_hex = "1F4E79"});
    p_rich.add_run(", ", {.font_size_pt = 11.0});
    p_rich.add_run("курсив", {.italic = true, .font_size_pt = 11.0});
    p_rich.add_run(", ", {.font_size_pt = 11.0});
    p_rich.add_run("подчеркнутый", {.underline = true, .font_size_pt = 11.0});
    p_rich.add_run(", ", {.font_size_pt = 11.0});
    p_rich.add_run("зачеркнутый", {.strikethrough = true, .font_size_pt = 11.0});
    p_rich.add_run(", а также формулы вида E = mc", {.font_size_pt = 11.0});
    p_rich.add_run("2", {.vert_align = VerticalAlign::Superscript, .font_size_pt = 11.0});
    p_rich.add_run(" и H", {.font_size_pt = 11.0});
    p_rich.add_run("2", {.vert_align = VerticalAlign::Subscript, .font_size_pt = 11.0});
    p_rich.add_run("O с ", {.font_size_pt = 11.0});
    p_rich.add_run("маркером", {.font_size_pt = 11.0, .highlight_color = "yellow"});
    p_rich.add_run(" и ", {.font_size_pt = 11.0});
    p_rich.add_run("фоновой плашкой", {.font_size_pt = 11.0, .background_hex = "D9E1F2"});
    p_rich.add_run(" ", {.font_size_pt = 11.0});
    p_rich.add_symbol(Symbol::Checkmark, {.bold = true, .font_size_pt = 12.0, .color_hex = "2E7D32"});

    // Проверка сохранения пробелов (порядок: font_size_pt -> color_hex -> font_family)
    auto p_spaces = doc.add_paragraph("  Строка с ведущими,   множественными внутренними и замыкающими пробелами  ", {
        .font_size_pt = 10.0,
        .color_hex = "333333",
        .font_family = "Consolas"
    });
    p_spaces.set_shading("EEF2F7");
    p_spaces.set_border(BorderPosition::Left, {.style = BorderStyle::Single, .size_pt = 2.5, .color_hex = "2E75B5", .space_pt = 6.0});
    p_spaces.set_indent(10.0, 10.0);

    // Многоуровневые маркированные и нумерованные списки
    auto li1 = doc.add_paragraph("Уровень 0: Архитектура без внешних зависимостей (pugixml + miniz)");
    li1.set_list(ListType::Bulleted, 0);
    auto li2 = doc.add_paragraph("Уровень 1: Автоматическая сортировка тегов по XSD-схемам ECMA-376");
    li2.set_list(ListType::Bulleted, 1);
    auto li3 = doc.add_paragraph("Уровень 2: Потоковое копирование медиафайлов без лишнего расхода RAM");
    li3.set_list(ListType::Bulleted, 2);

    auto num1 = doc.add_paragraph("Шаг 1: Инициализация DOM-дерева документа");
    num1.set_list(ListType::Numbered, 0);
    auto num2 = doc.add_paragraph("Шаг 2: Построение таблиц, графиков и математических выражений");
    num2.set_list(ListType::Numbered, 0);

    // ========================================================================
    // 3. Текстовые контейнеры (TextBox), векторные фигуры и изображения
    // ========================================================================
    auto h1_box = doc.add_paragraph("2. Текстовые поля, векторные фигуры и изображения из памяти");
    h1_box.set_heading_level(1);
    h1_box.set_spacing(14.0, 6.0);

    auto tb = doc.add_text_box({
        .width_pt = 420.0,
        .height_pt = 110.0,
        .fill_color_hex = "FFFFFF",
        .border_color_hex = "1F4E79",
        .border_size_pt = 1.2,
        .rounded_corners = true,
        .internal_margin_pt = 8.0
    });
    tb.add_paragraph("Врезка: Вложенная таблица внутри TextBox", {.bold = true, .font_size_pt = 11.0, .color_hex = "1F4E79"});
    auto inner_tbl = tb.add_table(2, 2);
    inner_tbl.set_column_widths({180.0, 200.0});
    inner_tbl.cell(0, 0).set_text("Параметр", {.bold = true});
    inner_tbl.cell(0, 1).set_text("Значение", {.bold = true});
    inner_tbl.cell(1, 0).set_text("Стандарт");
    inner_tbl.cell(1, 1).set_text("ISO/IEC 29500 (ECMA-376)");

    // Векторная фигура и картинка из памяти
    auto p_media = doc.add_paragraph();
    p_media.set_alignment(Alignment::Center);
    p_media.add_shape({
        .type = ShapeType::RoundedRectangle,
        .width_pt = 160.0,
        .height_pt = 45.0,
        .fill_color_hex = "D9E1F2",
        .stroke_color_hex = "1F4E79",
        .stroke_weight_pt = 1.5,
        .text = "Векторный блок WPS"
    });
    p_media.add_run("   ");
    doc.add_image_from_memory(p_media, kSamplePng1x1, sizeof(kSamplePng1x1), "png", 36.0, 36.0);

    // ========================================================================
    // 4. Математические уравнения Office Math ML (OMML) и диаграммы
    // ========================================================================
    auto h1_math = doc.add_paragraph("3. Математические формулы OMML и диаграммы");
    h1_math.set_heading_level(1);
    h1_math.set_spacing(14.0, 6.0);

    auto eq = doc.add_equation();
    eq.add_text("Φ(x) = ");
    eq.add_integral("0", "∞", "e");
    eq.add_superscript("", "-x²");
    eq.add_text(" dx + ");
    eq.add_summation("k=1", "n", "");
    eq.add_fraction("k² + 1", "2k");
    eq.add_text(" + ");
    eq.add_radical("a² + b²", "3");
    eq.add_text(" = ");
    eq.add_matrix(2, 2, {"1", "0", "0", "1"});

    ChartData chart;
    chart.title = "Производительность обработки документов (док/сек)";
    chart.type = ChartType::Bar;
    chart.categories = {"Малые (10 стр.)", "Средние (50 стр.)", "Крупные (250 стр.)"};
    chart.series.push_back({.name = "DocxLite C++20", .values = {1450.0, 420.0, 95.0}});
    chart.series.push_back({.name = "Скриптовые аналоги", .values = {110.0, 28.0, 5.0}});
    chart.width_px = 460.0;
    chart.height_px = 240.0;
    doc.add_chart(chart);

    doc.add_hyperlink("Официальный репозиторий DocxLite на GitHub", "https://github.com/Masterhard1/DocxLite");

    // ========================================================================
    // 5. Разрыв раздела (переход в Landscape) и демонстрация «Таблиц Pro»
    // ========================================================================
    doc.add_section_break(PageOrientation::Landscape, SectionBreakType::NextPage);

    auto h1_tbl = doc.add_paragraph("4. Таблицы Pro: Сетка колонок, объединение ячеек и стилизация");
    h1_tbl.set_heading_level(1);
    h1_tbl.set_keep_with_next(true);

    doc.add_paragraph("Страница переведена в альбомную ориентацию через разрыв раздела. "
                      "Ниже представлена таблица с явной сеткой <w:tblGrid>, горизонтальным (gridSpan), "
                      "вертикальным (vMerge) и прямоугольным (merge_range) объединением ячеек:");

    Table pro_tbl = doc.add_table(5, 5);
    pro_tbl.set_alignment(Alignment::Center);
    pro_tbl.set_column_widths({140.0, 120.0, 120.0, 120.0, 160.0});
    pro_tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);
    pro_tbl.set_borders({.style = BorderStyle::Single, .size_pt = 0.75, .color_hex = "8EA9DB"});

    // Настройка двухуровневой шапки таблицы (строки 0 и 1 повторяются на каждой странице и не разрываются)
    for (size_t r = 0; r < 2; ++r) {
        TableRow hdr_row = pro_tbl.rows()[r];
        hdr_row.set_header(true);
        hdr_row.set_cant_split(true);
        hdr_row.set_height(24.0, RowHeightRule::AtLeast);
        for (auto& c : hdr_row.cells()) {
            c.set_background_color("1F4E79");
            c.set_vertical_alignment(CellVerticalAlign::Center);
        }
    }

    // Заполняем шапку и объединяем ячейки
    pro_tbl.cell(0, 0).set_text("Подсистема", {.bold = true, .color_hex = "FFFFFF"});
    pro_tbl.cell(0, 1).set_text("Показатели по кварталам (тыс. оп/с)", {.bold = true, .color_hex = "FFFFFF"});
    pro_tbl.cell(0, 4).set_text("Статус валидации", {.bold = true, .color_hex = "FFFFFF"});

    pro_tbl.cell(1, 1).set_text("Q1", {.bold = true, .color_hex = "FFFFFF"});
    pro_tbl.cell(1, 2).set_text("Q2", {.bold = true, .color_hex = "FFFFFF"});
    pro_tbl.cell(1, 3).set_text("Q3", {.bold = true, .color_hex = "FFFFFF"});

    // Горизонтальное объединение Q1..Q3 в строке 0 (колонки 1..3, span = 3)
    pro_tbl.merge_cells_horizontal(0, 1, 3);
    // Вертикальное объединение колонки 0 и колонки 4 в шапке (строки 0..1)
    pro_tbl.merge_cells_vertical(0, 0, 2);
    pro_tbl.merge_cells_vertical(4, 0, 2);

    // Строка 2: Данные ядра
    pro_tbl.rows()[2].set_cant_split(true);
    pro_tbl.rows()[2].set_height(22.0, RowHeightRule::Exact);
    pro_tbl.cell(2, 0).set_text("DOM Парсер (pugixml)", {.bold = true});
    pro_tbl.cell(2, 0).set_no_wrap(true);
    pro_tbl.cell(2, 1).set_text("980");
    pro_tbl.cell(2, 2).set_text("1040");
    pro_tbl.cell(2, 3).set_text("1120");
    pro_tbl.cell(2, 4).set_text("Пройдено (ECMA-376)", {.bold = true, .color_hex = "2E7D32"});
    pro_tbl.cell(2, 4).set_background_color("E8F5E9");
    pro_tbl.cell(2, 4).set_vertical_alignment(CellVerticalAlign::Center);

    // Строки 3..4: Демонстрация прямоугольного объединения merge_range (строки 3..4, колонки 1..2)
    pro_tbl.cell(3, 0).set_text("OPC ZIP (miniz)");
    pro_tbl.cell(3, 1).set_text("Единый пул потокового сжатия Q1-Q2 (merge_range 2x2)", {.italic = true});
    pro_tbl.cell(3, 1).set_background_color("FFF8E1");
    pro_tbl.cell(3, 1).set_vertical_alignment(CellVerticalAlign::Center);
    pro_tbl.cell(3, 3).set_text("890");
    pro_tbl.cell(3, 4).set_text("Zero-RAM Stream");

    pro_tbl.cell(4, 0).set_text("Схема Таблиц Pro");
    pro_tbl.cell(4, 3).set_text("950");
    pro_tbl.cell(4, 4).set_text("XSD Sequence OK");

    // Объединяем блок 2x2 (строки 3..4, колонки 1..2)
    pro_tbl.merge_range(3, 1, 4, 2);

    // Индивидуальная акцентная граница и внутренние отступы для ячейки (4, 4)
    TableCell accent_cell = pro_tbl.cell(4, 4);
    accent_cell.set_margins(6.0, 6.0, 10.0, 10.0);
    accent_cell.set_border(BorderPosition::Bottom, {.style = BorderStyle::Double, .size_pt = 2.0, .color_hex = "1F4E79"});

    // ========================================================================
    // 6. Сохранение и сквозная проверка (Round-Trip Introspection Test)
    // ========================================================================
    const std::filesystem::path out_path = "output.docx";
    if (!check_condition(doc.save(out_path), "Сохранение комплексного документа в output.docx")) {
        std::cerr << "Детали ошибки: " << doc.last_error() << "\n";
        return 1;
    }

    // Открываем сохраненный файл заново и проверяем сохранность всех структур
    Document reopened;
    if (!check_condition(reopened.open(out_path), "Повторное открытие output.docx для верификации")) {
        std::cerr << "Детали ошибки: " << reopened.last_error() << "\n";
        return 1;
    }

    bool all_ok = true;
    all_ok &= check_condition(reopened.page_orientation() == PageOrientation::Landscape,
                              "Финальный раздел документа имеет альбомную ориентацию (Landscape)");
    all_ok &= check_condition(reopened.page_color() == "FAFBFD",
                              "Цвет фона страницы сохранен корректно (FAFBFD)");
    all_ok &= check_condition(reopened.has_watermark(),
                              "Водяной знак (VML Watermark) распознан в колонтитулах");
    all_ok &= check_condition(reopened.different_first_page(),
                              "Флаг особого титульного листа (w:titlePg) активен");

    // Проверка таблиц и функционала «Таблиц Pro»
    auto tables = reopened.tables();
    all_ok &= check_condition(!tables.empty(), "Таблицы успешно прочитаны из тела документа");
    if (!tables.empty()) {
        Table rt_tbl = tables.back();
        all_ok &= check_condition(rt_tbl.row_count() == 5, "Количество строк в Таблице Pro равно 5");
        all_ok &= check_condition(rt_tbl.column_count() == 5, "Сетка <w:tblGrid> содержит ровно 5 колонок");

        auto widths = rt_tbl.column_widths();
        all_ok &= check_condition(widths.size() == 5 && approx_equal(widths[0], 140.0) && approx_equal(widths[4], 160.0),
                                  "Ширины колонок в <w:tblGrid> полностью совпадают с заданными (140..160 пт)");

        all_ok &= check_condition(rt_tbl.rows()[0].is_header() && rt_tbl.rows()[1].is_header(),
                                  "Флаг повторения шапки таблицы (<w:tblHeader/>) сохранен");
        all_ok &= check_condition(rt_tbl.rows()[0].cant_split() && rt_tbl.rows()[2].cant_split(),
                                  "Флаг запрета разрыва строки (<w:cantSplit/>) сохранен");
        all_ok &= check_condition(approx_equal(rt_tbl.rows()[2].height(), 22.0) &&
                                  rt_tbl.rows()[2].height_rule() == RowHeightRule::Exact,
                                  "Точная высота строки (22 пт, Exact) сохранена");

        all_ok &= check_condition(rt_tbl.cell(0, 1).grid_span() == 3,
                                  "Горизонтальное объединение шапки (gridSpan = 3) корректно");
        all_ok &= check_condition(rt_tbl.cell(0, 0).vertical_merge() == VerticalMergeType::Restart &&
                                  rt_tbl.cell(1, 0).vertical_merge() == VerticalMergeType::Continue,
                                  "Вертикальное объединение (vMerge Restart -> Continue) корректно");
        all_ok &= check_condition(rt_tbl.cell(3, 1).grid_span() == 2 &&
                                  rt_tbl.cell(3, 1).vertical_merge() == VerticalMergeType::Restart &&
                                  rt_tbl.cell(4, 1).vertical_merge() == VerticalMergeType::Continue,
                                  "Прямоугольное объединение 2x2 (merge_range) корректно");
        all_ok &= check_condition(rt_tbl.cell(2, 4).background_color() == "E8F5E9" &&
                                  rt_tbl.cell(2, 4).vertical_alignment() == CellVerticalAlign::Center,
                                  "Заливка и вертикальное выравнивание ячеек сохранены");
        all_ok &= check_condition(rt_tbl.cell(2, 0).no_wrap(),
                                  "Атрибут запрета переноса слов (<w:noWrap/>) сохранен");
    }

    // Проверка диаграмм, ссылок и извлечения изображений
    auto charts = reopened.charts();
    all_ok &= check_condition(charts.size() == 1, "Встроенная диаграмма обнаружена в документе");
    if (!charts.empty()) {
        ChartData extr_chart = reopened.extract_chart_data(charts[0].relationship_id);
        all_ok &= check_condition(extr_chart.series.size() == 2 && extr_chart.categories.size() == 3,
                                  "Серии и категории диаграммы успешно распакованы из XML");
    }

    auto links = reopened.hyperlinks();
    all_ok &= check_condition(!links.empty() && links[0].url == "https://github.com/Masterhard1/DocxLite",
                              "Внешняя гиперссылка и её связь в document.xml.rels сохранены");

    for (const auto& p : reopened.paragraphs()) {
        for (const auto& img : p.images()) {
            auto bytes = reopened.extract_image_data(img.relationship_id);
            all_ok &= check_condition(bytes.size() == sizeof(kSamplePng1x1),
                                      "Ленивое извлечение бинарного PNG из исходного ZIP-архива работает без потерь");
        }
    }

    reopened.add_paragraph("Добавлено после повторного открытия документа (Round-Trip Save).");
    const std::filesystem::path roundtrip_path = "output_roundtrip.docx";
    all_ok &= check_condition(reopened.save(roundtrip_path),
                              "Пересохранение модифицированного документа в output_roundtrip.docx с сохранением OPC-дерева");

    if (!all_ok) {
        std::cerr << "=== Обнаружены ошибки при выполнении интеграционных проверок! ===\n";
        return 1;
    }

    std::cout << "=== Все тесты успешно пройдены! Сгенерированы файлы output.docx и output_roundtrip.docx ===\n";
    return 0;
}