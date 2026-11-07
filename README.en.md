# DocxLite

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=c%2B%2B)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-2E7D32.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![Zero Dependencies](https://img.shields.io/badge/Dependencies-Zero%20External-brightgreen.svg)](#-internal-architecture--reliability-guarantees)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

[Русский](README.md) | **English**

**DocxLite** is a fast, self-contained, modular C++20 library for creating, reading, introspecting, and modifying Microsoft Word (`.docx`) documents directly at the **ECMA-376 (Office Open XML)** specification level.

It requires zero external system dependencies, no COM automation, and no installed Microsoft Office. Everything needed for high-speed XML DOM manipulation (`pugixml`) and Open Packaging Conventions ZIP archiving (`miniz`) is vendored directly inside the source tree and compiles out of the box into a lightweight static library in seconds on Linux, macOS, and Windows.

---

## Table of Contents

1. [Why DocxLite?](#-why-docxlite)
2. [Feature Matrix](#-feature-matrix)
3. [Building & CMake Integration](#-building--cmake-integration)
4. [Comprehensive API Guide](#-comprehensive-api-guide)
   - [Document Lifecycle: Create, Open, Inspect & Save](#1-document-lifecycle-create-open-inspect--save)
   - [Page Geometry, Margins, Borders & Multi-Section Layouts](#2-page-geometry-margins-borders--multi-section-layouts)
   - [Headers, Footers, Page Numbering, Cover Pages & Watermarks](#3-headers-footers-page-numbering-cover-pages--watermarks)
   - [Typography, Paragraphs, Symbols & Multilevel Lists](#4-typography-paragraphs-symbols--multilevel-lists)
   - [Tables Pro: Grid Layout, Cell Merging & Styling](#5-tables-pro-grid-layout-cell-merging--styling)
   - [Office Math ML (OMML) Equations](#6-office-math-ml-omml-equations)
   - [Images, Vector Shapes, TextBoxes & Native Charts](#7-images-vector-shapes-textboxes--native-charts)
5. [Exception-Free Error Handling](#-exception-free-error-handling)
6. [Internal Architecture & Reliability Guarantees](#-internal-architecture--reliability-guarantees)
7. [Repository Layout](#-repository-layout)

---

## Why DocxLite?

Most C++ libraries targeting `.docx` are either abandoned wrappers that only support basic plain-text paragraphs, require complex third-party dependency chains (`libxml2`, `libzip`, `zlib`, `Boost`), or are expensive commercial SDKs.

**DocxLite** was built to solve this cleanly:
* **Modern C++20**: Fully embraces `std::format`, `<concepts>`, `std::span`, `std::string_view`, and strict RAII memory/resource management semantics.
* **Frictionless Build**: Clone the repository or add it via `add_subdirectory`—it compiles immediately with GCC, Clang, or MSVC under strict warning flags.
* **Strict ECMA-376 Schema Compliance**: Desktop Microsoft Word enforces strict `xsd:sequence` ordering for child elements inside property bags like `<w:pPr>`, `<w:tcPr>`, and `<w:tblPr>`. `DocxLite` automatically sorts property nodes according to the schema so documents open cleanly without corruption prompts.
* **Safe Round-Trip Editing**: When opening an existing `.docx`, `DocxLite` preserves the original DOM trees of `word/_rels/document.xml.rels`, `[Content_Types].xml`, and `word/settings.xml`. It also streams existing media binaries lazily from the source archive to the destination without inflating them into RAM (Zero-RAM Streaming).

---

## Feature Matrix

| Module | Supported Capabilities |
| :--- | :--- |
| **Page & Sections** | Presets (`A4`, `A3`, `A5`, `Letter`, `Legal`, `Executive`) and custom dimensions; `Portrait` & `Landscape` orientations; section breaks (`NextPage`, `Continuous`, `EvenPage`, `OddPage`); multi-column layouts with separator lines; page background color and decorative page borders. |
| **Headers, Footers & Watermarks** | Independent `Default`, `FirstPage`, and `EvenPages` headers/footers; dynamic `PAGE` and `NUMPAGES` fields; built-in cover page generator (`Modern`, `Corporate`, `Minimalist`); native VML WordArt watermarks with customizable opacity and diagonal/horizontal layout. |
| **Typography & Lists** | Fonts, point sizes, HEX colors, Office `ThemeColor` (with `shade`/`tint`), bold, italic, underline, strikethrough, `Superscript`/`Subscript`, highlight markers, run & paragraph shading, custom paragraph borders, indentation, line spacing rules, pagination control, and 9-level bulleted/numbered lists. |
| **Tables Pro** | Explicit `<w:tblGrid>` column width management, exact (`dxa`) and percentage (`pct`) widths, horizontal (`gridSpan`), vertical (`vMerge`), and 2D rectangular (`merge_range`) cell merging, repeating header rows (`tblHeader`), non-splitting rows (`cantSplit`), exact/minimum row heights, cell shading, vertical alignment, custom borders, `noWrap`, and cell margins (`tcMar`). |
| **Mathematics (OMML)** | Native `<m:oMath>` equations: fractions, n-th degree radicals, superscripts, subscripts, auto-scaling parentheses, definite integrals, summations, and `N × M` matrices. |
| **Graphics & Charts** | `PNG`, `JPEG`, `BMP`, and `GIF` insertion from disk or memory buffers; vector shapes (`Rectangle`, `RoundedRectangle`, `Ellipse`, `Line`); rich `TextBox` containers with nested tables and paragraphs; native DrawingML charts (`Bar`, `Line`, `Pie`). |

---

## Building & CMake Integration

### Requirements
* **C++20** compiler (`GCC 10+`, `Clang 11+`, `MSVC 2019+`)
* **CMake** `3.20` or newer

### Standalone Build & Integration Test
```bash
git clone https://github.com/Masterhard1/DocxLite.git
cd DocxLite
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Run the end-to-end round-trip modular test suite
ctest --test-dir build --output-on-failure
```

### Embedding in Your Project
Drop `DocxLite` into your source tree (or fetch it via CMake `FetchContent`) and link against the target:

```cmake
add_subdirectory(external/DocxLite)
target_link_libraries(your_target PRIVATE DocxLite)
```

---

## Comprehensive API Guide

All classes and types reside in the `docxlite` namespace and require a single modular header include:
```cpp
#include <docxlite/docxlite.hpp> // Modular C++20 API
// #include "DocxLite.hpp"       // Legacy backwards-compatibility header
```

### 1. Document Lifecycle: Create, Open, Inspect & Save

```cpp
docxlite::Document doc;

// Option A: Initialize a new blank document in memory
doc.create_empty();

// Option B: Open an existing .docx file for inspection or modification
if (!doc.open("input.docx")) {
    std::cerr << "Open failed: " << doc.last_error() << "\n";
    return;
}

// Extract all plain text (including paragraphs, tables, and equations)
std::string full_text = doc.get_text();

// Append new content
doc.add_paragraph("Appended paragraph", {.bold = true, .font_size_pt = 12.0});

// Save atomically (writes to a temporary .tmp file first to prevent corruption)
if (!doc.save("output.docx")) {
    const auto& err = doc.last_error_info();
    std::cerr << "Save error [" << err.system_code << "]: " << err.message << "\n";
}
```

---

### 2. Page Geometry, Margins, Borders & Multi-Section Layouts

You can configure global page properties or split a document into multiple sections—for example, rotating a single page to `Landscape` for a wide financial table or switching to a two-column layout mid-page:

```cpp
// Set A4 Portrait and standard 1-inch (72 pt) margins
doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
doc.set_page_margins(docxlite::PageMarginPreset::Normal);

// Or specify custom margins in points (top, bottom, left, right)
doc.set_page_margins(56.7, 56.7, 85.0, 42.5);

// Set page background tint and decorative double border
doc.set_page_color("FAFBFD");
doc.set_page_borders({
    .style = docxlite::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 20.0
}, docxlite::PageBorderOffset::Page);

// Insert a section break that switches the NEXT page to LANDSCAPE
doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);
doc.add_paragraph("This section is formatted in Landscape orientation.");

// Switch back to Portrait and enable a 2-column layout with a vertical divider line
doc.add_section_break(docxlite::PageOrientation::Portrait, docxlite::SectionBreakType::NextPage);
doc.add_section_break(docxlite::SectionBreakType::Continuous);
doc.set_columns(2, 24.0, /*separator_line=*/true);
```

---

### 3. Headers, Footers, Page Numbering, Cover Pages & Watermarks

```cpp
// Generate a styled cover page (automatically enables w:titlePg so page 1 has no header/footer)
doc.add_cover_page({
    .title = "System Architecture Specification",
    .subtitle = "High-Throughput Native Document Pipeline",
    .author = "Core Systems Team",
    .organization = "DocxLite Engineering",
    .date = "November 2026",
    .abstract_text = "Executive summary with an accented left border.",
    .style = docxlite::CoverPageStyle::Modern
});

// Configure Default Header
auto hdr = doc.header(docxlite::HeaderFooterType::Default);
auto hp = hdr.add_paragraph("DocxLite Specification", {.italic = true, .color_hex = "595959"});
hp.set_alignment(docxlite::Alignment::Right);

// Configure Default Footer with dynamic Word PAGE and NUMPAGES fields
auto ftr = doc.footer(docxlite::HeaderFooterType::Default);
ftr.add_page_number(docxlite::Alignment::Center, "Page ", " of ", "");

// Add a diagonal VML WordArt watermark across the document
doc.set_watermark({
    .text = "CONFIDENTIAL",
    .font_family = "Calibri",
    .color_hex = "D0D7DE",
    .opacity = 0.45,
    .layout = docxlite::WatermarkLayout::Diagonal
});
```

---

### 4. Typography, Paragraphs, Symbols & Multilevel Lists

`Paragraph` manages a sequence of `TextRun` nodes. Whenever a run contains leading, trailing, or consecutive internal spaces, `TextRun::set_text` automatically sets `xml:space="preserve"` so Word never collapses your formatting.

```cpp
// Heading 1 with keep-with-next pagination lock
auto h1 = doc.add_paragraph("1. Technical Specifications");
h1.set_heading_level(1);
h1.set_keep_with_next(true);

// Rich inline formatting within a single paragraph
auto p = doc.add_paragraph();
p.set_alignment(docxlite::Alignment::Justify);
p.set_spacing(/*before_pt=*/6.0, /*after_pt=*/8.0, /*line_multiplier=*/1.15);
p.set_indent(/*left_pt=*/0.0, /*right_pt=*/0.0, /*first_line_pt=*/24.0);

p.add_run("Operating threshold is ", {.font_family = "Calibri", .font_size_pt = 11.0});
p.add_run("1538 ", {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_symbol(docxlite::Symbol::Degree, {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_run("C ", {.bold = true, .font_size_pt = 11.0, .color_hex = "C00000"});
p.add_symbol(docxlite::Symbol::PlusMinus);
p.add_run(" 0.5%", {.italic = true});

// Callout / quote block with background shading and a thick left border
auto callout = doc.add_paragraph("Note: All OpenXML unit conversions (pt, twips, EMUs) are handled automatically.");
callout.set_shading("EEF2F7");
callout.set_border(docxlite::BorderPosition::Left, {
    .style = docxlite::BorderStyle::Single,
    .size_pt = 3.0,
    .color_hex = "2E75B5",
    .space_pt = 8.0
});

// Multilevel lists (automatically generates word/numbering.xml)
auto li0 = doc.add_paragraph("Top-level bullet item");
li0.set_list(docxlite::ListType::Bulleted, /*level=*/0);

auto li1 = doc.add_paragraph("Nested sub-bullet (level 1)");
li1.set_list(docxlite::ListType::Bulleted, /*level=*/1);
```

---

### 5. Tables Pro: Grid Layout, Cell Merging & Styling

The **Tables Pro** engine provides full control over table geometry and cell layout:

* **`set_column_widths`**: generates the mandatory `<w:tblGrid><w:gridCol w:w="..."/></w:tblGrid>` structure and updates every cell's `<w:tcW>` taking its `gridSpan` into account.
* **`merge_cells_horizontal(row, start_col, span)`**: merges cells horizontally, combines their widths, and removes absorbed `<w:tc>` nodes.
* **`merge_cells_vertical(col, start_row, count)`**: applies `<w:vMerge w:val="restart"/>` and `<w:vMerge/>` across rows.
* **`merge_range(top_row, left_col, bottom_row, right_col)`**: merges an arbitrary 2D rectangular block of cells.
* **Logical grid indexing `cell(row, col)`**: resolves logical column indices accurately even after horizontal merges.

```cpp
auto tbl = doc.add_table(4, 4);
tbl.set_alignment(docxlite::Alignment::Center);
tbl.set_column_widths({140.0, 110.0, 110.0, 120.0});
tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);

// Configure repeating header row
auto hdr_row = tbl.rows()[0];
hdr_row.set_header(true);     // Repeat header row at the top of each page
hdr_row.set_cant_split(true); // Prevent row from splitting across page breaks
hdr_row.set_height(26.0, docxlite::RowHeightRule::AtLeast);

for (auto& cell : hdr_row.cells()) {
    cell.set_background_color("1F4E79");
    cell.set_vertical_alignment(docxlite::CellVerticalAlign::Center);
}

tbl.cell(0, 0).set_text("Department", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 1).set_text("Semi-Annual Metrics (H1 & H2)", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 3).set_text("Total", {.bold = true, .color_hex = "FFFFFF"});

// Merge columns 1 and 2 in row 0
tbl.merge_cells_horizontal(/*row=*/0, /*start_col=*/1, /*span=*/2);

// Merge a 2x2 rectangular block (rows 1..2, columns 1..2)
tbl.cell(1, 1).set_text("Merged 2x2 Region", {.italic = true});
tbl.cell(1, 1).set_background_color("FFF8E1");
tbl.cell(1, 1).set_vertical_alignment(docxlite::CellVerticalAlign::Center);
tbl.merge_range(/*top_row=*/1, /*left_col=*/1, /*bottom_row=*/2, /*right_col=*/2);

// Individual cell customization
auto summary_cell = tbl.cell(3, 3);
summary_cell.set_text("100%", {.bold = true, .color_hex = "2E7D32"});
summary_cell.set_no_wrap(true);
summary_cell.set_border(docxlite::BorderPosition::Bottom, {
    .style = docxlite::BorderStyle::Double,
    .size_pt = 2.0,
    .color_hex = "1F4E79"
});
```

---

### 6. Office Math ML (OMML) Equations

`Equation` constructs native `<m:oMath>` trees that are fully editable inside Microsoft Word's built-in equation editor:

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

### 7. Images, Vector Shapes, TextBoxes & Native Charts

```cpp
// 1. Insert an image from disk or directly from a memory buffer
doc.add_image("logo.png", /*width_px=*/180.0, /*height_px=*/60.0, docxlite::Alignment::Center);

auto p_img = doc.add_paragraph();
doc.add_image_from_memory(p_img, raw_bytes.data(), raw_bytes.size(), "png", 120.0, 80.0);

// 2. Standalone TextBox with rounded corners and a nested table
auto tb = doc.add_text_box({
    .width_pt = 360.0,
    .height_pt = 95.0,
    .fill_color_hex = "F8F9FA",
    .border_color_hex = "2E75B5",
    .border_size_pt = 1.0,
    .rounded_corners = true,
    .internal_margin_pt = 8.0
});
tb.add_paragraph("Module Summary", {.bold = true, .color_hex = "1F4E79"});
auto inner_tbl = tb.add_table(2, 2);
inner_tbl.cell(0, 0).set_text("Revision");
inner_tbl.cell(0, 1).set_text("DL-2026");

// 3. Native DrawingML Chart (Bar, Line, Pie)
docxlite::ChartData chart;
chart.title = "Quarterly Throughput";
chart.type = docxlite::ChartType::Bar;
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "Target", .values = {100.0, 120.0, 140.0, 160.0}});
chart.series.push_back({.name = "Actual", .values = {108.0, 135.0, 152.0, 185.0}});
doc.add_chart(chart);
```

---

## Exception-Free Error Handling

`DocxLite` never throws C++ exceptions across its public API boundary on I/O failures or malformed files. All fallible operations return `bool` and populate a detailed `ErrorInfo` struct (including the underlying OS `errno` / system error code):

```cpp
if (!doc.save("report.docx")) {
    const docxlite::ErrorInfo& info = doc.last_error_info();
    std::cerr << "DocxLite Error Code: " << static_cast<int>(info.code) << "\n"
              << "OS System Code:      " << info.system_code << "\n"
              << "Target Path:         " << info.target_path << "\n"
              << "Diagnostic Message:  " << info.message << "\n";
}
```
If `report.docx` is locked by an open Microsoft Word instance during `save()`, `DocxLite` preserves the newly generated archive at `report.docx.tmp` and reports its path in `info.message` so no data is ever lost.

---

## Internal Architecture & Reliability Guarantees

1. **Deterministic XSD Sequence Sorting (`sort_pPr`, `sort_tcPr`, `sort_trPr`, `sort_tblPr`, `sort_sect_pr`)**  
   The ECMA-376 specification mandates a strict child element order (`xsd:sequence`). `DocxLite` lets you call property setters in any order and automatically sorts the underlying XML nodes using C++20 tag-ranking concepts to perfectly match the schema.
2. **OPC Relationship & Content-Type Graph Preservation**  
   When `open()` is called on an existing document, `DocxLite` loads and retains the DOM trees of `word/_rels/document.xml.rels`, `[Content_Types].xml`, and `word/settings.xml`. During `save()`, new relationships are seamlessly upserted into the existing graph.
3. **Zero-RAM Lazy Media Streaming**  
   Opening a `.docx` containing hundreds of megabytes of high-resolution images consumes virtually zero extra memory: `DocxLite` indexes only the relationship metadata and streams the compressed binary entries directly from the source ZIP archive into the destination archive during `save()` via `mz_zip_writer_add_from_zip_reader`.

---

## Repository Layout

```text
DocxLite/
├── include/docxlite/       # Modular C++20 Public API Headers
│   ├── docxlite.hpp        # Umbrella Header
│   ├── types.hpp           # Enums, structs, and error codes
│   ├── text_run.hpp        # Text chunk styling
│   ├── objects.hpp         # TextBoxes and OMML Equations
│   ├── paragraph.hpp       # Paragraph formatting and lists
│   ├── table.hpp           # Tables Pro engine (TableCell, TableRow, Table)
│   ├── header_footer.hpp   # Headers, footers, and page fields
│   └── document.hpp        # Central Document Facade
├── src/                    # Translation Units (*.cpp)
│   ├── detail/             # Private Core: XSD sorters and RAII ZIP guards
│   └── DocxLite.hpp        # Legacy backwards-compatibility shim
├── vendor/                 # Vendored Dependencies: pugixml & miniz
├── main.cpp                # Comprehensive Showcase & Unit/Integration Tests
└── CMakeLists.txt          # CMake Static Library Build Configuration
```