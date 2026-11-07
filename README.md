# DocxLite

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=c%2B%2B)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-2E7D32.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![Zero Dependencies](https://img.shields.io/badge/Dependencies-Zero%20External-brightgreen.svg)](#-внутреннее-устройство-и-гарантии-надежности)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

**Русский** | [English](README.en.md)

**DocxLite** — это быстрая, самодостаточная модульная C++20 библиотека для создания, чтения, анализа и модификации документов Microsoft Word (`.docx`) напрямую на уровне стандарта **ECMA-376 (Office Open XML)**.

В библиотеке нет внешних системных зависимостей, COM-объектов или привязки к установленному MS Office. Всё необходимое для разбора XML DOM (`pugixml`) и упаковки ZIP-контейнеров Open Packaging Conventions (`miniz`) уже встроено в исходное дерево проекта и собирается за секунды в виде легковесной статической библиотеки любым современным компилятором (GCC, Clang, MSVC).

---

## Оглавление

1. [Зачем нужен DocxLite](#-зачем-нужен-docxlite)
2. [Возможности библиотеки](#-возможности-библиотеки)
3. [Сборка и подключение к проекту](#-сборка-и-подключение-к-проекту)
4. [Подробное руководство по API](#-подробное-руководство-по-api)
   - [Базовый цикл: создание, чтение и сохранение](#1-базовый-цикл-создание-чтение-и-сохранение)
   - [Геометрия страницы, поля, рамки и мульти-секции](#2-геометрия-страницы-поля-рамки-и-мульти-секции)
   - [Колонтитулы, нумерация страниц, титульные листы и подложки](#3-колонтитулы-нумерация-страниц-титульные-листы-и-подложки)
   - [Абзацы, форматирование текста, спецсимволы и списки](#4-абзацы-форматирование-текста-спецсимволы-и-списки)
   - [Таблицы Pro: сетка, объединение ячеек и стилизация](#5-таблицы-pro-сетка-объединение-ячеек-и-стилизация)
   - [Математические формулы Office Math ML (OMML)](#6-математические-формулы-office-math-ml-omml)
   - [Изображения, векторные фигуры, TextBox и диаграммы](#7-изображения-векторные-фигуры-textbox-и-диаграммы)
5. [Обработка ошибок без исключений](#-обработка-ошибок-без-исключений)
6. [Внутреннее устройство и гарантии надежности](#-внутреннее-устройство-и-гарантии-надежности)
7. [Структура репозитория](#-структура-репозитория)

---

## Зачем нужен DocxLite

Большинство существующих решений для работы с `.docx` в C++ либо заброшены и умеют выводить только неформатированный текст, либо требуют тяжеловесных зависимостей (`libxml2`, `libzip`, `zlib`, `Boost`), либо представляют собой проприетарные коммерческие SDK.

**DocxLite** закрывает эту нишу:
* **Современный C++20**: Активное использование `std::format`, `<concepts>`, `std::span`, `std::string_view` и строгая RAII-модель работы с памятью и ресурсами.
* **Никакой боли со сборкой**: клонируете репозиторий или подключаете через `add_subdirectory` — проект сразу компилируется на Linux, macOS и Windows.
* **Строгое соблюдение схемы ECMA-376**: настольный Microsoft Word крайне чувствителен к порядку XML-тегов внутри `<w:pPr>`, `<w:tcPr>`, `<w:trPr>`, `<w:tblPr>` и `<w:sectPr>`, а также к наличию сетки `<w:tblGrid>`. `DocxLite` автоматически выстраивает узлы по XSD-последовательности стандарта, поэтому документы открываются чисто, без окон «В документе обнаружено нечитаемое содержимое».
* **Безопасное редактирование чужих документов**: при открытии существующего `.docx` библиотека сохраняет оригинальные деревья `word/_rels/document.xml.rels`, `[Content_Types].xml`, `word/settings.xml`, темы и стили, а встроенные картинки не распаковывает в оперативную память без запроса, перекидывая их потоково из архива в архив при сохранении (Zero-RAM Streaming).

---

## Возможности библиотеки

| Модуль | Что поддерживается |
| :--- | :--- |
| **Страница и разделы** | Форматы `A4`, `A3`, `A5`, `Letter`, `Legal`, `Executive` и произвольные размеры; книжная и альбомная ориентация; разрывы разделов (`NextPage`, `Continuous`, `EvenPage`, `OddPage`); многоколоночная верстка с разделительной линией; цвет фона листа и декоративные рамки страницы. |
| **Колонтитулы и подложки** | Верхние и нижние колонтитулы (`Default`, `FirstPage`, `EvenPages`); динамические поля `PAGE` и `NUMPAGES`; генератор титульных страниц (`Modern`, `Corporate`, `Minimalist`); нативные VML-подложки (Watermark) с настройкой прозрачности и наклона. |
| **Типографика и списки** | Шрифты, кегль, HEX-цвета и цвета тем Office (`ThemeColor` с `shade`/`tint`), жирный, курсив, подчеркивание, зачеркивание, верхний/нижний индексы (`Superscript`/`Subscript`), маркер (`highlight`), заливка текста и абзаца, индивидуальные рамки абзацев, отступы, интервалы, контроль висячих строк (`keepNext`, `keepLines`, `pageBreakBefore`), 9-уровневые маркированные и нумерованные списки. |
| **Таблицы Pro** | Автоматическая и ручная сетка `<w:tblGrid>`, точная и процентная ширина таблицы/ячеек, горизонтальное (`gridSpan`), вертикальное (`vMerge`) и прямоугольное (`merge_range`) объединение ячеек, повторяющиеся шапки (`tblHeader`), неразрывные строки (`cantSplit`), фиксированная высота строк, заливка, вертикальное выравнивание, индивидуальные границы и внутренние отступы ячеек (`tcMar`). |
| **Математика (OMML)** | Нативные формулы `<m:oMath>`: дроби, корни произвольной степени, верхние и нижние индексы, растягивающиеся скобки, определенные интегралы, суммы и матрицы `N × M`. |
| **Графика и диаграммы** | Вставка `PNG`, `JPEG`, `BMP`, `GIF` с диска или напрямую из памяти; векторные фигуры WordprocessingShape (`Rectangle`, `RoundedRectangle`, `Ellipse`, `Line`); текстовые блоков (`TextBox`) с поддержкой вложенных таблиц и списков; нативные диаграммы DrawingML (`Bar`, `Line`, `Pie`). |

---

## Сборка и подключение к проекту

### Требования
* Компилятор с поддержкой **C++20** (`GCC 10+`, `Clang 11+`, `MSVC 2019+`)
* **CMake** `3.20` или новее

### Сборка и запуск интеграционных тестов
```bash
git clone https://github.com/Masterhard1/DocxLite.git
cd DocxLite
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Запуск сквозного модульного и интеграционного теста
ctest --test-dir build --output-on-failure
```

### Подключение в ваш `CMakeLists.txt`
Достаточно положить папку `DocxLite` в ваш проект (или подключить через `FetchContent`) и слинковать цель `DocxLite`:

```cmake
add_subdirectory(external/DocxLite)
target_link_libraries(my_app PRIVATE DocxLite)
```

---

## Подробное руководство по API

Все классы и типы находятся в пространстве имен `docxlite` и подключаются единым зонтичным заголовком:
```cpp
#include <docxlite/docxlite.hpp> // Модульный API
// #include "DocxLite.hpp"       // Заголовок обратной совместимости для старых проектов
```

### 1. Базовый цикл: создание, чтение и сохранение

```cpp
docxlite::Document doc;

// Вариант А: создать новый чистый документ в памяти
doc.create_empty();

// Вариант Б: открыть существующий документ для чтения или модификации
if (!doc.open("input.docx")) {
    std::cerr << "Ошибка открытия: " << doc.last_error() << "\n";
    return;
}

// Быстрое извлечение всего текста документа (включая таблицы и формулы)
std::string all_text = doc.get_text();

// Добавляем новый контент в конец документа
doc.add_paragraph("Дополнительный абзац", {.bold = true, .font_size_pt = 12.0});

// Безопасное атомарное сохранение (исключающее потерю данных при сбоях)
if (!doc.save("output.docx")) {
    const auto& err = doc.last_error_info();
    std::cerr << "Ошибка сохранения [" << err.system_code << "]: " << err.message << "\n";
}
```

---

### 2. Геометрия страницы, поля, рамки и мульти-секции

Вы можете задавать параметры всей страницы, а также разбивать документ на независимые разделы (например, вставить широкую таблицу на альбомном листе посреди книжного отчета или переключить часть текста в две колонки):

```cpp
// Размер листа А4 и стандартные поля (25.4 мм со всех сторон)
doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
doc.set_page_margins(docxlite::PageMarginPreset::Normal);

// Или произвольные поля в пунктах (верх, низ, лево, право)
doc.set_page_margins(56.7, 56.7, 85.0, 42.5);

// Фоновый оттенок бумаги и двойная рамка по периметру листа
doc.set_page_color("FAFBFD");
doc.set_page_borders({
    .style = docxlite::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 20.0
}, docxlite::PageBorderOffset::Page);

// Переход на следующую страницу со сменой ориентации на АЛЬБОМНУЮ
doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);
doc.add_paragraph("Эта страница развернута горизонтально под широкую таблицу.");

// Возврат в книжную ориентацию и включение 2-колоночной верстки на текущей странице
doc.add_section_break(docxlite::PageOrientation::Portrait, docxlite::SectionBreakType::NextPage);
doc.add_section_break(docxlite::SectionBreakType::Continuous);
doc.set_columns(2, 24.0, /*separator_line=*/true);
```

---

### 3. Колонтитулы, нумерация страниц, титульные листы и подложки

```cpp
// Автоматическая генерация оформленного титульного листа (первая страница не будет иметь колонтитулов)
doc.add_cover_page({
    .title = "Архитектурная спецификация",
    .subtitle = "Система высокоскоростного документооборота",
    .author = "Отдел системной разработки",
    .organization = "Компания",
    .date = "Ноябрь 2026",
    .abstract_text = "Краткая аннотация документа с акцентной вертикальной линией.",
    .style = docxlite::CoverPageStyle::Modern
});

// Верхний колонтитул для основных страниц
auto hdr = doc.header(docxlite::HeaderFooterType::Default);
auto hp = hdr.add_paragraph("Конфиденциально — Экземпляр №1", {.italic = true, .color_hex = "595959"});
hp.set_alignment(docxlite::Alignment::Right);

// Нижний колонтитул с динамическими полями Word (PAGE и NUMPAGES)
auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
ftr.add_page_number(docxlite::Alignment::Center, "Страница ", " из ", "");

// Нативная полупрозрачная VML-подложка по диагонали листа
doc.set_watermark({
    .text = "ЧЕРНОВИК",
    .font_family = "Calibri",
    .color_hex = "D0D7DE",
    .opacity = 0.45,
    .layout = docxlite::WatermarkLayout::Diagonal
});
```

---

### 4. Абзацы, форматирование текста, спецсимволы и списки

`Paragraph` объединяет один или несколько форматированных фрагментов `TextRun`. При установке текста `TextRun` автоматически отслеживает начальные, конечные и множественные внутренние пробелы, выставляя атрибут `xml:space="preserve"`.

```cpp
// Заголовок 1-го уровня, который гарантированно не оторвется от следующего абзаца
auto h1 = doc.add_paragraph("Раздел 1. Технические требования");
h1.set_heading_level(1);
h1.set_keep_with_next(true);

// Смешанное форматирование внутри одного абзаца
auto p = doc.add_paragraph();
p.set_alignment(docxlite::Alignment::Justify);
p.set_spacing(/*before_pt=*/6.0, /*after_pt=*/8.0, /*line_multiplier=*/1.15);
p.set_indent(/*left_pt=*/0.0, /*right_pt=*/0.0, /*first_line_pt=*/24.0); // Красная строка

p.add_run("Температура плавления составляет ", {.font_family = "Calibri", .font_size_pt = 11.0});
p.add_run("1538 ", {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_symbol(docxlite::Symbol::Degree, {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_run("C ", {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_symbol(docxlite::Symbol::PlusMinus);
p.add_run(" 0.5%", {.italic = true});

// Выделение абзаца рамкой слева и фоновой заливкой (блок примечания / цитаты)
auto note = doc.add_paragraph("Важно: все размеры внутри OpenXML синхронизируются автоматически.");
note.set_shading("EEF2F7");
note.set_border(docxlite::BorderPosition::Left, {
    .style = docxlite::BorderStyle::Single,
    .size_pt = 3.0,
    .color_hex = "2E75B5",
    .space_pt = 8.0
});

// Многоуровневые списки (автоматически формируют word/numbering.xml)
auto item1 = doc.add_paragraph("Первый пункт маркированного списка");
item1.set_list(docxlite::ListType::Bulleted, /*level=*/0);

auto sub_item = doc.add_paragraph("Вложенный подпункт (уровень 1)");
sub_item.set_list(docxlite::ListType::Bulleted, /*level=*/1);
```

---

### 5. Таблицы Pro: сетка, объединение ячеек и стилизация

Модуль **Таблиц Pro** реализует полный набор инструментов верстки сложных отчетов:

* **`set_column_widths`**: формирует обязательный по стандарту узел `<w:tblGrid><w:gridCol w:w="..."/></w:tblGrid>` и синхронизирует ширины всех ячеек с учетом их `gridSpan`.
* **`merge_cells_horizontal(row, start_col, span)`**: объединяет ячейки по горизонтали, суммируя их ширину и удаляя поглощенные узлы `<w:tc>`.
* **`merge_cells_vertical(col, start_row, count)`**: расставляет теги `<w:vMerge w:val="restart"/>` и `<w:vMerge/>`.
* **`merge_range(top_row, left_col, bottom_row, right_col)`**: объединяет произвольный прямоугольный диапазон ячеек `R × C`.
* **Логическая адресация `cell(row, col)`**: автоматически учитывает `gridSpan` предшествующих ячеек в строке.

```cpp
auto tbl = doc.add_table(4, 4);
tbl.set_alignment(docxlite::Alignment::Center);
tbl.set_column_widths({140.0, 110.0, 110.0, 120.0});
tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);

// Оформление шапки таблицы
auto hdr_row = tbl.rows()[0];
hdr_row.set_header(true);     // Повторять шапку при переносе таблицы на новую страницу
hdr_row.set_cant_split(true); // Запретить разрыв строки между страницами
hdr_row.set_height(26.0, docxlite::RowHeightRule::AtLeast);

for (auto& cell : hdr_row.cells()) {
    cell.set_background_color("1F4E79");
    cell.set_vertical_alignment(docxlite::CellVerticalAlign::Center);
}

tbl.cell(0, 0).set_text("Отдел", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 1).set_text("Показатели (I и II полугодие)", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 3).set_text("Итог", {.bold = true, .color_hex = "FFFFFF"});

// Объединяем колонки 1 и 2 в первой строке под общий заголовок
tbl.merge_cells_horizontal(/*row=*/0, /*start_col=*/1, /*span=*/2);

// Объединяем прямоугольный блок 2x2 (строки 1..2, колонки 1..2)
tbl.cell(1, 1).set_text("Объединенный блок 2x2", {.italic = true});
tbl.cell(1, 1).set_background_color("FFF8E1");
tbl.cell(1, 1).set_vertical_alignment(docxlite::CellVerticalAlign::Center);
tbl.merge_range(/*top_row=*/1, /*left_col=*/1, /*bottom_row=*/2, /*right_col=*/2);

// Индивидуальная настройка конкретной ячейки
auto total_cell = tbl.cell(3, 3);
total_cell.set_text("100%", {.bold = true, .color_hex = "2E7D32"});
total_cell.set_no_wrap(true);
total_cell.set_border(docxlite::BorderPosition::Bottom, {
    .style = docxlite::BorderStyle::Double,
    .size_pt = 2.0,
    .color_hex = "1F4E79"
});
```

---

### 6. Математические формулы Office Math ML (OMML)

Класс `Equation` строит нативные математические выражения `<m:oMath>`, которые редактируются встроенным редактором формул Word:

```cpp
auto eq = doc.add_equation(docxlite::Alignment::Center);
eq.add_text("f(x) = ")
  .add_integral("0", "∞", "e")
  .add_superscript("", "-x²")
  .add_text(" dx + ")
  .add_summation("i=1", "n", "")
  .add_fraction("x_i", "i!")
  .add_text(" + ")
  .add_radical("1 + x²", "3")
  .add_text(" ⋅ ")
  .add_matrix(2, 2, {"a₁₁", "a₁₂", "a₂₁", "a₂₂"});
```

---

### 7. Изображения, векторные фигуры, TextBox и диаграммы

```cpp
// 1. Вставка изображения с диска или напрямую из буфера в памяти
doc.add_image("logo.png", /*width_px=*/180.0, /*height_px=*/60.0, docxlite::Alignment::Center);

auto p_img = doc.add_paragraph();
doc.add_image_from_memory(p_img, raw_bytes.data(), raw_bytes.size(), "png", 120.0, 80.0);

// 2. Независимый текстовый блок (TextBox) со скругленными углами и вложенной таблицей
auto tb = doc.add_text_box({
    .width_pt = 360.0,
    .height_pt = 95.0,
    .fill_color_hex = "F8F9FA",
    .border_color_hex = "2E75B5",
    .border_size_pt = 1.0,
    .rounded_corners = true,
    .internal_margin_pt = 8.0
});
tb.add_paragraph("Паспорт изделия", {.bold = true, .color_hex = "1F4E79"});
auto inner_tbl = tb.add_table(2, 2);
inner_tbl.cell(0, 0).set_text("Серия");
inner_tbl.cell(0, 1).set_text("DL-2026");

// 3. Нативная диаграмма DrawingML (Bar, Line, Pie)
docxlite::ChartData chart;
chart.title = "Динамика по кварталам";
chart.type = docxlite::ChartType::Bar;
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "План", .values = {100.0, 120.0, 140.0, 160.0}});
chart.series.push_back({.name = "Факт", .values = {108.0, 135.0, 152.0, 185.0}});
doc.add_chart(chart);
```

---

## Обработка ошибок без исключений

Внешний API `DocxLite` не выбрасывает C++ исключений при ошибках файловой системы или поврежденных входных данных. Все операции ввода-вывода возвращают `bool`, а полная диагностика (включая системный код `errno` / Windows error code) доступна через `last_error_info()`:

```cpp
if (!doc.save("report.docx")) {
    const docxlite::ErrorInfo& info = doc.last_error_info();
    std::cerr << "Код ошибки DocxLite: " << static_cast<int>(info.code) << "\n"
              << "Системный код ОС:    " << info.system_code << "\n"
              << "Целевой файл:        " << info.target_path << "\n"
              << "Описание:            " << info.message << "\n";
}
```
Если целевой файл `report.docx` в момент сохранения открыт и заблокирован в Microsoft Word, `DocxLite` не потеряет сформированный документ — он сохранит готовую копию в `report.docx.tmp` и укажет путь к ней в сообщении об ошибке.

---

## Внутреннее устройство и гарантии надежности

1. **Строгий XSD-порядок тегов (`sort_pPr`, `sort_tcPr`, `sort_trPr`, `sort_tblPr`, `sort_sect_pr`)**  
   По стандарту ECMA-376 большинство контейнеров свойств являются строгими последовательностями (`xsd:sequence`). В `DocxLite` вы можете вызывать методы в любом удобном порядке — библиотека автоматически отсортирует узлы согласно схеме, используя эффективные внутренние C++20 концепты и лямбды ранжирования.
2. **Сохранение графа связей OPC при редактировании**  
   При вызове `open()` библиотека парсит и сохраняет DOM-деревья `word/_rels/document.xml.rels`, `[Content_Types].xml` и `word/settings.xml`. При последующем вызове `save()` новые связи аккуратно добавляются (upsert) в существующие деревья.
3. **Потоковая работа с медиафайлами (`Zero-RAM Media Streaming`)**  
   Открытие документа с сотнями мегабайт встроенных иллюстраций происходит мгновенно: `DocxLite` регистрирует только метаданные связей `rId`, а при сохранении копирует бинарные потоки изображений напрямую из исходного ZIP-контейнера в целевой средствами `mz_zip_writer_add_from_zip_reader`.

---

## Структура репозитория

```text
DocxLite/
├── include/docxlite/       # Публичные модульные заголовки C++20 API
│   ├── docxlite.hpp        # Единый зонтичный заголовок (Umbrella Header)
│   ├── types.hpp           # Перечисления, структуры параметров и коды ошибок
│   ├── text_run.hpp        # Форматирование текстовых фрагментов
│   ├── objects.hpp         # TextBox и математические формулы Equation (OMML)
│   ├── paragraph.hpp       # Управление абзацами, списками и отступами
│   ├── table.hpp           # Движок «Таблицы Pro» (TableCell, TableRow, Table)
│   ├── header_footer.hpp   # Колонтитулы и нумерация страниц
│   └── document.hpp        # Класс Document (I/O, архитектура OPC, медиа)
├── src/                    # Модули реализации (*.cpp)
│   ├── detail/             # Приватное ядро: XSD-сортировщики и RAII-ZIP обертки
│   └── DocxLite.hpp        # Тонкий заголовок обратной совместимости
├── vendor/                 # Встроенные Zero-External зависимости: pugixml и miniz
├── main.cpp                # Комплексный демонстрационный и интеграционный тест
└── CMakeLists.txt          # Конфигурация модульной статической сборки
```