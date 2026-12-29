# Changelog

All notable changes to this project are documented in this file. The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/), and the project adheres to [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added

- **Tracked Changes (Revisions)**:
  - **Authoring**: `Paragraph::add_tracked_insertion()` (`<w:ins>` with `w:author`/`w:date`/unique `w:id`), `Paragraph::add_tracked_deletion()` (`<w:del>` with `<w:delText>`), `Paragraph::replace_text_tracked()` / `Paragraph::delete_text_tracked()` (marks existing paragraph text — including text split across runs or containing line breaks/tabs — as `<w:del>` followed by `<w:ins>` with the replacement, splitting runs at match boundaries and preserving run formatting; hyperlinks, drawings, OMML formulas, and fields are treated as opaque and never modified), `TextRun::set_style_tracked()` (`<w:rPrChange>` records the previous run properties), `Paragraph::set_alignment_tracked()` / `Paragraph::set_spacing_tracked()` (`<w:pPrChange>`), and `Paragraph::delete_paragraph_tracked()` (wraps the paragraph content in `<w:del>` with `<w:delText>` and records the paragraph mark deletion in `<w:pPr><w:rPr><w:del .../></w:rPr></w:pPr>`). Author and date are supplied via `TrackedChangeOptions`; the default author is `"ooxpress"` and the default date is the current UTC time.
  - **Inspection**: `Paragraph::revisions()` and `Document::revisions()` return `RevisionInfo` records (`id`, `kind`, `author`, `date_iso8601`, `text`, `paragraph_mark`) covering `w:ins`, `w:del`, `w:moveFrom`, `w:moveTo`, `w:rPrChange`, `w:pPrChange`, and paragraph-mark revisions across the body, headers/footers, footnotes, endnotes, and comments.
  - **Resolution**: `Document::accept_revision(id)` / `Document::reject_revision(id)` resolve a single revision by `w:id` (accepting keeps `<w:ins>`/`<w:moveTo>` content and removes `<w:del>`/`<w:moveFrom>`, rejecting restores deleted content by converting `<w:delText>` back to `<w:t>`, format-change accept/reject keeps or restores the recorded properties; paragraph-mark revisions merge the paragraph into the next one with the same paragraph-mark semantics as Word). `Document::accept_all_revisions()` / `Document::reject_all_revisions()` resolve every revision without touching comments. `Document::next_revision_id()` allocates unique revision ids (the counter is restored from the loaded parts on `open`).
  - `tests/test_tracked_changes.cpp`: coverage for authoring, inspection, accept/reject (single and whole-document), paragraph-mark merge, headers/tables, save/reopen round-trip, and error paths.

## [0.1.4-alpha] — 2026-12-29

### Added

- **Accessibility Pack (DOCX ready for EN 301 549 / European Accessibility Act)**:
  - **Image alt text**: `ImageOptions::alt_text` is written to `wp:docPr/@descr` and `@title` plus `pic:cNvPr/@descr`; `ImageOptions::decorative = true` marks an image as decorative (empty `@descr` and the `adec:decorative` extension in `wp:docPr/a:extLst`), excluding it from the alt-text requirement. `ImageInfo::alt_text` / `ImageInfo::decorative` read them back.
  - **Chart and shape alt text**: `ChartData::alt_text` is written to the chart frame `wp:docPr/@descr` and `@title` (`ChartInfo::alt_text` reads it back); `ShapeInfo::alt_text` is written to the VML `alt` / `o:title` attributes (`TextRun::shape_info()` reads it back).
  - **Document language**: `Document::set_language("ru-RU")` writes `<w:lang w:val w:eastAsia w:bidi>` to `w:docDefaults/w:rPrDefault/w:rPr` in `word/styles.xml` and mirrors it in `word/settings.xml` `<w:themeFontLang/>`; `Document::language()` reads it back. `TextRun::set_language()` / `TextRun::language()` set the proofing language of individual runs. Tags are validated (ASCII letters, digits, hyphen; 1..64 chars); an invalid tag records `ErrorCode::InvalidArgument` and leaves the document unchanged.
  - **Table semantics**: `Table::set_header_row(n)` marks the first `n` rows with `<w:tblHeader/>` and sets `<w:tblLook w:firstRow="1"/>` (`Table::header_row_count()` reads the leading header rows); `Table::set_alt_text(caption, description)` writes `<w:tblCaption>` and `<w:tblDescription>` in `w:tblPr` (`Table::caption()` / `Table::description()`).
  - **Accessibility audit**: `Document::check_accessibility()` returns an `AccessibilityReport` with `AccessibilityIssue` entries (`MissingTitle`, `MissingLanguage`, `MissingAltText` for images/charts/shapes, `HeadingLevelSkipped`, `EmptyHeading`, `TableWithoutHeaderRow`); the audit is read-only and covers the body, headers/footers, footnotes, endnotes, and comments. Watermarks and text boxes are not treated as unlabeled shapes. A title still equal to the factory placeholder is reported as missing.
- **Template engine formatters** inside braced placeholders: `{{upper key}}`, `{{lower key}}` (ASCII and Cyrillic), `{{date key "dd.MM.yyyy"}}` (inputs `YYYY-MM-DD`, `YYYY/MM/DD`, `DD.MM.YYYY`, optional time; tokens `yyyy`/`yy`/`MM`/`dd`/`HH`/`mm`/`ss`; an unparseable date is left unchanged), `{{money key "RUB"}}` (fixed 2 decimals, space-grouped thousands: `1 234.50 RUB`), `{{default key "fallback"}}`. Formatters work in global replacements, table rows, paragraph loops, headers/footers, and DrawingML/VML text; row fields shadow globals.
- **Missing-key policy and render report**: `TemplateContext::missing_key_policy` selects `KeepLiteral` (default, backward compatible), `Empty` (unresolved braced placeholders are replaced with an empty string) or `Strict` (placeholders stay literal and unresolved keys are recorded as `ErrorCode::MissingTemplateKey`). `Document::render_document_report(context)` returns `TemplateRenderReport` (`operations`, `replacements`, `missing_keys`, `missing_key_names`, `ok()`); `render_document()` keeps its previous return value.
- `tests/test_v014_features.cpp`: coverage for the accessibility APIs, the audit, formatters, missing-key policies, and the render report.

### Fixed

- Remaining absolute wall-clock thresholds in `tests/test_regressions_6.cpp` and `tests/test_regressions_2.cpp` are now scaled for Debug/ASan builds (same `kTimingScale` rule as `test_regressions_7`), so instrumented CTest runs are no longer flaky under load.
- `Document::save()` / `save_to_memory()` comments now state that wrapper handles are invalidated only by a failed save that reached the write stage (after the snapshot is taken); earlier failures (no target path, inability to open the temporary file) leave the document and its wrappers untouched.

### Changed

- **Saving a document with a TOC no longer deep-copies the whole DOM**: `refresh_tables_of_contents()` now opens a TOC journal in the save snapshot that records the service bookmarks inserted into heading paragraphs, deep-copies only the original children of each rebuilt `w:sdtContent` subtree, and stores the bookmark id counter. Rollback semantics are unchanged (a failed save removes the inserted bookmarks, restores the TOC contents and the bookmark counter); a 30 000-paragraph document with a TOC saves noticeably faster with ~10 MB lower peak RSS.
- The library sources compile clean with the extended warning set (`-Wmissing-field-initializers`, `-Wuseless-cast` under `-Werror`): aggregate members of `TextStyle`, `ErrorInfo`, `TextNodeSegment`, and `CachedRow` are explicitly default-initialized, and redundant casts in the ZIP writer callback and the money formatter were removed.
- **CMake consumers get C++20 automatically**: `target_compile_features(ooxpress PUBLIC cxx_std_20)` makes the exported `ooxpress::ooxpress` target request `cxx_std_20` through `INTERFACE_COMPILE_FEATURES`, so `find_package` / `add_subdirectory` projects no longer fail on the headers when their default standard is older.
- Version `0.1.4-alpha` (CMake package version `0.1.4`).

## [0.1.3-alpha] — 2026-12-29

### Fixed

- **`Document::add_style()` wrote XSD-invalid negative `w:spacing/@before|@after`**: `StyleDefinition::space_before_pt` / `space_after_pt` were converted to twips without clamping, although `ST_TwipsMeasure` is unsigned (the same family as the fixed `set_spacing()`/`set_columns()` defect). They now pass through `clamp_unsigned_spacing_pt()` like `Paragraph::set_spacing()`: negative and NaN values become `0`.
- **Rollback of a failed `save()` lost hyperlinks**: `SaveSnapshot` did not capture `m_hyperlinks`, so after a failed save the next successful save left an orphaned external hyperlink relationship (old URL) in `word/_rels/document.xml.rels`. `m_hyperlinks` is now restored on rollback; an empty header/footer part modified by the writer (injected empty `w:p`) is rolled back too.
- **Transactional `save()` deep-copied the whole document on every save**: the snapshot now captures each state piece lazily right before its first mutation (DOM only when a TOC exists, media/chart vectors only when an orphan is actually removed, etc.). A regular save of a large document without a TOC and orphaned resources no longer pays the +25–41 % time / +55 % peak memory regression while keeping the same rollback semantics.
- **`test_regressions_7` absolute time thresholds failed in Debug/ASan builds**: the three `ms < 1000.0` checks are scaled for non-optimized/instrumented builds (same idea as the sanitizer scale in `test_regressions_8`).
- Documentation and hygiene: `docs/ARCHITECTURE.md` / `docs/ARCHITECTURE.ru.md` and the public `Document::save()` comments now describe the transactional save (rollback to the state at the call, invalidation of all wrapper handles on failure), heading levels 1..9 with `Heading7..9` creation, the `{{/each}}` close-alias semantics, the `add_style()` spacing clamp, and the limitation of nested paragraph loops over the same collection name; the redundant `static_cast<long long>` around `std::llround` in `src/detail/xml_utils.hpp` was removed (`-Wuseless-cast`).
- **Documented `{{#each name}} ... {{/each}}` loop syntax did not work**: the parser matched a loop close against the per-name stack, so `{{/each}}` (which carries no collection name) never found its `{{#each name}}` opener and the whole block stayed in the document literally. `{{/each}}` now closes the most recently opened loop (`{{#each name}}` or `{{#name}}`); `{{/name}}` keeps matching by collection name.
- **DOCX with a dangling image relationship failed on every `save()`**: a relationship pointing to a media part missing from the archive was registered as a lazy media entry on `open()` (which succeeded, as in Word), and then any `save()`/`save_to_memory()` aborted with `MediaReadFailed`. Missing media parts are now skipped at load, so open and save stay consistent; the relationship remains "dangling" exactly as in the source package.
- **`set_spacing()` / `set_columns()` wrote XSD-invalid negative values**: `w:spacing/@before/@after` and `w:cols/@space` are unsigned `ST_TwipsMeasure`, but negative (and NaN) inputs were written verbatim (`w:before="-240"`, `w:space="-240"`). They are clamped to 0 now. `set_columns()` also clamps the column count to `[1, 45]` (Word's real maximum; `CT_Columns` allows at most 45 `w:col` elements) instead of writing arbitrary counts.
- **`TableRow::add_cell()` bypassed the 63-column limit** enforced by `add_table()`: a table built to 1×63 accepted another cell, producing a 64-column table beyond Word's hard limit. The limit is now enforced before any DOM mutation; the rejected call records `ErrorCode::InvalidArgument` and returns an invalid cell.
- **`TableCell::set_grid_span()` is now documented as a low-level setter**: it writes only `<w:gridSpan>` of the cell and does not extend `<w:tblGrid>` or pad the other rows — a span exceeding the table width is accepted by Word but leaves the grid sums inconsistent for strict validators (the public header now states this explicitly). To widen a table use `TableRow::add_cell()`, which synchronizes the grid automatically; the internal horizontal merge keeps using the raw write (absorbed cells are removed right after the span is written).
- **`insert_paragraph_before()` / `insert_paragraph_after()` with an invalid target silently appended a paragraph to the end of the body** instead of the documented `InvalidArgument` failure. An invalid target paragraph now returns an invalid `Paragraph` and records `ErrorCode::InvalidArgument`.
- **Empty `w:hyperlink` left behind by `remove_run()`**: deleting the only run inside a hyperlink kept the empty `<w:hyperlink r:id="..."/>` element and its dead relationship; `Document::hyperlinks()` kept reporting a link with empty text. The emptied wrapper is removed as well (same as Word deleting the link text).
- **`Paragraph::runs()` included runs inside `w:del` / `w:moveFrom`** (tracked-changes deleted content) with an empty `text()`, while `Paragraph::text()` excludes them. `runs()` now skips deleted/moved-from content and stays consistent with `text()`.
- **`replace_all()` kept raw control bytes in the DOM**: substitutions were written verbatim (invalid UTF-8, control characters) and cleaned only at serialization time, so `Paragraph::text()`/`get_text()` returned raw bytes before the save. Replacement values are now sanitized on input (broken UTF-8 → U+FFFD, forbidden C0 characters dropped) with the same contract as `TextRun::set_text()` — in paragraphs and in DrawingML/VML text alike.
- **`set_heading_level()` accepted only levels 1..6** while `heading_level()` documents and returns 1..9 (Word styles `heading 7..9`, `outlineLvl 6..8`). Levels 1..9 are now accepted; a missing `HeadingN` style is created for 7..9 as well.
- **`save()` was not transactional**: `refresh_tables_of_contents()` and `purge_unused_resources()` mutated the document (rebuilt the TOC, removed unused parts, retired wrappers) before the archive was written, so a failed write (locked target file, flush/rename error) left a half-mutated document. `save()` / `save_to_memory()` now take a snapshot before the write and roll the whole state back on any failure; on success the behaviour is unchanged. Wrapper handles retired during the failed save stay invalid (safe).
- `test_regressions_2` wall-clock performance-ratio checks are marked `RUN_SERIAL` so parallel test runs or concurrent builds do not make them flaky.
- Packaging and documentation: the vendored pugixml/miniz LICENSE files are installed; `docs/ARCHITECTURE.md` no longer claims the page-geometry schema allows signed twips (`ST_TwipsMeasure` is unsigned); `ooxpress.pc.in` ends with a newline; `OOXPRESS_ENABLE_SANITIZERS` warns explicitly instead of being silently ignored on MSVC; the internal `detail::resolve_style_heading_level` / `detail::ensure_heading_style_id` declarations in the public `document.hpp` are explicitly documented as not part of the public API (they are not exported from the shared library).
- **Table of contents of Word documents destroyed on save**: `Paragraph::heading_level()` recognized only `styleId="HeadingN"`, while Word saves built-in headings under integer/localized styleIds (`"1".."6"`) with the name `heading N` and `w:outlineLvl`; the TOC was replaced by a placeholder on the first save. Heading detection now resolves styles through `word/styles.xml` (name `heading N`, style `w:outlineLvl`, `w:basedOn` chain, cached per document) and the direct paragraph `w:outlineLvl`. `set_heading_level()` reuses the existing styleId of the level (e.g. `"1"`) or creates the canonical `HeadingN` style in `styles.xml` instead of writing a dangling reference.
- **`save()` overwrote the source file after a failed `open()`**: a failed `open()` left the path bound in the document, so a subsequent `save()` without a path replaced that file (or created a new empty document there). The path is now bound only after a successful load.
- **Template table search mutated unrelated tables**: `merge_table_rows()` / `render_document()` merged runs in every cell of every table and header/footer while only searching for a block marker, invalidating `TextRun` wrappers even when nothing matched. Row text is now extracted without mutating the DOM.
- **Documents with arbitrary WordprocessingML prefixes opened empty**: namespace normalization handled only the default namespace; elements/attributes under prefixes such as `ns0:` or `wml:` are now rewritten to the canonical prefixes on load (with the required `xmlns` declarations added to the root).
- **Broken image/chart links from header/footer parts in subdirectories**: new relationships of a part such as `word/headers/header1.xml` received `Target="media/..."` instead of `../media/...`; the target is now computed relative to the owning part directory, so the image survives a round trip and repeated saving.
- **Ragged table grid after `TableRow::add_cell()`**: adding a cell now pads the other rows with empty cells up to the new logical column count (taking `w:gridSpan` into account) and extends `w:tblGrid`, keeping the table grid consistent.
- **Quadratic template block matching**: unclosed or deeply nested `{{#if}}`/loop markers caused an O(B²) rescan of all following siblings. Markers and their matching close/else nodes are precomputed in a single linear pass with explicit stacks.
- `Paragraph::runs()` / `remove_run()` now include runs inside inline containers (`w:hyperlink`, `w:ins`, `w:sdt`, `w:fldSimple`, ...).
- `TextRun::has_image()` / `image_info()` now recognize linked images (`a:blip/@r:link`) and legacy VML images (`v:imagedata`); `Document::charts()` and `Document::hyperlinks()` now traverse headers, footers, footnotes, endnotes and comments as well, resolving each relationship against its own part.
- Table structure cache is invalidated when template image replacement or `clear_watermark()` removes a subtree that could contain a cached table.
- `replace_all()` now reports `ErrorCode::InvalidArgument` for an embedded NUL in a replacement value also when the text lives in DrawingML/VML (`a:t`, `v:textpath`), matching paragraph replacement semantics.
- `Document::merge_range()` no longer rescans the table from the first row for every row of the range.
- `word/numbering.xml` lookups made by `set_list()`, `list_type()` and `list_numid_is_numbered()` use a per-document cache that is invalidated when the numbering part changes.
- `add_chart()` rejects non-positive, NaN and infinite sizes with `ErrorCode::InvalidArgument`; the paragraph-returning overload leaves no empty paragraph behind on rejection.
- `header()` / `footer()` reuse an existing dangling `w:headerReference` / `w:footerReference` of the same type instead of appending a duplicate reference.
- Packaging and documentation: the vcpkg portfile points at the `v${VERSION}` tag with the matching SHA512; CMake/Conan/pkg-config report `0.1.2-alpha` consistently; `ooxpress.pc` gained `Libs.private` for pthreads on Unix; the README logos are installed with the documentation; `README.en.md` became a pointer to the maintained `README.md`; vendored miniz warnings are suppressed; sanitizer builds instrument the vendored objects too.

### Changed

- **CMake `find_package(ooxpress 0.1.2)` version semantics (documented)**: CMake package versions cannot carry a prerelease suffix, so `ooxpressConfigVersion.cmake` reports `0.1.2` while pkg-config (`Version: 0.1.2-alpha`), vcpkg and Conan report `0.1.2-alpha`. Deliberate limitation: `find_package(ooxpress 0.1.2)` accepts the package, and a hypothetical `0.1.2.1` patch would not match the literal `0.1.2` requirement.
- Internal reader-writer locks use a portable wrapper: native `SRWLOCK` on Windows (instead of `std::shared_mutex`, whose MinGW/winpthreads implementation cost ~76 ns per uncontended shared lock against ~7 ns) and `pthread_rwlock` on POSIX. `is_valid()` has a lock-free fast path when no structural removal happened since the wrapper was created. On the benchmark machine 100 000 random `cell()` lookups dropped from ~51 ms to ~20 ms under GCC.
- The table structure cache threshold for small tables was lowered from 8 to 4 rows.
- `TableCell::text()` documentation now states explicitly that a `'\n'` is appended after every paragraph.

### Added

- `tests/test_regressions_8.cpp`: regression tests for the fixes above, extended with coverage for the `{{#each}}...{{/each}}` loop, the missing-media round trip, spacing/columns clamping, the `add_cell()` column limit, `set_grid_span()` grid synchronization, `insert_paragraph_before/after()` failure semantics and `set_heading_level()` levels 7..9.
- Architecture and algorithm reference: `docs/ARCHITECTURE.md` (English) and `docs/ARCHITECTURE.ru.md` (Russian), linked from the READMEs and installed with the documentation.
- License files for the vendored third-party libraries: `vendor/pugixml/LICENSE` (MIT, © Arseny Kapoulkine) and `vendor/miniz/LICENSE` (MIT-style RAD Game Tools / Valve / Rich Geldreich notice plus the public-domain Unlicense statement embedded in `miniz.c`). The files are installed to `share/doc/ooxpress/licenses/pugixml/LICENSE` and `share/doc/ooxpress/licenses/miniz/LICENSE` (CMake) and included in the Conan and vcpkg packages; the README Third-Party Code section is updated accordingly.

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
