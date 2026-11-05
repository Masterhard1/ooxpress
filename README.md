# DocxLite 📄⚡

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-success.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Dependencies](https://img.shields.io/badge/Dependencies-Bundled-brightgreen.svg)](#-благодарности)

**Русский** | [English](README.en.md)

---

**DocxLite** — высокопроизводительная, легковесная C++20 библиотека для создания, чтения и модификации документов Microsoft Word (`.docx`) без внешних системных зависимостей и без необходимости устанавливать MS Office.

Библиотека спроектирована с упором на строгую валидность по стандарту **ECMA-376 (Office Open XML)**, работу со строками без лишних копирований (`std::string_view`), атомарную запись на диск и чистый современный C++ API.

## 📌 Содержание
1. [Ключевые преимущества](#-ключевые-преимущества)
2. [Быстрый старт и сборка](#-быстрый-старт-и-сборка)
3. [Руководство по API](#-руководство-по-api)
   - [Создание и сохранение](#1-создание-открытие-и-сохранение)
   - [Верстка страницы и разрывы разделов](#2-верстка-страницы-и-разрывы-разделов)
   - [Подложка (Watermark)](#3-подложка-водяной-знак--watermark)
   - [Списки и форматирование текста](#4-списки-и-форматирование-текста)
   - [Таблицы и текстовые блоки](#5-таблицы-и-текстовые-блоки)
   - [Формулы и диаграммы](#6-формулы-и-диаграммы)
4. [Обработка ошибок](#-обработка-ошибок-и-диагностика)
5. [Архитектура и гарантии OpenXML](#-архитектура-и-гарантии-openxml)
6. [Дорожная карта](#-дорожная-карта-roadmap)
7. [Благодарности](#-благодарности)

---

## 🎯 Ключевые преимущества

* **Всё включено (Zero External Dependencies)**: В проект уже встроены библиотеки `pugixml` (быстрый XML DOM) и `miniz` (работа с ZIP-контейнером). Никаких сторонних менеджеров пакетов или внешних `.dll` не требуется.
* **100% совместимость с настольным Word**: Автоматическая сортировка дочерних узлов в `<w:pPr>`, `<w:sectPr>`, `<w:pgBorders>` и соблюдение структуры DrawingML гарантируют открытие документа без предупреждений о повреждении.
* **Безопасный ввод-вывод**: Документ всегда записывается через временный файл `.tmp` с атомарным переименованием. Если Word заблокировал файл, исходный документ не повредится.
* **Современный C++20**: Поддержка Designated Initializers (`{.bold = true, .color_hex = "1F4E79"}`), `std::string_view`, RAII-обертки над ресурсами и отсутствие исключений в пользу структуры `ErrorInfo`.

---

## 🚀 Быстрый старт и сборка

### Требования
* Компилятор с поддержкой **C++20** (GCC 10+, Clang 11+, MSVC 2019+)
* **CMake** 3.20 или выше

### Сборка
```bash
git clone https://github.com/Masterhard1/DocxLite.git
cd DocxLite
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

---

## 📖 Руководство по API

### 1. Создание, открытие и сохранение
```cpp
#include "src/DocxLite.hpp"

docxlite::Document doc;

// Создание нового пустого документа
doc.create_empty();

// Или открытие существующего .docx для чтения и правки
if (!doc.open("template.docx")) {
    std::cerr << doc.last_error() << "\n";
}

// Извлечение всего текста документа (включая таблицы)
std::string plain_text = doc.get_text();

// Сохранение документа
doc.save("output.docx");
```

### 2. Верстка страницы и разрывы разделов
```cpp
// Формат A4 и поля
doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
doc.set_page_margins(docxlite::PageMarginPreset::Normal);

// Цвет фона листа и декоративная рамка
doc.set_page_color("F8F9FA");
doc.set_page_borders({
    .style = docxlite::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 24.0
});

// Разрыв раздела с переходом следующей страницы в АЛЬБОМНУЮ ориентацию:
doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);

// Контроль потока абзаца:
auto p = doc.add_paragraph("Заголовок таблицы");
p.set_page_break_before(true);   // Начинать абзац с новой страницы
p.set_keep_with_next(true);      // Не отрывать от следующего элемента
p.set_keep_lines_together(true); // Запретить разрыв строк абзаца между страницами
```

### 3. Подложка (Водяной знак / Watermark)
Нативная VML-подложка WordArt с идеальным центрированием по полям страницы:
```cpp
doc.set_watermark("КОНФИДЕНЦИАЛЬНО", "D0D7DE", docxlite::WatermarkLayout::Diagonal);
```

### 4. Списки и форматирование текста
```cpp
// Абзац с разным форматированием
auto p = doc.add_paragraph();
p.add_run("Жирный синий текст", {.bold = true, .color_hex = "1F4E79"});
p.add_run(" и верхний индекс", {.vert_align = docxlite::VerticalAlign::Superscript});

// Маркированный список (автоматически генерируется word/numbering.xml)
auto li = doc.add_paragraph("Пункт маркированного списка");
li.set_list(docxlite::ListType::Bulleted, 0); // Уровень вложенности 0..8
```

### 5. Таблицы и текстовые блоки
```cpp
// Таблица
auto tbl = doc.add_table(3, 3);
tbl.cell(0, 0).set_text("Заголовок", {.bold = true});
tbl.cell(0, 1).set_text("Значение");

// Независимый текстовый блок (TextBox)
auto tb = doc.add_text_box({
    .width_pt = 320.0,
    .height_pt = 70.0,
    .fill_color_hex = "FFFFFF",
    .border_color_hex = "2E75B5",
    .rounded_corners = true,
    .internal_margin_pt = 8.0
});
tb.add_paragraph("Текст внутри блока");
```

### 6. Формулы и диаграммы
```cpp
// Формула Office Math ML
auto eq = doc.add_equation();
eq.add_text("f(x) = ");
eq.add_integral("0", "1", "x² dx = ");
eq.add_fraction("1", "3");

// Кликабельная ссылка
doc.add_hyperlink("Открыть репозиторий", "https://github.com/Masterhard1/DocxLite");

// Столбчатая диаграмма
docxlite::ChartData chart;
chart.title = "Продажи по кварталам";
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "2025", .values = {120.0, 150.0, 180.0, 210.0}});
doc.add_chart(chart);
```

---

## 🛡️ Обработка ошибок и диагностика

Функции возвращают `bool`, а расширенная информация об ошибке сохраняется в `Document::last_error_info()`:

```cpp
if (!doc.save("output.docx")) {
    const auto& err = doc.last_error_info();
    std::cerr << "Код ошибки: " << static_cast<int>(err.code) << "\n"
              << "Сообщение:   " << err.message << "\n"
              << "Путь:        " << err.target_path << "\n";
}
```

---

## 🏗️ Архитектура и гарантии OpenXML

Стандарт ECMA-376 требует строгого порядка тегов (`xsd:sequence`). Нарушение порядка даже двух тегов приводит к отказу Word открывать документ. `DocxLite` берет эту работу на себя:
* Автоматическая сортировка `<w:pPr>` (`sort_pPr`) и `<w:sectPr>` (`sort_sect_pr`).
* Полноценная генерация пакета OPC (`[Content_Types].xml`, `_rels/.rels`, `word/_rels/document.xml.rels`, `docProps/`).
* Изоляция титульных колонтитулов и поддержка двусторонней печати.

---

## 🗺️ Дорожная карта (Roadmap)

- [ ] **Таблицы Pro**: объединение ячеек по горизонтали (`gridSpan`) и вертикали (`vMerge`), фон ячеек, запрет разрыва строк между страницами (`cantSplit`).
- [ ] **Шаблонизатор**: поиск и замена плейсхолдеров `{{placeholder}}` с сохранением исходного стиля.
- [ ] **Сноски**: постраничные (`footnotes`) и концевые (`endnotes`).
- [ ] **Оглавление (TOC)**: автособираемое оглавление документа.

---

## 🌟 Благодарности

Этот проект опирается на первоклассные библиотеки с открытым исходным кодом:
* **[pugixml](https://pugixml.org/)** — легковесный, быстрый и удобный XML-парсер с DOM-деревом.
* **[miniz](https://github.com/richgel999/miniz)** — компактная реализация Deflate/Inflate и упаковки ZIP-архивов.

*При проектировании, рефакторинге и полировке кодовой базы аккуратно привлекался AI-ассистент 🤖.*