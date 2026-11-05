# DocxLite 📄⚡

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-success.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Dependencies](https://img.shields.io/badge/Dependencies-Bundled-brightgreen.svg)](#-acknowledgments)

[Русский](README.md) | **English**

---

**DocxLite** is a high-performance, lightweight C++20 library for creating, reading, and modifying Microsoft Word (`.docx`) documents without any external system dependencies or MS Office installation.

The library is designed with strict adherence to the **ECMA-376 (Office Open XML)** standard, zero-copy string handling (`std::string_view`), atomic disk writes, and a clean, modern C++ API.

## 📌 Table of Contents
1. [Key Features](#-key-features)
2. [Quick Start & Build](#-quick-start--build)
3. [API Guide](#-api-guide)
   - [Document Lifecycle](#1-document-lifecycle)
   - [Page Layout & Section Breaks](#2-page-layout--section-breaks)
   - [Watermark](#3-watermark)
   - [Lists & Text Formatting](#4-lists--text-formatting)
   - [Tables & Text Boxes](#5-tables--text-boxes)
   - [Equations & Charts](#6-equations--charts)
4. [Error Handling](#-error-handling--diagnostics)
5. [Architecture & OpenXML Guarantees](#-architecture--openxml-guarantees)
6. [Roadmap](#-roadmap)
7. [Acknowledgments](#-acknowledgments)

---

## 🎯 Key Features

* **Zero External Dependencies**: Embedded with `pugixml` (lightning-fast XML DOM) and `miniz` (ZIP container handling). No external package managers or shared libraries required.
* **100% MS Word Compatibility**: Automatic sorting of child elements in `<w:pPr>`, `<w:sectPr>`, `<w:pgBorders>`, and DrawingML structures ensures that Word opens files without unreadable content warnings.
* **Safe File I/O**: Documents are written atomically using a temporary `.tmp` file. If Word has locked the target file, your original file remains untouched.
* **Modern C++20**: Designated initializers (`{.bold = true, .color_hex = "1F4E79"}`), `std::string_view`, RAII wrappers for archive streams, and detailed `ErrorInfo` structures instead of exceptions.

---

## 🚀 Quick Start & Build

### Requirements
* **C++20** compliant compiler (GCC 10+, Clang 11+, MSVC 2019+)
* **CMake** 3.20 or newer

### Building
```bash
git clone https://github.com/Masterhard1/DocxLite.git
cd DocxLite
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

---

## 📖 API Guide

### 1. Document Lifecycle
```cpp
#include "src/DocxLite.hpp"

docxlite::Document doc;

// Create a new blank document
doc.create_empty();

// Or open an existing .docx file for reading and modification
if (!doc.open("template.docx")) {
    std::cerr << doc.last_error() << "\n";
}

// Extract plain text from the entire document (including tables)
std::string text = doc.get_text();

// Save document atomically
doc.save("output.docx");
```

### 2. Page Layout & Section Breaks
```cpp
// Set A4 size and margins
doc.set_page_size(docxlite::PageSizePreset::A4, docxlite::PageOrientation::Portrait);
doc.set_page_margins(docxlite::PageMarginPreset::Normal);

// Page background color and decorative borders
doc.set_page_color("F8F9FA");
doc.set_page_borders({
    .style = docxlite::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 24.0
});

// Section break: switches the NEXT page to LANDSCAPE orientation!
doc.add_section_break(docxlite::PageOrientation::Landscape, docxlite::SectionBreakType::NextPage);

// Paragraph-level pagination control:
auto p = doc.add_paragraph("Table Caption");
p.set_page_break_before(true);   // Always start this paragraph on a new page
p.set_keep_with_next(true);      // Keep on the same page with the following item
p.set_keep_lines_together(true); // Prevent paragraph lines from splitting across pages
```

### 3. Watermark
Native VML WordArt watermark centered precisely relative to the page margins:
```cpp
doc.set_watermark("CONFIDENTIAL", "D0D7DE", docxlite::WatermarkLayout::Diagonal);
```

### 4. Lists & Text Formatting
```cpp
// Paragraph with mixed inline styles
auto p = doc.add_paragraph();
p.add_run("Bold navy text", {.bold = true, .color_hex = "1F4E79"});
p.add_run(" and superscript", {.vert_align = docxlite::VerticalAlign::Superscript});

// Bulleted list (automatically generates word/numbering.xml)
auto li = doc.add_paragraph("Bulleted list item");
li.set_list(docxlite::ListType::Bulleted, 0); // Nesting level 0..8
```

### 5. Tables & Text Boxes
```cpp
// Tables
auto tbl = doc.add_table(3, 3);
tbl.cell(0, 0).set_text("Header", {.bold = true});
tbl.cell(0, 1).set_text("Value");

// Standalone Text Box
auto tb = doc.add_text_box({
    .width_pt = 320.0,
    .height_pt = 70.0,
    .fill_color_hex = "FFFFFF",
    .border_color_hex = "2E75B5",
    .rounded_corners = true,
    .internal_margin_pt = 8.0
});
tb.add_paragraph("Text inside the box");
```

### 6. Equations & Charts
```cpp
// Office Math ML Equation
auto eq = doc.add_equation();
eq.add_text("f(x) = ");
eq.add_integral("0", "1", "x² dx = ");
eq.add_fraction("1", "3");

// Hyperlink
doc.add_hyperlink("Open Repository", "https://github.com/Masterhard1/DocxLite");

// Bar Chart
docxlite::ChartData chart;
chart.title = "Quarterly Revenue";
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "2025", .values = {120.0, 150.0, 180.0, 210.0}});
doc.add_chart(chart);
```

---

## 🛡️ Error Handling & Diagnostics

Methods return `bool`, while full diagnostic details are stored in `Document::last_error_info()`:

```cpp
if (!doc.save("output.docx")) {
    const auto& err = doc.last_error_info();
    std::cerr << "Error code:  " << static_cast<int>(err.code) << "\n"
              << "Message:     " << err.message << "\n"
              << "Target path: " << err.target_path << "\n";
}
```

---

## 🏗️ Architecture & OpenXML Guarantees

The ECMA-376 standard strictly enforces child tag order (`xsd:sequence`). Transposing even two adjacent tags causes Word to report a file corruption error. `DocxLite` handles this automatically:
* Tree sorting for `<w:pPr>` (`sort_pPr`) and `<w:sectPr>` (`sort_sect_pr`).
* Complete OPC package generation (`[Content_Types].xml`, `_rels/.rels`, `word/_rels/document.xml.rels`, `docProps/`).
* First-page header isolation and odd/even headers support.

---

## 🗺️ Roadmap

Planned features:
- [ ] **Table Pro**: horizontal (`gridSpan`) and vertical (`vMerge`) cell merging, cell background shading, `cantSplit` row settings.
- [ ] **Template Engine**: search and replace for `{{placeholder}}` tags preserving original run formatting.
- [ ] **Footnotes & Endnotes**: page footnotes and document endnotes.
- [ ] **Table of Contents (TOC)**: auto-updating document TOC.

---

## 🌟 Acknowledgments

This project relies on fantastic, battle-tested open-source libraries:
* **[pugixml](https://pugixml.org/)** — ultra-fast, lightweight XML parser and DOM tree builder.
* **[miniz](https://github.com/richgel999/miniz)** — compact Deflate/Inflate implementation and ZIP container compressor.

*An AI assistant was subtly (and productively) involved in designing, refactoring, and polishing the codebase 🤖.*