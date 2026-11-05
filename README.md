# DocxLite 📄⚡

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-success.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Zero Dependencies](https://img.shields.io/badge/Dependencies-Bundled-brightgreen.svg)](#)

**DocxLite** — высокопроизводительная, легковесная C++20 библиотека для создания, чтения и модификации документов Microsoft Word (`.docx`) без внешних системных зависимостей и необходимости установки MS Office.

Библиотека спроектирована с упором на строгую валидность по стандарту **ECMA-376 (Office Open XML)**, минимальное количество аллокаций памяти (zero-copy `std::string_view`), атомарную запись на диск и чистый современный C++ API.

---

## 📌 Содержание

1. [Ключевые преимущества](#-ключевые-преимущества)
2. [Быстрый старт и сборка](#-быстрый-старт-и-сборка)
3. [Полное руководство по API](#-полное-руководство-по-api)
   - [Создание, открытие и сохранение документа](#1-создание-открытие-и-сохранение-документа)
   - [Форматирование текста и абзацев](#2-форматирование-текста-и-абзацев)
   - [Заголовки и многоуровневые списки](#3-заголовки-и-многоуровневые-списки)
   - [Верстка страницы, ориентация и разрывы](#4-верстка-страницы-ориентация-и-разрывы)
   - [Колонтитулы, нумерация и подложка (Watermark)](#5-колонтитулы-нумерация-и-подложка-watermark)
   - [Таблицы](#6-таблицы)
   - [Текстовые блоки (TextBox) и векторные фигуры (Shape)](#7-текстовые-блоки-textbox-и-векторные-фигуры-shape)
   - [Изображения (из файла и памяти)](#8-изображения-из-файла-и-памяти)
   - [Диаграммы и графики (Charts)](#9-диаграммы-и-графики-charts)
   - [Математические формулы (Office Math ML)](#10-математические-формулы-office-math-ml)
   - [Гиперссылки и спецсимволы](#11-гиперссылки-и-спецсимволы)
   - [Титульные страницы (Cover Pages)](#12-титульные-страницы-cover-pages)
4. [Обработка ошибок и диагностика](#-обработка-ошибок-и-диагностика)
5. [Архитектура и гарантии OpenXML](#-архитектура-и-гарантии-openxml)
6. [Дорожная карта (Roadmap)](#-дорожная-карта-roadmap)

---

## 🎯 Ключевые преимущества

* **Никаких внешних зависимостей (`Zero External Dependencies`)**: В проект уже встроены проверенные библиотеки `pugixml` (парсинг и DOM-генерация XML) и `miniz` (работа с ZIP-контейнером).
* **100% совместимость с настольным Microsoft Word**: Автоматическая сортировка дочерних узлов в `<w:pPr>`, `<w:sectPr>`, `<w:pgBorders>` и `<wp:inline>` исключает ошибку *"Ошибка Word при попытке открытия файла"*.
* **Безопасность файлового ввода-вывода**: Сохранение выполняется атомарно через временный `.tmp` файл с поддержкой Unicode-путей (`std::filesystem::path` / `_wfopen` на Windows) и защитой от повреждения документа, если целевой файл открыт и заблокирован в Word.
* **Современный C++20 стиль**: Использование Designated Initializers (`.bold = true, .color_hex = "1F4E79"`), `std::string_view`, RAII-оберток над ZIP-потоками и отсутствие исключений в пользу детальных кодов ошибок `ErrorInfo`.

---

## 🚀 Быстрый старт и сборка

### Требования
* Компилятор с поддержкой **C++20** (GCC 10+, Clang 11+, MSVC 2019+)
* **CMake** 3.20 или выше

### Сборка через консоль
```bash
git clone https://github.com/Masterhard1/DocxLite.git
cd DocxLite
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Подключение в свой CMake-проект
Добавьте папку `DocxLite` в ваш проект и подключите через `add_subdirectory`:
```cmake
add_subdirectory(external/DocxLite)
target_link_libraries(your_app PRIVATE DocxLite)
```

---

## 📖 Полное руководство по API

### 1. Создание, открытие и сохранение документа
```cpp
#include "src/DocxLite.hpp"

docxlite::Document doc;

// Создание нового пустого документа
doc.create_empty();

// ИЛИ открытие существующего .docx для чтения и модификации
if (!doc.open("template.docx")) {
    std::cerr << doc.last_error() << "\n";
}

// Извлечение всего текста документа (включая таблицы)
std::string plain_text = doc.get_text();

// Сохранение изменений
doc.save("result.docx");
```

---

### 2. Форматирование текста и абзацев
Каждый абзац (`Paragraph`) состоит из одного или нескольких стилевых прогонов (`TextRun`).

```cpp
// Создание абзаца с единым стилем
auto p = doc.add_paragraph("Основной текст с ", {
    .font_size_pt = 12.0,
    .font_family = "Calibri"
});

// Добавление фрагментов с разным форматированием в тот же абзац
p.add_run("жирным акцентом, ", {.bold = true, .color_hex = "1F4E79"});
p.add_run("выделением маркером ", {.highlight_color = "yellow"});
p.add_run("и системным цветом темы.", {
    .italic = true,
    .theme_color = docxlite::ThemeColor::Accent1,
    .theme_shade = "BF"
});

// Верхний и нижний индексы (степени и химические формулы)
p.add_run(" H");
p.add_run("2", {.vert_align = docxlite::VerticalAlign::Subscript});
p.add_run("O, x");
p.add_run("2", {.vert_align = docxlite::VerticalAlign::Superscript});

// Настройка выравнивания, отступов и интервалов абзаца
p.set_alignment(docxlite::Alignment::Justify);
p.set_indent(0.0, 0.0, 28.35); // Красная строка 1 см (28.35 пт)
p.set_spacing(6.0, 6.0, 1.15); // 6 пт до, 6 пт после, межстрочный 1.15

// Фоновая заливка и рамка вокруг абзаца (например, блок цитаты или предупреждения)
auto quote = doc.add_paragraph("Важное примечание к разделу документации.");
quote.set_shading("F2F4F8");
quote.set_border(docxlite::BorderPosition::Left, {
    .style = docxlite::BorderStyle::Single,
    .size_pt = 3.0,
    .color_hex = "2E75B5",
    .space_pt = 8.0
});
```

---

### 3. Заголовки и многоуровневые списки
Библиотека автоматически генерирует стили `Heading 1` – `Heading 6` в `word/styles.xml` и схему списков в `word/numbering.xml`.

```cpp
// Заголовок 1-го уровня
auto h1 = doc.add_paragraph("1. Архитектура системы");
h1.set_heading_level(1);
h1.set_keep_with_next(true); // Не отрывать заголовок от следующего абзаца

// Маркированный список (уровни вложенности 0..8)
auto b1 = doc.add_paragraph("Серверный модуль");
b1.set_list(docxlite::ListType::Bulleted, 0);

auto b2 = doc.add_paragraph("Пул соединений БД");
b2.set_list(docxlite::ListType::Bulleted, 1); // Подуровень

// Нумерованный список
auto n1 = doc.add_paragraph("Инициализация контекста");
n1.set_list(docxlite::ListType::Numbered, 0);
```

---

### 4. Верстка страницы, ориентация и разрывы

#### Размер листа, поля и ориентация всего документа:
```cpp
// Установка формата A4 и книжной ориентации
doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);

// Быстрое переключение ориентации
doc.set_landscape(); // Альбомная
doc.set_portrait();  // Книжная

// Поля страницы (Normal, Narrow, Moderate, Wide или свои в пт)
doc.set_page_margins(docxlite::PageMarginPreset::Normal);
doc.set_page_margins(56.7, 56.7, 85.0, 42.5); // ГОСТ: верх/низ 2см, лево 3см, право 1.5см

// Цвет листа бумаги и рамка по периметру страницы
doc.set_page_color("F8F9FA");
doc.set_page_borders({
    .style = docxlite::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 24.0
}, docxlite::PageBorderOffset::Page);

// Многоколоночная (газетная) верстка с разделительной линией
doc.set_columns(2, 24.0, true);
```

#### Смена ориентации внутри документа и управление разрывами:
```cpp
// Обычный разрыв страницы
doc.add_page_break();

// Разрыв колонки (переход во вторую колонку)
doc.add_break(docxlite::BreakType::Column);

// Разрыв раздела с переключением новой страницы в АЛЬБОМНУЮ ориентацию!
doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);
doc.add_paragraph("Эта страница расположена в альбомной ориентации.");

// Возврат обратно к книжной ориентации на следующей странице
doc.add_section_break(docxlite::PageOrientation::Portrait, docxlite::SectionBreakType::NextPage);

// Контроль разрывов на уровне абзаца:
auto p = doc.add_paragraph("Абзац с защитой от разрыва");
p.set_page_break_before(true);   // Всегда начинать этот абзац с новой страницы
p.set_keep_with_next(true);      // Держать на одной странице со следующим абзацем
p.set_keep_lines_together(true); // Запретить перенос части строк этого абзаца на другую страницу
```

---

### 5. Колонтитулы, нумерация и подложка (Watermark)

```cpp
// Особый колонтитул для первой страницы и раздельная печать четных/нечетных листов
doc.set_different_first_page(true);
doc.set_different_odd_even_pages(true);

// Верхний колонтитул
auto hdr = doc.header(docxlite::HeaderFooterType::Default);
auto hp = hdr.add_paragraph("Официальная документация DocxLite", {.color_hex = "595959"});
hp.set_alignment(docxlite::Alignment::Right);

// Нижний колонтитул с динамической нумерацией: "Страница X из Y"
auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
ftr.add_page_number(docxlite::Alignment::Center, "Страница ", " из ", "");

// Диагональная или горизонтальная полупрозрачная подложка (Watermark) по центру страницы
doc.set_watermark({
    .text = "КОНФИДЕНЦИАЛЬНО",
    .font_family = "Calibri",
    .color_hex = "D0D7DE",
    .opacity = 0.45,
    .layout = docxlite::WatermarkLayout::Diagonal,
    .width_pt = 480.0,
    .height_pt = 120.0
});
```

---

### 6. Таблицы

```cpp
auto tbl = doc.add_table(3, 3);

// Заполнение ячеек с поддержкой стилей
tbl.cell(0, 0).set_text("№", {.bold = true});
tbl.cell(0, 1).set_text("Наименование", {.bold = true});
tbl.cell(0, 2).set_text("Значение", {.bold = true});

tbl.cell(1, 0).set_text("1");
tbl.cell(1, 1).set_text("Производительность");
tbl.cell(1, 2).set_text("Высокая");

// Добавление новой строки динамически
auto new_row = tbl.add_row();
new_row.add_cell("2");
new_row.add_cell("Потребление памяти");
new_row.add_cell("Минимальное");
```

---

### 7. Текстовые блоки (TextBox) и векторные фигуры (Shape)

```cpp
// Текстовый блок со скругленными углами и внутренними отступами
auto tb = doc.add_text_box({
    .width_pt = 340.0,
    .height_pt = 80.0,
    .fill_color_hex = "FFFFFF",
    .border_color_hex = "2E75B5",
    .border_size_pt = 1.0,
    .rounded_corners = true,
    .internal_margin_pt = 8.0
});
tb.add_paragraph("Врезка / Выноска", {.bold = true, .color_hex = "1F4E79"});
tb.add_paragraph("Внутри TextBox можно размещать любые абзацы, списки и даже таблицы.");

// Векторная фигура (Rectangle, RoundedRectangle, Ellipse, Line)
doc.add_shape({
    .type = docxlite::ShapeType::RoundedRectangle,
    .width_pt = 160.0,
    .height_pt = 50.0,
    .fill_color_hex = "D9E1F2",
    .stroke_color_hex = "2F5597",
    .stroke_weight_pt = 1.5,
    .text = "Блок-схема"
});
```

---

### 8. Изображения (из файла и памяти)
Поддерживаются форматы `PNG`, `JPEG`, `BMP`, `GIF`.

```cpp
// Вставка из файла на диске (ширина и высота в пикселях)
doc.add_image("assets/logo.png", 240.0, 80.0, docxlite::Alignment::Center);

// Вставка напрямую из буфера в оперативной памяти (например, сгенерированного графика или ресурса)
std::vector<uint8_t> png_bytes = get_image_buffer();
auto p_img = doc.add_paragraph();
doc.add_image_from_memory(p_img, png_bytes.data(), png_bytes.size(), "png", 300.0, 200.0);
```

---

### 9. Диаграммы и графики (Charts)
Нативные диаграммы DrawingML (`Bar`, `Line`, `Pie`), редактируемые внутри Word.

```cpp
docxlite::ChartData chart;
chart.title = "Квартальная выручка (млн ₽)";
chart.type = docxlite::ChartType::Bar;
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series = {
    {"2025 год", {120.5, 145.0, 160.2, 190.8}},
    {"2026 год", {150.0, 180.4, 210.0, 245.5}}
};
chart.width_px = 480.0;
chart.height_px = 280.0;

doc.add_chart(chart, docxlite::Alignment::Center);
```

---

### 10. Математические формулы (Office Math ML)
Генерация настоящих формул `<m:oMath>`, которые открываются во встроенном редакторе уравнений Word.

```cpp
auto eq = doc.add_equation();
eq.add_text("f(x) = ")
  .add_integral("0", "∞", "e")
  .add_superscript("", "-x²")
  .add_text(" dx = ")
  .add_fraction("√π", "2");

// Матрицы, корни n-й степени и суммы
auto eq2 = doc.add_equation();
eq2.add_summation("i=1", "n", "a_i")
   .add_text(" = ")
   .add_radical("x + 1", "3")
   .add_text(" + ")
   .add_matrix(2, 2, {"1", "0", "0", "1"});
```

---

### 11. Гиперссылки и спецсимволы

```cpp
// Внешняя кликабельная гиперссылка
doc.add_hyperlink("Документация на GitHub", "https://github.com/Masterhard1/DocxLite");

// Вставка типографических, валютных и греческих символов
auto p_sym = doc.add_paragraph("Температура: 25 ");
p_sym.add_symbol(docxlite::Symbol::Degree);
p_sym.add_run("C ");
p_sym.add_symbol(docxlite::Symbol::PlusMinus);
p_sym.add_run(" 0.5, ");
p_sym.add_symbol(docxlite::Symbol::GreekOmega);
p_sym.add_run(" = 100 Ом.");
```

---

### 12. Титульные страницы (Cover Pages)
Пять готовых макетов оформления: `Modern`, `Corporate`, `Minimalist`, `Elegant`, `Technical`.

```cpp
doc.add_cover_page({
    .title = "Техническое задание",
    .subtitle = "Система автоматизированного документооборота",
    .author = "Иванов И. И.",
    .organization = "ООО «ТехноСофт»",
    .date = "05.11.2026",
    .abstract_text = "Документ содержит полное описание архитектуры и протоколов обмена.",
    .style = docxlite::CoverPageStyle::Modern
});
```

---

## 🛡️ Обработка ошибок и диагностика

Все операции чтения и записи возвращают `bool` и сохраняют полную диагностическую сводку в `Document::last_error_info()`:

```cpp
if (!doc.save("output.docx")) {
    const auto& err = doc.last_error_info();
    std::cerr << "Код ошибки: " << static_cast<int>(err.code) << "\n"
              << "Описание: "   << err.message << "\n"
              << "Файл: "       << err.target_path << "\n";
}
```

---

## 🏗️ Архитектура и гарантии OpenXML

Microsoft Word предъявляет крайне жесткие требования к порядку следования XML-тегов (XSD `xsd:sequence`). Нарушение порядка хотя бы двух тегов приводит к отказу открытия файла. В `DocxLite` реализованы автоматические нормализаторы дерева:
* **`sort_pPr`**: гарантирует порядок `pStyle -> keepNext -> keepLines -> pageBreakBefore -> numPr -> pBdr -> shd -> spacing -> ind -> jc -> outlineLvl -> rPr -> sectPr`.
* **`sort_sect_pr`**: гарантирует порядок `headerReference -> footerReference -> footnotePr -> endnotePr -> type -> pgSz -> pgMar -> paperSrc -> pgBorders -> lnNumType -> pgNumType -> cols -> formProt -> vAlign -> noEndnote -> titlePg -> textDirection -> bidi -> rtlGutter -> docGrid`.
* **`sort_pg_borders` / `sort_pBdr`**: строго упорядочивает стороны рамок `top -> left -> bottom -> right -> between`.
* **`word/settings.xml`**: автоматически включает `<w:displayBackgroundShape/>` для отображения цвета страницы и `<w:evenAndOddHeaders/>` для четных/нечетных колонтитулов.

---

## 🗺️ Дорожная карта (Roadmap)

Планируемые направления дальнейшего развития библиотеки:
- [ ] **Продвинутые таблицы (`Table Pro`)**: объединение ячеек по горизонтали (`gridSpan`) и вертикали (`vMerge`), заливка отдельных ячеек, границы ячеек, фиксированная ширина столбцов, повторение шапки таблицы на новых страницах (`tblHeader`).
- [ ] **Сноски (`Footnotes & Endnotes`)**: постраничные и концевые сноски с автоматической нумерацией.
- [ ] **Автособираемое Оглавление (`Table of Contents / TOC`)**: генерация поля `TOC \o "1-3" \h \z \u` и настройка `<w:updateFields w:val="true"/>` при открытии.
- [ ] **Поиск и замена по шаблонам (`Template Engine`)**: быстрый поиск и замена тегов вида `{{client_name}}` с сохранением исходного форматирования, даже если Word разбил слово на несколько `<w:r>`.
- [ ] **Комментарии и рецензирование (`Comments`)**: добавление примечаний на полях документа (`word/comments.xml`).
- [ ] **Метаданные документа (`Document Properties`)**: настройка автора, заголовка, компании и ключевых слов в `docProps/core.xml`.