# Changelog

All notable changes to this project are documented in this file. The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/), and the project adheres to [Semantic Versioning](https://semver.org/).

## [0.1.2-alpha] — 2026-12-28

### Fixed

- **Use-After-Free after `remove_header()` / `remove_footer()`**: the header/footer part was destroyed on the next `save()` while wrappers (`Header`, `Paragraph`, `TextRun`, `Table`) created earlier still reported `is_valid() == true`; reading through them crashed. The removed part is now retired before it is destroyed and the wrappers report `is_valid() == false` immediately.
- **Stale wrappers on structural removal.** `coalesce_runs()`, `replace_text()` / `replace_all()`, `merge_cells_horizontal()`, `HeaderFooter::clear()`, `clear_watermark()`, `accept_all_revisions_and_strip_comments()`, image-placeholder replacement and TOC regeneration now invalidate the wrappers of every node they remove, at any nesting depth (the tombstone traversal no longer stops at 256 levels). `remove_run()` rejects a stale run or a run of another paragraph without touching it.
- **Round-trip of LibreOffice documents with footnotes/endnotes**: LibreOffice writes `separator` / `continuationSeparator` entries with positive `w:id`, and they were pruned as "orphans" on save, which made desktop Word report the file as corrupted. Service note entries are now always preserved and are no longer returned by `footnotes()` / `endnotes()`.
- **Second-order template injection**: a row/loop value equal to `{{image:key}}` or `{{#if ...}}` was executed as a template construct on the next rendering step. Block markers and image placeholders are now recognized only in the original template text, never in substituted data.
- `Equation::add_matrix()` accepted unbounded dimensions (`SIZE_MAX x SIZE_MAX` hung or exhausted memory). The cell count is now limited like `add_table()` (overflow-safe, bounded by `SecurityLimits::max_single_part_bytes`); a violation records `ErrorCode::InvalidArgument` and creates no nodes.
- `Document::add_empty_page()` did not create an empty page (the content after it landed on the same page as the empty paragraph). It now inserts page breaks before and after the empty paragraph.
- Documents that declare WordprocessingML as the default XML namespace (`<document xmlns="...">` without a prefix) opened as empty. Elements of the known OOXML namespaces are normalized to their canonical prefixes on load.
- A TOC field instruction split by Word/LibreOffice across several `w:instrText` runs was truncated on save (for example `\o "1-4"` became `\o "1-`, dropping the level-4 headings). The whole instruction is now collected.
- `replace_text()` / `replace_all()` did not replace text inside OMML formulas although the paragraph text included it. Formula text (`m:t`) is now replaced as well.
- `refresh_table_of_contents()`: hostile `w:pgSz` / `w:pgMar` values caused signed overflow (undefined behaviour) when computing the right tab stop position; the values are now clamped to the twips range.
- `Document::add_internal_hyperlink()` accepted a paragraph of another document and silently modified that document; it now returns an invalid `TextRun` and records `ErrorCode::InvalidArgument`, like `add_hyperlink()`.
- `charts()` / `extract_chart_data()` could return the chart of a header, footnote or comment part when it shared a `rel_id` with a chart of `word/document.xml`. Lookups by `rel_id` now prefer the main document part.
- Linked images (`a:blip/@r:link`, external image relationships) in headers, footers, footnotes, endnotes and comments were removed on save. They are now preserved.
- `remove_paragraph()` / `remove_table()` invalidated the wrappers of the target (and reset internal caches) even when nothing was removed, for example for a paragraph inside a table cell or a table of another document. They now reject such targets with `ErrorCode::InvalidArgument` and leave everything untouched.
- `Application` / `AppVersion` missing from `docProps/app.xml` were replaced by the ooxpress defaults on open and written back on save. Absent fields now stay empty.
- Fixed relationship IDs (`rIdStyles`, `rIdSettings`, `rIdNumbering`, `rIdFootnotes`, `rIdEndnotes`, `rIdComments`) could overwrite an existing relationship of another type with the same Id, leaving `styles.xml` without a relationship. A free Id is generated when the preferred one is taken.
- `scripts/validate_docx_deep.py`: rows and cells of nested tables were counted as part of the outer table and produced false `gridSpan sum` errors. Only direct children are checked now.

### Changed

- Template rendering with many `{{#if}}` blocks or paragraph loops, and `replace_text()` on paragraphs with many formatted runs, no longer scale quadratically (3200 conditional blocks: ~1.7 s → ~9 ms; 16 000 formatted runs: ~182 ms → ~9 ms).
- `TableRow::add_cell()` documentation now states explicitly that it extends `w:tblGrid` but does not pad the other rows with empty cells.

### Added

- `tests/test_regressions_7.cpp`: regression tests for all of the fixes above.

## [0.1.1-alpha] — 2026-12-28

Hotfix release for [0.1.0-alpha]: documents saved by the 0.1.0-alpha builds could not be opened by desktop Word. The 0.1.0-alpha binaries were superseded by this release instead of being rebuilt in place, so the old tag keeps pointing at the original (broken) artifacts.

### Fixed

- `docProps/app.xml`: the default `AppVersion` ("0.1.0") and any custom value not matching the "NN.NNNN" pattern made desktop Word refuse to open the saved document (MS-OI29500). The default is now "1.0000", and non-conforming values are normalized to "00.0000" at save time.

### Added

- `scripts/validate_docx_deep.py`: a deep diagnostic validator for `.docx` files (ZIP container integrity, OPC package rules, WordprocessingML consistency, desktop-Word strictness heuristics, and optional per-part XSD validation) with a severity-ranked report.

### Changed

- README: added an early-alpha disclaimer (use at your own risk).

## [0.1.0-alpha] — 2026-12-27

First public alpha release under the name **ooxpress** (the project was previously named DocxLite). The public API may change before `1.0.0` is reached.

### Added

- Template engine: `Document::render_document(const TemplateContext&)` — conditional blocks `{{#if ...}}` / `{{else}}` / `{{/if}}`, paragraph loops `{{#name}}...{{/name}}` and `{{#each name}}...{{/each}}`, image placeholders `{{image:key}}`, and processing/cloning of `w:sdt` content.
- Floating images via `wp:anchor` (`ImageOptions::floating`, `Square`, `Tight`, `Through`, `TopAndBottom`, `BehindText`, `InFrontOfText` wrap modes, anchors and offsets) and PNG/JPEG header dimension auto-detection (`detect_image_dimensions`, zero `width_px`/`height_px` in `ImageOptions`).
- Multilevel `1.`, `1.1.`, `1.1.1.` numbering and list numbering restart (`set_multilevel_list`, `restart_list_numbering`, `w:lvlOverride`/`w:startOverride`).
- Charts with an embedded `.xlsx` workbook (`word/embeddings/*.xlsx`, the `c:externalData` relationship, cached `c:strRef`/`c:numRef`).
- Nested OMML formulas: the `add_fraction()`, `add_radical()`, `add_superscript()`, `add_subscript()`, `add_sub_superscript()`, `add_parentheses()`, `add_integral()`, and `add_summation()` slots.
- New tests and fuzzing targets for template blocks, floating images, numbering, charts with `.xlsx`, and nested formulas; usage examples in `examples/`.

### Changed

- Project rename DocxLite → ooxpress: the `ooxpress` namespace, headers under `include/ooxpress/`, the `ooxpress::ooxpress` CMake target, and the `ooxpress` CMake/pkg-config package names.
- Project version is `0.1.0-alpha` (pre-release). The public API may change until `1.0.0`.
- The vendored `pugixml` and `miniz` libraries are isolated from the public ABI and their internal symbols are renamed, so static linking does not collide with the consumer's own copies.
- Tests, examples, and benchmarks are built by default only in the root project (`add_subdirectory()` pulls in the library alone).
- Documentation (README.md, README.ru.md) reworked: project status, limitations, the thread-safety model, and an up-to-date benchmark table for GCC/Clang/MSVC/clang-cl.

### Fixed

- `docProps/app.xml`: the default `AppVersion` ("0.1.0") and any custom value not matching the "NN.NNNN" pattern made desktop Word refuse to open the saved document (MS-OI29500). The default is now "1.0000", and non-conforming values are normalized to "00.0000" at save time.
- OPC: case-insensitive part-name handling during comment sanitization and saving (removed comments no longer reappear in the archive; duplicate parts differing only in case are no longer created).
- Document-ownership checks for `Paragraph` objects passed from another `Document` (footnotes, comments, hyperlinks, bookmarks, images, charts).
- Protection against second-order template injection in table Mail Merge and DrawingML/VML.
- Correct loading of charts and images of secondary parts (headers/footers, footnotes, comments); `.rels` paths for parts located in nested directories.
- Use-After-Free protection: wrapper invalidation on structural node removals and table-structure cache resets.
- Fixed a data race in `Document::last_error_code()` (atomic `ErrorCode`).
- Text with an embedded `\0` is rejected before DOM mutations and identifier allocation.
- Strict warnings: the build is clean with `-Werror` / `/W4 /WX` on GCC, Clang, MSVC, and clang-cl; fixed `C4099` and type mismatches.
- Fixed CMake package parameters and the portability of `ooxpress.pc` when installed via `--prefix`.
- Fixed the XSD schema selection order for `.rels` in `scripts/validate_docx.py`.
- Text boxes and vector shapes are now written as VML (`w:pict`) instead of `wps:wsp`: documents containing them pass ECMA-376 XSD validation; reading documents with previously written `wps` markup is preserved.
- Fixed duplicate `w:numId`/`w:abstractNumId` entries when counters saturate towards `INT_MAX` (`restart_list_numbering`, `ensure_list_definition`).
- XML parts in UTF-16 are rejected with a clear `XmlParseError` instead of `InvalidDocumentStructure`.
- Unknown ZIP entries with a leading `/` are no longer copied into the saved package.
- CI now validates the examples against the ECMA-376 XSD schemas (`scripts/fetch_xsd.py` + `validate_docx.py --xsd-dir`).

### Known Limitations

- XML parts in UTF-16 encoding are not supported on open (`ErrorCode::XmlParseError`).
- Block template markers (`{{#if ...}}`, `{{else}}`, `{{/if}}`, `{{#name}}`) must occupy an entire paragraph; paragraph loops do not run inside tables.
- `save()` without an argument writes to the path opened via `open(path)`; after `create_empty()`/`open_from_memory()` the path must be passed explicitly.

See also the «Limitations & Thread-Safety» sections in README.md / README.ru.md.
