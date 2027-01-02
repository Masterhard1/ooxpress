<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
  <img src="docs/logo-light.svg" alt="OOXPRESS" width="400">
</picture>

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=c%2B%2B)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-2E7D32.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![Zero Dependencies](https://img.shields.io/badge/Dependencies-Zero%20External-brightgreen.svg)](#внутреннее-устройство-и-гарантии-надежности)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Status: alpha](https://img.shields.io/badge/status-0.1.5--alpha-orange.svg)](#статус-проекта)

[![English](https://img.shields.io/badge/README-English-6E7681.svg)](README.md)
![Русский](https://img.shields.io/badge/README-%D0%A0%D1%83%D1%81%D1%81%D0%BA%D0%B8%D0%B9-2E75B5.svg)

</div>

**ooxpress** — это высокопроизводительная, самодостаточная модульная C++20 библиотека для создания, чтения, интроспекции, шаблонизации (Mail Merge) и модификации документов Microsoft Word (`.docx`) напрямую на уровне спецификации **ECMA-376 (Office Open XML)**.

Библиотека не требует внешних системных зависимостей, COM-автоматизации или установленного Microsoft Office. Всё необходимое для работы с XML DOM (`pugixml`) и ZIP-контейнерами Open Packaging Conventions (`miniz`) встроено в исходное дерево проекта и полностью изолировано от публичного ABI за идиомой PIMPL.

## Статус проекта

**`0.1.5-alpha` (pre-release).** Библиотека находится на стадии alpha: публичный API может меняться до стабилизации версии `1.0.0`. История изменений ведётся в [`CHANGELOG.md`](CHANGELOG.md), известные ограничения и модель потокобезопасности описаны в разделе [«Ограничения и модель потокобезопасности»](#ограничения-и-модель-потокобезопасности).

Полное описание внутренней архитектуры, структур данных и алгоритмов — в [docs/ARCHITECTURE.ru.md](docs/ARCHITECTURE.ru.md).

<sub><em>Это ранняя alpha-версия. Разработчик не несёт ответственности за баги, потерю данных или любой ущерб от использования — используйте на свой страх и риск.</em></sub>

<details>
<summary><strong>Оглавление</strong></summary>

1. [Статус проекта](#статус-проекта)
2. [Быстрый старт](#быстрый-старт)
3. [Ключевые преимущества](#ключевые-преимущества)
4. [Матрица возможностей](#матрица-возможностей)
5. [Установка](#установка)
6. [Руководство по API](#руководство-по-api)
   - [1. Жизненный цикл документа: диск, память (Zero-Copy) и метаданные](#1-жизненный-цикл-документа-диск-память-zero-copy-и-метаданные)
   - [2. Шаблонизатор (Mail Merge) и склейка разорванных тегов](#2-шаблонизатор-mail-merge-и-склейка-разорванных-тегов)
   - [3. Геометрия страницы, поля, рамки и управление разделами (`Section`)](#3-геометрия-страницы-поля-рамки-и-управление-разделами-section)
   - [4. Колонтитулы, нумерация, оглавление (TOC), титульные листы и подложки](#4-колонтитулы-нумерация-оглавление-toc-титульные-листы-и-подложки)
   - [5. Абзацы, пользовательские стили, гиперссылки, закладки и списки](#5-абзацы-пользовательские-стили-гиперссылки-закладки-и-списки)
   - [6. Сноски, концевые сноски, комментарии и очистка ревизий](#6-сноски-концевые-сноски-комментарии-и-очистка-ревизий)
   - [7. Tables Pro: сетка, слияние ячеек и динамические строки](#7-tables-pro-сетка-слияние-ячеек-и-динамические-строки)
   - [8. Математические формулы Office Math ML (OMML)](#8-математические-формулы-office-math-ml-omml)
   - [9. Изображения, векторные фигуры, TextBox и диаграммы](#9-изображения-векторные-фигуры-textbox-и-диаграммы)
7. [Бенчмарки производительности](#бенчмарки-производительности)
8. [Безопасность (защита от ZIP-бомб и Path Traversal) и обработка ошибок](#безопасность-защита-от-zip-бомб-и-path-traversal-и-обработка-ошибок)
9. [Внутреннее устройство и гарантии надежности](#внутреннее-устройство-и-гарантии-надежности)
10. [Ограничения и модель потокобезопасности](#ограничения-и-модель-потокобезопасности)
11. [Структура репозитория](#структура-репозитория)
12. [Лицензия](#лицензия)

</details>

## Быстрый старт

```cpp
#include <ooxpress/ooxpress.hpp>

#include <cstdio>
#include <format>
#include <string>

int main() {
    ooxpress::Document doc;
    doc.create_empty();

    auto title = doc.add_paragraph("Квартальный отчет");
    title.set_heading_level(1);
    doc.add_paragraph("Сгенерировано ooxpress — без Office, без COM, без внешних зависимостей.");

    auto tbl = doc.add_table(2, 2);
    tbl.cell(0, 0).set_text("Квартал", {.bold = true});
    tbl.cell(0, 1).set_text("Выручка", {.bold = true});
    tbl.cell(1, 0).set_text("Q4");
    tbl.cell(1, 1).set_text("$1.2M");

    if (!doc.save("report.docx")) {
        const std::string err = std::format("Ошибка сохранения: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }
    return 0;
}
```

Как подключить библиотеку — в разделе [«Установка»](#установка); остальное (Mail Merge, разделы, колонтитулы, оглавление, таблицы, формулы, изображения и диаграммы) описано в [руководстве по API](#руководство-по-api).

## Ключевые преимущества

* **Современный C++20 и чистый ABI**: активное использование `std::format`, `<concepts>`, `std::span`, `std::string_view`, прозрачного гетерогенного поиска (`TransparentStringHash`) и строгой изоляции заголовков (`XmlNodeHandle` не протекает типами `pugixml` или `miniz` в пользовательский код).
* **Защита от Use-After-Free**: обертки `Paragraph`, `Table`, `Section`, `HeaderFooter`, `TextBox` и `Equation` связаны с документом через косвенный якорь `DocumentAnchorPtr`, который переживает `std::move(Document)`, автоматически инвалидирует старые дескрипторы при переоткрытии документа и при структурных удалениях (`remove_table`, `remove_paragraph`, `remove_row`, `remove_header` / `remove_footer`, `clear`, `coalesce_runs`, `replace_all`, `merge_cells_horizontal`, `set_watermark` / `clear_watermark`, `accept_all_revisions_and_strip_comments`, рендеринг шаблонов, `set_text` с удалением поддеревьев и др.): обёртка удалённого узла — на любой глубине вложенности — возвращает `is_valid() == false`.
* **Соответствие XSD-схемам ECMA-376**: для корректной обработки документа настольным Microsoft Word важен строгий порядок дочерних элементов (`xsd:sequence`) внутри `<w:rPr>`, `<w:pPr>`, `<w:tcPr>`, `<w:trPr>`, `<w:tblPr>`, `<w:sectPr>`, `<w:settings>` и `docProps/app.xml`. `ooxpress` автоматически сортирует узлы по схеме и поддерживает обязательные инварианты контейнеров. Генерируемые документы, включая текстовые поля и векторные фигуры (они записываются как VML `w:pict`/`v:shape`), проходят валидацию по официальным XSD-схемам ECMA-376 5th edition Transitional.
* **Встроенный движок шаблонизации (Mail Merge)**: автоматическая нормализация и склейка плейсхолдеров `{{key}}`, разорванных Word на несколько `<w:r>` и `<w:proofErr/>`, а также клонирование строк таблиц по блочным тегам `{{#items}}...{{/items}}` с перегенерацией идентификаторов `wp:docPr`, `pic:cNvPr` и закладок в каждой копии, чтобы идентификаторы оставались уникальными в пределах документа.
* **Корректный Round-Trip для файлов Word**: `toggle`-флаги с явным `w:val="0"/"false"` включаются сеттерами, списки используют `numId` из `word/numbering.xml` открытого документа, метаданные не затираются значениями по умолчанию, внешние (`TargetMode="External"`) ресурсы не мешают сохранению.
* **Работа в памяти и ленивый медиа-стриминг (Zero-RAM Streaming)**: поддержка открытия и сохранения `.docx` напрямую в буферы оперативной памяти (`std::span` / `std::vector<std::byte>`), а также прямая потоковая перекачка бинарных медиафайлов из исходного архива в целевой без распаковки в RAM.

## Матрица возможностей

<details>
<summary><strong>Поддерживаемая функциональность по модулям</strong></summary>

| Модуль | Поддерживаемая функциональность |
| :--- | :--- |
| **Ввод-вывод и пакет OPC** | Чтение и запись на диск (с атомарным переименованием `.tmp`) и в оперативную память (`open_from_memory`, `save_to_memory`); метаданные `docProps/core.xml` и `docProps/app.xml` (связи на них добавляются в `_rels/.rels` при сохранении); настраиваемые лимиты безопасности `SecurityLimits`; при ошибке записи временного файла (например, переполнение диска) целевой файл остается нетронутым. |
| **Страница и разделы (`Section`)** | Форматы `A4`, `A3`, `A5`, `Letter`, `Legal`, `Executive` и пользовательские размеры; ориентация `Portrait` / `Landscape` (явный атрибут `w:orient`, а при его отсутствии — по соотношению сторон `w > h`, как пишут сторонние генераторы); разрывы разделов (`NextPage`, `Continuous`, `EvenPage`, `OddPage`); многоколоночная верстка; цвет фона страницы и рамки листа; интроспекция всех разделов документа (`sections()`, `last_section()`). |
| **Колонтитулы, TOC и подложки** | Независимые колонтитулы `Default`, `FirstPage`, `EvenPages` для каждого раздела; поля `PAGE` и `NUMPAGES`; автособираемое оглавление (`TOC \o "1-N"`, с пересчетом при `save()` и учетом `Continuous`-разрывов разделов); 5 стилей титульных страниц (`Modern`, `Minimalist`, `Corporate`, `Elegant`, `Technical`); VML-водяные знаки (`Diagonal`, `Horizontal`) во всех разделах документа. |
| **Типографика, стили и списки** | Управление `word/styles.xml` (`set_default_font`, пользовательские стили абзацев и символов `add_style` в порядке XSD-схемы `CT_Style`); шрифты, кегль, HEX-цвета, `ThemeColor`, жирный, курсив, подчеркивание, зачеркивание, индексы, маркер, заливка, границы, интервалы, отступы (включая отрицательные), контроль потока (`keepNext`, `keepLines`, `pageBreakBefore`), 9-уровневые списки (`set_list`, `set_multilevel_list` с нумерацией `1.`, `1.1.`, `1.1.1.`, `restart_list_numbering` через `w:lvlOverride`/`w:startOverride`, `list_type`, `list_level`, `list_num_id` с опорой на `word/numbering.xml` документа); безопасный ввод текста: `\n` → `<w:br/>`, `\t` → `<w:tab/>`, `\r` нормализуется, управляющие символы, недопустимые в XML 1.0, удаляются на входе и при сериализации пакета, а текст со встроенным `\0` отклоняется с `ErrorCode::InvalidArgument`. |
| **Шаблонизатор (Mail Merge)** | `replace_text`, пакетный `replace_all`, табличный `merge_table_rows` (`{{#items}}...{{/items}}`) и комбинированный `render_template`; полный проход `render_document(TemplateContext)`: условные блоки `{{#if ...}}...{{else}}...{{/if}}` на уровне абзацев и inline внутри абзаца (например, `Текст {{#if vip}}VIP{{else}}Стандарт{{/if}} текст`, с вложенностью и разбиением тегов по ранам), циклы по абзацам вне таблиц (`{{#name}}...{{/name}}` и `{{#each name}}...{{/each}}`), вложенные циклы, включая циклы с одинаковым именем коллекции (поиск по цепочке областей видимости: дочерние коллекции `TemplateRecord`, `TemplateContext::nested_blocks`, затем плоский `paragraph_blocks`), подстановка изображений `{{image:key}}`, фрагменты Markdown/HTML `{{markdown:key}}` / `{{html:key}}` с преобразованием в нативные блоки Word, подшаблоны DOCX `{{include:key}}` с рендерингом в том же контексте, обработка и клонирование содержимого `w:sdt`; ключи `{{key}}` и fallback-виды `$key` / `%key` / `@key`; подстановка в `DrawingML`/`VML` (`a:t`, `v:textpath`); склейка разорванных ранов (`coalesce_runs`); конвертация `\n` в `<w:br/>`; замена в теле, таблицах, колонтитулах, `TextBox`, подложках, сносках и комментариях; форматтеры `{{upper key}}`, `{{lower key}}`, `{{date key "dd.MM.yyyy"}}`, `{{money key "RUB"}}`, `{{default key "fallback"}}`; политика отсутствующих ключей (`KeepLiteral`, `Empty`, `Strict`) и `render_document_report()` со статистикой подстановок и неразрешённых ключей. |
| **Ссылки, сноски и рецензирование** | Внешние и внутренние гиперссылки (`w:hyperlink`), закладки (`w:bookmarkStart`/`End`), постраничные сноски (`word/footnotes.xml`), концевые сноски (`word/endnotes.xml`), комментарии (`word/comments.xml`) и санитизация ревизий (`accept_all_revisions_and_strip_comments`) в теле, колонтитулах, сносках и концевых сносках; сноска/концевая сноска/комментарий может быть поставлена в любой абзац документа — включая абзацы внутри ячеек таблиц, текстовых полей и колонтитулов. |
| **Отслеживаемые изменения (ревизии)** | Авторство с `w:author`/`w:date`/уникальным `w:id`: отслеживаемые вставки (`add_tracked_insertion`), удаления (`add_tracked_deletion` с `w:delText`), отслеживаемая замена/удаление существующего текста через границы ранов (`replace_text_tracked`, `delete_text_tracked`), отслеживаемое форматирование рана и абзаца (`TextRun::set_style_tracked` → `w:rPrChange`, `Paragraph::set_alignment_tracked`/`set_spacing_tracked` → `w:pPrChange`) и удаление абзаца целиком (`delete_paragraph_tracked` → `w:pPr/w:rPr/w:del`); чтение через `Paragraph::revisions()` / `Document::revisions()`; принятие/отклонение по id (`accept_revision`, `reject_revision`) и всего документа (`accept_all_revisions`, `reject_all_revisions`), включая объединение абзацев при ревизии знака абзаца. |
| **Сборка, импорт/экспорт и сравнение** | `append_document(other)` / `append_document(path)` объединяет содержимое тела документов с переносом недостающих стилей, определений списков (с перенумерацией `numId`/`abstractNumId`), изображений, диаграмм и внешних гиперссылок; `clone()` создаёт глубокую копию документа; `split_by_sections()` делит документ по секциям `w:sectPr` (включая inline-разрывы) на отдельные документы; `append_markdown()` / `append_html()` / `set_markdown()` преобразуют Markdown и HTML в оформленное нативное содержимое Word (заголовки, полужирный/курсив/подчёркивание/зачёркивание/код, ссылки, вложенные списки, таблицы с шапкой, блоки кода, цитаты, разделители); `to_markdown()`, `to_html()` и `to_json()` экспортируют заголовки, списки с вложенностью, таблицы, ссылки и inline-форматирование в Markdown/HTML/JSON; `compare(original, modified)` возвращает копию `modified` с отслеживаемыми изменениями `w:ins`/`w:del` (LCS-выравнивание блоков, пословный diff абзацев, поячеечный diff таблиц). |
| **Tables Pro** | Управление сеткой `<w:tblGrid>`, ширина в `dxa` и процентах (`pct`), горизонтальное (`gridSpan`), вертикальное (`vMerge`) и прямоугольное (`merge_range`) слияние ячеек с проверкой выравнивания по сетке (таблица не портится при неверном диапазоне; слияния не бросают исключений даже при переполнении диапазона, а после слияния или удаления строки осиротевших `<w:vMerge/>` не остаётся — цепочки автоматически получают новое начало); вставка и удаление строк (`insert_row` при отсутствии создаёт `<w:tblGrid>`, `remove_row` всегда оставляет минимум одну строку) с автопересчетом `vMerge` по логическим колонкам; повторяющиеся шапки (`tblHeader`), высота строк, поля и границы ячеек. |
| **Математика (OMML)** | Нативные формулы `<m:oMath>`: дроби, радикалы $n$-й степени, верхние и нижние индексы, скобки, определенные интегралы, суммы и матрицы $N \times M$; вложенные структуры произвольной глубины (дробь в радикале, степень в числителе, формула в пределах интеграла/суммы, скобки с выражениями). |
| **Графика и диаграммы** | Вставка и извлечение `PNG`, `JPEG`, `BMP`, `GIF` (с записью сжатых форматов без повторного прогона DEFLATE); автоопределение размеров PNG/JPEG по заголовку (`detect_image_dimensions`, нулевые `width_px`/`height_px` в `ImageOptions`); плавающие изображения `wp:anchor` (`ImageOptions::floating`, режимы `Square`, `Tight`, `Through`, `TopAndBottom`, `BehindText`, `InFrontOfText`, привязка и смещения); векторные фигуры (`Rectangle`, `RoundedRectangle`, `Ellipse`, `Line`); контейнеры `TextBox` с вложенными таблицами; диаграммы DrawingML (`Bar`, `Line`, `Pie`) со встроенной книгой `.xlsx` (`word/embeddings/*.xlsx`, `c:externalData`, `c:strRef`/`c:numRef`) и чтением данных; alt-текст для изображений (`ImageOptions::alt_text`, `decorative`), диаграмм (`ChartData::alt_text`) и фигур (`ShapeInfo::alt_text`). |
| **Доступность (EN 301 549 / EAA)** | Alt-текст в `wp:docPr/@descr|@title`, `pic:cNvPr/@descr` или VML `alt`/`o:title`; декоративные изображения помечаются `adec:decorative`; язык документа (`Document::set_language` → `w:lang` в `docDefaults` + `w:themeFontLang` в `settings.xml`) и `TextRun::set_language` для отдельных фрагментов; семантика таблиц (`Table::set_header_row` → `w:tblHeader` + `w:tblLook/@w:firstRow`, `Table::set_alt_text` → `w:tblCaption`/`w:tblDescription`); read-only аудит `Document::check_accessibility()`: отсутствие title/языка, отсутствие alt-текста, пропуски уровней заголовков, пустые заголовки, таблицы без строки заголовка. |

</details>

## Установка

### Требования
* Компилятор с поддержкой **C++20** и `<format>`: `GCC 13+`, `Clang 14+` (с libstdc++ 13+ или libc++ 14+), `MSVC 19.29+` (Visual Studio 2022)
* **CMake** `3.20` или новее

Сборка версии `0.1.5-alpha` проверена на GCC 16.2.0 (MSYS2 UCRT64) и MSVC 14.44.35207, статическая и динамическая, а также в сборке MSVC с AddressSanitizer.

### Готовые сборки (Windows x64)

Готовые сборки **0.1.5-alpha** для Windows x64 опубликованы в разделе [Releases](https://github.com/Masterhard1/ooxpress/releases/tag/v0.1.5-alpha):

| Компилятор | Тип библиотеки | Архив |
| :--- | :--- | :--- |
| MSVC 14.44 (Visual Studio 2022) | статическая (`ooxpress.lib`, `/MD`) | [ooxpress-0.1.5-alpha-windows-x64-msvc-static.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.5-alpha/ooxpress-0.1.5-alpha-windows-x64-msvc-static.zip) |
| MSVC 14.44 (Visual Studio 2022) | динамическая (`ooxpress.dll` + импорт-библиотека) | [ooxpress-0.1.5-alpha-windows-x64-msvc-shared.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.5-alpha/ooxpress-0.1.5-alpha-windows-x64-msvc-shared.zip) |
| GCC 16.2.0 (MSYS2 UCRT64) | статическая (`libooxpress.a`) | [ooxpress-0.1.5-alpha-windows-x64-mingw-gcc-static.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.5-alpha/ooxpress-0.1.5-alpha-windows-x64-mingw-gcc-static.zip) |
| GCC 16.2.0 (MSYS2 UCRT64) | динамическая (`libooxpress.dll` + `libooxpress.dll.a`) | [ooxpress-0.1.5-alpha-windows-x64-mingw-gcc-shared.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.5-alpha/ooxpress-0.1.5-alpha-windows-x64-mingw-gcc-shared.zip) |

Контрольные суммы SHA-256 — [SHA256SUMS.txt](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.5-alpha/SHA256SUMS.txt). Внутри архивов: заголовки `include/ooxpress/`, библиотека, CMake-пакет (`ooxpressConfig.cmake`), `ooxpress.pc`, `LICENSE`, README и CHANGELOG.

<details>
<summary><strong>Сборка из исходников и запуск тестов</strong></summary>

```bash
git clone https://github.com/Masterhard1/ooxpress.git
cd ooxpress
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOOXPRESS_BUILD_TESTS=ON -DOOXPRESS_BUILD_EXAMPLES=ON
cmake --build build --parallel

# Запуск модульных и интеграционных тестов
ctest --test-dir build --output-on-failure
```

</details>

### Подключение через CMake (`find_package` или `add_subdirectory`)

```bash
cmake --install build --prefix /usr/local
```
В вашем `CMakeLists.txt`:
```cmake
# Вариант 1: через установленный пакет (CMake Config)
find_package(ooxpress CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE ooxpress::ooxpress)

# Вариант 2: встраивание исходников в подкаталог проекта.
# При подключении через add_subdirectory тесты, примеры и бенчмарки по умолчанию
# не собираются (опции OOXPRESS_BUILD_TESTS / OOXPRESS_BUILD_EXAMPLES /
# OOXPRESS_BUILD_BENCHMARKS по умолчанию включены только в корневом проекте)
add_subdirectory(external/ooxpress)
target_link_libraries(my_app PRIVATE ooxpress::ooxpress)
```

## Руководство по API

Все примеры предполагают подключение зонтичного заголовка `#include <ooxpress/ooxpress.hpp>`.

<details>
<summary><strong>1. Жизненный цикл документа</strong></summary>

### 1. Жизненный цикл документа: диск, память (Zero-Copy) и метаданные

```cpp
ooxpress::Document doc;
doc.create_empty();

// Настройка метаданных пакета (docProps/core.xml и docProps/app.xml).
// Структура называется DocProperties: прежнее имя DocumentProperties удалено из-за конфликта
// с одноимённым макросом winspool.h / windows.h
doc.set_properties({
    .title = "Технический отчет",
    .subject = "Спецификация ECMA-376",
    .author = "Инженерный отдел",
    .keywords = "C++20, OpenXML, DOCX",
    .revision = 3,
    .company = "ooxpress Engineering"
});

// Сохранение в оперативную память без обращения к диску
std::vector<std::byte> archive_bytes;
doc.save_to_memory(archive_bytes);

// Открытие из памяти с перемещением буфера (Zero-Copy move)
ooxpress::Document doc_in_ram;
if (doc_in_ram.open_from_memory(std::move(archive_bytes))) {
    std::string full_text = doc_in_ram.get_text();
}

// Атомарное сохранение на диск (через временный файл .tmp)
doc_in_ram.save("report.docx");
```

</details>

<details>
<summary><strong>2. Шаблонизатор (Mail Merge)</strong></summary>

### 2. Шаблонизатор (Mail Merge) и склейка разорванных тегов

При редактировании шаблона в настольном Word плейсхолдер вида `{{customer_name}}` часто разбивается на несколько узлов `<w:r>` из-за маркеров проверки орфографии `<w:proofErr/>` и идентификаторов сессий `w:rsidR`. `ooxpress` автоматически нормализует раны и выполняет пакетную замену за один проход:

```cpp
ooxpress::Document doc;
doc.open("invoice_template.docx");

std::unordered_map<std::string, std::string> global_fields = {
    {"{{invoice_no}}", "DL-2026/1107"},
    {"{{customer_name}}", "АО «ТехноПром»"},
    {"{{shipping_address}}", "119021, г. Москва\nул. Строителей, д. 15\nофис 404"} // '\n' -> <w:br/>
};

// Строки таблицы, помеченные тегами {{#items}} ... {{/items}}, автоматически клонируются
std::vector<ooxpress::TemplateRowData> item_rows = {
    {{"idx", "1"}, {"title", "Лицензия Enterprise Server"}, {"qty", "2"}, {"price", "240 000 ₽"}},
    {{"idx", "2"}, {"title", "Модуль Tables Pro"},          {"qty", "1"}, {"price", "95 000 ₽"}}
};

doc.render_template(global_fields, {{"items", item_rows}});
doc.save("invoice_filled.docx");
```

Внутри блока данные одной строки подставляются и в текст абзацев, и в надписи DrawingML/VML (`<a:t>`, `v:textpath/@string`). Ключи записи записываются в виде `{{key}}` либо `key`; для ключей вида `$key`, `%key`, `@key` дополнительно выполняется замена подстроки без фигурных скобок, причем независимо от того, сработали ли в абзаце `{{...}}`-плейсхолдеры. Клонированные строки получают уникальные `wp:docPr/@id`, `pic:cNvPr/@id` и пары `w:bookmarkStart`/`w:bookmarkEnd`; глобальная замена их не затрагивает, поэтому данные строки не могут повторно сработать как шаблон.

Расширенный проход `render_document(const TemplateContext&)` добавляет условные блоки, циклы по абзацам, картинки и работу с `w:sdt`:

```cpp
ooxpress::TemplateContext ctx;
ctx.replacements = {{"{{customer_name}}", "АО «ТехноПром»"}};
ctx.conditions = {{"is_vip", true}};                 // также поддерживается {{#if !flag}} и значения из replacements

// Блок абзацев вне таблиц: {{#rows}} ... {{/rows}} (или {{#each rows}} ... {{/each}})
ctx.paragraph_blocks["rows"] = {
    {{"title", "Сервер"}, {"qty", "2"}},
    {{"title", "Коммутатор"}, {"qty", "1"}}
};

// Подстановка изображения по плейсхолдеру {{image:logo}}
ooxpress::TemplateImage logo;
logo.path = "logo.png";                              // или logo.data = байты; logo.extension — опционально
logo.options.width_px = 180.0;                       // 0 — автоопределение размеров PNG/JPEG
ctx.images["logo"] = logo;

doc.render_document(ctx);
```

Блоки `{{#if key}} ... {{else}} ... {{/if}}` и циклы работают в теле, колонтитулах, сносках и внутри `w:sdt/w:sdtContent`; если `w:sdt` входит в клонируемый блок, он клонируется целиком с новым `w:sdtPr/w:id`. Маркеры блоков и плейсхолдеры могут быть разбиты на несколько `<w:r>` — текст абзаца собирается до разбора.

Выражения-форматтеры, политика отсутствующих ключей и подробный отчёт о рендеринге:

```cpp
doc.add_paragraph("{{upper client}} — {{date issue_date \"dd.MM.yyyy\"}} — {{money total \"RUB\"}}");
ooxpress::TemplateContext ctx;
ctx.replacements = {
    {"client", "АО «ТехноПром»"},
    {"issue_date", "2026-12-29"},
    {"total", "1234567.8"}
};
ctx.missing_key_policy = ooxpress::MissingKeyPolicy::Empty; // KeepLiteral (по умолчанию) | Empty | Strict
ooxpress::TemplateRenderReport report = doc.render_document_report(ctx);
// текст абзаца: "АО «ТЕХНОПРОМ» — 29.12.2026 — 1 234 567.80 RUB"
// report.ok(), report.replacements, report.missing_keys, report.missing_key_names
```

Поддерживаемые форматтеры: `{{upper key}}`, `{{lower key}}`, `{{date key "fmt"}}`, `{{money key "CUR"}}`, `{{default key "fallback"}}`. При `MissingKeyPolicy::Strict` неразрешённые плейсхолдеры остаются как есть, а вызов фиксирует `ErrorCode::MissingTemplateKey` со списком отсутствующих ключей.

</details>

<details>
<summary><strong>3. Геометрия страницы и разделы</strong></summary>

### 3. Геометрия страницы, поля, рамки и управление разделами (`Section`)

```cpp
// Настройка текущего (последнего) раздела документа
doc.set_page_size(ooxpress::PageSizePreset::A4, ooxpress::PageOrientation::Portrait);
doc.set_page_margins(ooxpress::PageMarginPreset::Normal);
doc.set_page_color("FAFBFD");
doc.set_page_borders({
    .style = ooxpress::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 20.0
}, ooxpress::PageBorderOffset::Page);

// Добавление нового раздела с альбомной ориентацией со следующей страницы
doc.add_section_break(ooxpress::PageOrientation::Landscape, ooxpress::SectionBreakType::NextPage);
doc.add_paragraph("Широкая таблица на альбомном листе.");

// Прямой доступ к любому разделу по индексу
for (ooxpress::Section& sec : doc.sections()) {
    if (sec.is_landscape()) {
        sec.set_columns(2, 24.0, /*separator_line=*/true);
    }
}
```

</details>

<details>
<summary><strong>4. Колонтитулы, TOC, титульные листы и подложки</strong></summary>

### 4. Колонтитулы, нумерация, оглавление (TOC), титульные листы и подложки

```cpp
// Титульная страница (поддерживаются стили: Modern, Minimalist, Corporate, Elegant, Technical)
doc.add_cover_page({
    .title = "Архитектурный регламент",
    .subtitle = "Высокоскоростная генерация документов в C++20",
    .author = "Инженерный департамент",
    .organization = "ooxpress Engineering",
    .date = "07.11.2026",
    .abstract_text = "Документ сформирован автоматически без внешних зависимостей.",
    .style = ooxpress::CoverPageStyle::Modern
});

// Автоматическое оглавление (включает флаг <w:updateFields w:val="true"/> в settings.xml)
doc.add_table_of_contents("Оглавление", /*max_level=*/3);
doc.add_page_break();

// Колонтитулы и динамическая нумерация страниц
auto hdr = doc.header(ooxpress::HeaderFooterType::Default);
hdr.add_paragraph("Технический регламент — ooxpress", {.italic = true, .color_hex = "595959"})
   .set_alignment(ooxpress::Alignment::Right);

auto ftr = doc.footer(ooxpress::HeaderFooterType::Default);
ftr.add_page_number(ooxpress::Alignment::Center, "Стр. ", " из ", "");

// Водяной знак (VML WordArt) — ставится в колонтитулы каждого раздела документа
doc.set_watermark("УТВЕРЖДЕНО", "D9D9D9", ooxpress::WatermarkLayout::Diagonal);
```

</details>

<details>
<summary><strong>5. Абзацы, стили, ссылки и списки</strong></summary>

### 5. Абзацы, пользовательские стили, гиперссылки, закладки и списки

```cpp
// Глобальный шрифт по умолчанию (<w:docDefaults>) и регистрация собственного стиля в word/styles.xml
doc.set_default_font("Times New Roman", 14.0, "000000");
doc.add_style({
    .style_id = "CalloutQuote",
    .name = "Callout Quote",
    .based_on = "Normal",
    .alignment = ooxpress::Alignment::Justify,
    .space_before_pt = 6.0,
    .space_after_pt = 6.0,
    .text_style = {.italic = true, .font_size_pt = 12.0, .color_hex = "1F4E79"}
});

// Повторный add_style с тем же style_id полностью заменяет содержимое стиля.
// Для is_character_style = true наследование от "Normal" не записывается (ECMA-376 §17.7.4.3)

// Заголовок с закладкой (Bookmark); имя обрезается до 40 байт по границе UTF-8-символа
auto h1 = doc.add_paragraph("1. Общие положения");
h1.set_heading_level(1);
h1.set_keep_with_next(true);
doc.add_bookmark(h1, "sec_general");

// Позиционная вставка абзацев (до и после целевого узла). Целевой абзац должен быть
// прямым потомком body; иначе возвращается невалидный Paragraph и InvalidArgument
auto p_intro = doc.insert_paragraph_after(h1, "Вводный блок с пользовательским стилем.");
p_intro.set_style_id("CalloutQuote");

// Внешние и внутренние гиперссылки
auto p_nav = doc.add_paragraph("Навигация: ");
doc.add_internal_hyperlink(p_nav, "К разделу 1", "sec_general");
p_nav.add_run(" | ");
doc.add_hyperlink(p_nav, "Спецификация ECMA-376", "https://ecma-international.org");

// Многоуровневые списки
auto li = doc.add_paragraph("Элемент списка");
li.set_list(ooxpress::ListType::Numbered, /*level=*/0);
// set_list() работает и на открытых файлах Word: нужный numId берется из существующего
// word/numbering.xml (или определение списка добавляется), list_type() читает numFmt этого numId

// Иерархическая нумерация 1., 1.1., 1.1.1. ...
auto m1 = doc.add_paragraph("Раздел");
auto m2 = doc.add_paragraph("Подраздел");
auto m3 = doc.add_paragraph("Пункт");
m1.set_multilevel_list(/*level=*/0);
m2.set_multilevel_list(/*level=*/1);
m3.set_multilevel_list(/*level=*/2);
// li.list_num_id() возвращает numId списка; restart_list_numbering() создаёт новый
// w:num с w:lvlOverride/w:startOverride и переназначает его целевому абзацу и
// следующим подряд абзацам того же списка
doc.restart_list_numbering(li);
```

</details>

<details>
<summary><strong>6. Сноски, комментарии и ревизии</strong></summary>

### 6. Сноски, концевые сноски, комментарии и очистка ревизий

```cpp
auto p = doc.add_paragraph("Основной текст с пояснениями.");
p.add_footnote("Текст постраничной сноски внизу листа.");
p.add_endnote("Текст концевой сноски в конце документа.");
p.add_comment("Замечание рецензента", "Архитектор", "АР");

// Принятие всех правок (<w:ins>, удаление <w:del>) и полное удаление комментариев перед публикацией.
// Обрабатываются тело документа, колонтитулы, сноски и концевые сноски
doc.accept_all_revisions_and_strip_comments();

// Отслеживаемые изменения (ревизии) с автором и датой
ooxpress::TrackedChangeOptions rev{"Алиса", "2026-12-29T10:00:00Z"};
p.replace_text_tracked("Основной", "Главный", rev);   // <w:del> с <w:delText> + <w:ins>
p.add_tracked_insertion(" Добавленный пункт.", {.bold = true}, rev);
p.add_tracked_deletion(" Устаревшая формулировка.", {}, rev);
TextRun run = p.runs().front();
run.set_style_tracked({.italic = true}, rev);         // <w:rPrChange> со старыми свойствами

auto revisions = doc.revisions();                     // RevisionInfo{id, kind, author, date, text, paragraph_mark}
for (const auto& r : revisions) {
    if (r.kind == ooxpress::RevisionKind::Insert) doc.accept_revision(r.id); // или reject_revision(r.id)
}
// Принятие/отклонение всех ревизий документа (комментарии не затрагиваются):
doc.accept_all_revisions();                           // или doc.reject_all_revisions()
```

</details>

<details>
<summary><strong>7. Tables Pro</strong></summary>

### 7. Tables Pro: сетка, слияние ячеек и динамические строки

```cpp
auto tbl = doc.add_table(4, 4);
tbl.set_alignment(ooxpress::Alignment::Center);
tbl.set_column_widths({140.0, 110.0, 110.0, 120.0});
tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);

auto hdr_row = tbl.rows()[0];
hdr_row.set_header(true);
hdr_row.set_cant_split(true);
hdr_row.set_height(26.0, ooxpress::RowHeightRule::AtLeast);

tbl.cell(0, 0).set_text("Подразделение", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 1).set_text("Полугодие I и II", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 3).set_text("Итог", {.bold = true, .color_hex = "FFFFFF"});
tbl.merge_cells_horizontal(/*row=*/0, /*start_col=*/1, /*span=*/2);

// Прямоугольное объединение 2x2 (строки 1..2, колонки 1..2)
tbl.cell(1, 1).set_text("Единый кластер высокой доступности");
tbl.cell(1, 1).set_background_color("FFF8E1");
tbl.cell(1, 1).set_vertical_alignment(ooxpress::CellVerticalAlign::Center);
tbl.merge_range(1, 1, 2, 2);

// Динамическая вставка строки внутрь таблицы с автоматическим продлением вертикальных слияний <w:vMerge>
tbl.insert_row(2);
```

При вертикальном и прямоугольном слиянии проверяется выравнивание диапазона по сетке: объединяемые ячейки во всех строках должны начинаться с одной логической колонки и иметь одинаковый `gridSpan`. Для невыровненного диапазона (`false` + `ErrorCode::InvalidTableCoordinates`) таблица остается без изменений. `set_column_widths()` с вектором короче числа колонок изменяет только указанные ширины, не удаляя остальные `<w:gridCol>`. Слияния и `remove_row()` следят за целостностью вертикальных слияний: осиротевших `<w:vMerge/>` не остаётся — ячейка, потерявшая начало цепочки, получает собственный `Restart`, а цепочки с действующим мостом не разрываются.

</details>

<details>
<summary><strong>8. Математические формулы (OMML)</strong></summary>

### 8. Математические формулы Office Math ML (OMML)

```cpp
auto eq = doc.add_equation(ooxpress::Alignment::Center);
eq.add_text("R(N) = ")
  .add_fraction("N", "1 + α(N - 1) + βN(N - 1)")
  .add_text(" + ")
  .add_integral("0", "∞", "e")
  .add_superscript("", "-λt")
  .add_text(" dt");

// Вложенные формулы: слоты numerator/denominator, degree/base, base/script и т.д.
auto nested = doc.add_equation();
auto frac = nested.add_fraction();
auto power = frac.numerator.add_superscript();
power.base.add_text("a");
power.script.add_text("2");
auto root = frac.denominator.add_radical();
root.degree.add_text("3");
root.base.add_fraction("b", "c");
auto sum = nested.add_summation();
sum.lower.add_text("k=1");
sum.upper.add_text("N");
sum.body.add_fraction("1", "k");
```

</details>

<details>
<summary><strong>9. Изображения, фигуры, TextBox и диаграммы</strong></summary>

### 9. Изображения, векторные фигуры, TextBox и диаграммы

```cpp
// 1. Вставка изображения с диска или из памяти.
// Нулевые width_px/height_px включают автоопределение размеров PNG/JPEG по заголовку,
// ненулевая одна сторона масштабирует вторую пропорционально
doc.add_image("logo.png", /*width_px=*/180.0, /*height_px=*/60.0);
std::vector<std::uint8_t> png_bytes; // байты PNG/JPEG-файла (загрузите из файла или памяти)
ooxpress::ImageDimensions dims = ooxpress::detect_image_dimensions(png_bytes);

// Плавающее изображение wp:anchor (режим обтекания, привязка, смещения, z-order)
ooxpress::ImageOptions floating;
floating.width_px = 160.0;
floating.height_px = 0.0;               // авто по пропорциям
floating.floating = true;
floating.floating_options.wrap = ooxpress::ImageWrapMode::Square;
floating.floating_options.horizontal_anchor = ooxpress::ImageHorizontalAnchor::Page;
floating.floating_options.vertical_anchor = ooxpress::ImageVerticalAnchor::Paragraph;
floating.floating_options.offset_x_pt = 12.0;
floating.floating_options.offset_y_pt = 24.0;
doc.add_image("logo.png", floating);

// 2. Текстовое поле (TextBox) с вложенной таблицей
auto tb = doc.add_text_box({
    .width_pt = 360.0,
    .height_pt = 95.0,
    .fill_color_hex = "F8F9FA",
    .border_color_hex = "2E75B5",
    .rounded_corners = true
});
tb.add_paragraph("Паспорт узла", {.bold = true});
auto inner_tbl = tb.add_table(2, 2);
inner_tbl.cell(0, 0).set_text("Код");
inner_tbl.cell(0, 1).set_text("DL-2026");

// 3. Нативная диаграмма DrawingML (Bar, Line, Pie)
ooxpress::ChartData chart;
chart.title = "Пропускная способность (тыс. оп/сек)";
chart.type = ooxpress::ChartType::Bar;
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "План", .values = {120.0, 140.0, 165.0, 190.0}});
chart.series.push_back({.name = "Факт", .values = {128.0, 152.0, 178.0, 210.0}});
// Диаграмма сохраняется со встроенной книгой word/embeddings/*.xlsx,
// связью c:externalData и кэшированными c:strRef/c:numRef на лист Sheet1
chart.alt_text = "Пропускная способность: план и факт";
doc.add_chart(chart);

// 4. Пакет доступности: alt-текст, язык, семантика таблиц и отчёт аудита
ooxpress::ImageOptions img;
img.width_px = 180.0;
img.alt_text = "Логотип компании";
doc.add_image("logo.png", img);
doc.set_language("ru-RU");
doc.set_properties({.title = "Квартальный отчёт"});

auto table = doc.add_table(3, 2);
table.set_header_row(1);                             // w:tblHeader на строке 0 + w:tblLook/@w:firstRow="1"
table.set_alt_text("Итоги", "Выручка по кварталам"); // w:tblCaption / w:tblDescription

ooxpress::AccessibilityReport audit = doc.check_accessibility();
for (const auto& issue : audit.issues) {
    // issue.kind: MissingTitle, MissingLanguage, MissingAltText,
    //             HeadingLevelSkipped, EmptyHeading, TableWithoutHeaderRow
    // issue.location: "docProps", "body", "header", "footer", "footnote", "endnote", "comment"
    std::fprintf(stderr, "%s: %s\n", issue.location.c_str(), issue.detail.c_str());
}
```

</details>

## Бенчмарки производительности

<details>
<summary><strong>Методика, результаты (GCC / Clang / MSVC / clang-cl) и как повторить</strong></summary>

Результаты цели `benchmark_ooxpress` (лучший из 5 прогонов каждого сценария) на одной машине; все сборки — Release, статическая библиотека, Ninja:

| Железо | ОС | Компиляторы | Конфигурация |
| :--- | :--- | :--- | :--- |
| Intel Core i7-11700KF @ 3.60 ГГц (8 ядер / 16 потоков), 64 ГБ ОЗУ | Windows 11 Pro (сборка 26300) | GCC 16.2.0 (MSYS2 UCRT64, `-O3`), Clang 23.1.7 (MSYS2 UCRT64, `-O3`), MSVC 14.44.35207 (`/O2 /Ob2 /Oi /Ot`), clang-cl 19.1.5 | Release, статическая библиотека, Ninja |

| Сценарий | GCC 16.2.0 | Clang 23.1.7 | MSVC 14.44 | clang-cl 19.1.5 |
| :--- | ---: | ---: | ---: | ---: |
| Заполнение таблицы 4000×40 по строкам (`cell(r,c).set_text`, 160 000 ячеек) | 284 мс | 292 мс | 235 мс | 223 мс |
| Заполнение таблицы 4000×40 по столбцам | 364 мс | 368 мс | 254 мс | 259 мс |
| Полное удаление таблицы по одной строке `remove_row(0)` ×8000 | 10.8 мс | 10.8 мс | 13.9 мс | 16.7 мс |
| То же `remove_row(last)` ×8000 | 14.8 мс | 15.7 мс | 17.1 мс | 17.0 мс |
| Добавление строк `add_row()` ×8000 | 11.3 мс | 11.3 мс | 8.7 мс | 9.0 мс |
| Вставка строк в начало `insert_row(0)` ×8000 | 8.2 мс | 8.4 мс | 8.2 мс | 8.0 мс |
| Вставка строк в середину `insert_row(середина)` ×8000 | 66.9 мс | 49.7 мс | 62.7 мс | 69.5 мс |
| Случайная смесь вставок/удалений по индексу, 4000 операций | 18.4 мс | 18.3 мс | 11.3 мс | 11.5 мс |
| 100 000 случайных `cell()` по таблице 800×63 | 48.1 мс | 48.1 мс | 22.8 мс | 21.4 мс |
| Вложенные таблицы: внешняя 300×5 + 2×2 в каждой ячейке | 12.3 мс | 12.4 мс | 8.4 мс | 8.4 мс |
| Документ: 500 абзацев + таблица 300×8 + `save_to_memory` | 8.7 мс | 8.6 мс | 7.1 мс | 6.9 мс |
| Повторное открытие сохранённого архива (`open_from_memory`) | 1.2 мс | 1.4 мс | 1.4 мс | 1.5 мс |
| Табличный Mail Merge на 400 строк данных + сохранение | 7.3 мс | 7.5 мс | 7.0 мс | 7.0 мс |

GCC и Clang (UCRT64, libstdc++) дают близкие результаты. В прежних сборках они были до ~2 раз медленнее MSVC на заполнении таблиц и случайном доступе `cell()` — причина не в алгоритмах, а в примитиве синхронизации: `std::shared_mutex` в MinGW/libstdc++ построен поверх winpthreads, где неконкурентные shared lock/unlock стоят ~76 нс против ~7 нс у нативного `SRWLOCK`, а один вызов `cell(r, c)` брал shared-lock трижды (проверка `is_valid()` через реестр удалённых узлов, кэш таблицы и обёртка возвращённой ячейки). Теперь библиотека использует переносимую внутреннюю блокировку чтения-записи (нативный `SRWLOCK` в Windows, `pthread_rwlock` в POSIX) и lock-free быстрый путь в `is_valid()`, когда с момента создания обёртки не было структурных удалений. На той же машине 100 000 случайных обращений `cell()` ускорились с ~51 мс до ~20 мс под GCC — на уровне сборки MSVC.

Сценарии подобраны под гарантии сложности: серийные `insert_row` / `remove_row` / `add_row` выполняются за амортизированное O(1) на операцию (кэш списка строк), заполнение ячеек `cell(r, c)` — за O(1) на ячейку (индекс ячеек строки с префиксными суммами `w:gridSpan`), и время растёт линейно по числу строк/ячеек. Мелкие таблицы (меньше 4 строк) обходятся без кэша и блокировок — накладных расходов на них нет.

#### Сборка и запуск бенчмарков

Бенчмарки (`benchmarks/benchmark_ooxpress.cpp`) собираются опцией `OOXPRESS_BUILD_BENCHMARKS` (по умолчанию включена при сборке корневого проекта) и не входят в `ctest` — это отдельная цель для ручных замеров:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOOXPRESS_BUILD_BENCHMARKS=ON
cmake --build build --target benchmark_ooxpress --parallel

# Аргумент — число прогонов на сценарий (по умолчанию 3, выводится лучший результат)
./build/benchmark_ooxpress 5
```

Замеры имеют смысл только в Release-сборке: в Debug кэш структуры таблиц дополнительно сверяется с DOM (отладочная проверка консистентности), и время операций не показательно.

</details>

## Безопасность (защита от ZIP-бомб и Path Traversal) и обработка ошибок

<details>
<summary><strong>Пример SecurityLimits и справочник ErrorCode</strong></summary>

При открытии внешних документов из недоверенных источников `ooxpress` контролирует потоковую распаковку в реальном времени (не доверяя заголовкам `uncompressed_size` внутри ZIP) и блокирует обход каталогов (`../`, абсолютные системные пути в `.rels`):

```cpp
ooxpress::Document doc;
doc.set_security_limits({
    .max_single_part_bytes = 32ULL * 1024ULL * 1024ULL, // Макс. 32 МБ на одну XML-часть
    .max_total_xml_bytes   = 128ULL * 1024ULL * 1024ULL,// Суммарная квота RAM: 128 МБ (включая медиа-части)
    .max_compression_ratio = 500.0,                     // Порог степени сжатия (эвристика раннего отказа;
                                                        // по умолчанию 1050 — выше физического потолка
                                                        // DEFLATE ~1032:1; жёсткие границы памяти — байтовые лимиты)
    .max_archive_entries   = 5000                       // Макс. число файлов в контейнере
});

if (!doc.open("untrusted.docx")) {
    const ooxpress::ErrorInfo info = doc.last_error_info();
    std::cerr << "Код ошибки: " << static_cast<int>(info.code)
              << " | Описание: " << info.message << "\n";
}
```

Основные коды `ErrorCode`, возвращаемые через `last_error_code()` / `last_error_info()`:

| Код | Ситуация |
| :--- | :--- |
| `FileNotFound` | Файл не существует по указанному пути |
| `FileAccessDenied` | Доступ запрещен, в том числе когда файл занят другой программой (открыт в Word) |
| `InvalidZipArchive` | Файл не является ZIP-контейнером или поврежден |
| `InvalidArgument` | Некорректные параметры: `insert_paragraph_before/after` для абзаца не из `body`, таблица 0×0, текст со встроенным `\0` (см. `TextRun::set_text`) |
| `InvalidTableCoordinates` | Выход за границы сетки таблицы или невыровненный диапазон слияния |
| `SecurityViolation`, `DecompressionLimitExceeded` | Path Traversal в `.rels`, превышение лимитов `SecurityLimits`, ZIP-бомба |
| `ZipFinalizationFailed`, `TempFileRenameFailed` | Не удалось дописать или атомарно переместить сохраняемый архив; существующий целевой файл при этом не изменяется |

</details>

## Внутреннее устройство и гарантии надежности

<details>
<summary><strong>Изоляция ABI, ротация якорей, XSD-сортировка, атомарное сохранение, кэш таблиц</strong></summary>

1. **Полная изоляция ABI (PIMPL + `XmlNodeHandle`)**  
   Публичные заголовки в `include/ooxpress/` не включают `pugixml.hpp` или `miniz.h`. Все легковесные обертки хранят непрозрачный указатель `detail::XmlNodeHandle` (размером `sizeof(void*)`). Вендоренные библиотеки живут в `vendor/`, и все их внутренние символы переименованы в приватное пространство с префиксом `ooxpress`, поэтому статическая линковка `ooxpress` никогда не конфликтует с собственными (других версий) копиями pugixml или miniz у потребителя.
2. **Ротация якорей жизни (`DocumentAnchorPtr`)**  
   Каждый экземпляр `Document` управляет косвенным якорем в куче. При перемещении `Document` адрес якоря остается валидным, а при вызове `open()`, `open_from_memory()` или `create_empty()` старый якорь безопасно обнуляется, предотвращая обращение к освобожденным узлам DOM (`is_valid() == false`).
3. **Строгая XSD-сортировка и сборка мусора OPC**  
   При сохранении `Document` синхронизированно очищает неиспользуемые связи и сиротские медиафайлы (`purge_unused_resources`), гарантирует непустоту `<w:hdr>` / `<w:ftr>` и `<w:txbxContent>`, а также упорядочивает теги в соответствии со схемами ECMA-376. Осиротевшие сноски и комментарии удаляются до проверки медиафайлов, поэтому принадлежавшие им картинки и связи тоже покидают архив.
4. **Атомарное сохранение без потери данных**  
   `save()` пишет во временный файл и заменяет цель только после успешной финализации ZIP и сброса буферов на диск (`fflush`/`fclose`). При любой ошибке записи усеченный архив не переименовывается поверх целевого файла, а временный файл удаляется.
5. **Кэш структуры таблиц (список строк и индекс ячеек)**  
   Серийные `insert_row` / `remove_row` / `add_row` и доступ по координатам `cell(r, c)` опираются на кэш структуры таблиц, хранящийся в реализации документа (PIMPL): два LRU-слота (внешняя и вложенная таблица не вытесняют друг друга) под переносимой внутренней блокировкой чтения-записи (нативный `SRWLOCK` в Windows, `pthread_rwlock` в POSIX) — const-чтение ничего не записывает, мутации DOM и кэша выполняются под одной блокировкой. Кэш сбрасывается при любых мутациях DOM вне табличных методов (Mail Merge, `clear`, удаление таблиц/абзацев, принятие ревизий, перезагрузка документа), а мутации строк через обёртки, не связанные с документом, отслеживаются глобальным счётчиком. Таблицы меньше 4 строк в кэш не попадают и разрешаются прямым обходом DOM.

</details>

## Ограничения и модель потокобезопасности

<details>
<summary><strong>Известные ограничения и модель потокобезопасности</strong></summary>

### Ограничения

* **Текстовые поля и векторные фигуры.** `add_text_box()` и `add_shape()` записывают фигуры как VML (`w:pict`: `v:shape`, `v:rect`, `v:roundrect`, `v:oval`, `v:line`), входящий в ECMA-376 Transitional и проходящий XSD-валидацию. При чтении поддерживаются также документы, созданные ранее с разметкой `wps:wsp` (Word 2010).
* **XML-части в кодировке UTF-16** при открытии не поддерживаются: pugixml разбирает UTF-8, и документ отклоняется с `ErrorCode::XmlParseError` и сообщением о неподдерживаемой кодировке UTF-16. На практике Word сохраняет XML-части в UTF-8.
* **Блочный шаблонизатор** (`{{#if ...}}` / `{{else}}` / `{{/if}}`, `{{#name}}` / `{{/name}}`, `{{#each name}}` / `{{/each}}`): блочные маркеры занимают весь абзац (он может быть разбит на несколько `<w:r>`). Inline-условия внутри одного абзаца (`Текст {{#if x}}...{{else}}...{{/if}} текст`) поддерживаются, могут быть вложенными и вычисляются по `conditions`, текущей строке цикла и `replacements`; в клонированных строках таблиц — по полям строки. Циклы по абзацам (`{{#name}}`) не выполняются внутри таблиц — для строк таблиц используется `{{#block}}...{{/block}}`. Вложенные циклы могут использовать одинаковое имя коллекции: плоский `paragraph_blocks` повторно итерируется с корректной областью видимости строк, а `nested_blocks` (`TemplateRecord { fields, children }`) задаёт иерархические дочерние коллекции. Маркеры, `{{image:...}}`, `{{markdown:...}}`, `{{html:...}}` и `{{include:...}}` распознаются только в самом шаблоне (значения из данных записываются буквально и не исполняются); фрагменты и подшаблоны вставляются после глобальной замены и повторно не раскрываются.
* **Комментарии 2.0, сравнение, разметка и сборка**: ветки комментариев хранят `w14:paraId` в `word/comments.xml` и метаданные ветки в `word/commentsExtended.xml` (расширение Word 2013+); как и у собственных файлов Word с ветками, строгая XSD-проверка чистого ECMA-376 сообщает об этих атрибутах расширения, а глубокий валидатор пакет принимает (обычные комментарии остаются строго XSD-валидными). `compare()` отслеживает текстовые и блочные изменения (изменения только форматирования не отслеживаются; таблицы сравниваются по ячейкам, структурные изменения таблиц сводятся к отслеживаемому содержимому ячеек). Импорт Markdown/HTML покрывает распространённое подмножество (изображения Markdown/HTML сохраняются как alt-текст; внешние ресурсы не загружаются). `append_document()`, `clone()` и `split_by_sections()` переносят блоки тела и их ресурсы (стили, нумерацию, медиа, диаграммы, гиперссылки, свойства секций), но не колонтитулы, сноски, концевые сноски и комментарии источника.
* **Подстановка изображений `{{image:key}}`:** если данные изображения не заданы или не читаются либо размеры не определяются, плейсхолдер остаётся в тексте без изменений.
* **`save()` без аргумента** пишет в путь, открытый через `open(path)`. После `create_empty()` и `open_from_memory()` путь по умолчанию не задан (нужно передать путь явно). Вызов `save(new_path)` не меняет путь по умолчанию: если документ был открыт из `A`, то последующий `save()` перезапишет `A`, а не `new_path`.
* **Висячие ссылки на отношения** (`r:id`/`r:embed` без соответствующих записей в `.rels`) из входного файла сохраняются как есть: библиотека не переписывает ссылки в существующем содержимом и не удаляет их автоматически.
* **Ошибки** сообщаются через возвращаемые значения, `ErrorCode` и `last_error_info()`; библиотека не бросает исключений для ошибок ввода-вывода и валидации (возможны только стандартные исключения выделения памяти, например `std::bad_alloc`).

### Модель потокобезопасности

* Отдельные экземпляры `Document` полностью независимы и могут использоваться в разных потоках без общей синхронизации.
* Один экземпляр `Document` **не является потокобезопасным для одновременного изменения**: мутации (абзацы, таблицы, стили, сохранение) должны выполняться под внешней блокировкой.
* `last_error()`, `last_error_code()` и `last_error_info()` потокобезопасны.
* Внутренний кэш структуры таблиц синхронизирован переносимой блокировкой чтения-записи (нативный `SRWLOCK` в Windows, `pthread_rwlock` в POSIX). Одновременное чтение без мутаций на практике не меняет DOM, однако API не даёт формальной гарантии потокобезопасности для произвольной комбинации методов одного экземпляра — для конкурентного использования рекомендуются отдельные `Document` или внешняя синхронизация.

</details>

## Структура репозитория

<details>
<summary><strong>Дерево каталогов</strong></summary>

```text
ooxpress/
├── benchmarks/                 # Бенчмарки производительности (benchmark_ooxpress, вне ctest)
├── cmake/                      # Шаблоны CMake Package Config и pkg-config (.pc.in)
├── docs/                       # Логотип (logo-light.svg, logo-dark.svg)
├── examples/                   # Примеры использования (отчеты, таблицы/графики, Mail Merge)
├── include/ooxpress/           # Публичные модульные заголовки C++20 API
│   ├── ooxpress.hpp            # Единый зонтичный заголовок (Umbrella Header)
│   ├── export.hpp              # Макросы экспорта DLL/SO и непрозрачный XmlNodeHandle
│   ├── types.hpp               # Перечисления, структуры параметров, лимиты и коды ошибок
│   ├── text_run.hpp            # Форматирование текстовых прогонов (<w:r>)
│   ├── objects.hpp             # Контейнеры TextBox и математические формулы Equation (OMML)
│   ├── paragraph.hpp           # Управление абзацами, списками, закладками и шаблонизацией
│   ├── table.hpp               # Движок Tables Pro (TableCell, TableRow, Table)
│   ├── header_footer.hpp       # Колонтитулы и поля нумерации страниц
│   └── document.hpp            # Классы Document и Section
├── scripts/                    # fetch_xsd.py (загрузка XSD ECMA-376) и validate_docx.py (XSD/PDF-валидация)
├── src/                        # Модули реализации (*.cpp); Document разбит по доменам:
│   │                           # document.cpp (ядро Document/Section), document_load.cpp,
│   │                           # document_resources.cpp, document_toc.cpp, document_styling.cpp,
│   │                           # document_notes.cpp, document_template.cpp, document_content.cpp,
│   │                           # document_charts.cpp, document_save.cpp
│   └── detail/                 # Приватное ядро: XSD-сортировщики, потоковые RAII-ZIP обертки
│                               # и document_impl.hpp (PIMPL Document::Impl, только для document_*.cpp)
├── tests/                      # Модульные и регрессионные тесты (test_regressions_1..8.cpp,
│                               # test_windows_header.cpp и др.) и фаззинг-цели (tests/fuzz/)
├── vendor/                     # Встроенные зависимости: pugixml и miniz (у каждой свой LICENSE)
├── CMakeLists.txt              # Конфигурация сборки, тестов и установки пакета
├── CHANGELOG.md                # История изменений (0.1.5-alpha)
└── LICENSE                     # Текст лицензии MIT
```

</details>

## Лицензия

Проект распространяется под лицензией [MIT](LICENSE).

### Сторонний код

В каталоге `vendor/` находятся две сторонние библиотеки, компилируемые прямо в состав `ooxpress` и изолированные от публичного ABI:

| Библиотека | Версия | Лицензия | Источник |
| :--- | :--- | :--- | :--- |
| [pugixml](https://pugixml.org/) | 1.16 | MIT (© Arseny Kapoulkine) | `vendor/pugixml/`, текст лицензии в `vendor/pugixml/LICENSE` (также встроен в `pugixml.hpp`) |
| [miniz](https://github.com/richgel999/miniz) | 3.1.2 | MIT-стиль (© RAD Game Tools, Valve Software, Rich Geldreich, Tenacious Software LLC) и посвящение в общественное достояние (Unlicense) | `vendor/miniz/`, текст лицензии в `vendor/miniz/LICENSE` (также встроен в `miniz.c` / `miniz.h`) |

Файлы лицензий лежат рядом с исходниками вендоренных библиотек (`vendor/pugixml/LICENSE`, `vendor/miniz/LICENSE`), устанавливаются вместе с документацией в `share/doc/ooxpress/licenses/{pugixml,miniz}/` и входят в пакеты vcpkg и Conan.

Все их внутренние символы переименованы в приватное пространство с префиксом `ooxpress`, поэтому они никогда не конфликтуют с собственными копиями этих библиотек у потребителя (см. [«Внутреннее устройство»](#внутреннее-устройство-и-гарантии-надежности)).
