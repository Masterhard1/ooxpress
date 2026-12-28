# ooxpress

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=c%2B%2B)](https://isocpp.org/)
[![ECMA-376](https://img.shields.io/badge/OpenXML-ECMA--376-2E7D32.svg)](https://www.ecma-international.org/publications-and-standards/standards/ecma-376/)
[![Zero Dependencies](https://img.shields.io/badge/Dependencies-Zero%20External-brightgreen.svg)](#internal-architecture--reliability-guarantees)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Status: alpha](https://img.shields.io/badge/status-0.1.0--alpha-orange.svg)](#project-status)

[Русский](README.md) | **English**

**ooxpress** is a high-performance, self-contained, modular C++20 library for creating, reading, introspecting, templating (Mail Merge), and modifying Microsoft Word (`.docx`) documents directly at the **ECMA-376 (Office Open XML)** specification level.

It requires zero external system dependencies, no COM automation, and no installed Microsoft Office. Everything needed for fast XML DOM manipulation (`pugixml`) and Open Packaging Conventions ZIP archiving (`miniz`) is vendored directly inside the source tree and strictly isolated behind a clean PIMPL ABI boundary.

## Project Status

**`0.1.0-alpha` (pre-release).** The library is in alpha: the public API may change before `1.0.0` is reached. Changes are tracked in [`CHANGELOG.md`](CHANGELOG.md); known limitations and the thread-safety model are described in [Limitations & Thread-Safety](#limitations--thread-safety).

## Download

Prebuilt **0.1.0-alpha** binaries for Windows x64 are published on the [Releases](https://github.com/Masterhard1/ooxpress/releases/tag/v0.1.0-alpha) page:

| Compiler | Library type | Archive |
| :--- | :--- | :--- |
| MSVC 14.44 (Visual Studio 2022) | static (`ooxpress.lib`, `/MD`) | [ooxpress-0.1.0-alpha-windows-x64-msvc-static.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.0-alpha/ooxpress-0.1.0-alpha-windows-x64-msvc-static.zip) |
| MSVC 14.44 (Visual Studio 2022) | shared (`ooxpress.dll` + import library) | [ooxpress-0.1.0-alpha-windows-x64-msvc-shared.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.0-alpha/ooxpress-0.1.0-alpha-windows-x64-msvc-shared.zip) |
| GCC 16.2.0 (MSYS2 UCRT64) | static (`libooxpress.a`) | [ooxpress-0.1.0-alpha-windows-x64-mingw-gcc-static.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.0-alpha/ooxpress-0.1.0-alpha-windows-x64-mingw-gcc-static.zip) |
| GCC 16.2.0 (MSYS2 UCRT64) | shared (`libooxpress.dll` + `libooxpress.dll.a`) | [ooxpress-0.1.0-alpha-windows-x64-mingw-gcc-shared.zip](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.0-alpha/ooxpress-0.1.0-alpha-windows-x64-mingw-gcc-shared.zip) |

SHA-256 checksums — [SHA256SUMS.txt](https://github.com/Masterhard1/ooxpress/releases/download/v0.1.0-alpha/SHA256SUMS.txt). Each archive contains: public headers `include/ooxpress/`, the library, the CMake package (`ooxpressConfig.cmake`), `ooxpress.pc`, `LICENSE`, README and CHANGELOG. Source archives on the release page do not include tests, fuzzers, benchmarks, or vcpkg/Conan recipes.

---

## Table of Contents

1. [Why ooxpress?](#why-ooxpress)
2. [Feature Matrix](#feature-matrix)
3. [Building, Installation & CMake Integration](#building-installation--cmake-integration)
4. [Comprehensive API Guide](#comprehensive-api-guide)
   - [1. Document Lifecycle: Disk, In-Memory (Zero-Copy) & Metadata](#1-document-lifecycle-disk-in-memory-zero-copy--metadata)
   - [2. Template Engine (Mail Merge) & Split-Run Coalescing](#2-template-engine-mail-merge--split-run-coalescing)
   - [3. Page Geometry, Margins, Borders & Multi-Section Management (`Section`)](#3-page-geometry-margins-borders--multi-section-management-section)
   - [4. Headers, Footers, Page Numbering, TOC, Cover Pages & Watermarks](#4-headers-footers-page-numbering-toc-cover-pages--watermarks)
   - [5. Typography, Custom Styles, Hyperlinks, Bookmarks & Lists](#5-typography-custom-styles-hyperlinks-bookmarks--lists)
   - [6. Footnotes, Endnotes, Comments & Revision Sanitization](#6-footnotes-endnotes-comments--revision-sanitization)
   - [7. Tables Pro: Grid Layout, Cell Merging & Dynamic Rows](#7-tables-pro-grid-layout-cell-merging--dynamic-rows)
   - [8. Office Math ML (OMML) Equations](#8-office-math-ml-omml-equations)
   - [9. Images, Vector Shapes, TextBoxes & Native Charts](#9-images-vector-shapes-textboxes--native-charts)
5. [Security Hardening (ZIP-Bomb & Path Traversal Protection) & Error Handling](#security-hardening-zip-bomb--path-traversal-protection--error-handling)
6. [Performance Benchmarks](#performance-benchmarks)
7. [Internal Architecture & Reliability Guarantees](#internal-architecture--reliability-guarantees)
8. [Repository Layout](#repository-layout)

---

## Why ooxpress?

* **Modern C++20 & Clean Public ABI**: Built with `std::format`, `<concepts>`, `std::span`, `std::string_view`, C++20 heterogeneous lookup (`TransparentStringHash`), and pointer-sized `XmlNodeHandle` wrappers—neither `pugixml` nor `miniz` ever leak into user translation units.
* **Use-After-Free Protection**: Lightweight wrappers (`Paragraph`, `Table`, `Section`, `HeaderFooter`, `TextBox`, `Equation`) track their owning `Document` via an indirect heap anchor (`DocumentAnchorPtr`) that survives `std::move(Document)`, automatically invalidates stale handles when a document is reopened, and detects structural deletions (`remove_table`, `remove_paragraph`, `remove_row`, `remove_header` / `remove_footer`, `clear`, `coalesce_runs`, `replace_all`, `merge_cells_horizontal`, `set_watermark` / `clear_watermark`, `accept_all_revisions_and_strip_comments`, template rendering, subtree-removing `set_text`, and others): a wrapper whose node was removed — at any nesting depth — reports `is_valid() == false`.
* **ECMA-376 XSD Conformance**: Desktop Microsoft Word relies on strict `xsd:sequence` ordering inside `<w:rPr>`, `<w:pPr>`, `<w:tcPr>`, `<w:trPr>`, `<w:tblPr>`, `<w:sectPr>`, `<w:settings>`, and `docProps/app.xml`. `ooxpress` automatically sorts child elements and enforces container invariants. Generated documents, including text boxes and vector shapes (emitted as VML `w:pict`/`v:shape`), validate against the official ECMA-376 5th edition Transitional XSD schemas.
* **Resilient Mail Merge Engine**: Automatically heals placeholders (`{{client_name}}`) split across multiple `<w:r>` nodes by Word's spellchecker (`<w:proofErr/>`) and revision tracking (`w:rsidR`), and clones table rows via `{{#block}}...{{/block}}` markers, regenerating `wp:docPr`, `pic:cNvPr`, and bookmark IDs in every copy so that IDs stay unique within the document.
* **Faithful Round-Trip for Word Files**: Setters enable toggle flags that carry an explicit `w:val="0"/"false"`, lists reuse `numId` values from the opened document's `word/numbering.xml`, metadata is never overwritten with defaults, and external (`TargetMode="External"`) resources do not break saving.
* **In-Memory I/O & Zero-RAM Media Streaming**: Open and save `.docx` packages directly in memory buffers (`std::span` / `std::vector<std::byte>`), and stream untouched media binaries directly from source to destination archives during round-trip editing without inflating them in RAM.

---

## Feature Matrix

| Module | Supported Capabilities |
| :--- | :--- |
| **I/O & OPC Package** | Atomic disk save (via `.tmp` rename) and in-memory I/O (`open_from_memory`, `save_to_memory`); package metadata (`docProps/core.xml` and `docProps/app.xml`, with relationships added to `_rels/.rels` on save); configurable `SecurityLimits`; if the temporary file cannot be fully written (e.g. disk full), the existing target file is left untouched. |
| **Page & Sections (`Section`)** | Presets (`A4`, `A3`, `A5`, `Letter`, `Legal`, `Executive`) and custom dimensions; `Portrait` & `Landscape` orientations (explicit `w:orient` attribute; when absent, inferred from the `w > h` aspect ratio as written by third-party generators); section breaks (`NextPage`, `Continuous`, `EvenPage`, `OddPage`); multi-column layouts; page background color and borders; full multi-section introspection (`sections()`, `last_section()`). |
| **Headers, Footers, TOC & Watermarks** | Per-section `Default`, `FirstPage`, and `EvenPages` headers/footers; dynamic `PAGE` and `NUMPAGES` fields; native Table of Contents (`TOC \o "1-N"`, rebuilt on `save()` with correct handling of `Continuous` section breaks); 5 cover page styles (`Modern`, `Minimalist`, `Corporate`, `Elegant`, `Technical`); VML WordArt watermarks (`Diagonal`, `Horizontal`) applied to every section. |
| **Typography, Styles & Lists** | Stylesheet management in `word/styles.xml` (`set_default_font`, custom paragraph & character styles via `add_style` following the `CT_Style` XSD sequence); fonts, point sizes, HEX colors, Office `ThemeColor`, bold, italic, underline, strikethrough, `Superscript`/`Subscript`, highlight, shading, borders, negative/positive indents, pagination locks (`keepNext`, `keepLines`, `pageBreakBefore`), and 9-level lists (`set_list`, `set_multilevel_list` with `1.`, `1.1.`, `1.1.1.` numbering, `restart_list_numbering` via `w:lvlOverride`/`w:startOverride`, `list_type`, `list_level`, `list_num_id` driven by the document's `word/numbering.xml`); safe text input: `\n` → `<w:br/>`, `\t` → `<w:tab/>`, `\r` normalized, control characters invalid in XML 1.0 stripped at input and during package serialization, and text with an embedded `\0` rejected with `ErrorCode::InvalidArgument`. |
| **Template Engine (Mail Merge)** | `replace_text`, single-pass `replace_all`, table block cloning via `merge_table_rows` (`{{#items}}...{{/items}}`), `render_template`, and the full `render_document(TemplateContext)` pass: `{{#if ...}}...{{else}}...{{/if}}` conditionals, paragraph block loops outside tables (`{{#name}}...{{/name}}` and `{{#each name}}...{{/each}}`), `{{image:key}}` image placeholders, and `w:sdt` content controls (processed/cloned as a whole); `{{key}}` placeholders plus `$key` / `%key` / `@key` fallback forms; substitution inside DrawingML/VML (`a:t`, `v:textpath`); split-run coalescing (`coalesce_runs`); `\n` to `<w:br/>` expansion; replacements across body, tables, headers/footers, `TextBox`, watermarks, footnotes, and comments. |
| **Links, Notes & Review** | External and internal hyperlinks (`w:hyperlink`), bookmarks (`w:bookmarkStart`/`End`), footnotes (`word/footnotes.xml`), endnotes (`word/endnotes.xml`), review comments (`word/comments.xml`), and revision sanitization (`accept_all_revisions_and_strip_comments`) across the body, headers/footers, footnotes, and endnotes; a footnote/endnote/comment anchor may be any paragraph of the document — including paragraphs inside table cells, text boxes, and headers/footers. |
| **Tables Pro** | Explicit `<w:tblGrid>` management, exact (`dxa`) and percentage (`pct`) widths, horizontal (`gridSpan`), vertical (`vMerge`), and 2D rectangular (`merge_range`) cell merging with grid alignment checks (a bad range never corrupts the table; merges never throw even on out-of-range overflow, and after merging or row removal no orphaned `<w:vMerge/>` remains — broken chains automatically get a new restart); dynamic row insertion/removal (`insert_row` creates a missing `<w:tblGrid>`, `remove_row` always keeps at least one row) with logical column `vMerge` recalculation; repeating headers (`tblHeader`), row heights, cell margins, and borders. |
| **Mathematics (OMML)** | Native `<m:oMath>` equations: fractions, $n$-th degree radicals, superscripts, subscripts, auto-scaling parentheses, definite integrals, summations, and $N \times M$ matrices; arbitrarily nested structures (fractions inside radicals, powers inside numerators, expressions inside integral/summation limits, delimiters with structured content). |
| **Graphics & Charts** | `PNG`, `JPEG`, `BMP`, and `GIF` insertion and extraction (storing pre-compressed formats without redundant DEFLATE passes); PNG/JPEG header dimension auto-detection (`detect_image_dimensions`, zero `width_px`/`height_px` in `ImageOptions`); floating `wp:anchor` images (`ImageOptions::floating`, `Square`, `Tight`, `Through`, `TopAndBottom`, `BehindText`, `InFrontOfText` wrap modes, anchors and offsets); vector shapes (`Rectangle`, `RoundedRectangle`, `Ellipse`, `Line`); `TextBox` containers with nested tables; native DrawingML charts (`Bar`, `Line`, `Pie`) with embedded `.xlsx` workbooks (`word/embeddings/*.xlsx`, `c:externalData`, `c:strRef`/`c:numRef`) and data extraction. |

---

## Building, Installation & CMake Integration

### Requirements
* **C++20** compiler with `<format>` support: `GCC 13+`, `Clang 14+` (with libstdc++ 13+ or libc++ 14+), `MSVC 19.29+` (Visual Studio 2022)
* **CMake** `3.20` or newer

The `0.1.0-alpha` build was verified with GCC 16.2.0 (MSYS2 UCRT64), Clang 23.1.7 (MSYS2 UCRT64), MSVC 14.44.35207, and clang-cl 19.1.5.

### Standalone Build & Test Suite
```bash
git clone https://github.com/Masterhard1/ooxpress.git
cd ooxpress
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOOXPRESS_BUILD_TESTS=ON -DOOXPRESS_BUILD_EXAMPLES=ON
cmake --build build --parallel

# Run the modular unit and round-trip test suite
ctest --test-dir build --output-on-failure
```

### Building & Running Benchmarks
Benchmarks (`benchmarks/benchmark_ooxpress.cpp`) are built with the `OOXPRESS_BUILD_BENCHMARKS` option (enabled by default for root-project builds) and are not part of `ctest` — a standalone target for manual performance measurements:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOOXPRESS_BUILD_BENCHMARKS=ON
cmake --build build --target benchmark_ooxpress --parallel

# The argument is the number of runs per scenario (default 3, the best result is reported)
./build/benchmark_ooxpress 5
```

Measurements only make sense in a Release build: in Debug the table structure cache additionally verifies itself against the DOM (a debug consistency check), so operation timings are not representative.

### Installing & Linking in CMake (`find_package` or `add_subdirectory`)
```bash
cmake --install build --prefix /usr/local
```
In your `CMakeLists.txt`:
```cmake
# Option 1: Installed package (CMake Config / vcpkg / Conan)
find_package(ooxpress CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE ooxpress::ooxpress)

# Option 2: Vendored source tree.
# When included via add_subdirectory, tests, examples and benchmarks are not built
# by default (OOXPRESS_BUILD_TESTS / OOXPRESS_BUILD_EXAMPLES /
# OOXPRESS_BUILD_BENCHMARKS default to ON only in the root project)
add_subdirectory(external/ooxpress)
target_link_libraries(your_target PRIVATE ooxpress::ooxpress)
```

---

## Comprehensive API Guide

Include the single umbrella header:
```cpp
#include <ooxpress/ooxpress.hpp>
```

### 1. Document Lifecycle: Disk, In-Memory (Zero-Copy) & Metadata

```cpp
ooxpress::Document doc;
doc.create_empty();

// Configure package metadata (docProps/core.xml and docProps/app.xml).
// The struct is named DocProperties: the old DocumentProperties name was removed due to
// a conflict with the same-named winspool.h / windows.h macro
doc.set_properties({
    .title = "Architecture Report",
    .subject = "ECMA-376 Specification",
    .author = "Systems Engineering",
    .keywords = "C++20, OpenXML, DOCX",
    .revision = 3,
    .company = "ooxpress Engineering"
});

// Serialize directly into a memory buffer without touching disk
std::vector<std::byte> archive_bytes;
doc.save_to_memory(archive_bytes);

// Open from memory using zero-copy move semantics
ooxpress::Document doc_in_ram;
if (doc_in_ram.open_from_memory(std::move(archive_bytes))) {
    std::string full_text = doc_in_ram.get_text();
}

// Save atomically to disk (writes to a temporary .tmp file first)
doc_in_ram.save("report.docx");
```

---

### 2. Template Engine (Mail Merge) & Split-Run Coalescing

Desktop Word frequently fragments template tags like `{{customer_name}}` across multiple `<w:r>` nodes due to `<w:proofErr/>` markers and `w:rsidR` attributes. `ooxpress` coalesces adjacent runs and replaces placeholders in a single pass:

```cpp
ooxpress::Document doc;
doc.open("invoice_template.docx");

std::unordered_map<std::string, std::string> global_fields = {
    {"{{invoice_no}}", "DL-2026/1107"},
    {"{{customer_name}}", "Acme Technologies Ltd."},
    {"{{shipping_address}}", "742 Evergreen Terrace\nSuite 404\nSpringfield"} // '\n' -> <w:br/>
};

// Table rows wrapped in {{#items}} ... {{/items}} are automatically cloned and populated
std::vector<ooxpress::TemplateRowData> item_rows = {
    {{"idx", "1"}, {"title", "ooxpress Enterprise Server"}, {"qty", "2"}, {"price", "$2,400.00"}},
    {{"idx", "2"}, {"title", "Tables Pro Reporting Module"}, {"qty", "1"}, {"price", "$950.00"}}
};

doc.render_template(global_fields, {{"items", item_rows}});
doc.save("invoice_filled.docx");
```

Inside a block, row data is substituted both into paragraph text and into DrawingML/VML text (`<a:t>`, `v:textpath/@string`). Row keys may be written as `{{key}}` or plain `key`; keys of the form `$key`, `%key`, `@key` are additionally matched as bare substrings, independently of whether any `{{...}}` placeholder fired in the same paragraph. Cloned rows receive unique `wp:docPr/@id`, `pic:cNvPr/@id`, and `w:bookmarkStart`/`w:bookmarkEnd` pairs, and global replacements skip them, so row data can never be re-evaluated as a template.

The extended `render_document(const TemplateContext&)` pass adds conditionals, paragraph loops, image placeholders, and `w:sdt` handling:

```cpp
ooxpress::TemplateContext ctx;
ctx.replacements = {{"{{customer_name}}", "TechnoProm LLC"}};
ctx.conditions = {{"is_vip", true}};                 // {{#if !flag}} and replacements fallback are supported too

// Paragraph block loop outside tables: {{#rows}} ... {{/rows}} (or {{#each rows}} ... {{/each}})
ctx.paragraph_blocks["rows"] = {
    {{"title", "Server"}, {"qty", "2"}},
    {{"title", "Switch"}, {"qty", "1"}}
};

// Image placeholder {{image:logo}}
ooxpress::TemplateImage logo;
logo.path = "logo.png";                              // or logo.data = bytes; logo.extension is optional
logo.options.width_px = 180.0;                       // 0 enables PNG/JPEG auto-sizing
ctx.images["logo"] = logo;

doc.render_document(ctx);
```

`{{#if key}} ... {{else}} ... {{/if}}` blocks and loops work in the body, headers/footers, footnotes, and inside `w:sdt/w:sdtContent`; when an `w:sdt` is part of a cloned block, it is cloned as a whole with a fresh `w:sdtPr/w:id`. Block markers and placeholders may be split across several `<w:r>` runs — the paragraph text is assembled before parsing.

---

### 3. Page Geometry, Margins, Borders & Multi-Section Management (`Section`)

```cpp
// Configure the active (last) section of the document
doc.set_page_size(ooxpress::PageSizePreset::A4, ooxpress::PageOrientation::Portrait);
doc.set_page_margins(ooxpress::PageMarginPreset::Normal);
doc.set_page_color("FAFBFD");
doc.set_page_borders({
    .style = ooxpress::BorderStyle::Double,
    .size_pt = 1.5,
    .color_hex = "1F4E79",
    .space_pt = 20.0
}, ooxpress::PageBorderOffset::Page);

// Insert a section break switching the next page to Landscape
doc.add_section_break(ooxpress::PageOrientation::Landscape, ooxpress::SectionBreakType::NextPage);
doc.add_paragraph("Wide financial table on a Landscape page.");

// Inspect or modify individual sections
for (ooxpress::Section& sec : doc.sections()) {
    if (sec.is_landscape()) {
        sec.set_columns(2, 24.0, /*separator_line=*/true);
    }
}
```

---

### 4. Headers, Footers, Page Numbering, TOC, Cover Pages & Watermarks

```cpp
// Built-in cover page (supported styles: Modern, Minimalist, Corporate, Elegant, Technical)
doc.add_cover_page({
    .title = "System Architecture Specification",
    .subtitle = "High-Throughput Native Document Pipeline",
    .author = "Core Systems Team",
    .organization = "ooxpress Engineering",
    .date = "November 2026",
    .abstract_text = "Executive summary with an accented border.",
    .style = ooxpress::CoverPageStyle::Modern
});

// Automated Table of Contents (enables <w:updateFields w:val="true"/> in word/settings.xml)
doc.add_table_of_contents("Table of Contents", /*max_level=*/3);
doc.add_page_break();

// Headers & dynamic page numbering fields
auto hdr = doc.header(ooxpress::HeaderFooterType::Default);
hdr.add_paragraph("ooxpress Specification", {.italic = true, .color_hex = "595959"})
   .set_alignment(ooxpress::Alignment::Right);

auto ftr = doc.footer(ooxpress::HeaderFooterType::Default);
ftr.add_page_number(ooxpress::Alignment::Center, "Page ", " of ", "");

// Diagonal VML WordArt watermark — placed into the headers of every section
doc.set_watermark("CONFIDENTIAL", "D9D9D9", ooxpress::WatermarkLayout::Diagonal);
```

---

### 5. Typography, Custom Styles, Hyperlinks, Bookmarks & Lists

```cpp
// Configure global default font (<w:docDefaults>) and register a custom style in word/styles.xml
doc.set_default_font("Calibri", 11.0, "1A1A1A");
doc.add_style({
    .style_id = "CalloutQuote",
    .name = "Callout Quote",
    .based_on = "Normal",
    .alignment = ooxpress::Alignment::Justify,
    .space_before_pt = 6.0,
    .space_after_pt = 6.0,
    .text_style = {.italic = true, .font_size_pt = 11.5, .color_hex = "1F4E79"}
});

// Calling add_style again with the same style_id fully replaces the style content.
// For is_character_style = true, inheritance from "Normal" is not written (ECMA-376 §17.7.4.3)

// Heading with an internal Bookmark; names are trimmed to 40 bytes on a UTF-8 character boundary
auto h1 = doc.add_paragraph("1. General Provisions");
h1.set_heading_level(1);
h1.set_keep_with_next(true);
doc.add_bookmark(h1, "sec_general");

// Positional paragraph insertion (before/after a target paragraph). The target must be a direct
// child of body; otherwise an invalid Paragraph is returned with ErrorCode::InvalidArgument
auto p_intro = doc.insert_paragraph_after(h1, "Introductory callout paragraph.");
p_intro.set_style_id("CalloutQuote");

// Internal and external hyperlinks
auto p_nav = doc.add_paragraph("Links: ");
doc.add_internal_hyperlink(p_nav, "Jump to Section 1", "sec_general");
p_nav.add_run(" | ");
doc.add_hyperlink(p_nav, "ECMA-376 Standard", "https://ecma-international.org");

// Multilevel lists
auto li = doc.add_paragraph("Numbered list item");
li.set_list(ooxpress::ListType::Numbered, /*level=*/0);
// set_list() also works on files authored in Word: the numId comes from the existing
// word/numbering.xml (or a matching list definition is added); list_type() reads that numId's numFmt

// Hierarchical 1., 1.1., 1.1.1. ... numbering
auto m1 = doc.add_paragraph("Section");
auto m2 = doc.add_paragraph("Subsection");
auto m3 = doc.add_paragraph("Item");
m1.set_multilevel_list(/*level=*/0);
m2.set_multilevel_list(/*level=*/1);
m3.set_multilevel_list(/*level=*/2);
// li.list_num_id() returns the list numId; restart_list_numbering() creates a new w:num
// with w:lvlOverride/w:startOverride and reassigns it to the target paragraph and the
// following contiguous paragraphs of the same list
doc.restart_list_numbering(li);
```

---

### 6. Footnotes, Endnotes, Comments & Revision Sanitization

```cpp
auto p = doc.add_paragraph("Core specification statement.");
p.add_footnote("Bottom-of-page footnote reference.");
p.add_endnote("End-of-document endnote reference.");
p.add_comment("Verified against schema.", "Reviewer", "RV");

// Accept all tracked insertions (<w:ins>), strip deletions (<w:del>), and remove all comments.
// Covers the document body, headers/footers, footnotes, and endnotes
doc.accept_all_revisions_and_strip_comments();
```

---

### 7. Tables Pro: Grid Layout, Cell Merging & Dynamic Rows

```cpp
auto tbl = doc.add_table(4, 4);
tbl.set_alignment(ooxpress::Alignment::Center);
tbl.set_column_widths({140.0, 110.0, 110.0, 120.0});
tbl.set_default_cell_margins(5.0, 5.0, 8.0, 8.0);

auto hdr_row = tbl.rows()[0];
hdr_row.set_header(true);
hdr_row.set_cant_split(true);
hdr_row.set_height(26.0, ooxpress::RowHeightRule::AtLeast);

tbl.cell(0, 0).set_text("Department", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 1).set_text("Semi-Annual (H1 & H2)", {.bold = true, .color_hex = "FFFFFF"});
tbl.cell(0, 3).set_text("Total", {.bold = true, .color_hex = "FFFFFF"});
tbl.merge_cells_horizontal(/*row=*/0, /*start_col=*/1, /*span=*/2);

// Merge a 2x2 rectangular region (rows 1..2, columns 1..2)
tbl.cell(1, 1).set_text("High-Availability Cluster");
tbl.cell(1, 1).set_background_color("FFF8E1");
tbl.cell(1, 1).set_vertical_alignment(ooxpress::CellVerticalAlign::Center);
tbl.merge_range(1, 1, 2, 2);

// Dynamically insert a row while automatically extending active vertical merges (<w:vMerge>)
tbl.insert_row(2);
```

Vertical and rectangular merges validate grid alignment first: in every row the merged cells must start at the same logical column and share the same `gridSpan`. A misaligned range returns `false` with `ErrorCode::InvalidTableCoordinates` and leaves the table unchanged. `set_column_widths()` with a vector shorter than the column count only updates the listed widths and keeps the remaining `<w:gridCol>` elements. Merges and `remove_row()` keep vertical merges consistent: no orphaned `<w:vMerge/>` remains — a cell that loses its chain start gets its own `Restart`, while chains with a valid bridge stay intact.

---

### 8. Office Math ML (OMML) Equations

```cpp
auto eq = doc.add_equation(ooxpress::Alignment::Center);
eq.add_text("R(N) = ")
  .add_fraction("N", "1 + α(N - 1) + βN(N - 1)")
  .add_text(" + ")
  .add_integral("0", "∞", "e")
  .add_superscript("", "-λt")
  .add_text(" dt");

// Nested formulas: slot handles (numerator/denominator, degree/base, base/script, ...)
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

---

### 9. Images, Vector Shapes, TextBoxes & Native Charts

```cpp
// 1. Insert an image from disk or memory.
// Zero width_px/height_px enables PNG/JPEG header auto-sizing; one non-zero side
// scales the other proportionally
doc.add_image("logo.png", /*width_px=*/180.0, /*height_px=*/60.0);
std::vector<std::uint8_t> png_bytes; // PNG/JPEG bytes loaded from a file or memory
ooxpress::ImageDimensions dims = ooxpress::detect_image_dimensions(png_bytes);

// Floating wp:anchor image (wrap mode, anchor base, offsets, z-order)
ooxpress::ImageOptions floating;
floating.width_px = 160.0;
floating.height_px = 0.0;               // proportional auto height
floating.floating = true;
floating.floating_options.wrap = ooxpress::ImageWrapMode::Square;
floating.floating_options.horizontal_anchor = ooxpress::ImageHorizontalAnchor::Page;
floating.floating_options.vertical_anchor = ooxpress::ImageVerticalAnchor::Paragraph;
floating.floating_options.offset_x_pt = 12.0;
floating.floating_options.offset_y_pt = 24.0;
doc.add_image("logo.png", floating);

// 2. Standalone TextBox with a nested table
auto tb = doc.add_text_box({
    .width_pt = 360.0,
    .height_pt = 95.0,
    .fill_color_hex = "F8F9FA",
    .border_color_hex = "2E75B5",
    .rounded_corners = true
});
tb.add_paragraph("Node Summary", {.bold = true});
auto inner_tbl = tb.add_table(2, 2);
inner_tbl.cell(0, 0).set_text("Revision");
inner_tbl.cell(0, 1).set_text("DL-2026");

// 3. Native DrawingML Chart (Bar, Line, Pie)
ooxpress::ChartData chart;
chart.title = "Quarterly Throughput (kOps/s)";
chart.type = ooxpress::ChartType::Bar;
chart.categories = {"Q1", "Q2", "Q3", "Q4"};
chart.series.push_back({.name = "Planned", .values = {120.0, 140.0, 165.0, 190.0}});
chart.series.push_back({.name = "Actual",  .values = {128.0, 152.0, 178.0, 210.0}});
// The chart is saved with an embedded workbook word/embeddings/*.xlsx,
// a c:externalData link, and cached c:strRef/c:numRef formulas pointing at Sheet1
doc.add_chart(chart);
```

---

## Performance Benchmarks

Results of the `benchmark_ooxpress` target (best of 5 runs per scenario) on a single machine; all builds are Release, static library, Ninja:

| Hardware | OS | Compilers | Configuration |
| :--- | :--- | :--- | :--- |
| Intel Core i7-11700KF @ 3.60 GHz (8 cores / 16 threads), 64 GB RAM | Windows 11 Pro (build 26300) | GCC 16.2.0 (MSYS2 UCRT64, `-O3`), Clang 23.1.7 (MSYS2 UCRT64, `-O3`), MSVC 14.44.35207 (`/O2 /Ob2 /Oi /Ot`), clang-cl 19.1.5 | Release, static library, Ninja |

| Scenario | GCC 16.2.0 | Clang 23.1.7 | MSVC 14.44 | clang-cl 19.1.5 |
| :--- | ---: | ---: | ---: | ---: |
| Filling a 4000×40 table row-by-row (`cell(r,c).set_text`, 160 000 cells) | 284 ms | 292 ms | 235 ms | 223 ms |
| Filling the same table column-by-column | 364 ms | 368 ms | 254 ms | 259 ms |
| Draining a table one row at a time, `remove_row(0)` ×8000 | 10.8 ms | 10.8 ms | 13.9 ms | 16.7 ms |
| Same with `remove_row(last)` ×8000 | 14.8 ms | 15.7 ms | 17.1 ms | 17.0 ms |
| Appending rows, `add_row()` ×8000 | 11.3 ms | 11.3 ms | 8.7 ms | 9.0 ms |
| Inserting rows at the front, `insert_row(0)` ×8000 | 8.2 ms | 8.4 ms | 8.2 ms | 8.0 ms |
| Inserting rows in the middle, `insert_row(count/2)` ×8000 | 66.9 ms | 49.7 ms | 62.7 ms | 69.5 ms |
| Random mix of indexed inserts/removes, 4000 operations | 18.4 ms | 18.3 ms | 11.3 ms | 11.5 ms |
| 100 000 random `cell()` lookups on an 800×63 table | 48.1 ms | 48.1 ms | 22.8 ms | 21.4 ms |
| Nested tables: outer 300×5 + 2×2 table in every cell | 12.3 ms | 12.4 ms | 8.4 ms | 8.4 ms |
| Document: 500 paragraphs + 300×8 table + `save_to_memory` | 8.7 ms | 8.6 ms | 7.1 ms | 6.9 ms |
| Reopening the saved archive (`open_from_memory`) | 1.2 ms | 1.4 ms | 1.4 ms | 1.5 ms |
| Table Mail Merge over 400 data rows + save | 7.3 ms | 7.5 ms | 7.0 ms | 7.0 ms |

GCC and Clang (UCRT64, libstdc++) produce similar results; MSVC and clang-cl are faster at table filling and `cell()` access — up to about 2× on random cell lookups.

The scenarios mirror the complexity guarantees: sequential `insert_row` / `remove_row` / `add_row` run in amortized O(1) per operation (row-list cache), and filling cells via `cell(r, c)` costs O(1) per cell (per-row cell index with `w:gridSpan` prefix sums), so the time grows linearly with the number of rows/cells. Small tables (fewer than 8 rows) bypass the cache and its locks entirely — there is no overhead for them. To reproduce: `cmake -B build -DCMAKE_BUILD_TYPE=Release -DOOXPRESS_BUILD_BENCHMARKS=ON && cmake --build build --target benchmark_ooxpress && ./build/benchmark_ooxpress 5`.

---

## Security Hardening (ZIP-Bomb & Path Traversal Protection) & Error Handling

When opening untrusted `.docx` files, `ooxpress` monitors streaming decompression in real time (defending against spoofed ZIP header sizes) and rejects malicious OPC relationship targets (`../`, drive letters, or null bytes):

```cpp
ooxpress::Document doc;
doc.set_security_limits({
    .max_single_part_bytes = 32ULL * 1024ULL * 1024ULL, // Max 32 MB per XML part
    .max_total_xml_bytes   = 128ULL * 1024ULL * 1024ULL,// Max 128 MB total in RAM (incl. media parts)
    .max_compression_ratio = 500.0,                     // Compression ratio guard (early-exit heuristic;
                                                        // default 1050 — above the DEFLATE ceiling ~1032:1;
                                                        // hard memory bounds are the byte limits)
    .max_archive_entries   = 5000                       // Max entries in ZIP container
});

if (!doc.open("untrusted.docx")) {
    const ooxpress::ErrorInfo info = doc.last_error_info();
    std::cerr << "Error Code: " << static_cast<int>(info.code)
              << " | Message: " << info.message << "\n";
}
```

Key `ErrorCode` values reported through `last_error_code()` / `last_error_info()`:

| Code | Situation |
| :--- | :--- |
| `FileNotFound` | The file does not exist at the given path |
| `FileAccessDenied` | Access is denied, including a file locked by another program (open in Word) |
| `InvalidZipArchive` | The file is not a ZIP container or is corrupted |
| `InvalidArgument` | Invalid parameters: `insert_paragraph_before/after` for a paragraph outside `body`, a 0×0 table, text with an embedded `\0` (see `TextRun::set_text`) |
| `InvalidTableCoordinates` | Out-of-grid table coordinates or a misaligned merge range |
| `SecurityViolation`, `DecompressionLimitExceeded` | Path traversal in `.rels`, `SecurityLimits` exceeded, ZIP bomb |
| `ZipFinalizationFailed`, `TempFileRenameFailed` | The archive could not be finalized or moved atomically; the existing target file stays unchanged |

---

## Internal Architecture & Reliability Guarantees

1. **Strict ABI Isolation (PIMPL + `XmlNodeHandle`)**  
   Public headers under `include/ooxpress/` never include `pugixml.hpp` or `miniz.h`. All node wrappers hold an opaque pointer-sized `detail::XmlNodeHandle`.
2. **Active Anchor Rotation (`DocumentAnchorPtr`)**  
   Each `Document` manages an indirect heap anchor. Moving a `Document` updates the anchor target seamlessly, while calling `open()`, `open_from_memory()`, or `create_empty()` retires and nulls the previous anchor so stale wrapper handles immediately report `is_valid() == false`.
3. **Deterministic XSD Sorting & OPC Garbage Collection**  
   During `save()`, `Document` thread-safely purges unreferenced relationships and orphaned media entries (`purge_unused_resources`), ensures non-empty `<w:hdr>` / `<w:ftr>` and `<w:txbxContent>` containers, and sorts all property bags to match ECMA-376 schemas. Orphaned footnotes and comments are removed before the media pass, so the images and relationships that belonged to them leave the package as well.
4. **Atomic Save Without Data Loss**  
   `save()` writes to a temporary file and replaces the target only after the ZIP is finalized and OS buffers are flushed (`fflush`/`fclose`). On any write error the truncated archive is never renamed over the target, and the temporary file is deleted.
5. **Table Structure Cache (Row List & Cell Index)**  
   Sequential `insert_row` / `remove_row` / `add_row` and coordinate-based `cell(r, c)` access rely on a table structure cache kept inside the document implementation (PIMPL): two LRU slots (an outer table and its nested table do not evict each other) guarded by a `std::shared_mutex` — const reads never write to the cache, and DOM mutations plus cache updates run under a single lock. The cache is dropped on any DOM mutation outside the table methods (Mail Merge, `clear`, table/paragraph removal, revision sanitization, reopening), while row mutations through wrappers that are not bound to a document are tracked by a global counter. Tables with fewer than 8 rows never enter the cache and are resolved by direct DOM traversal.

---

## Limitations & Thread-Safety

### Limitations

* **Text boxes and vector shapes.** `add_text_box()` and `add_shape()` emit shapes as VML (`w:pict`: `v:shape`, `v:rect`, `v:roundrect`, `v:oval`, `v:line`), which is part of ECMA-376 Transitional and passes XSD validation. Reading documents created earlier with `wps:wsp` markup (Word 2010) is also supported.
* **UTF-16 XML parts** are not supported on open: pugixml parses UTF-8, so such a document is rejected with `ErrorCode::XmlParseError` and a message that UTF-16 is not supported. In practice Word stores XML parts as UTF-8.
* **Block template engine** (`{{#if ...}}` / `{{else}}` / `{{/if}}`, `{{#name}}` / `{{/name}}`, `{{#each name}}` / `{{/each}}`): markers are paragraph-level — the whole paragraph text must be the marker (it may still be split across several `<w:r>` runs). Inline conditionals inside a single paragraph (`A {{#if x}}...{{/if}} B`) are not supported. Paragraph loops (`{{#name}}`) do not run inside tables; use `{{#block}}...{{/block}}` row tags there.
* **Image placeholders `{{image:key}}`:** if the image data is missing/unreadable or its dimensions cannot be determined, the placeholder is left in the text unchanged.
* **`save()` without an argument** writes to the path previously opened with `open(path)`. After `create_empty()` or `open_from_memory()` there is no default path (pass it explicitly). Calling `save(new_path)` does not change the default path: if the document was opened from `A`, a subsequent `save()` overwrites `A`, not `new_path`.
* **Dangling relationship references** (`r:id`/`r:embed` without matching `.rels` entries) from an input file are preserved as-is: the library does not rewrite or automatically remove existing references.
* **Errors** are reported through return values, `ErrorCode`, and `last_error_info()`; the library does not throw for I/O or validation errors (only standard allocation failures such as `std::bad_alloc` are possible).

### Thread Safety

* Separate `Document` instances are fully independent and may be used from different threads without shared synchronization.
* A single `Document` instance is **not thread-safe for concurrent mutation**: mutations (paragraphs, tables, styles, saving) must be serialized externally.
* `last_error()`, `last_error_code()`, and `last_error_info()` are thread-safe.
* The internal table structure cache is synchronized (`std::shared_mutex`). Concurrent read-only access without mutations does not modify the DOM in practice, but the API makes no formal thread-safety guarantee for arbitrary combinations of methods on one instance — prefer separate `Document` objects or external locking for concurrent use.

---

## Repository Layout

```text
ooxpress/
├── benchmarks/                 # Performance benchmarks (benchmark_ooxpress, not part of ctest)
├── cmake/                      # CMake Package Config and pkg-config (.pc.in) templates
├── examples/                   # Usage examples (basic report, tables & charts, Mail Merge)
├── include/ooxpress/           # Modular C++20 Public API Headers
│   ├── ooxpress.hpp            # Umbrella Header
│   ├── export.hpp              # DLL/SO visibility macros and opaque XmlNodeHandle
│   ├── types.hpp               # Enums, structs, SecurityLimits, and ErrorCode
│   ├── text_run.hpp            # Text chunk styling (<w:r>)
│   ├── objects.hpp             # TextBoxes and OMML Equations
│   ├── paragraph.hpp           # Paragraph formatting, lists, bookmarks, and Mail Merge
│   ├── table.hpp               # Tables Pro engine (TableCell, TableRow, Table)
│   ├── header_footer.hpp       # Headers, footers, and page numbering fields
│   └── document.hpp            # Central Document and Section facades
├── packaging/vcpkg/            # vcpkg port configuration
├── scripts/                    # fetch_xsd.py (ECMA-376 XSD downloader) and validate_docx.py (XSD/PDF validator)
├── src/                        # Implementation translation units (*.cpp); Document split by domain:
│   │                           # document.cpp (Document/Section core), document_load.cpp,
│   │                           # document_resources.cpp, document_toc.cpp, document_styling.cpp,
│   │                           # document_notes.cpp, document_template.cpp, document_content.cpp,
│   │                           # document_charts.cpp, document_save.cpp
│   └── detail/                 # Private core: XSD sorters, streaming RAII ZIP guards, and
│                               # document_impl.hpp (Document::Impl PIMPL, used by document_*.cpp only)
├── tests/                      # Unit tests, regression suites (test_regressions_1..6.cpp,
│                               # test_windows_header.cpp, etc.), and fuzzing targets (tests/fuzz/)
├── vendor/                     # Vendored dependencies: pugixml & miniz
├── CMakeLists.txt              # Build, test, and install configuration
├── CHANGELOG.md                # Change history (0.1.0-alpha)
├── conanfile.py                # Conan 2 package recipe
└── vcpkg.json                  # vcpkg package manifest
```