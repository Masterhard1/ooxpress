# DocxLite 📄⚡

**DocxLite** — быстрая, легковесная C++20 библиотека без внешних системных зависимостей для генерации, чтения и модификации документов Microsoft Word (`.docx` / ECMA-376 OpenXML).

Библиотека включает внутри себя `pugixml` и `miniz`, собирается одним статическим таргетом через CMake на Windows, Linux и macOS и генерирует на 100% валидные файлы для настольного Microsoft Word.

---

## ✨ Возможности

### 1. Форматирование текста и абзацев
- Начертания: **жирный**, *курсив*, <u>подчеркнутый</u>, ~~зачеркнутый~~, верхний (`Superscript`) и нижний (`Subscript`) индексы.
- Произвольные шрифты, кегль (в пт), цвета HEX (`#1F4E79`), системные цвета тем Office (`ThemeColor` с поддержкой `shade`/`tint`), выделение текстовым маркером (`highlight`) и фоновая заливка.
- Выравнивание (`Left`, `Center`, `Right`, `Justify`), отступы (левый, правый, красная/висячая строка), межстрочные интервалы (`Multiple`, `Exact`, `AtLeast`).
- Заголовки `Heading 1` – `Heading 6` с генерацией `word/styles.xml`.
- Многоуровневые маркированные и нумерованные списки (до 9 уровней вложенности) с генерацией `word/numbering.xml`.
- Рамки вокруг абзацев (`BorderPosition`: Top, Bottom, Left, Right, Between) и заливка фона абзаца.

### 2. Верстка страницы, ориентация и разрывы
- Форматы листа: `A4`, `A3`, `A5`, `Letter`, `Legal`, `Executive` или произвольные размеры в пунктах.
- Управление ориентацией: **Книжная (`Portrait`)** и **Альбомная (`Landscape`)** как для всего документа (`doc.set_portrait()`, `doc.set_landscape()`), так и для отдельных страниц через разрывы разделов (`doc.add_section_break(PageOrientation::Landscape)`).
- Управление разрывами:
  - Разрыв страницы (`add_page_break()`), колонки (`BreakType::Column`), обтекания текста (`BreakType::TextWrapping`).
  - Разрывы разделов (`SectionBreakType`: `NextPage`, `Continuous`, `EvenPage`, `OddPage`).
  - Контроль потока абзацев: «С новой страницы» (`set_page_break_before`), «Не отрывать от следующего» (`set_keep_with_next`), «Не разрывать абзац» (`set_keep_lines_together`).
- Настройка полей (`Normal`, `Narrow`, `Moderate`, `Wide`, `Custom`), многоколоночная газетная верстка (`set_columns`), цвет фона страницы (`set_page_color`) и декоративные рамки страницы (`set_page_borders`).
- Встроенный генератор титульных страниц (`add_cover_page`: стили `Modern`, `Corporate`, `Minimalist`, `Elegant`, `Technical`).

### 3. Колонтитулы, нумерация и подложка (Watermark)
- Верхние и нижние колонтитулы (`Default`, `FirstPage`, `EvenPages`).
- Динамические поля нумерации страниц (`PAGE`, `NUMPAGES`, формат `"Страница X из Y"`).
- Нативная полупрозрачная текстовая VML-подложка (`set_watermark`) с точным центрированием по листу и диагональным (`315°`) либо горизонтальным расположением.

### 4. Графика, таблицы, диаграммы и формулы
- **Таблицы**: создание, чтение и модификация ячеек.
- **Текстовые поля (`TextBox`)**: скругленные углы, настраиваемые внутренние отступы, заливка, вложенные абзацы и таблицы.
- **Векторные фигуры (`Shape`)**: прямоугольники, скругленные блоки, эллипсы, линии.
- **Изображения**: вставка `PNG`, `JPEG`, `BMP`, `GIF` из файла или буфера памяти (`add_image_from_memory`).
- **Диаграммы (`Chart`)**: столбчатые (`Bar`), линейные (`Line`) и круговые (`Pie`) графики (`c:chartSpace`).
- **Формулы Office Math ML (`Equation`)**: дроби, корни/радикалы, интегралы, суммы, степени, индексы, скобки и матрицы.
- **Гиперссылки и спецсимволы**: кликабельные внешние ссылки и набор математических/типографических символов.

---

## 🚀 Быстрый старт

### Сборка через CMake
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Пример использования
```cpp
#include "src/DocxLite.hpp"

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // Книжная ориентация A4 и поля Normal
    doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
    doc.set_page_margins(docxlite::PageMarginPreset::Normal);

    // Нативная диагональная подложка по центру страницы
    doc.set_watermark("КОНФИДЕНЦИАЛЬНО", "D0D7DE", docxlite::WatermarkLayout::Diagonal);

    // Заголовок с защитой от отрыва от следующего абзаца
    auto h1 = doc.add_paragraph("Отчет по проекту");
    h1.set_heading_level(1);
    h1.set_keep_with_next(true);

    doc.add_paragraph("Основной текст на первой (книжной) странице.");

    // Переход на новую страницу с АЛЬБОМНОЙ ориентацией
    doc.add_section_break(docxlite::PageOrientation::Landscape);
    doc.add_paragraph("Широкая таблица на альбомном листе:");
    auto tbl = doc.add_table(2, 4);
    tbl.cell(0, 0).set_text("Колонка 1", {.bold = true});

    doc.save("report.docx");
    return 0;
}
```

---

## 📂 Структура проекта
- `src/DocxLite.hpp` — публичный API библиотеки.
- `src/DocxLite.cpp` — ядро генерации OpenXML и упаковки ZIP.
- `vendor/pugixml` — парсер и DOM-генератор XML.
- `vendor/miniz` — библиотека работы с ZIP-архивами.
- `main.cpp` — демонстрационный пример.