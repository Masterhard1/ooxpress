# ooxpress — Architecture and Algorithms

**English** | [Русский](ARCHITECTURE.ru.md)

This document explains how `ooxpress` works internally: the in-memory document model, the
load and save pipelines, garbage collection of OPC resources, caching, text and template
processing, table geometry, security hardening, and the invariants that keep everything
consistent. It is the companion to the user-facing [README](../README.md) and describes the
implementation as of `0.1.5-alpha` (see [`CHANGELOG.md`](../CHANGELOG.md)).

## Table of Contents

1. [Layered Architecture](#1-layered-architecture)
2. [In-Memory Document Model](#2-in-memory-document-model)
3. [Wrappers, Anchors and Use-After-Free Protection](#3-wrappers-anchors-and-use-after-free-protection)
4. [Loading Pipeline](#4-loading-pipeline)
5. [Saving Pipeline](#5-saving-pipeline)
6. [OPC Garbage Collection (`purge_unused_resources`)](#6-opc-garbage-collection-purge_unused_resources)
7. [Caches and Complexity](#7-caches-and-complexity)
8. [Text Layer: Writing, Reading, Coalescing, Replacing](#8-text-layer-writing-reading-coalescing-replacing)
9. [Template Engine](#9-template-engine)
10. [Styles, Headings, Lists and Units](#10-styles-headings-lists-and-units)
11. [Tables: Grid Model, Rows, Merges](#11-tables-grid-model-rows-merges)
12. [Sections, Headers/Footers, Watermarks, Notes, Comments, Revisions](#12-sections-headersfooters-watermarks-notes-comments-revisions)
13. [Rich Objects: Images, Charts, Shapes, Text Boxes, Equations](#13-rich-objects-images-charts-shapes-text-boxes-equations)
14. [Table of Contents and Cover Pages](#14-table-of-contents-and-cover-pages)
15. [Security and Robustness](#15-security-and-robustness)
16. [Error Handling and Thread Safety](#16-error-handling-and-thread-safety)
17. [Invariants Checklist for Contributors](#17-invariants-checklist-for-contributors)
18. [Tracked Changes (Revisions)](#18-tracked-changes-revisions)
19. [Toolkit: Template 2.0, Assembly, Markup, Export, Comments 2.0, Compare](#19-toolkit-template-20-assembly-markup-export-comments-20-compare)

---

## 1. Layered Architecture

`ooxpress` is a C++20 library that reads and writes `.docx` packages directly at the
ECMA-376 (WordprocessingML / DrawingML / OMML) level. It has no external dependencies:
`pugixml` (XML DOM) and `miniz` (ZIP) are vendored in `vendor/`.

### 1.1 Isolation boundary

* **Public headers** (`include/ooxpress/*.hpp`) never include `pugixml.hpp` or `miniz.h`.
  Node wrappers (`Paragraph`, `TextRun`, `Table`, `TableCell`, `TableRow`, `TextBox`,
  `Equation`, `HeaderFooter`, `Section`) store an opaque pointer-sized
  `detail::XmlNodeHandle` (defined in `export.hpp`) plus a reference-counted
  `detail::DocumentAnchor`.
* **`Document` uses PIMPL.** All state lives in `Document::Impl`
  (`src/detail/document_impl.hpp`), which is compiled only into the library. Public headers
  expose just a `std::unique_ptr<Impl>`.
* **Vendored libraries are namespace-isolated.** `pugixml` and `miniz` symbols are renamed
  to an `ooxpress`-private namespace (`ooxpress_pugi::pugi`, prefixed miniz shim), so a
  consumer can link its own copies of these libraries without ODR/symbol collisions.

### 1.2 Source file map

| Area | Files | Responsibility |
| :--- | :--- | :--- |
| Public API | `include/ooxpress/*.hpp` | Types, enums, wrappers, `Document`, `Section` |
| Document core | `src/document.cpp` | `Document`/`Section` lifecycle, page geometry, sections, paragraphs/tables entry points, error accessors |
| Loading | `src/document_load.cpp` | ZIP parsing, XML part loading, relationship/media/chart discovery, ID scanning |
| Saving | `src/document_save.cpp` | OPC serialization, atomic save, content types, relationships, passthrough entries |
| Resources | `src/document_resources.cpp` | `purge_unused_resources`, header/footer part ownership, relationship registration |
| Templates | `src/document_template.cpp` | `replace_all`, table mail merge, `render_document`, DrawingML/VML substitution |
| Content | `src/document_content.cpp` | Hyperlinks, bookmarks, images (insert/extract) |
| Charts/objects | `src/document_charts.cpp` | Charts + embedded workbook, shapes, text boxes, equations, symbols |
| Accessibility | `src/document_accessibility.cpp` | Read-only accessibility audit (`Document::check_accessibility`) |
| Revisions | `src/document_revisions.cpp` | Tracked changes: authoring (`w:ins`/`w:del`/`w:rPrChange`/`w:pPrChange`), inspection, accept/reject |
| Assembly | `src/document_assembly.cpp` | `DocumentToolkit`: append/clone/split by sections, style/numbering import, resource remapping |
| Markup import | `src/document_markup.cpp` | Markdown and HTML parsers -> block model -> styled native Word content |
| Export | `src/document_export.cpp` | `to_markdown`, `to_html`, `to_json` |
| Compare | `src/document_compare.cpp` | `Document::compare`: block LCS, word-level paragraph diff, table cell diff |
| Styling | `src/document_styling.cpp` | Styles, heading resolution, numbering, page color, watermarks |
| Notes | `src/document_notes.cpp` | Footnotes, endnotes, comments, revision/comment stripping |
| TOC/cover | `src/document_toc.cpp` | Cover page generation, TOC field creation and refresh |
| Text | `src/text_run.cpp`, `src/paragraph.cpp` | Run formatting, paragraph text, coalescing, replacement, fields |
| Tables | `src/table.cpp` | Table geometry, row insertion/removal, merging, cell properties |
| Internal core | `src/detail/xml_utils.{hpp,cpp}` | Anchors/tombstones, iterative traversal, XSD sorters, sanitizers, unit conversions, validation helpers |
| Cache | `src/detail/table_cache.{hpp,cpp}` | Table structure cache |
| ZIP guards | `src/detail/zip_archive.hpp` | Streaming safe ZIP reader/writer RAII guards |
| Lock | `src/detail/shared_mutex.hpp` | Portable reader-writer lock (`SRWLOCK` on Windows, `pthread_rwlock` on POSIX) |
| Internal PIMPL | `src/detail/document_impl.hpp` | Full `Document::Impl` definition and shared constants/helpers |
| Vendored | `vendor/pugixml/`, `vendor/miniz/` | Third-party XML DOM and ZIP sources, symbol-renamed and isolated; each directory carries its license text (`LICENSE`) |

### 1.3 OPC package model

A `.docx` file is a ZIP archive of OPC parts. `ooxpress` directly manages:

* `word/document.xml` (required main part with `w:document/w:body`)
* `word/_rels/document.xml.rels` (relationships of the main part)
* `word/styles.xml`, `word/settings.xml`, `word/numbering.xml`
* `word/footnotes.xml`, `word/endnotes.xml`, `word/comments.xml` and their `.rels`
* `word/headerN.xml`, `word/footerN.xml` (arbitrary subdirectories are supported) and their `.rels`
* `word/media/*` (images), `word/charts/chartN.xml`, `word/embeddings/*.xlsx`
* `docProps/core.xml`, `docProps/app.xml`, `_rels/.rels`, `[Content_Types].xml`

All other entries in the source archive that the library does not rewrite are copied
verbatim during save (see §5).

---

## 2. In-Memory Document Model

`Document::Impl` holds one parsed `pugi::xml_document` per known XML part, plus metadata
that mirrors the OPC relational graph.

### 2.1 DOM parts

* `m_doc` / `m_body` — main document and its `w:body` element; `m_sect_pr` caches the
  trailing body-level `<w:sectPr>`.
* `m_rels_doc`, `m_content_types_doc`, `m_settings_doc`, `m_styles_doc`,
  `m_numbering_doc`, `m_footnotes_doc`, `m_endnotes_doc`, `m_comments_doc`,
  `m_core_props_doc`, `m_app_props_doc` — optional parts, each paired with a
  `bool m_has_*` flag. A missing optional part is `false`; it is materialized lazily only
  when an operation needs it.
* `m_footnotes_rels_doc`, `m_endnotes_rels_doc`, `m_comments_rels_doc` — optional `.rels`
  documents of secondary parts, kept as `shared_ptr` because they may be copied from the
  source archive on save.
* `m_header_footers` — a list of `HeaderFooterEntry` records. A record represents one
  **relationship** (`r:id`) in `document.xml.rels`, not necessarily one part:
  `is_header`, `HeaderFooterType type`, `rel_id`, `filename` (target relative to `word/`),
  `archive_path`, a `shared_ptr<pugi::xml_document> xml_doc`, `shared_ptr` rels document,
  and accumulated `part_rels`. Multiple relationships pointing to the same header/footer
  part share the same `xml_doc`/`rels_doc` so edits through either reference are visible
  everywhere; the part is written to the archive only once.

### 2.2 Resource tables

* `m_media` — `EmbeddedMedia` records: `owner_part`, `rel_id`, `filename`,
  `target_in_word`, `archive_path`, `content_type`, `extension`, `data`,
  `is_lazy_in_source` (bytes stay in the source archive and are copied on save),
  `in_secondary_part`.
* `m_charts` — `EmbeddedChart`: owner part, relationship id, archive/target path, raw XML,
  a pre-parsed `ChartData` (`parsed`), size, plus an optional embedded workbook
  (`workbook_rel_id`, `workbook_archive_path`, `workbook_target`, `workbook_data`).
* `m_hyperlinks` — `EmbeddedHyperlink`: owner part, relationship id, external URL,
  secondary-part flag. Internal links (`w:anchor`) need no relationship and are not stored.
* `m_known_rels` — `StringMap<std::string>` mapping keys `"part_path|rId"` (and fast
  aliases `"rId"` for main-document relationships) to the raw `Target` string. Used by
  extraction and resource lookups.
* `m_removed_archive_files` — lowercase keys of parts that must not be copied from the
  source archive on save (removed headers/footers, comments, media, charts).

### 2.3 Identity, limits and settings

* `SecurityLimits m_security_limits` — per-document configurable limits (see §15).
* `m_pretty_print_xml` — switches pugixml's indentation; off by default.
* `m_update_fields_on_open`, `m_different_odd_even` — flags mirrored to `word/settings.xml`
  on save.
* `m_source_path` / `m_source_memory_archive` — where the document was loaded from, used
  for lazy media copies and as the default `save()` target (path only; cleared by
  `create_empty()` / `open_from_memory()`).
* `m_properties` (`DocProperties`) — package metadata with round-trip semantics (see §4.5).

### 2.4 Identifier generators

Five monotonically increasing counters live in `Impl`:

| Counter | Used for | Starting value |
| :--- | :--- | :--- |
| `m_next_docpr_id` | `wp:docPr/@id`, `pic:cNvPr/@id`, SDT ids, `rIdImg{N}`, `rIdChart{N}`, `rIdHl{N}`, media/chart filenames | 100 |
| `m_next_bookmark_id` | `w:bookmarkStart/@w:id` | 1 |
| `m_next_footnote_id` | `w:footnote/@w:id` | 1 |
| `m_next_endnote_id` | `w:endnote/@w:id` | 1 |
| `m_next_comment_id` | `w:comment/@w:id` | 1 |

On load, the counters are advanced past every numeric id found in the archive (relationships,
targets, drawing objects, bookmarks, notes, comments), capped at sane maxima
(`INT_MAX - 1` for signed ids, `UINT32_MAX` for `docPr`). The global drawing/bookmark
generators (`generate_unique_drawing_id`, `generate_unique_bookmark_id`) are used only when
a wrapper has no owning document. If a counter saturates, `allocate_free_int_id` /
`allocate_free_docpr_id` scan all parts, build the set of used positive ids, and return the
smallest free one using a hint for subsequent calls. This protects against hostile ids
such as `w:id="2147483647"` driving a counter to overflow.

### 2.5 Error state

`m_last_error_info` is guarded by `m_error_mutex`; `m_last_error_code` is a duplicated
`std::atomic<ErrorCode>` so the `noexcept` `last_error_code()` can be read without locking
and without a data race. `set_error(code, message, target, system_code)` updates both.
`report_error()` is the public entry used by child wrappers (e.g. `Table`) to record an
error in their owning document.

---

## 3. Wrappers, Anchors and Use-After-Free Protection

Every lightweight wrapper (`Paragraph`, `TextRun`, `Table`, `TableRow`, `TableCell`,
`TextBox`, `Equation`, `Section`, `HeaderFooter`) stores:

1. `detail::XmlNodeHandle m_handle` — opaque `void*` pointing to a `pugi::xml_node_struct`.
2. `detail::DocumentAnchor m_doc_anchor` — reference-counted pointer to an `AnchorBlock`.
3. `std::uint64_t m_dom_epoch` — the DOM epoch captured at wrapper creation.

### 3.1 `AnchorBlock`

Defined in `src/detail/xml_utils.cpp`:

* `std::atomic<Document*> owner` — current owning document (updated on `Document` move).
* `std::atomic<std::size_t> ref_count` — shared by all wrappers of the document.
* `std::atomic<std::uint64_t> dom_epoch` — incremented on every structural subtree removal.
* `SharedMutex retired_mutex` + `unordered_map<const void*, uint64_t> retired_nodes` —
  tombstone registry: node pointer → epoch of the removal.
* `uint64_t retired_floor_epoch` — conservative invalidation floor after registry overflow.

The block is created in `Document` construction/initialization (`create_document_anchor`)
and owned by `Document::Impl::m_active_anchor`. Wrappers copy the anchor via
`anchor_retain`, and release it in their destructor; the block is deleted when the last
reference drops (`anchor_release`). When a `Document` is moved, `update_anchor_owner`
updates `owner`; when it is reopened (`open`, `open_from_memory`, `create_empty`),
`reset_state()` retires the old DOM and `rotate_anchor()` clears the old owner and creates a
fresh block — wrappers created before reopening become invalid and never touch the new DOM.

### 3.2 Validity check

`Wrapper::is_valid()` is:

```text
m_handle.is_valid()
&& m_doc_anchor.is_alive_or_unbound()
&& ( !m_doc_anchor.has_anchor()
     || !anchor_node_retired_since(block, m_handle.internal_ptr, m_dom_epoch) )
```

`anchor_node_retired_since` has a lock-free fast path: if
`dom_epoch.load(acquire) <= since_epoch`, no structural removal has happened since the
wrapper was created, so the node cannot have been retired. Otherwise it takes a shared lock
and returns true if `since_epoch < retired_floor_epoch` or the node pointer is in
`retired_nodes` with a removal epoch greater than `since_epoch`.

**Why both epoch and map are needed:** pugixml frees removed nodes immediately and may
reuse their memory address for a new node. The epoch rejects any wrapper created before a
removal whose pointer happens to be reused; the tombstone check rejects wrappers created
*before* the specific node was retired even if the current epoch is not higher than the
wrapper's captured epoch in edge cases. An entry with an epoch smaller than the wrapper's
captured epoch (address reused after the wrapper was created) does not invalidate it.

### 3.3 Tombstone registration

Before every `remove_child` / `remove_children` that can destroy elements reachable through
wrappers, the code calls `anchor_retire_subtree(block, subtree)`:

* It increments `dom_epoch` once, producing `removal_epoch`.
* It iteratively walks the subtree with an explicit heap stack (no depth limit, unlike
  `for_each_descendant`, so deep nodes are still tombstoned), collecting `(pointer, epoch)`.
* Under a unique lock it inserts the entries. If the registry would exceed
  `kMaxRetiredNodes = 262144`, it is cleared and `retired_floor_epoch` is raised to
  `removal_epoch`; wrappers created before the clear are then conservatively invalidated.

Call sites include paragraph/run removal, table row/cell removal and merges,
`Document::clear`, template node removal, orphan note/comment pruning, revision
sanitization, header/footer removal, and parts destroyed during save-time cleanup.

### 3.4 Iterative traversals

The library avoids recursive XPath and recursive DOM walks on untrusted input because a
pathologically deep XML tree would overflow the call stack. `for_each_descendant(root, fn,
max_depth = 256)` performs a pre-order traversal with an explicit parent/sibling cursor and
stops descending after 256 levels. `find_descendant` is an iterative allocation-free
first-match search. Deep-recursion helpers (e.g. template block processing) pass an explicit
`depth` counter and stop at `kMaxDomDepth`.

---

## 4. Loading Pipeline

### 4.1 Entry points

* `open(path)` — validates existence (`FileNotFound`), rejects directories (`NotAFile`),
  opens the file, and distinguishes access problems (`EACCES`, `EAGAIN`, `EBUSY` →
  `FileAccessDenied`) from corrupted archives (`InvalidZipArchive`).
* `open_from_memory(span | rvalue vector)` — copies/moves the buffer into
  `m_source_memory_archive` and opens it with `mz_zip_reader_init_mem`.
* `create_empty()` — resets all state and builds a minimal `w:document/w:body/w:sectPr`
  skeleton (A4 portrait, 1-inch margins) with all needed namespaces.
* All three call `Impl::reset_state()` first: every DOM document is reset (which destroys
  its nodes), caches are cleared, properties are reset to defaults, flags are reset, and
  resource tables are emptied.
* `open(path)` binds `m_source_path` **only after** a successful load, so a failed `open()`
  never leaves a path that a subsequent `save()` without arguments would overwrite.
  `open_from_memory` and `create_empty` clear the default save path.

### 4.2 ZIP-level checks

`ZipReaderGuard` wraps miniz and enforces `SecurityLimits`:

1. Entry count: `mz_zip_reader_get_num_files` must not exceed `max_archive_entries`
   (default 10 000) — otherwise `DecompressionLimitExceeded`.
2. Part lookup (`ZipReaderGuard::locate_file`): OPC compares part names case-insensitively
   (ECMA-376 Part 2), so every load lookup first tries the exact name (fast miniz search) and,
   on a miss, scans the archive entries with ASCII case folding. This applies to all parts
   (`word/document.xml`, styles/settings/numbering, footnotes/endnotes/comments,
   commentsExtended, headers/footers, `.rels`, media/charts, `[Content_Types].xml`) and to
   the source-entry checks when saving (`source_has_file`). Recomputed part paths in the
   output always use canonical lowercase names, and `written_files` (lowercase keys) prevents
   a case-variant source entry from being copied twice.
3. For each entry (`extract_part_safe`):
   * archive file name must pass `is_safe_opc_path` (no `\`, `:`, NUL, leading `//`,
     `.`/`..` segments) — otherwise `SecurityViolation`;
   * compressed size must not exceed the archive size;
   * declared uncompressed size must fit `max_single_part_bytes` (64 MB) and the remaining
     total quota `max_total_xml_bytes` (256 MB); the quota is consumed by **all** extracted
     parts including media;
   * heuristic ratio check: if uncompressed size > 4096 bytes and
     `uncompressed / compressed > max_compression_ratio` (default 1050, above the physical
     DEFLATE ceiling of ~1032:1) — reject;
   * decompression itself runs through `mz_zip_reader_extract_to_callback` with a streaming
     callback. For every written chunk it enforces per-part and remaining-total limits and
     the ratio check **again against the actual number of decompressed bytes**, so forged
     ZIP headers claiming a small uncompressed size cannot bypass the limits. Buffers grow
     geometrically up to the part limit; allocation failure is reported cleanly.

### 4.3 XML part parsing

`extract_xml_part` extracts a part, detects UTF-16 (BOM or `<\0?\0` pattern in the first
bytes) and rejects it with `XmlParseError` (pugixml parses UTF-8 only), then parses with
`pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single`.

* `word/document.xml` is mandatory (`MissingDocumentXml`). The root must contain
  `w:document` and `w:body` (matched by local name); otherwise `InvalidDocumentStructure`.
* Optional parts are loaded if present: `[Content_Types].xml`, `word/settings.xml`,
  `word/styles.xml`, `word/numbering.xml`, `word/footnotes.xml`, `word/endnotes.xml`,
  `word/comments.xml`, `docProps/core.xml`, `docProps/app.xml`.
* `normalize_namespaces` rewrites arbitrary WordprocessingML prefixes (e.g. `ns0:`,
  `wml:`) to the canonical prefixes `w`, `r`, `m`, `wp`, `a`, `pic`, `wps`, `v`, `o`,
  `w10`, `c` by inspecting the root declarations, so documents produced by other
  generators open correctly. `ensure_namespaces` adds missing standard declarations to
  roots when creating new content.

### 4.4 Relationships, media, charts, headers/footers

Relationships are loaded for the main document and for every loaded secondary part.
Secondary `.rels` paths are derived from the actual part directory:
`word/headers/header1.xml` → `word/headers/_rels/header1.xml.rels`, and relative targets
are resolved against that directory.

For each relationship:

* Ids and numeric suffix of `Target` advance `m_next_docpr_id`, so generated image/chart
  names never collide with existing parts.
* Non-external targets must resolve safely through `resolve_safe_opc_target` (relative
  normalization; escaping the package root or containing forbidden characters yields
  `SecurityViolation`).
* **Main document** (`word/document.xml.rels`):
  * external `/hyperlink` → `m_hyperlinks`;
  * internal `/image` → `EmbeddedMedia` with `is_lazy_in_source = true` (bytes are not
    decompressed now; copied from the source archive on save);
  * `/header` or `/footer` → `HeaderFooterEntry`. The type (`Default`, `FirstPage`,
    `EvenPages`) comes from a pre-scanned map of `w:headerReference`/`w:footerReference`
    `r:id` → `w:type`. If several relationships point to the same part path, the new
    record shares the existing `xml_doc`/`rels_doc`. The part XML and its secondary rels
    are loaded once.
  * `/chart` → `EmbeddedChart`; the chart XML is read and sanitized if invalid UTF-8, then
    parsed once via `parse_chart_xml`. The display size is read from the referencing
    `wp:extent` (found by scanning the body for `c:chart` with that `r:id`, then locating
    the enclosing `w:r` and using `TextRun::chart_info()`). The chart's own relationships
    part (`word/charts/_rels/chartN.xml.rels`) is also read: a `/package` relationship
    pointing to the embedded workbook (`word/embeddings/*.xlsx`) records
    `workbook_rel_id`, `workbook_archive_path`, `workbook_target` and loads the workbook
    bytes into `workbook_data`. Charts loaded from a file or memory therefore keep their
    `.rels` and workbook when copied by `clone()`, `append_document()`, `compare()` or
    `split_by_sections()` into a new package without the source archive.
* **Secondary parts** (footnotes, endnotes, comments, headers, footers): their rels are
  scanned with the same rules. Image relationships become lazy `EmbeddedMedia` records
  with `owner_part` set and `in_secondary_part = true`; chart relationships load chart XML
  (and their own `.rels` + embedded workbook, as above) eagerly into `m_charts`.

### 4.5 One-pass scanning, settings and properties

A single iterative pass over the body (plus footnotes/endnotes/comments roots) collects:

* `w:bookmarkStart/@w:id` and `wp:docPr|pic:cNvPr/@id` → advance counters;
* `w:headerReference|w:footerReference` `r:id` → `w:type` map;
* first `c:chart/@r:id` occurrence → chart display size (via the enclosing run).

Settings: `word/settings.xml` toggles `w:evenAndOddHeaders` and `w:updateFields` are read
using `check_openxml_toggle` (understands `w:val` `"0"`, `"false"`, `"off"`).

Metadata round-trip: core/app properties present in the source overwrite the defaults; fields
**missing** from the source are cleared to empty strings rather than left as the
`"ooxpress"`/`"1.0000"` defaults. This means `set_properties(properties())` never invents
metadata, and save does not inject defaults that were absent (except for brand-new
documents, which start with the defaults). `AppVersion` is preserved on load; on save an
invalid value is replaced with `"00.0000"` (Word requires `NN.NNNN`).

### 4.6 Error reporting

Loading stops at the first fatal problem, sets `ErrorInfo` (`code`, `message`, `target_path`,
`system_code`) and returns `false`. On success the error state is reset to
`ErrorCode::Success`.

---

## 5. Saving Pipeline

### 5.1 Atomic file save

`save(path)` resolves the target: explicit argument, otherwise `m_source_path` (empty →
`FileNotFound`). It creates a temporary sibling file named
`<target>.tmp_<steady_clock_count>_<this-pointer>` and:

1. Opens it with `ZipWriterGuard` (`mz_zip_writer_init_cfile`).
2. Calls `Impl::write_to_zip_writer(writer, target_utf8)`.
3. Finalizes the ZIP central directory (`mz_zip_writer_finalize_archive`); failure →
   `ZipFinalizationFailed`, temp file removed by RAII guard.
4. Calls `writer.close()`, which ends the ZIP writer and then `fflush`/`ferror`/`fclose` the
   FILE; any error (e.g. `ENOSPC`) → `ZipFinalizationFailed` and **no rename**.
5. Atomically replaces the target: `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING |
   MOVEFILE_WRITE_THROUGH)` on Windows, `std::filesystem::rename` elsewhere. On failure the
   temp file is removed and `TempFileRenameFailed` is reported with the OS error code and a
   hint distinguishing access-denied from sharing/lock violations.

`save_to_memory(vector<byte|uint8_t>&)` uses the same `write_to_zip_writer` with a
`ZipWriterGuard` that writes directly into the output vector via a callback (no second
buffer). On any error the output buffer is cleared.

Saving is transactional with respect to in-memory state (L-10). Both `save()` and
`save_to_memory()` construct a lazy `SaveSnapshot` before `write_to_zip_writer()` and commit it
only after the archive is fully written, finalized and (for `save()`) atomically renamed.
`refresh_tables_of_contents()` and `purge_unused_resources()` capture each state piece
(`.rels` / `[Content_Types].xml`, vectors, shared header/footer parts) right before its first
mutation, so a regular save of a document without a TOC and without orphaned resources copies
almost nothing. TOC refresh is journaled separately instead of copying the whole DOM: the
snapshot records the service bookmarks inserted into heading paragraphs, deep-copies only the
original children of each rebuilt `w:sdtContent` subtree, and stores the bookmark id counter
before the refresh. On any failure the captured pieces are restored to the state at the
moment `save()` was called (not to the last successful save), the TOC journal removes the
inserted bookmarks and restores the copied contents, the anchor is rotated: every existing
wrapper handle (`Paragraph`, `Table`, `HeaderFooter`, ...) becomes invalid
(`is_valid() == false`), the same reset as on reload. The mutations of a successful save
(TOC refresh, resource purge) stay applied in memory.

### 5.2 `write_to_zip_writer` order of operations

Under `m_io_mutex`:

1. `refresh_tables_of_contents(&snapshot)` — rebuilds TOC entries from current headings (§14);
   opens the TOC journal before mutating when TOC SDTs exist (inserted bookmarks, original
   `w:sdtContent` children, bookmark id counter — the rest of the DOM is not copied).
2. `purge_unused_resources(&snapshot)` — garbage-collects unreferenced parts (§6); captures
   each mutated part lazily on the first mutation (small metadata lists — header/footer
   records, secondary-part rel lists, `m_known_rels`, `m_removed_archive_files` — are copied
   eagerly).
3. Re-opens the source archive (file or memory) to copy untouched entries and lazy media.
4. Builds a case-insensitive `written_files` set (lowercase via `ascii_lower_key`), seeded
   with `m_removed_archive_files`.
5. Computes `has_lists` (any `w:numPr` in body or secondary parts) and `has_fields`
   (`m_update_fields_on_open`).
6. Writes parts in a deterministic order:
   * `word/document.xml`
   * header/footer parts (each unique `archive_path` once; ensures each root has at least
     one `w:p` or `w:tbl` — Word requires non-empty containers) and their `.rels`
   * media: lazy images present in the source archive are skipped here and copied later in
     the passthrough phase; new images are written with `choose_media_compression`
     (level 1 for png/jpg/jpeg/gif/webp — already compressed; level 6 otherwise; STORE is
     not used because STORED + data descriptor is rejected by strict Word/LibreOffice ZIP
     parsers); if a lazy image has no source archive it must have in-memory bytes, else
     `MediaReadFailed`
   * charts (`word/charts/chartN.xml`), their embedded workbooks
     (`word/embeddings/*.xlsx`), and a generated chart `.rels` pointing to
     `../embeddings/...`
   * `word/footnotes.xml`, `word/endnotes.xml`, `word/comments.xml` and their `.rels`
   * `docProps/core.xml`: clones the loaded doc or creates one; upserts all metadata elements
     (`dc:title`, `dc:subject`, `dc:creator`, `cp:keywords`, `dc:description`,
     `cp:lastModifiedBy`, `cp:revision` ≥ 1, `cp:category` only if non-empty or already
     present, `dcterms:created`/`modified` filled with current UTC time when empty)
   * `docProps/app.xml`: upserts `Company`, `ScaleCrop=false`, `Application`/`AppVersion`
     only when non-empty (with `AppVersion` validated as `NN.NNNN`, fallback `"00.0000"`),
     `DocSecurity=0`, then applies `sort_app_props` (strict XSD order)
   * `_rels/.rels`: clones the source root rels (extracted through the same safe reader) or
     creates one; ensures `officeDocument`, `core-properties`, `extended-properties`
     relationships exist, allocating free `rIdN`
   * `word/settings.xml`: clones or creates; forces `w:displayBackgroundShape`, sets or
     removes `w:evenAndOddHeaders` from `m_different_odd_even`, sets
     `<w:updateFields w:val="true"/>` or removes it, then sorts with `sort_settings`
   * `word/styles.xml`: serializes the loaded/edited styles document, or writes the built-in
     `kDefaultStylesXml` (Calibri 11, Normal + Heading1..6) when absent and not present in
     the source
   * `word/numbering.xml`: serializes the loaded/edited document, or generates the default
     bullet (numId 1 / abstractNum 0) + decimal (numId 2 / abstractNum 1) definitions when
     lists are used and the source had no numbering part
   * `word/_rels/document.xml.rels`: built with a hash index (`drels_by_id`) for O(1)
     upserts. Adds missing `/styles`, `/settings`, `/numbering`, `/footnotes`, `/endnotes`,
     `/comments` relationships using preferred ids (`rIdStyles`, …) **only if free**,
     otherwise appends numeric suffixes; upserts header/footer, image, chart and hyperlink
     relationships for records owned by the main part. Existing relationships not owned by
     these tables are preserved.
   * `[Content_Types].xml`: hash-indexed `Default`/`Override` upserts (lowercase keys);
     adds standard defaults (`rels`, `xml`, `png`, `jpeg`, `jpg`, `bmp`, `gif`), defaults
     for every media extension, `xlsx` if an embedded workbook exists, and overrides for
     all managed parts, headers/footers and charts.
7. Passthrough: iterates the source ZIP entries and copies every entry whose lowercase name
   is not already written, is not listed as removed, is safe (`is_safe_opc_path`), and does
   not start with `/`. Thus unknown parts (customXml, theme, fontTable, diagrams, external
   relationships, untouched images, …) survive a round trip verbatim.
8. XML serialization uses pugixml with `serialize_xml_doc(doc, reserve, pretty)`; pretty
   printing is off unless `set_pretty_print_xml(true)`.

Every write failure sets `ZipCompressionFailed` (with the part name) and aborts; `save()`
then deletes the temporary file.

### 5.3 Serialization and sanitization helpers

* `escape_xml` escapes `& < > " '` and strips XML 1.0 control characters (except
  `\t`, `\n`, `\r`).
* `set_attr_utf8` writes an attribute guaranteed to be valid UTF-8 without C0 characters
  (using `sanitize_xml_utf8` if needed).
* `sort_*` functions (`sort_rPr`, `sort_pPr`, `sort_tcPr`, `sort_trPr`, `sort_tblPr`,
  `sort_sect_pr`, `sort_pg_borders`, `sort_settings`, `sort_app_props`,
  `sort_cell_margins_node`, `sort_borders_node`) reorder children into the exact sequence
  required by ECMA-376 XSD types. Each rank table is sorted by tag name with `static_assert`
  checking compile-time correctness; `sort_children_by_rank` first detects an
  already-sorted child list (O(n), no allocations) and otherwise stable-sorts by precomputed
  rank. This matters because Word is strict about child order in property bags.

---

## 6. OPC Garbage Collection (`purge_unused_resources`)

Run on every save before writing. It is a single-pass (plus bounded fixpoint) iterative
collector that keeps the package free of relationships/parts that no longer have a
referencing node.

1. Clears the table structure cache (removing header/footer parts destroys their tables).
2. Scans `m_doc` iteratively to collect active references keyed by
   `part_path|rel_id` (`make_scoped_rel_key`):
   * `w:headerReference` / `w:footerReference` → `r:id` set;
   * `a:blip` → `r:embed` and `r:link`; `v:imagedata` → `r:id`/`r:embed`/`r:link`/`o:relid`;
   * `c:chart` → `r:id`; `w:hyperlink` → `r:id`;
   * `w:footnoteReference`, `w:endnoteReference`, `w:commentReference` → ids.
3. Removes header/footer records whose `rel_id` is no longer referenced:
   * if the removed record shared its `xml_doc` with another surviving record, accumulated
     `part_rels` are transferred to the survivor;
   * the `.rels` part path is added to `m_removed_archive_files`, the relationship is
     removed from `document.xml.rels`, and the content-type override is removed;
   * if no other record keeps the DOM alive, all its nodes are tombstoned first
     (`retire_document_nodes`) so existing wrappers become invalid;
   * the part path is marked removed only if no surviving record uses it.
4. Orphan footnote/endnote/comment pruning, repeated up to 8 times to a fixpoint (removing a
   footnote can orphan references inside it):
   * references are collected across body, headers/footers, footnotes, endnotes, comments;
   * footnotes/endnotes with `id > 0`, no matching reference, and not a service entry
     (`w:type` = `separator`, `continuationSeparator`, `continuationNotice`) are tombstoned
     and removed — service entries are never treated as orphans even with positive ids
     (LibreOffice writes `continuationSeparator` with `id="1"`);
   * comments with no `w:commentReference` are tombstoned and removed.
5. For every secondary part (headers/footers, footnotes, endnotes, comments): scans its DOM
   for active embeds/charts/links, adds them to the scoped active sets, erases stale entries
   from `part_rels`, and removes orphaned `/image`, `/chart`, `/hyperlink` relationships
   from the part's `.rels` document. External image relationships are exempt from GC.
6. Removes unreferenced media: removes the relationship from `document.xml.rels` (for
   main-part media), erases the scoped key from `m_known_rels`, and marks the archive path
   removed if no other media record uses it.
7. Removes unreferenced charts: same, plus removes the `/word/charts/chartN.xml`
   Override from content types. The chart XML, its `.rels` and the embedded workbook are
   written only through surviving chart records; the chart relation itself is marked
   removed. (Any other source entry not written by the library remains subject to the
   passthrough copy described in §5.)
8. Removes unreferenced hyperlink records.
9. Rebuilds the `rId` alias entries in `m_known_rels` from surviving scoped keys, so
   `extract_image_data` / `extract_chart_data` stop resolving removed relationships.

Output of this pass is fully reflected in what `write_to_zip_writer` writes and in the
passthrough filter (`m_removed_archive_files`).

---

## 7. Caches and Complexity

### 7.1 Trailing `w:sectPr` cache

`Impl::m_sect_pr` + `m_sect_pr_cached` cache the body-level trailing `<w:sectPr>`.
`find_sect_pr()` (const) walks from the last child backwards and returns the node without
filling the cache; `sect_pr()` (non-const) caches the result including "absent";
`ensure_sect_pr()` appends one if missing. `invalidate_sect_pr_cache()` is called after any
mutation of body direct children (paragraph/table removal, `clear`, template block
resolution, revision acceptance), so paragraph insertion is O(1) instead of an O(N) scan per
call.

### 7.2 Table structure cache

Implemented in `src/detail/table_cache.{hpp,cpp}`, one per document (`Impl::m_table_cache`).

**Problem:** without caching, each `Table::cell(r,c)` traverses rows from the first and
scans cells with `gridSpan` — O(r+c) per call (O(n³) to fill an n×n table with
`cell(r,c).set_text(...)`), and each `insert_row`/`remove_row` re-collects all rows — O(n)
per call (O(n²) for a series).

**Structure:**

* Two fixed slots (`std::array<CachedTable, 2>`), LRU by `m_mru`, so an outer table and its
  nested table can both stay cached without evicting each other.
* `CachedTable`: the `pugi::xml_node table` key and a `std::deque<CachedRow>` row list.
* `CachedRow`: `w:tr` node, `cells` index (vector of `{w:tc node, start_col}`), `total_cols`
  (sum of `gridSpan`), and `cell_stamp` (generation when the index was built).
* `m_cell_generation` (atomic uint64): incremented whenever cell composition or `gridSpan`
  changes (`note_cells_changed()`), causing lazy re-indexing of rows.
* `m_hint[2]` (atomic pointer mirror of `slots[i].table`): lock-free hint used by
  `may_contain` / `Table::row_count` to avoid taking the lock when the table is certainly
  absent.
* `m_untracked_stamp`: snapshot of the process-global `untracked_table_mutations()` counter
  at build time. Wrappers constructed without a `Document` (anchor unbound) cannot reach the
  document cache; their row/cell mutations call `note_untracked_table_mutation()`. Any cache
  whose stamp differs is discarded.
* `SharedMutex mutex` (portable RW lock, `SRWLOCK` on Windows, `pthread_rwlock` elsewhere).
* `kUncachedRowIndexLimit = 4`: tables with fewer than 4 rows are never cached; they are
  cheaper via direct traversal, and small tables cannot evict big ones.

**Consistency checks:** `is_consistent` verifies O(1) that the first cached row equals
`table.child("w:tr")` and the last equals the last DOM row (pointer comparison only, without
dereferencing pointers); debug builds verify the whole chain with assertions. If a
mismatch is found, `ensure()` rebuilds the table under a unique lock. Cache pointers must
be invalidated on any removal/move/reload of DOM nodes outside
`Table::insert_row`/`remove_row`: `invalidate_dom_caches()` clears both the sectPr cache and
the table cache (called by `clear`, `remove_paragraph`, `remove_table`, template processing,
revision sanitization, etc.).

**Lock protocol:**

* `Table::cell(r,c)`:
  1. Under a shared lock, find a consistent table cache; if the row exists and its
     `cell_stamp` matches the current generation, locate the cell by binary search over
     prefix sums (`upper_bound` on `start_col`), verifying `col < end_col`.
  2. Otherwise upgrade: take a unique lock, `ensure(table)` (possibly builds/rebuilds the
     cache), lazily rebuild the requested row's index (`ensure_row_index`), then search.
  3. If the cache is unavailable (small table, no memory, unbound wrapper), fall back to
     linear DOM traversal.
* `Table::row_count()`: tries a shared lock with `try_to_lock` (the method is `noexcept`);
  on success returns `rows.size()`; if the lock is busy with a writer or the cache is not
  present, counts via DOM.
* `Table::insert_row`/`remove_row`: take the unique lock for the whole DOM mutation and
  cache update (when a cache is used), so a reader never sees a diverging cache.
* `TableRow::add_cell` and merges call `note_table_cells_changed(anchor)`: with an owner it
  bumps `m_cell_generation`; without an owner it bumps the global untracked counter.

**Row insertion/removal semantics** are described in §11.

### 7.3 Other caches

* **Style heading cache** (`m_style_heading_cache`: styleId → level, `m_style_heading_cache_ready`).
  Built lazily on the first `resolve_style_heading_level_impl` lookup, invalidated when
  `m_styles_doc` is reloaded or modified (`add_style`, `ensure_heading_style_id_impl`,
  `set_default_font`).
* **Numbering cache** (`m_numbering_cache`: numId → `{numbered, multilevel}`,
  `m_first_bullet_num_id`, `m_first_numbered_num_id`, `m_first_multilevel_num_id`,
  `m_numbering_cache_ready`). Built in one pass over `w:num`/`w:abstractNum`/`w:lvl`;
  invalidated whenever the numbering document is created or modified.
* **Lazy chart parsing:** chart XML is parsed once on load / `add_chart` into
  `EmbeddedChart::parsed`; `charts()` and `extract_chart_data()` only read the cached struct.
* **Relationship/content-type hash indexes** during save (`drels_by_id`,
  `defaults_by_ext`, `overrides_by_part`) turn repeated upserts from O(R) scans into O(1).
* **Transparent hashing** (`TransparentStringHash`, `std::equal_to<>`) lets
  `StringSet`/`StringMap` look up by `std::string_view` without allocating a temporary
  `std::string`.

---

## 8. Text Layer: Writing, Reading, Coalescing, Replacing

### 8.1 Writing text (`TextRun::set_text`)

1. Rejects text containing an embedded NUL (`'\0'`) **before** mutating anything:
   `report_embedded_nul` records `ErrorCode::InvalidArgument` in the owning document and the
   call returns; DOM nodes are C strings so such text would silently truncate.
2. Sanitizes UTF-8/XML with `sanitize_xml_utf8`:
   * invalid UTF-8 (overlong encodings, lone surrogates, truncated sequences, > U+10FFFF)
     and the non-characters U+FFFE/U+FFFF are replaced with U+FFFD;
   * XML 1.0 control characters `\x01–\x08`, `\x0B`, `\x0C`, `\x0E–\x1F` are removed.
3. Maps control characters:
   * `'\r'` is dropped (CRLF normalization);
   * `'\n'` becomes `<w:br/>` (a new run child inserted after the current `<w:t>`);
   * `'\t'` becomes `<w:tab/>`.
4. Adjacent text chunks are accumulated in a string buffer and flushed into `<w:t>` nodes;
   `xml:space="preserve"` is set when the text starts/ends with whitespace or contains
   consecutive spaces (`needs_xml_space_preserve`) and removed otherwise.
5. Empty leftover `<w:t>` nodes are removed.

The same `set_t_node_text_with_controls` logic is used by paragraph replacement when a
replacement contains `\n`/`\t`.

### 8.2 Style/format properties

`TextStyle` maps to `w:rPr` children: `w:b`, `w:i`, `w:u`, `w:strike`, `w:vertAlign`,
`w:sz`/`w:szCs` (half-points), `w:color`, `w:themeColor` + `w:themeShade`/`w:themeTint`,
`w:rFonts`, `w:highlight`, `w:shd`, `w:rStyle`. Children are written and then sorted with
`sort_rPr`.

Toggle properties (`w:b`, `w:i`, `w:u`, `w:strike`, `w:titlePg`, etc.) require care with
opened Word files: an explicit `w:val="0"`/`"false"`/`"off"` disables the property even
when the element is present. `check_openxml_toggle` implements this interpretation, and
`set_toggle_child(parent, name, enable)`:

* `enable == true`: returns the existing element after removing any explicit off
  `w:val`, or creates a new element;
* `enable == false`: removes the element entirely.

Per-run proofing language is not part of `TextStyle`: `TextRun::set_language(tag)` writes
`<w:lang w:val w:eastAsia w:bidi>` into `w:rPr` (sorted with `sort_rPr`) after validating
the tag (`is_valid_language_tag`); an empty tag removes `w:lang`, and an `w:rPr` that
becomes empty is removed. `TextRun::language()` reads `w:lang/@w:val`.

### 8.3 Reading text

* `Paragraph::text()` uses `collect_paragraph_visible_text`: recursively walks the
  paragraph, **skipping** `w:pPr`, `w:rPr`, deleted/moved-away text (`w:del`, `w:moveFrom`,
  `w:delText`), field instructions (`w:instrText`), and nested content that does not belong
  to this paragraph (`wps:txbx`, `w:txbxContent`, `w:drawing`, `w:pict`). It concatenates
  `w:t` values, turns `w:br` (with empty or `textWrapping` type) and `w:cr` into `'\n'`,
  `w:tab` into `'\t'`, and collects OMML `m:t` text via `collect_math_text`.
* `Paragraph::runs()` returns direct `w:r` children and runs inside inline containers
  (`w:hyperlink`, `w:ins`, `w:sdt`, `w:fldSimple`, `w:smartTag`, `w:customXml`), but not runs
  of nested paragraphs (text boxes/shapes).
* `Document::get_text()` and `TableCell::text()` use `collect_block_container_text`, which
  walks paragraphs/tables/SDT/text boxes in document order; cell text appends `'\n'` after
  every paragraph (including the last), so an empty cell returns `"\n"`.

### 8.4 Run coalescing (`Paragraph::coalesce_runs`)

Normalization pass over a paragraph container (recursing into `w:hyperlink`, `w:ins`,
`w:smartTag`, `w:fldSimple` up to `kMaxDomDepth`):

1. Remove `w:proofErr` markers and strip `w:rsidR`, `w:rsidRPr`, `w:rsidDel` attributes from
   runs.
2. Within each pure text run (a `w:r` whose only element children are `w:rPr` and `w:t`),
   merge all `<w:t>` children into the first one; removed `<w:t>` nodes are tombstoned.
3. Merge consecutive pure text runs whose `w:rPr` are structurally equal (ignoring
   `xml:lang` and `w:lang`, via `xml_nodes_equal_ignoring_lang`). Text is accumulated into a
   `std::string` once and written back to the first run's `<w:t>`; merged runs are
   tombstoned before `remove_child` (wrappers on them become invalid).
4. `xml:space` is updated on every kept `<w:t>`.

`replace_all` only calls `coalesce_runs()` after confirming that at least one placeholder
occurs in the paragraph text, so paragraphs without matches are not modified.

### 8.5 Cross-run replacement (`Paragraph::replace_all`)

Replacing a placeholder that Word split across several runs (`{{na` + `me}}`) without
destroying formatting is done in phases:

1. **Quick pre-check (read-only).** Build visible paragraph text; if no placeholder occurs
   in it, return 0 immediately — no coalescing, no mutation, no wrapper invalidation.
2. **Normalize** with `coalesce_runs()`.
3. **Build a virtual text and segment map** (`collect_paragraph_segments`):
   * every `w:t` (including inside inline containers and inside OMML `m:t`) becomes a
     non-separator segment with `[start_offset, end_offset)` in the virtual text;
   * `w:br` (line-break types), `w:cr`, `w:tab` become 1-char separator segments
     (`'\n'`/`'\t'`) and occupy a position in the virtual text. A placeholder can therefore
     include a line break/tab; separators covered by an accepted match are consumed, and
     if a match consists only of separators the replacement is attached to the first one;
   * skipped elements: `w:pPr`, `w:rPr`, `w:del`, `w:moveFrom`, `w:instrText`, `w:delText`,
     `wps:txbx`, `w:txbxContent`, `w:drawing`, `w:pict`.
4. **Collect all matches** for every non-empty placeholder: `find` loop over the virtual
   text; replacements containing `'\0'` are skipped for that pair and
   `ErrorCode::InvalidArgument` is recorded.
5. **Select non-overlapping matches:** sort by `(position asc, length desc)` — so at the
   same position the longest placeholder wins — then greedily accept matches whose start
   is ≥ current end.
6. **Apply in reverse order** (right to left) with a single segment cursor moving only
   left (`O(M + S)` instead of scanning segments per match):
   * for each match, locate overlapping segments; the first overlapping **text** segment
     receives the replacement text in place of the matched range (preserving its run
     properties), subsequent text segments have the matched characters erased;
   * overlapping separator segments are marked consumed; if a match consists only of
     separators, the replacement is stored on the first separator;
   * replacement with `\n`/`\t` marks that segment for control-character expansion via
     `set_t_node_text_with_controls` (which can split a `w:t` into multiple `w:t` +
     `w:br`/`w:tab` nodes).
7. **Write back:** modified text segments update `<w:t>` (or expand controls); segments that
   became empty are removed and their run removed too if it has no other content (tombstone
   first). Consumed separators are replaced (if a replacement was attached) and removed; a
   run emptied by this is also removed.

Return value: number of accepted matches (placeholders replaced).

`Paragraph::replace_text(placeholder, replacement)` is a one-pair wrapper around
`replace_all`.

`Document::replace_all(map)` applies `Paragraph::replace_all` to every paragraph found by
iterative traversal in the body, all headers/footers, footnotes, endnotes and comments,
then calls `replace_in_drawing_and_vml` on each root (see §9.2).

---

## 9. Template Engine

### 9.1 Supported syntax

| Construct | Where | Meaning |
| :--- | :--- | :--- |
| `{{key}}`, `$key`, `%key`, `@key` | Any text, including DrawingML `<a:t>` and VML `v:textpath/@string` | Global or row-field substitution |
| `{{#block}} ... {{/block}}` | Table rows (`w:tr`) | Row block: the rows containing the tags (inclusive) are cloned per data record |
| `{{#if expr}}` / `{{else}}` / `{{/if}}` | Paragraph-level (whole paragraph text is the marker) or inline inside a paragraph (`A {{#if x}}...{{/if}} B`, nestable) | Conditional block of sibling paragraphs or an inline text branch |
| `{{#name}} ... {{/name}}` or `{{#each name}} ... {{/each}}` | Paragraph-level, outside tables | Paragraph block loop; nested loops may repeat the same collection name (scoped lookup through `TemplateRecord::children`, `nested_blocks`, `paragraph_blocks`) |
| `{{markdown:key}}`, `{{html:key}}` | Whole paragraph | Markdown/HTML fragment converted to native blocks (`TemplateContext::markdown_fragments` / `html_fragments`) |
| `{{include:key}}` | Whole paragraph | DOCX sub-template inserted in place (`TemplateContext::sub_templates`), rendered with the same context |
| `{{image:key}}` | Paragraph text | Image placeholder, replaced by an inline image from `TemplateContext::images` |
| `{{upper key}}`, `{{lower key}}` | Any text | Case conversion (ASCII and the Cyrillic block U+0400..U+04FF; other code points unchanged) |
| `{{date key "fmt"}}` | Any text | Date formatting. Accepted inputs: `YYYY-MM-DD`, `YYYY/MM/DD`, `DD.MM.YYYY`, optionally followed by a space or `T` and `HH:MM[:SS]`. Format tokens: `yyyy`/`YYYY`, `yy`/`YY`, `MM`/`M` (month), `dd`/`DD`/`d`/`D`, `HH`/`H`, `mm`/`m` (minutes), `ss`/`s`; other characters are copied. An unparseable value is left unchanged |
| `{{money key "CUR"}}` | Any text | Amount formatting: `.` is the decimal separator, spaces/apostrophes/commas are ignored as thousands separators; output is fixed 2 decimals, space-grouped thousands, decimal point, and the currency argument appended after a space (`1 234.50 RUB`). An unparseable or non-finite value is left unchanged |
| `{{default key "fallback"}}` | Any text | Uses `fallback` when the key is missing or its trimmed value is empty |

Formatter expressions tokenize the inner text respecting single/double quotes and `\\`
escapes; the first token must be one of the formatter names above and the second token is
the key. Row fields are looked up first (raw key or `{{key}}`), then
`TemplateContext::replacements` (raw key or `{{key}}`). Unclosed braces, empty braces,
block markers (`#...`, `/...`, `else`) and `{{image:...}}` are not treated as expressions.
Unresolved braced placeholders follow `TemplateContext::missing_key_policy`:
`KeepLiteral` (default — stay verbatim), `Empty` (replaced with an empty string) or
`Strict` (stay literal, and the missing keys are recorded as `ErrorCode::MissingTemplateKey`
after the pass). `{{default ...}}` never counts as missing.

Markers may be split across multiple `<w:r>` runs; detection uses `Paragraph::text()` on
the original template text. Block markers must be the entire paragraph text (trimmed).
Inline conditionals (`A {{#if x}}...{{else}}...{{/if}} B`) are supported and nestable;
their tags and branch ranges are computed over the paragraph's visible text and erased
segments by segment, preserving the run formatting of the kept text (see §19.1).

### 9.2 Single-pass string replacement and anti-second-order-injection

`replace_all_pairs_in_string(str, pairs)` (used for DrawingML/VML, and mirrored by
`Paragraph::replace_all` for paragraph text):

* Finds occurrences of every placeholder in the **original** string and records
  `(pos, length, pair_index)`.
* Sorts by `(pos asc, length desc)` and accepts non-overlapping matches.
* Builds the result in one pass, copying original slices and replacement values.
* Substituted values are never scanned again, so a value containing another placeholder
  (`value = "{{k2}}"`) is not expanded regardless of pair order. Prefix forms (`$key`,
  `%key`, `@key`) are passed as additional pairs in the same list, so e.g. a value for
  `{{email}}` containing `@domain` cannot trigger the `@domain` key.
* Replacement values containing `'\0'` are skipped and `InvalidArgument` is reported.

For DrawingML/VML (`replace_in_drawing_and_vml`): iteratively walks the subtree and replaces
in every `a:t` text node and `v:textpath/@string` attribute. It can skip nodes inside
cloned blocks (`skip_rows` set of node pointers) to prevent second-order injection on
global pass.

### 9.3 Table mail merge (`merge_table_rows` / `render_template`)

The table block merge algorithm (`process_table_mail_merge_in_node`) works on each `w:tbl`:

1. Iterate direct `w:tr` children. For each row, extract its **visible** text
   (`extract_row_text`: concatenates `Paragraph::text()` of every direct paragraph of every
   direct cell, each followed by `\n`) without mutating the DOM.
2. If the row text contains `{{#block}}`:
   * determine the closing row: same row if it also contains `{{/block}}`, otherwise scan
     following sibling rows for the first one containing `{{/block}}`;
   * if none, skip the row;
   * collect the consecutive template rows `[open .. close]` and remember
     `next_after_block`.
3. For each data record in `rows_data`:
   * clone each template row before the opening row (`insert_copy_before`);
   * regenerate IDs in each clone (`regenerate_cloned_row_ids`): `wp:docPr/@id` and
     `pic:cNvPr/@id` get fresh ids (`doc->next_docpr_id()`), `w:sdtPr/w:id/@w:val` gets a
     fresh id, and `w:bookmarkStart/@w:id` gets a fresh bookmark id with consistent remap of
     the matching `w:bookmarkEnd/@w:id` (duplicate ids are treated by Word as corruption);
   * substitute row data and fallback globals in a **single** `Paragraph::replace_all` call
     per paragraph (row keys become `{{key}}` pairs; if a key starts with `$`, `%`, `@` it
     is additionally registered as a prefix-form pair; global keys not shadowed by row keys
     are added as fallbacks); delete the block tags themselves; also substitute in
     DrawingML/VML; ensure each cell ends with `w:p` (CT_Tc requirement) and sort `tcPr`/`trPr`;
   * snapshot original template text of every cloned paragraph before substitution
     (stored in `template_texts`) — used later to recognize block/image markers only in
     template text, never in substituted data.
4. Remove the template rows (tombstone before `remove_child`).
5. CT_Tbl requires at least one row: if the table became empty, append an empty row with as
   many cells as `tblGrid` columns (or 1).
6. Continue from `next_after_block`; after handling the current table, recurse into all
   child nodes (nested tables), without caching removed nested `<w:tbl>` nodes.

`merge_table_rows` clears the table cache before and invalidates caches after, since row
cloning/removal bypasses the cache API.

### 9.4 Full template pass (`render_document`)

`render_document(TemplateContext)` runs four phases over the body, headers/footers,
footnotes, endnotes, and comments:

0. Clear table cache; record `anchor`; prepare `cloned_nodes` set and `template_texts`.
1. **Table blocks** (`context.table_blocks`): for each block name run the table merge
   algorithm with `global_fallbacks = &context.replacements` and `out_cloned_rows =
   &cloned_nodes`. Each cloned row is recorded in `cloned_nodes`. Row fields shadow global
   fields when they share a braced key. Invalidate caches.
2. **Paragraph blocks** (`{{#if}}`/`{{else}}`/`{{/if}}`, `{{#name}}`/`{{#each name}}`):
   only if conditions, paragraph_blocks, or replacements are non-empty. For each root:
   * `process_blocks_on_root`: for `w:footnotes`/`w:endnotes`/`w:comments` process each
     child element as a container; otherwise process the root itself.
   * `process_block_container(container, allow_loops, in_table, depth)`:
     * **Marker cache:** `build_block_marker_cache` scans siblings once from a start node
       until it reaches an already cached node. It parses each `w:p` marker
       (`parse_block_marker`) and matches pairs with explicit stacks: an `if` stack for
       `OpenIf`/`Else`/`CloseIf` and a per-name loop stack plus a source-order list of open
       loops. `{{/each}}` (M-1) closes the most recently opened loop (`{{#each name}}` or
       `{{#name}}`) regardless of its collection name; `{{/name}}` keeps matching the
       per-name stack. Each cached entry records `close_node` and `else_node`. This turns
       nested/unclosed block handling from quadratic rescans into one linear pass; loop
       clones are parsed as a contiguous region until the next original sibling.
     * **Marker parsing** (`parse_block_marker`): uses the paragraph's original template
       text if present in `template_texts` (clones), otherwise current text. Trimmed text
       must start with `{{` and end with `}}`. `else` → Else; `#if`/`#if …` → OpenIf with
       expression; `/<name>` → CloseLoop (or CloseIf for `/if`); `#each <name>` → OpenLoop;
       `#<name>` → OpenLoop only if `paragraph_blocks` contains `name`.
     * **Conditionals:** on OpenIf with a matching close, collect true-branch nodes (between
       open and else/close) and false-branch nodes (between else and close); evaluate the
       expression with `evaluate_template_condition`; remove nodes of the rejected branch,
       the `else` marker, the close marker and the open marker (each tombstoned); keep the
       other branch in place and continue from its first node (or after the block). If the
       condition is false and there is no `else`, all body nodes are removed.
     * **Evaluate condition:** trims; leading `!` or `not ` negates; looks up `conditions`
       map first; otherwise looks up `replacements` by `{{expr}}` or raw `expr` and applies
       truthiness: trimmed value non-empty and not one of `0`, `false`, `no`, `off`, `null`
       (ASCII case-insensitive); empty expr is false.
     * **Paragraph loops:** on OpenLoop with matching close, when allowed (`allow_loops &&
       !in_table`) and `paragraph_blocks` contains the name, take body nodes (between open
       and close); for each record clone every element node before the opening node
       (`insert_copy_before`), record the clone in `cloned_nodes`, regenerate IDs, snapshot
       original template text, substitute row data + global fallbacks in one pass
       (`substitute_cloned_template_node`), then remove the template body nodes and markers.
       Continue from the first clone or after the block.
     * **Recursion:** after the sibling pass, descend into `w:sdt`/`w:sdtContent` (loops
       allowed) and into table cells `w:tbl/w:tr/w:tc` with `allow_loops = false`
       (`in_table = true`) for conditionals; depth capped at `kMaxDomDepth`.
   * Invalidate caches.
3. **Image placeholders** (`context.images`): for each paragraph in each root:
   * detect `{{image:key}}` in the paragraph's original template text if available
     (clones), else in current text;
   * load bytes from `TemplateImage::data`, or read the file at `path` if data is empty;
     detect extension from PNG/JPEG signature if empty;
   * if the whole trimmed paragraph is the token: remove all children except `w:pPr`
     (tombstone each; invalidate table cache if a removed subtree contained a table) and
     call `doc->add_image_from_memory(para, ...)`;
   * otherwise insert the image via `add_image_from_memory` and erase the token with
     `replace_all(token, "")`.
   * If data is missing or unreadable, the placeholder is left unchanged.
4. **Global replacement:** build base pairs from `context.replacements`, then for every root:
   replace in all paragraphs not inside `cloned_nodes` (`is_inside_cloned_row` checks the
   ancestor chain for pointer membership) and in DrawingML/VML skipping cloned subtrees.
   This prevents global replacements from re-expanding row data (second-order template
   injection). For every paragraph (and every `a:t` / `v:textpath/@string` value) the
   expression pass `collect_expression_pairs` scans the text for braced placeholders,
   resolves formatter expressions (`upper`, `lower`, `date`, `money`, `default`) and plain
   keys (including extra spaces inside braces, e.g. `{{ key }}`), applies the missing-key
   policy, and runs the static and generated pairs in one `Paragraph::replace_all` /
   `replace_all_pairs_in_string` call (values are never rescanned). Row substitution
   (`replace_in_table_rows`, `substitute_cloned_template_node`) uses the same expression
   pass per paragraph/`a:t` with the row scope (row fields shadow globals).
   `MissingKeyPolicy::Strict` with unresolved keys records `ErrorCode::MissingTemplateKey`
   and lists the unique unresolved keys in the last-error message.

`render_document(context)` returns `report.operations`. `render_document_report(context)`
returns `TemplateRenderReport`:
`operations` (same value as `render_document()`), `replacements` (substitutions
performed), `missing_keys` (occurrences of unresolved braced placeholders) and
`missing_key_names` (unique unresolved keys in order of first appearance); `ok()` is
`missing_keys == 0`.

**Limitations:** block markers are paragraph-level; paragraph loops do not run inside
tables; cloned data cannot create new markers/placeholders/images because marker detection
uses snapshots of the original template text; nested loops may reuse the same collection
name — the inner loop resolves the nearest scope collection (`TemplateRecord::children`),
then top-level `nested_blocks`, then flat `paragraph_blocks` (see §19.2); a placeholder
whose key is missing stays literal `{{key}}` in the output under the default
`KeepLiteral` policy (or is replaced with an empty string under `Empty`). Fragment and
sub-template placeholders must occupy the whole paragraph and are expanded after the
global replacement pass (§19.3).

---

## 10. Styles, Headings, Lists and Units

### 10.1 Heading level resolution

`Paragraph::heading_level()`:

1. If `w:pPr/w:outlineLvl` is present on the paragraph: value 0..8 → level = value + 1;
   value 9 ("body text") → 0. Any other value falls through.
2. Otherwise read `w:pPr/w:pStyle/@w:val` (no `w:pStyle` → 0) and call
   `detail::resolve_style_heading_level(doc, style_id)`:
   * `"HeadingN"` (N 1..9) → N immediately;
   * otherwise, if a styles document exists, check the per-document cache;
   * walk the style and its `w:basedOn` chain (up to 10 hops): a style whose `w:name/@w:val`
     matches `heading N` (case-insensitive) gives N; else a `w:pPr/w:outlineLvl` with
     value 0..8 gives value + 1 (value 9 = body text → 0); else follow `w:basedOn`;
   * store the result in the cache.

This is what makes TOCs of real Word documents work: Word stores built-in headings under
localized/integer style ids (`"1"`) with the English name `heading N` and `outlineLvl`.

`Paragraph::set_heading_level(level)`:

* `level <= 0` removes `w:pStyle` and `w:outlineLvl` from `w:pPr`.
* `level 1..9` (clamped) calls `ensure_heading_style_id(doc, level)` (L-9):
  * for `level > 6`, `ensure_styles_initialized()` materializes the default stylesheet
    first (it contains Heading1..6), so a missing `Heading7..9` style is created instead of
    writing a dangling `pStyle` reference;
  * if `styles.xml` is absent and `level <= 6` → returns canonical `HeadingN` (the default
    stylesheet written on save contains Heading1..6);
  * if `HeadingN` exists → use it;
  * otherwise search paragraph styles whose resolved heading level equals `level` (e.g.
    integer style id `"1"` in Word documents) and reuse that id;
  * otherwise create a new `w:style` (`w:type="paragraph"`, `w:styleId="HeadingN"`,
    `w:name="heading N"`, `w:basedOn="Normal"` if Normal exists, `w:qFormat`,
    `w:pPr/w:outlineLvl = level-1`), sort `pPr`, invalidate the heading cache;
  * write `w:pStyle w:val="{id}"` **and** `w:pPr/w:outlineLvl w:val="{level-1}"`, then
    sort `pPr`.

### 10.2 Custom styles and default font

* `add_style(StyleDefinition)` finds or creates the `<w:style>` with `w:styleId`, marks
  `w:customStyle="1"`, removes all old children, and rebuilds them in CT_Style order:
  `w:name` (fallback to `style_id`), optional `w:basedOn` (for character styles
  `based_on == "Normal"` is not written because a character style can only inherit from a
  character style), `w:qFormat`, `w:pPr` for paragraph styles (`w:jc`, `w:spacing` with
  before/after in twips clamped to non-negative values — `ST_TwipsMeasure` is unsigned, so
  negative and NaN inputs become 0 — and `w:line = multiplier × 240` clamped to
  24..31680 with `w:lineRule="auto"`, sorted), and `w:rPr` produced by applying `text_style` to a
  temporary run and copying the result (an empty `TextStyle` produces no `w:rPr`). The
  heading cache is invalidated.
* `set_default_font(family, size_pt, color_hex)` updates or creates
  `w:docDefaults/w:rPrDefault/w:rPr`: `w:rFonts` (ascii/hAnsi/eastAsia/cs), `w:sz`/`w:szCs`
  in half-points, optional `w:color`. `default_font()` reads them back.
* `has_style(id)` scans `w:style/@w:styleId`.
* `set_language(tag)` sets the document default language: validates the BCP 47 tag
  (`is_valid_language_tag`: ASCII letters, digits, hyphen; 1..64 chars; starts with a
  letter; no leading/trailing/doubled hyphen; invalid → `InvalidArgument`, document
  unchanged), ensures `word/styles.xml`, writes
  `w:docDefaults/w:rPrDefault/w:rPr/w:lang` with `w:val`, `w:eastAsia` and `w:bidi`
  (sorted by `sort_rPr`), and mirrors the tag in `word/settings.xml`
  `w:themeFontLang` (creating a minimal settings document if the package had none,
  sorted by `sort_settings`). An empty tag removes `w:lang` and `w:themeFontLang` and
  does not materialize missing parts. `language()` reads `w:lang/@w:val` from the styles
  document, falling back to `w:themeFontLang/@w:val` in settings.

### 10.3 Numbering and lists

**Lazy numbering document.** If the opened file has no `word/numbering.xml`,
`ensure_numbering_doc_initialized()` creates a default one with two abstract definitions
(abstractNum 0 = bullet, abstractNum 1 = decimal with hierarchical `lvlText` `%1.`,
`%1.%2.`, …, `%1.%2…%9.`), each with 9 levels, `hybridMultilevel`, indentation
`left = 720*(lvl+1)`, `hanging = 360`; and two `<w:num>` entries: numId 1 → abstract 0,
numId 2 → abstract 1. In the absence of a numbering doc, `ensure_builtin_list_numid`
returns 1 (bullet) or 2 (numbered) directly.

**Cache.** `build_numbering_cache()` maps every `w:abstractNum` id to its node, then for each
`w:num` determines `numbered` (level-0 `w:numFmt` != `bullet`) and `multilevel` (`lvlText`
of levels 0..2 equals `%1.`, `%1.%2.`, `%1.%2.%3.`) and stores the first id of each kind.

**Definition lookup/creation** (`ensure_list_definition_ex(numbered, multilevel)`):

1. Use the cache to return an existing numId of the required kind, if any.
2. Otherwise compute the smallest free positive `abstractNumId` and `numId` (`next_free_positive_id`).
3. Insert the new `w:abstractNum` **before the first `w:num` or `w:numIdMacAtCleanup`**
   (CT_Numbering sequence requires `numPicBullet*`, `abstractNum*`, `num*`,
   `numIdMacAtCleanup?`), with `multiLevelType=hybridMultilevel` and 9 levels via
   `append_list_levels` (bullet → `•`; numbered → hierarchical decimal text).
4. Insert `<w:num>` before `w:numIdMacAtCleanup` if present, else append. Invalidate cache,
   return new numId.

`Paragraph::set_list(type, level)` calls `ensure_list_definition` and writes
`w:pPr/w:numPr` with `w:ilvl` (clamped 0..8) and `w:numId` (0 clears `numPr`).
`Paragraph::list_type()` inspects the paragraph's `numId` via the document numbering cache
(and `list_numid_is_numbered`: without numbering.xml applies the ooxpress convention
numId 1 = bullet, 2 = numbered).
`set_multilevel_list(level)` requests `ensure_multilevel_list_definition()`.

`Document::restart_list_numbering(Paragraph target)`:

* requires the paragraph to belong to this document and be a list item;
* creates a new `<w:num>` with the same `w:abstractNumId` and adds
  `<w:lvlOverride w:ilvl="..."><w:startOverride w:val="1"/></w:lvlOverride>` for the
  paragraph's level (`ilvl` clamped to 0..8), placed before `w:numIdMacAtCleanup` if
  present;
* assigns the new numId to the target paragraph and then walks following siblings: while
  a sibling is a `w:p` whose `w:numPr/w:numId` equals the old numId, it is switched to the
  new numId; the walk stops at any non-paragraph or a paragraph with another numId.

### 10.4 XSD ordering

All property-bag writers call the appropriate `sort_*` helper after modifications. The
rank tables (`kRPrRanks`, `kPPrRanks`, `kTcPrRanks`, `kTrPrRanks`, `kTblPrRanks`,
`kSectPrRanks`, `kSettingsRanksTable`, `kAppPropsRanks`) encode the exact child sequence of
the corresponding ECMA-376 complex type. `sort_children_by_rank` is stable and skips work
when already sorted; unknown tags get a rank of 999 (kept at the end relative to known
tags).

### 10.5 Units and clamping

All conversions go through `safe_scale_round(value, factor, min, max)`, which guards against
NaN, infinities, overflow, and clamps the result:

* twips = pt × 20 (`pt_to_twip` / `twip_to_pt`)
* EMU = px × 9525 or pt × 12700 (`px_to_emu`, `pt_to_emu`), capped at 27 273 042 316 900
* half-points = pt × 2 (font size), eighth-points = pt × 8 (borders)
* fiftieths of a percent = percent × 50

Page geometry: `w:pgSz` and `w:pgMar` values are clamped to `[1, 100000]` pt for sizes and
`[0, 100000]` pt for margins, header/footer, gutter (`clamp_page_measure_pt`: NaN maps to
the lower bound). Word treats negative/out-of-range values as a corrupted file; note that
`ST_TwipsMeasure` — the type of the `w:pgSz`/`w:pgMar` attributes — is an unsigned union
(`ST_UnsignedDecimalNumber | ST_UniversalMeasure`), so negative values are rejected by strict
XSD validators as well. Presets: A4 595.3×841.9 pt, A3 841.9×1190.5, A5 419.5×595.3,
Letter 612×792, Legal 612×1008, Executive 522×756; margins Normal 72 pt, Narrow 36 pt,
Moderate 72/54, Wide 72/144. Landscape swaps width and height and writes
`w:orient="landscape"`.

---

## 11. Tables: Grid Model, Rows, Merges

### 11.1 Logical grid model

* `w:tblGrid/w:gridCol/@w:w` lists physical column widths in twips.
* Each `<w:tc>` may have `w:tcPr/w:gridSpan/@w:val` (clamped to 1..1024 by
  `grid_span_of`); a cell covers `gridSpan` consecutive logical columns.
* `row_cols(tr)` = sum of cell `gridSpan` values in the row.
* `column_count()` = max of `tblGrid` column count and the maximum logical row width.
* `Table::cell(r, c)` resolves the cell whose logical column range `[start, start+span)`
  contains `c`. Out-of-range row → `row_out_of_range` error; out-of-range column →
  `InvalidTableCoordinates` ("column index out of row range (or corrupted w:tblGrid)").

`Table::cell` uses the cache when available (see §7.2) and otherwise linear traversal
(`find_logical_cell_info(tr, col)`).

### 11.2 Creating tables

`validate_table_dimensions(rows, cols, anchor, limits)`:

* `1 <= cols <= 63` (hard Word limit), `1 <= rows <= 100000`,
  `rows * cols <= 1 000 000` (checked without overflow: `rows > 0 && cols > max / rows`),
* minimal XML skeleton (`rows` × `<w:tr><w:tc><w:tcPr><w:tcW/><w:p/></w:tcPr></w:tc></w:tr>`
  size estimation) must fit within `limits->max_single_part_bytes` (default when no limits);
* on failure records `InvalidArgument` and returns false (no nodes created).

`init_table_structure` builds `<w:tbl>` with `w:tblPr` (`w:tblW w:type="auto" w:w="0"`,
single 0.5 pt light-gray `D3D3D3` borders on all six sides, sorted), `<w:tblGrid>` with
`cols` `w:gridCol`s of equal width (`450 pt / cols`, minimum 180 twips), and `rows` rows,
each with `cols` cells containing `<w:tcW>` of the same width (`dxa`) and a `<w:p/>`.

`add_table` on `Document` inserts before the trailing `sectPr`; on `TableCell`,
`TextBox`, `HeaderFooter` inserts and (for cell/textbox/hf) appends a trailing `<w:p>`
after the table as Word requires.

### 11.3 Row insertion (`Table::insert_row(index)`)

* `index >= row_count()` (including `SIZE_MAX`) appends at the end.
* Uses the cache row list when available; otherwise locates the row via DOM; remembers a
  wrapper-without-anchor mutation globally.
* Ensures a `w:tblGrid` exists; if absent, derives column count from `column_count()` and
  creates `gridCol`s with 1440 twips each.
* For each logical column (stepping by `span`):
  * checks the row **below** the new row (old row at `index`), if any:
    `find_logical_cell_info(below, c)`; if that cell has `w:vMerge` Continue, the new cell
    also gets `w:vMerge` (Continue) and, if the below cell starts at `c` with `span > 1`,
    the new cell inherits the same `gridSpan`. This keeps an active vertical or rectangular
    merge geometrically intact.
  * cell width `w:tcW` = sum of the covered grid columns' twips (`dxa`), `gridSpan` if
    `span > 1`, `w:vMerge` (Continue) if inherited, `sort_tcPr`, and an empty `<w:p/>`.
* At `index == 0` there is no bridge above, so no vMerge is inherited.

### 11.4 Row removal (`Table::remove_row(index)`)

* Out-of-range (including `SIZE_MAX`) returns false + `InvalidTableCoordinates`.
* Finds `victim`, `above_tr`, `below_tr` (from cache or DOM).
* If a `below_tr` exists, calls `repair_vmerge_below(above_tr, below_tr)`:
  * if there is no `above_tr` (first row removed): every continuation cell in the new
    first row becomes `Restart`;
  * otherwise two cursors over the cell lists of `above_tr` and `below_tr` (by logical
    columns): for each continuation cell in `below_tr` (has `w:vMerge`, not `Restart`),
    it remains a valid bridge only if the above cell covering its start column also has
    `w:vMerge`; otherwise it is switched to `Restart`. This is O(cols) instead of
    per-column relookup.
* Tombstones `victim`, removes it, erases from cache.
* CT_Tbl requires at least one row: if the table has none, inserts an empty row via
  `insert_row(0)`.

### 11.5 Adding a cell (`TableRow::add_cell`)

Appends a cell, extends `w:tblGrid` if needed, and pads all other rows with empty cells up
to the new logical row width (taking `gridSpan` into account), so every row has the same
logical width. Announces cell change (`note_table_cells_changed`).

### 11.6 Merging

* `merge_cells_horizontal(row, start_col, span)`:
  * `span <= 1` or overflow (`span > SIZE_MAX - start_col`) → false;
  * scans cells of the row, finds the cell containing `start_col` (target) and all
    subsequent cells starting before `start_col + span` (absorbed); verifies coverage reaches
    `start_col + span`;
  * if absorbed cells were part of a vertical merge and the target cell is not, then in the
    next row every `Continue` cell in each absorbed column range is switched to `Restart`
    (avoids an orphaned vMerge continuation);
  * sets target `gridSpan = initial_offset + covered width`, sums `Exact` widths of absorbed
    cells into target `tcW`, tombstones and removes absorbed cells, calls
    `note_table_cells_changed`;
  * invalid range → `InvalidTableCoordinates`.
* `merge_cells_vertical(col, start_row, count)`:
  * `count <= 1` → false; pre-checks `count <= row_count()` **before** `reserve(count)` so
    huge counts return false instead of throwing;
  * for each row in range, resolves the cell covering `col`; requires its `start_col == col`
    and the same `gridSpan` in every row (otherwise `InvalidTableCoordinates`, no changes);
  * sets `Restart` on the first cell and `Continue` on the rest.
* `merge_range(top, left, bottom, right)`:
  * validates ordering and row bounds;
  * **transactional pre-check** over every row in `[top, bottom]`: `right < row_cols`,
    both boundary cells exist, the left cell starts exactly at `left`, and the right cell
    ends exactly at `right` (aligned to the grid); otherwise returns false without changes;
  * collects row nodes once, applies horizontal merge per row directly
    (`merge_cells_horizontal_in_row`, avoiding rescanning the table for each row), then
    vertical merge if needed.

### 11.7 Widths and formatting helpers

* `set_column_widths(widths_pt)`: converts to twips (min 1 pt), keeps existing trailing
  grid columns when the vector is shorter than the logical column count (or 1440 twips),
  rewrites `tblGrid`, sets `tblW` (`dxa`, total), and updates each cell's `tcW` as the sum
  of the grid widths it spans.
* `column_widths()` reads `gridCol/@w:w` → pt (0.0 if missing? reads as twips / 20).
* `set_width`, `alignment` (`w:jc`), `indent` (`w:tblInd`), margins (`w:tblCellMar`),
  borders (`w:tblBorders`) all write into `w:tblPr` and sort it.
* `set_header_row(n)` marks the first `n` rows (clamped to `row_count()`) with
  `w:trPr/w:tblHeader` via `set_toggle_child` (clears explicit `w:val="0"` from Word
  files) and writes `w:tblPr/w:tblLook/@w:firstRow = n > 0 ? "1" : "0"`;
  `header_row_count()` counts the leading rows carrying `w:tblHeader`.
* `set_alt_text(caption, description)` writes `w:tblPr/w:tblCaption/@w:val` and
  `w:tblPr/w:tblDescription/@w:val` (trimmed non-empty values; empty removes the
  element, `set_attr_utf8` sanitizes); `caption()` / `description()` read them back.
  `tblLook` (rank 150) precedes `tblCaption` (160) and `tblDescription` (170) in
  `sort_tblPr`.

---

## 12. Sections, Headers/Footers, Watermarks, Notes, Comments, Revisions

### 12.1 Sections

A section is a `<w:sectPr>`: either inside `w:p/w:pPr/w:sectPr` (it closes the section that
ends with this paragraph) or the trailing direct child of `w:body` (closes the last
section). `Document::sections()` enumerates paragraph-level sectPr in body order, then the
trailing one. `Section` wraps the `sectPr` node and offers page size/orientation/margins,
columns (`w:cols`: count, space, sep, equalWidth), page borders (`w:pgBorders`), and
header/footer references.

`add_section_break(type)`:

1. Ensures the trailing body `sectPr`.
2. Appends a paragraph and copies the current body `sectPr` into its `pPr` as the new
   (closed) section's properties; sorts that `sectPr` and `pPr`.
3. Removes `w:headerReference`/`w:footerReference` from the body `sectPr`: per ECMA-376 the
   new section would otherwise inherit them ("Link to Previous"); the new section gets its
   own parts on first `header()`/`footer()` call.
4. Sets `w:type` on the body `sectPr` (`nextPage`, `continuous`, `evenPage`, `oddPage`).
5. Orientation/preset overloads call `set_page_orientation` / `set_page_size` on the last
   section afterwards.

### 12.2 Header/footer parts

`get_or_create_header_for_sect(sect, type)` (and footer twin):

1. Maps `HeaderFooterType` to `w:type` (`default`/`first`/`even`) and looks for an existing
   `w:headerReference` with that `w:type`.
2. If a reference of that type exists and its `r:id` matches a live `HeaderFooterEntry`
   with an `xml_doc` → returns the header/footer root element of that part (adding
   `w:hdr`/`w:ftr` and namespaces if the part was empty).
3. If a reference of that type exists but is dangling (no matching entry/part): that
   reference is reused — its `r:id` is rewritten to the newly created entry instead of
   appending a duplicate `w:headerReference` of the same type.
4. Otherwise creates a new `HeaderFooterEntry`: `uid = next_docpr_id()`,
   `rel_id = "rIdHdr{uid}"` / `"rIdFtr{uid}"`, `filename = "header{uid}.xml"` /
   `"footer{uid}.xml"`, `archive_path = "word/..."`; creates a new XML document with
   declaration and root (`w:hdr`/`w:ftr` with all standard namespaces); erases the part
   (and its `.rels`) from `m_removed_archive_files`; appends the reference to `sectPr`
   (or updates the dangling reference), sorts `sectPr`; pushes the entry into
   `m_header_footers`.
5. The relationship itself is written into the owner part's `.rels` (derived by
   `register_relationship_for_node` / `detect_owner_part`) during save — for a header
   created through a `Section` that is the main document rels (`Target="header{uid}.xml"`)
   or a header/footer subdirectory rels as appropriate.

`remove_header/footer` removes the reference from `sectPr`, and the entry is purged from
`m_header_footers` on next save via `purge_unused_resources` (which also marks the part
removed and tombstones its DOM). `has_header/has_footer` check only reference presence.

`different_first_page` reads `<w:titlePg/>` accounting for explicit off values
(`w:val="0|false|off"`); `set_different_first_page(true)` removes such an attribute or
creates the element. `different_odd_even_pages` is stored in `Impl::m_different_odd_even`
and written as `<w:evenAndOddHeaders/>` in `settings.xml`.

### 12.3 Watermarks

`set_watermark(options)`:

1. `clear_watermark()` on **all** sections: finds VML shapes in header/footer parts whose
   `v:shape/@id` starts with the watermark id (or `v:shapetype` + `v:shape` marked as
   watermark) and removes them (tombstoning removed subtrees; invalidating table cache if
   needed).
2. For each section, in Default and (if present) FirstPage/EvenPages headers/footers,
   inserts a VML `w:pict`/`v:shape` (with `v:textpath` text, rotation for diagonal layout,
   opacity via `o:opacity`, fill color, size in pt) into the part.
`has_watermark()` scans all header/footer parts for a watermark shape.

### 12.4 Footnotes, endnotes, comments

* Lazy initialization (`ensure_footnotes_initialized`, etc.): creates the part with the
  standard root namespaces and, for footnotes/endnotes, the two service notes:
  `<w:footnote w:type="separator" w:id="-1">` with `<w:separator/>` and
  `<w:footnote w:type="continuationSeparator" w:id="0">` with `<w:continuationSeparator/>`
  (same for endnotes).
* `Document::add_footnote(target_paragraph, text, style)` / `add_endnote` / `add_comment`:
  * validate that the paragraph is valid and belongs to this document (otherwise -1 /
    `InvalidArgument`);
  * allocate id: `next_footnote_id()/next_endnote_id()/next_comment_id()`, ensuring no
    collision with existing ids;
  * append a reference run to the target paragraph (the reference is inserted into the
    paragraph's DOM, which may be in a table cell, text box, header/footer):
    * footnote/endnote: a run with `w:rPr/w:vertAlign="superscript"` and
      `<w:footnoteReference w:id="N"/>` or `<w:endnoteReference w:id="N"/>`;
    * comment: `w:commentRangeStart w:id="N"` right after `w:pPr` (or prepended),
      `w:commentRangeEnd w:id="N"` appended to the paragraph, and a run containing
      `<w:commentReference w:id="N"/>`;
  * append the entry to the notes/comments part:
    * footnote/endnote: `<w:footnote w:id="N">` / `<w:endnote w:id="N">` with a paragraph
      containing a superscript run with `<w:footnoteRef/>` / `<w:endnoteRef/>` and a run
      with `" " + text` and the requested style;
    * comment: `<w:comment w:id="N" w:author="..." w:initials="..." w:date="...">`
      (UTF-8-sanitized attributes; date defaults to current UTC ISO-8601) with a paragraph
      containing a run with `text`;
  * the relationship to the notes/comments part is added to `document.xml.rels` on save
    automatically when `m_has_footnotes_doc` / `m_has_endnotes_doc` / `m_has_comments_doc`
    is true.
* `footnotes()/endnotes()/comments()` iterate the corresponding part, skipping service note
  entries (`is_service_note_entry`) and empty ids, and concatenate all paragraph text.
* `accept_all_revisions_and_strip_comments()`:
  1. Invalidate DOM caches (sanitization can remove/replace rows/tables).
  2. Recursively `sanitize_revisions_and_comments_in_node` over body, every header/footer
     root, footnotes, endnotes:
     * remove and tombstone `w:del`, `w:moveFrom`, `w:moveFromRangeStart/End`,
       `w:moveToRangeStart/End`, `w:commentRangeStart/End`, `w:commentReference`,
       `w:proofErr`, and any element whose local name ends with `Change` (e.g.
       `w:rPrChange`, `w:pPrChange`);
     * for `w:ins` and `w:moveTo`: recurse into children, **move** surviving children out
       before the wrapper (`insert_move_before`) so their wrappers stay valid, then
       tombstone and remove the empty wrapper;
     * recursively clean; remove empty runs (runs with no child except `w:rPr`), tombstoned
       first.
  3. Tombstone the whole comments root, reset `m_comments_doc`, clear its rels, mark
     `word/comments.xml` and `word/_rels/comments.xml.rels` as removed, delete `/comments`
     relationships from `document.xml.rels`, remove `/word/comments.xml` Override from
     content types.
  4. Invalidate sectPr cache for body (unwrapping `w:ins`/`w:moveTo` changes direct children).

---

## 13. Rich Objects: Images, Charts, Shapes, Text Boxes, Equations

### 13.1 Image insertion (`add_image`, `add_image_from_memory`)

1. Read the file (binary, `ate` seek for size, reject empty/errors with `MediaReadFailed`)
   or accept memory data (`InvalidArgument` for null/empty).
2. Verify `target_paragraph` belongs to this document (`InvalidArgument` otherwise — avoids
   mutating foreign DOMs and registering relationships in the wrong package).
3. Resolve dimensions (`resolve_image_dimensions`):
   * non-finite/non-positive inputs normalized to 0;
   * if both > 0 use them;
   * otherwise `detect_image_dimensions` parses PNG (signature + `IHDR` big-endian
     width/height) or JPEG (segment scan for SOF0..SOF15 excluding DHT/JPG/DAC; reads
     height/width after 3 length bytes; stops at EOI/SOS);
   * both 0 → native size; one 0 → proportional scaling by the detected aspect ratio;
   * undetectable and missing size → `InvalidArgument`.
4. Extension: given one, or detected from magic bytes (PNG/JPEG/BMP/GIF/…); sanitized
   (lowercase alphanumeric); MIME type from `mime_type_for_extension`.
5. Allocate `uid = next_docpr_id()`; media record: `rel_id = "rIdImg{uid}"`,
   `filename = "image{uid}.{ext}"`, `target_in_word = "media/..."`,
   `archive_path = "word/media/..."`, `is_lazy_in_source = false`, bytes stored.
6. Register the relationship in the owning part (`register_relationship_for_node` determines
   whether the paragraph belongs to the main document, a header/footer, a note, or a
   comment; target is computed relative to that part's directory, e.g. `../media/...` for
   headers in subdirectories).
7. Append a run with DrawingML:
   * `wp:inline` (default) with `wp:extent` in EMU (`px_to_emu`), `wp:docPr/@id = uid`,
     `a:graphic/pic:pic` with `a:blip/@r:embed = rel_id`, `a:xfrm` extent;
   * or `wp:anchor` when `options.floating`: distances in EMU (pt × 12700), `relativeHeight`,
     `behindDoc` (1 for `BehindText`), `layoutInCell`, `allowOverlap`, `wp:positionH/V`
     with anchor base (`page`/`column`/`margin` or `page`/`paragraph`/`margin`) and
     `wp:posOffset` in EMU (signed, clamped), wrap element (`wrapSquare`, `wrapTight`,
     `wrapThrough` with a full polygon, `wrapTopAndBottom`, `wrapNone`).
   * `wrap == Inline` on a floating image is coerced to `Square`.
   * Alt text: `wp:docPr/@descr` and `@title` plus `pic:cNvPr/@descr` receive
     `ImageOptions::alt_text` (sanitized with `set_attr_utf8`). With
     `ImageOptions::decorative = true`, `wp:docPr/@descr` is written empty and
     `wp:docPr/a:extLst` carries the Microsoft extension
     `<adec:decorative val="1"/>` (`uri="{C183D7F6-B498-43B3-948B-1728B52AA6E4}"`) instead
     of alt text. `ImageInfo::alt_text` / `decorative` read these back.
8. `add_image(path, options, align)` creates a paragraph, sets alignment, inserts the
   image, and removes the paragraph again if insertion fails (no empty paragraph left).

`extract_image_data(key)` accepts an `archive_path`, `target_in_word`, or `rel_id`.
`rel_id` is unique only within a part: matching prefers main-document relationships, then
falls back to the first other match. For in-memory media data is returned directly;
otherwise finds the archive path (via record or `m_known_rels`, resolving safely relative
to `word/` unless the target starts with `word/`) and extracts it from the source archive
with the same safe streaming reader; not found → empty vector.

### 13.2 Charts

`add_chart(target_paragraph, chart)`:

* validates the paragraph/document ownership and that width/height are positive finite
  numbers (`InvalidArgument`, leaving the paragraph-returning overload to remove the
  created paragraph);
* `uid = next_docpr_id()`; relationship `rIdChart{uid}`; part `word/charts/chart{uid}.xml`;
* builds a minimal spreadsheet `word/embeddings/Microsoft_Excel_Worksheet{uid}.xlsx` in
  memory (`build_embedded_xlsx`): `[Content_Types].xml`, `_rels/.rels`, `xl/workbook.xml`,
  `xl/_rels/workbook.xml.rels`, `xl/worksheets/sheet1.xml` with row 1 = `Category` +
  series names, column A = categories, columns B.. = numeric series values (non-finite
  values replaced by 0); written using the in-memory `ZipWriterGuard`;
* emits `c:chartSpace/c:chart` XML: optional title (`c:title` with `a:r/a:t` plus
  `c:autoTitleDeleted`), plot area (`c:barChart` with `barDir=col`, `grouping=clustered`;
  `c:lineChart`; or `c:pieChart` with `c:varyColors=1` before series and `c:firstSliceAng`
  after all series — strict CT_PieChart order), one `c:ser` per series with `c:idx`/`c:order`,
  `c:tx` (string ref with cache when embedded, literal otherwise), `c:cat` (`strRef` with
  `c:strCache`, or `strLit`), `c:val` (`numRef` + `numCache`, or `numLit`), axis ids and
  `c:catAx`/`c:valAx` for bar/line, `c:legend`, `c:plotVisOnly`, `c:dispBlanksAs`, and
  `c:externalData r:id` pointing to the workbook when embedded;
* sanitizes XML to valid UTF-8, parses once via `parse_chart_xml` into `parsed`
  (iterative traversal: title text from `c:title`'s `a:t`/`c:v`, type from presence of
  `c:lineChart`/`c:pieChart`, categories from first `c:ser/c:cat` `c:v` values, series
  names/values from `c:tx`/`c:val`);
* clears removed-file markers for its part/workbook/rels;
* registers the relationship in the owning part (may be a header, note, or comment), then
  appends a run with `wp:inline` + `a:graphicData` uri chart + `c:chart r:id`; a non-empty
  `ChartData::alt_text` is written to the frame `wp:docPr/@descr` and `@title`
  (`ChartInfo::alt_text` reads `@descr` back).

`charts()` scans paragraphs of body, each unique header/footer part, footnotes, endnotes,
comments; for each `Paragraph::charts()` entry it enriches with cached parsed metadata by
`(owner_part, rel_id)`, then main-part rel_id, then global lookup. `extract_chart_data`
returns a copy of `parsed` with dimensions.

### 13.3 Shapes, text boxes, equations, symbols

* `Paragraph::add_shape` / `Document::add_shape`: VML (`w:pict`) shape (`v:rect`,
  `v:roundrect`, `v:oval`, `v:line`) with fill/stroke attributes, size in points, optional
  `v:textbox` with text; a non-empty `ShapeInfo::alt_text` is written to the VML `alt` and
  `o:title` attributes. Reads `ShapeInfo` (including `alt_text` from `alt` / `o:title`)
  back from both VML and `wps:wsp` (Word 2010) markup.
* `Paragraph::add_text_box` / `Document::add_text_box`: VML shape with
  `w:txbxContent`; `TextBox` wraps the shape and content handles and allows paragraphs,
  tables, etc. inside. `text_boxes()` collects nested text boxes safely with depth limit.
* `Equation`: Office Math ML `<m:oMath>` builder. Plain functions append text/fraction
  (`m:f` with `m:num`/`m:den`), radical (`m:rad` with optional `m:deg`), scripts
  (`m:sSup`, `m:sSub`, `m:sSubSup`), delimiter (`m:d`), n-ary (`m:nary` with
  `m:naryPr/m:chr`, sub/sup, `m:e`), matrices (`m:m` with rows `m:mr` and cells `m:e`;
  dimensions validated like tables: 0 dimension, > 1 000 000 cells, or skeleton exceeding
  `max_single_part_bytes` → ignored with `InvalidArgument`). Zero-argument overloads
  create empty structures and return slot handles (`EquationFraction`, `EquationRadical`,
  …) whose fields are `Equation` containers for arbitrary nesting. `to_text()` collects
  `m:t` text; `raw_xml()` serializes the node subtree.
* `add_symbol(Symbol, style)` inserts a UTF-8 symbol run from a built-in table
  (`symbol_to_utf8`); the font/hex overload writes `<w:sym w:font="..." w:char="..."/>`.

### 13.4 Accessibility audit (`Document::check_accessibility`)

`check_accessibility()` is read-only (const, never mutates the DOM) and returns an
`AccessibilityReport` with a list of `AccessibilityIssue { kind, location, detail }`:

* `MissingTitle` — `properties().title` is empty or still the factory placeholder
  `"ooxpress Document"` (location `"docProps"`);
* `MissingLanguage` — `Document::language()` is empty (location `"docProps"`);
* `HeadingLevelSkipped` — among direct `w:p` children of `w:body`, a heading
  (`Paragraph::heading_level()` > 0) increases by more than one level, including a first
  heading whose level is not 1;
* `EmptyHeading` — a heading paragraph whose trimmed text is empty (it would produce an
  empty TOC entry);
* `MissingAltText` — a DrawingML frame with `pic:pic` (image) or `c:chart` (chart) whose
  `wp:docPr/@descr` (for images also `pic:cNvPr/@descr`) is empty and that does not carry
  the `adec:decorative` extension, or a VML shape (`v:shape`/`v:rect`/`v:roundrect`/
  `v:oval`/`v:line`) without `alt`/`o:title`. Watermark shapes
  (`PowerPlusWatermark*` / `#_x0000_t136`) and text boxes (`#_x0000_t202` /
  `TextBox_*`, whose content is regular text) are skipped;
* `TableWithoutHeaderRow` — a `w:tbl` whose first `w:tr` has no enabled `w:tblHeader`
  and whose `w:tblLook` has neither `w:firstRow` on (`1`/`true`/`on`) nor the legacy
  `w:val` bitmask bit `0x0020`.

The audit covers `w:body` (headings, alt text, tables), each unique header/footer part
(location `"header"` / `"footer"`), and footnotes, endnotes, and comments (locations
`"footnote"`, `"endnote"`, `"comment"`). `report.ok()` is `issues.empty()`;
`report.count(kind)` counts issues of one kind.

---

## 14. Table of Contents and Cover Pages

### 14.1 Creating the field

`add_table_of_contents(title, max_level, title_style)`:

1. Clamps `max_level` to 1..9; sets `m_update_fields_on_open = true` (Word only refreshes
   fields when `<w:updateFields w:val="true"/>` is in settings).
2. Inserts a `w:sdt` before the trailing body `sectPr` with `w:sdtPr/w:docPartObj`:
   `w:docPartGallery w:val="Table of Contents"`, `w:docPartUnique`.
3. Inside `w:sdtContent`: optionally a title paragraph (spacing, keep-with-next, run with
   `title_style`); then a paragraph with a complex field: `w:fldChar begin`, `w:instrText`
   ` TOC \o "1-N" \h \z \u `, `fldChar separate`, a placeholder run ("The table of contents
   will be generated automatically when the document is opened.", italic gray), `fldChar
   end`.

### 14.2 Refresh algorithm (`refresh_tables_of_contents`)

Called automatically at the start of every save and by `refresh_table_of_contents()`.

1. Find all direct body `w:sdt` children whose
   `sdtPr/docPartObj/docPartGallery/@w:val == "Table of Contents"`. If none, return.
2. **Collect headings** in one forward pass over direct `w:body` children only:
   * maintain `current_page` (starts at 1) and `pending_heading_indices` for the section
     being collected;
   * paragraph:
     * `page_break_before()` → `++current_page`;
     * `heading_level()` in 1..9 and non-empty text (trailing `\n`/`\r` trimmed) → record
       heading with current page and an anchor: prefer an existing `w:bookmarkStart` in the
       paragraph whose name starts with `_Toc`; ignore empty and `_GoBack`; else the first
       non-service bookmark; if none, create bookmark `_Tocoooxpress{id}` (id from
       `next_bookmark_id()`) with `w:bookmarkStart` after `w:pPr` (or prepended) and
       `w:bookmarkEnd` appended to the paragraph;
     * count `w:r/w:br[@w:type="page"]` → `++current_page` for each;
     * if the paragraph has `w:pPr/w:sectPr`, call
       `apply_section_start_type(sectPr/w:type/@w:val, default "nextPage")`;
   * body-level `w:sectPr`: call `apply_section_start_type(...)` as well.
   * **Section-break accounting:** per ECMA-376, `w:type` in a section's `sectPr` describes
     how **that** section starts; so when the sectPr closing the current section is seen
     and its type is not `continuous` (and it is not the first section), all headings
     collected since the previous section break have their page incremented, and
     `current_page` advances. The first section's type is ignored (no predecessor).
3. For each TOC SDT:
   * compute right-tab position (`compute_tab_pos_twips`): look for the section of this SDT
     (first following paragraph with `pPr/sectPr` or body sectPr; fallback to trailing
     `sectPr`), clamp `pgSz/@w:w`, `pgMar/@w:left`, `@w:right` to ±2,000,000 twips (avoid
     signed overflow on hostile values), tab pos = clamp(pageW - left - right, 2880,
     2,000,000);
   * read the field instruction: concatenate `w:instrText` values while inside the first
     complex field (`fldChar begin` … `separate`/`end`) — Word often splits the instruction
     across runs; fallback to the first `w:instrText` containing `TOC`; default
     ` TOC \o "1-3" \h \z \u `; parse `max_level` from the digit after `1-`;
   * filter headings by `level <= max_level`;
   * determine whether the first existing paragraph is a title (no `fldChar`/`instrText`
     inside it);
   * remove all other children of `sdtContent`, tombstoning each removed subtree;
   * if no headings remain, append a minimal field paragraph with the instruction and a
     placeholder run ("No headings of the requested level were found."), leaving the field
     recalculable by Word;
   * otherwise build entries:
     * each entry is a `<w:p>` with `pPr`: right tab with dot leader at `tab_pos`,
       spacing before/after 60 twips, left indent `(level-1)*240` for level > 1, then
       `sort_pPr`;
     * the first entry starts the outer field: runs with `fldChar begin`, `instrText`
       instruction, `fldChar separate`;
     * inside `w:hyperlink w:anchor="{anchor}" w:history="1"`: run with heading text (bold
       for level 1), run with `w:tab`, run `fldChar begin`, run `instrText`
       ` PAGEREF {anchor} \h `, run `fldChar separate`, run with page number text (bold for
       level 1), run `fldChar end`;
     * the last entry ends the outer field with `fldChar end`.
4. `refresh_tables_of_contents` is called under `m_io_mutex` in `write_to_zip_writer`, so
   the refreshed entries are what gets serialized.

**Known limitations:** all headings are direct body children (tables, text boxes, SDT
contents do not participate); page numbers are estimates from explicit breaks and section
starts — Word recalculates the real pagination when opening (the field remains valid).

### 14.3 Cover pages

`add_cover_page(CoverPageData)` prepends/generates a sequence of styled paragraphs,
borders, spacing and (for `Corporate`) a details table according to `CoverPageStyle`
(`Modern`, `Minimalist`, `Corporate`, `Elegant`, `Technical`): title, subtitle, author,
organization, date, abstract text, then inserts a page break/section separation so the cover
occupies its own page. It does not create a separate section/header; generated content is
ordinary body blocks.

---

## 15. Security and Robustness

### 15.1 ZIP bomb and resource exhaustion

* Entry count limit (`max_archive_entries`, default 10 000).
* Per-part decompressed limit (`max_single_part_bytes`, 64 MB).
* Total decompressed quota (`max_total_xml_bytes`, 256 MB) consumed by **all** extracted
  parts, including media.
* Heuristic compression-ratio guard (`max_compression_ratio`, default 1050) checked on
  declared sizes and **again streamingly** in the write callback against actual bytes;
  the callback aborts decompression the moment a limit or ratio is exceeded, so forged
  headers (`m_uncomp_size` artificially small) cannot bypass the quota.
* Allocated buffers grow geometrically and are capped by the part limit; allocation failure
  is reported as `ZipExtractionFailed`.
* Compressed size exceeding archive size is rejected as a corrupted header.

### 15.2 Path traversal and OPC safety

* Archive entry names: `is_safe_opc_path` rejects empty names, NUL, `\`, `:`, `//` prefix,
  `.`/`..` segments. Entries with leading `/` are not copied during passthrough.
* Relationship targets: `resolve_safe_opc_target` normalizes relative paths against the
  part's base directory and rejects escaping above the archive root or forbidden
  characters/drive letters (`SecurityViolation`, load fails).
* Part names in OPC are case-insensitive; `written_files`, `m_removed_archive_files`,
  `defaults_by_ext`, `overrides_by_part` all use lowercase keys (`ascii_lower_key`) so
  case-variant duplicates cannot leak removed parts or create duplicate ZIP entries. Loading
  uses the same rule through `ZipReaderGuard::locate_file()` (exact name first, then an ASCII
  case-folded scan).
* Header/footer part path .rels derivation uses the actual part directory.

### 15.3 Text and XML integrity

* Embedded NUL in any text/attribute input is rejected **before** mutation and reported as
  `InvalidArgument` (DOM C strings would truncate).
* Invalid UTF-8 sequences and U+FFFE/U+FFFF are replaced by U+FFFD; XML 1.0 C0 controls
  (except tab/LF/CR) are removed (`sanitize_xml_utf8`, `sanitize_utf8_xml`,
  `set_attr_utf8`, `escape_xml`).
* UTF-16 XML parts are rejected explicitly (`XmlParseError`).
* `xml:space="preserve"` is maintained for leading/trailing/consecutive spaces.
* `w:val` values written for ids/colors/attributes go through sanitizers
  (`clean_hex`, `sanitize_hex_color`, `sanitize_bookmark_name`,
  `sanitize_media_extension`, `sanitize_css_font_family`, `is_valid_highlight_color`).

### 15.4 DOM depth and structural limits

* `kMaxDomDepth = 256` limits recursion through untrusted XML.
* `for_each_descendant` is iterative and depth-limited; XPath is not used on untrusted
  input.
* Table limits: `cols <= 63`, `rows <= 100000`, `rows*cols <= 1 000 000`, minimal XML
  skeleton must fit `max_single_part_bytes`. `gridSpan` values read from files are clamped
  to 1..1024.
* Equation matrices: rows/cols > 0, cells <= 1 000 000, skeleton fits the part limit.
* Page geometry values are clamped to avoid Word rejecting files with negative/NaN/huge
  values; `safe_scale_round` prevents UB in all unit conversions.
* TOC tab-position arithmetic clamps twips to ±2 000 000 before subtraction.
* ID counters capped at `INT_MAX-1` / `UINT32_MAX`; saturated counters fall back to a
  collision-free scan instead of overflowing.
* ID values read from files are capped while advancing counters; generated IDs are
  regenerated for cloned template content (docPr/cNvPr/bookmarks/SDT ids).

### 15.5 Use-after-free protection

Covered in §3: every structural removal tombstones the subtree before `pugixml` frees it;
`retired_floor_epoch` provides conservative invalidation if the registry overflows;
wrappers hold a reference-counted anchor so destroying/reopening a `Document` invalidates
all old wrappers without dangling pointers.

---

## 16. Error Handling and Thread Safety

### 16.1 Error reporting

* The library does not throw for I/O, validation, or XML errors; errors are reported via
  return values (`false`, invalid wrappers, `0`, `-1`), `last_error()`,
  `last_error_code()`, `last_error_info()`.
* `ErrorInfo` carries `code`, `message`, `target_path`, `system_code` (errno / Win32 error).
* `ErrorCode` covers file/zip/XML/structure/security/table/argument categories (see
  `types.hpp`); `InvalidArgument` is recorded for embedded NUL, wrong-owner targets,
  non-positive chart sizes, invalid table dimensions, etc.; `InvalidTableCoordinates` for
  out-of-grid cells, bad rows, unaligned merge ranges.
* `last_error_info()` copies under `m_error_mutex`; `last_error_code()` reads the atomic
  mirror lock-free.
* Child wrappers (`Paragraph`, `Table`, `TextRun`, …) call `document()->report_error(...)`
  when they have an owner; unbound wrappers silently return defaults.

### 16.2 Thread safety

* Separate `Document` instances are independent and can be used from different threads
  without shared synchronization (the only shared globals are atomics for fallback drawing
  and bookmark ids and the untracked table mutation counter).
* A single `Document` is **not** safe for concurrent mutation: mutating different parts of
  the same object from multiple threads requires external locking.
* Error accessors (`last_error`, `last_error_code`, `last_error_info`) are thread-safe.
* The table structure cache is internally synchronized by `SharedMutex` (readers shared,
  writers exclusive) and the cache hint is atomic. `Table::row_count` / `cell` readers do
  not mutate the DOM or cache under the shared lock (they only read a ready cache); cache
  building happens under a unique lock.
* `save()`/`write_to_zip_writer` holds `m_io_mutex` for the whole serialization, so two
  concurrent saves on the same document are serialized.

---

## 17. Invariants Checklist for Contributors

Use this checklist whenever you change code.

1. **Tombstone before removal.** Before any `remove_child`/`remove_children`/`erase` of DOM
   nodes (or resetting a DOM document) that wrappers might point to, call
   `anchor_retire_subtree(anchor_block, subtree)` (or `retire_document_nodes` for whole
   parts). Deep subtrees must be tombstoned (the iterative walk has no depth limit).
2. **Invalidate caches.** After any DOM change outside the table cache API that removes,
   moves, or reloads nodes (body children, rows/cells, tables in text boxes, header/footer
   removal): call `invalidate_dom_caches()` (sectPr + table cache) or
   `invalidate_table_structure_cache()`. After changing styles/numbering parts:
   invalidate the heading/numbering cache.
3. **Keep XSD child order.** After modifying `rPr`, `pPr`, `tcPr`, `trPr`, `tblPr`,
   `sectPr`, borders, margins, settings, or app properties, call the matching `sort_*`.
4. **Reject invalid input before mutating.** Check embedded NUL, wrong owner document,
   invalid sizes/dimensions, foreign/nested targets before creating nodes or registering
   relationships. Validate ranges (overflow-safe) before `reserve()`.
5. **Sanitize text.** Use `sanitize_xml_utf8`/`set_attr_utf8`/`escape_xml`; keep
   `xml:space="preserve"` correct.
6. **Respect limits and no-throw contracts.** Enforce `SecurityLimits` and table/equation
   dimension caps; `noexcept` getters must not allocate/throw (use `try`/`catch` or
   fallback traversal where noted).
7. **Single-pass substitution.** Keep replacements position-based on the original text;
   never re-scan substituted values. Keep template marker detection based on original
   template text snapshots for cloned content.
8. **Preserve round-trip data.** Unknown archive entries are passed through; relationships
   and content types must be upserted with collision-free ids; deleted parts must be added
   to `m_removed_archive_files` (lowercase) and their content-type overrides removed.

---

## 18. Tracked Changes (Revisions)

Tracked changes live in the DOM as standard WordprocessingML revision elements; revision
ids (`w:id`) are allocated by `Document::next_revision_id()` (the counter is restored from
the maximum observed `w:id` over all revision elements when a document is loaded). Dates
default to `current_iso8601_utc()` when `TrackedChangeOptions::date_iso8601` is empty and
the author falls back to `"ooxpress"`.

### 18.1 Authoring

* `Paragraph::add_tracked_insertion(text, style, options)` appends
  `<w:ins w:id w:author w:date><w:r>…</w:r></w:ins>` using the regular `TextRun::set_text`
  / `set_style` rules (embedded NUL is rejected before any DOM mutation).
* `Paragraph::add_tracked_deletion(text, style, options)` appends
  `<w:del …><w:r><w:rPr>…</w:rPr><w:delText>…</w:delText></w:r></w:del>`: after writing
  the run text every `<w:t>` inside is renamed to `<w:delText>` (keeping `xml:space`).
  Deleted content is excluded from `Paragraph::text()` / `Document::get_text()`.
* `Paragraph::replace_text_tracked(text, replacement, options, replacement_style)`:
  1. Builds the paragraph virtual visible text and a map of direct `w:r` runs. A run is
     eligible when its children are only `w:rPr` plus `w:t`, `w:br` (textWrapping or no
     type), `w:cr`, or `w:tab`; text from any other child (hyperlinks, `w:sdt`, drawings,
     symbols, page/column breaks, OMML formulas, fields) is recorded as an opaque span.
  2. Searches the virtual text for exact non-overlapping occurrences of `text` (from a
     monotonically advancing offset); occurrences that overlap an opaque span are skipped.
     All matches are collected on the initial run map before any DOM change, and the map is
     never rebuilt per match: the cost is linear in the paragraph size instead of quadratic
     in the number of matches in one paragraph.
  3. Applies all matches in one pass over the original runs. Every affected eligible run is
     split along the match boundaries into untouched pieces (runs with cloned `w:rPr`) and
     matched pieces: one `<w:del>` per match collects one `<w:r>` per matched run piece
     (cloned `w:rPr`, `<w:delText>` text, copied break/tab nodes), followed by one `<w:ins>`
     with the replacement (`replacement_style` if non-empty, otherwise the `w:rPr` of the
     first run touched by the match; omitted for an empty replacement). The original
     affected runs are tombstoned with `anchor_retire_subtree()` and removed after their
     pieces are emitted; runs with no match stay untouched. The return value is the number
     of matches.
  4. A replacement containing an embedded NUL records `InvalidArgument` and returns 0.
  `delete_text_tracked()` is `replace_text_tracked(text, "")`.
* `TextRun::set_style_tracked(style, options)` snapshots the current `w:rPr` children
  (excluding an old `w:rPrChange`), applies `set_style(style)`, and appends
  `<w:rPrChange w:id w:author w:date><w:rPr>old properties</w:rPr></w:rPrChange>` (sorted
  last by `sort_rPr`).
* `Paragraph::set_alignment_tracked()` / `set_spacing_tracked()` snapshot the current
  `w:pPr` base properties (excluding `w:rPr`, `w:sectPr`, old `w:pPrChange`), apply the
  setter, append `<w:pPrChange …><w:pPr>old properties</w:pPr></w:pPrChange>` and sort
  `pPr`.
* `Paragraph::delete_paragraph_tracked(options)` recursively wraps direct `w:r` runs
  (including runs inside `w:hyperlink`, `w:smartTag`, `w:fldSimple`, `w:sdtContent`,
  `w:ins`, `w:moveTo`, where the schema allows `w:del` inside the container) into
  `<w:del>` elements with cloned run properties and `<w:delText>`, and records the
  paragraph mark deletion as `<w:pPr><w:rPr><w:del w:id w:author w:date/></w:rPr></w:pPr>`
  (the `w:rPr` child order is normalized by `sort_rPr`, which ranks `w:ins`/`w:del`/
  `w:moveFrom`/`w:moveTo` before the run properties). Returns false if the paragraph mark
  is already deleted.

### 18.2 Inspection

`Paragraph::revisions()` and `Document::revisions()` walk the DOM iteratively
(skipping `w:txbxContent`, `w:drawing`, `w:pict`) and return `RevisionInfo` for every
`w:ins`, `w:del`, `w:moveFrom`, `w:moveTo`, `w:rPrChange`, and `w:pPrChange`. Content
revision wrappers are traversed so nested revisions (for example a `w:del` created by
deleting a paragraph whose runs were already inside `w:ins`) are reported with their own
ids; property-change snapshots (`w:rPrChange`/`w:pPrChange`) are not traversed.
`find_revision_node()` looks into nested content revisions as well, so
`accept_revision(id)`/`reject_revision(id)` can resolve a nested id directly. `w:ins`/`w:del`/`w:moveFrom`/`w:moveTo` with parent
`w:rPr` and grandparent `w:pPr` are reported with `paragraph_mark = true` and empty text;
run-level revisions concatenate descendant `w:t`/`w:delText` text; row-level revision
markers (`w:trPr/w:ins`, `w:trPr/w:del`, created by `compare()` for inserted/deleted tables)
are reported as `Insert`/`Delete` with empty text (not a paragraph mark); cell-level markers
(`w:tcPr` children) are still ignored. `Document::revisions()` covers the body, each unique
header/footer part, footnotes, endnotes, and comments.

### 18.3 Accept and reject

`accept_revision(id)` / `reject_revision(id)` locate the first revision element with the
given `w:id` across the same roots and apply Word semantics:

| Element | Accept | Reject |
| :--- | :--- | :--- |
| `w:ins`, `w:moveTo` (run level) | Unwrap children (moved out with `insert_move_before`), retire and remove wrapper | Retire and remove the subtree |
| `w:del`, `w:moveFrom` (run level) | Retire and remove the subtree | Convert every `<w:delText>` back to `<w:t>`, unwrap children, remove wrapper |
| `w:ins` in `w:trPr` (table row) | Remove marker (row stays) | Retire and remove the whole row; a table left without rows is removed as well |
| `w:del` in `w:trPr` (table row) | Retire and remove the whole row; a table left without rows is removed as well | Remove marker (row stays) |
| `w:del` in `w:pPr/w:rPr` (paragraph mark) | Remove marker and merge the paragraph into the next `w:p` (content moved after the next paragraph's `w:pPr`; the emptied paragraph is retired and removed). Without a next `w:p`, the paragraph is removed when only the discarded `w:del` wrappers/containers remain and it has no `w:sectPr` (and another paragraph in a table cell) | Remove marker (paragraph stays) |
| `w:ins` in `w:pPr/w:rPr` (paragraph mark) | Remove marker (paragraph break becomes permanent) | Remove marker and merge the paragraph into the next `w:p`; without a next `w:p`, the paragraph is removed when only the discarded `w:ins` wrappers/containers remain |
| `w:rPrChange` | Remove the element | Restore the recorded `<w:rPr>` children into the parent `w:rPr` and sort |
| `w:pPrChange` | Remove the element | Restore the recorded base `<w:pPr>` children (keeping `w:rPr`/`w:sectPr`) and sort |

Removed nodes are tombstoned so existing wrappers become invalid; unwrapped children keep
their wrappers valid. DOM caches are invalidated after every change. `accept_all_revisions()`
and `reject_all_revisions()` resolve the whole document in one pre-order pass
(`collect_revision_nodes` + `resolve_all_revisions_in_roots`): revision elements (including
nested ones) are collected once across `Document::Impl::revision_roots()`, every removed
subtree erases its pending entries from `PendingRevisions::ptrs` before pugixml frees the
nodes (merged paragraphs, removed table rows/tables, discarded wrappers), and each live
revision is applied once — no per-revision document rescan and no pass limit. Revisions in the
comments part invalidate the comment threading cache; comments themselves are untouched.
`accept_all_revisions_and_strip_comments()` keeps its previous sanitization behavior
(`w:ins` unwrapped, `w:del` removed, comments part deleted).


---

## 19. Toolkit: Template 2.0, Assembly, Markup, Export, Comments 2.0, Compare

### 19.1 Inline conditionals

`process_inline_conditions_in_paragraph()` operates on a paragraph's visible text
(`Paragraph::text()`):

1. Braced tokens `{{#if expr}}`, `{{else}}`, `{{/if}}` are collected with their absolute
   offsets (`tokenize_inline_markers`). Other tokens are ignored.
2. A recursive parser (`parse_inline_if_nodes`, depth limit 64) builds `InlineIfNode`s
   with open/else/close spans and nested children; unmatched `{{#if}}` stays literal.
3. Each node is evaluated with `evaluate_template_condition(expr, context, scope)`: the
   trimmed expression checks `context.conditions` first, then the loop scope chain
   (nearest row field with truthiness `""`/`0`/`false`/`no`/`off`/`null` = false), then
   `context.replacements`; a leading `!` or `not ` negates.
4. The kept branch is recursed into; erase ranges are recorded for the markers, the
   rejected branch and the `{{else}}` marker.
5. `erase_paragraph_text_ranges()` merges the ranges and removes the covered characters
   from `w:t`/`m:t` text segments (and `w:br`/`w:cr`/`w:tab` separators) without
   re-coalescing runs; emptied runs (and emptied `w:hyperlink` wrappers) are retired and
   removed. Kept runs keep their original `w:rPr`.

The same routine runs for cloned table rows (`replace_in_table_rows`) and for cloned
paragraph-loop rows (inside `process_sibling_range`) with the row scope, before the row
fields are substituted. For non-cloned paragraphs it runs in the paragraph-block phase
(phase 2 of `render_document_report`).

### 19.2 Scoped nested loops

Loop execution uses an explicit scope chain (`ScopeNode { flat_fields | record, parent }`)
instead of a single row map:

* `analyze_range()` parses block markers for one sibling range in a single linear pass
  and pairs `if`/`else`/`/if` and loop opens/closes with explicit stacks (the `{{/each}}`
  alias closes the most recently opened loop; `{{/name}}` matches the per-name stack).
* `process_sibling_range()` resolves `OpenIf` (removes rejected branch nodes) and
  `OpenLoop` (`resolve_loop_collection`):
  1. `children[name]` of the nearest enclosing `TemplateRecord` scope, when present
     (even an empty vector means "no iterations" — no fallback);
  2. `TemplateContext::nested_blocks[name]`;
  3. `TemplateContext::paragraph_blocks[name]`.
  Each record is wrapped in a child scope whose parent is the enclosing scope. For every
  record, the loop body element nodes are cloned before the opening marker, IDs are
  regenerated, template texts are snapshotted, and the cloned range is processed
  recursively with `substitute_scope = true`.
* `collect_scope_substitution_pairs()` merges fields from outer to inner scope (inner
  shadows outer) and then adds global replacements that are not shadowed. Substitution
  of the cloned range runs after nested constructs are resolved, so outer rows are
  substituted only into surviving outer text and inner clones keep their own scope.
* `loop_name_is_known()` accepts `{{#name}}` markers when the name exists in
  `paragraph_blocks`, `nested_blocks`, or any enclosing record's `children`.

### 19.3 Fragments and sub-templates

Phase 5 of `render_document_report()` expands paragraphs whose **template text** was a
single `{{markdown:key}}`, `{{html:key}}`, or `{{include:key}}` token
(`parse_insert_placeholder`):

* Trusted placeholder records are captured before any data substitution: non-cloned
  paragraphs are parsed right after phase 2 into `template_insert_placeholders`; cloned
  paragraphs (paragraph loops, table rows) are checked against their `template_texts`
  snapshot (original template text taken before substitution). Only a paragraph that was a
  single insertion placeholder in the template and whose current text is still that same
  placeholder is expanded — a placeholder that appeared from substituted data
  (`replacements`, loop or table-row fields) is never executed, and inserted content is
  never re-expanded. Stale snapshot entries of removed placeholder paragraphs are erased
  before their addresses can be reused.
* All candidates are collected in one pass, then processed: Markdown/HTML fragments build
  a temporary `Document` with `append_markdown` / `append_html`; sub-templates open
  `TemplateSubDocument::data` or `path` and render it recursively with the same
  `TemplateContext` (the nested report's missing keys are merged into the outer report).
* A thread-local include stack stores `key|path` (or `key|mem:size`) signatures: repeated
  signatures or depth >= 8 skip the include (the paragraph is left unchanged). The stack is
  popped by a scope guard, so a failed include never leaves stale entries for the thread.
* `DocumentToolkit::insert_document_before()` copies the fragment body before the
  placeholder paragraph (importing resources), then the placeholder paragraph is retired
  and removed.
* `render_document_report` phase 2 runs when `conditions`, `paragraph_blocks`,
  `nested_blocks`, or `replacements` are non-empty.

### 19.4 Assembly (`DocumentToolkit`)

`DocumentToolkit` is a friend of `Document` and reaches `Document::Impl` without exposing
pugixml in public headers:

* `copy_nodes_into(dst, src, blocks, position, options)` copies the given block elements
  before `position` (or before the trailing `w:sectPr`). Before copying it imports the
  source stylesheet's missing `w:style` definitions (`import_styles`) and used list
  definitions (`import_numbering`, source `numId`s processed in ascending order so the
  generated `numbering.xml` is deterministic): `w:abstractNum` elements are copied with a
  fresh `abstractNumId` before the first `w:num`, `w:num` elements are appended with a
  fresh `numId`, and `w:numId/@w:val` in copied blocks is remapped. Imported styles are
  scanned for their own `w:pPr/w:numPr/w:numId` references: the referenced definitions are
  imported as well and the copied style references are remapped to the new destination ids
  (a style-only list keeps working after `append_document`/`clone`/`split_by_sections`).
* `CopyState` caches the numbering state for the whole copy pass: the source
  `w:abstractNum`/`w:num` nodes are indexed once (instead of rescanning the source
  `numbering.xml` for every block) and the destination max ids and first `w:num` position
  are tracked incrementally, so appending many unique restarted/multilevel lists is linear
  instead of quadratic.
* One `CopyState` is shared by all blocks of the call. It is filled **before any copy is
  inserted**: bookmark names from the destination body and headers/footers, relationship
  ids from `document.xml.rels` and the media/chart/hyperlink/header-footer records, used
  media/chart/workbook archive paths, and the bookmark names of all source blocks. The
  source -> destination bookmark-name, bookmark-id and relationship maps persist across
  blocks, so a bookmark spanning several paragraphs keeps one id pair, anchors of internal
  hyperlinks refer to the renamed names even when the bookmark is in a later block, and a
  media/chart/hyperlink referenced by several blocks is imported once.
* Each copy is rewritten with those maps: `wp:docPr/@id`, `pic:cNvPr/@id`,
  `w:sdtPr/w:id`, `w:ins`/`w:del`/`w:moveFrom`/`w:moveTo`/`w:rPrChange`/`w:pPrChange`
  `w:id` (fresh revision id, so copied tracked changes never collide with ids generated
  later), bookmark ids and names (deduplicated, never renamed without a collision), internal
  hyperlink `w:anchor`, external hyperlink `r:id`, image `a:blip`/`v:imagedata`
  relationships (media bytes copied once with a new `word/media/image_ooN.ext` path), chart
  `c:chart` relationships (chart XML and embedded workbook copied to fresh paths).
  Dangling `w:bookmarkEnd` markers whose start was not copied, footnote/endnote/comment
  anchors and header/footer references in copied section properties are removed. When a
  relationship is not imported (`AppendOptions` disabled it, or the source has no such
  relationship), the attribute is removed (`r:id`, `r:embed`, `r:link`, `o:relid`) instead
  of being left empty; unhandled elements that still carry a relationship attribute (OLE
  objects, media, VML fills ...) have that attribute dropped, so a copy can never point at
  a foreign or missing relationship of the destination.
* `prepare_copy_state()` / `register_copy_bookmarks()` / `copy_block_into()` split the pass into
  reusable steps: `compare()` prepares one `CopyState` for the whole result document, registers
  the bookmark names of all original blocks once and copies every deleted block with that shared
  state (styles and destination identifiers are scanned once per call, and list definitions are
  imported on demand into the shared `num_remap`).
* `Document::append_document`, `clone()` and `split_by_sections()` are thin wrappers:
  `split_by_sections()` walks body children, groups them up to each paragraph carrying
  `w:pPr/w:sectPr` (or the trailing body `w:sectPr`), copies each group into a fresh
  document with the group's section properties (inline `w:sectPr` removed from the last
  paragraph of the part), and strips header/footer references.

### 19.5 Markdown / HTML import

`document_markup.cpp` uses an intermediate block model (`MarkupBlock`: paragraph,
heading, list item, table, code block, quote, rule; inline spans with bold/italic/
underline/strike/code/link/tooltip):

* The Markdown parser handles fenced code blocks, ATX headings, horizontal rules,
  GFM pipe tables (header + delimiter row, escaped pipes), bullets/ordered lists with
  indentation-based levels and continuation lines, paragraphs with hard breaks (two
  trailing spaces or a trailing backslash: the flag is tracked for the previous line, so
  the next line is joined with a line break instead of a space); the
  inline parser handles `**`/`__`, `*`/`_`, `***`, `~~`, `` `code` ``, `[label](url)`,
  images (kept as alt text), backslash escapes, HTML entities, and inline HTML tags.
  Inline parsing runs with a scan budget proportional to the text length (32x + 256
  characters, charged by delimiter/bracket/HTML-tag searches and the single-delimiter scan);
  when exhausted, the remaining text is emitted literally, so pathological chains of unmatched
  delimiters stay linear. Entity references inspect only a 12-character window, both in
  `decode_entities()` and in the inline parser. If the HTML tokenizer finds no `>` in the
  rest of the input, the remainder is appended as text in one step instead of retrying the
  search for every following `<`.
* The HTML parser tokenizes tags/comments/attributes into a tree (`HtmlNode` with
  `unique_ptr` children), then walks block elements (`h1..h6`, `p`, `ul/ol/li`, `table`,
  `pre`, `blockquote`, `hr`, `div`) and inline elements (`b/strong`, `i/em`, `u`, `s/del`,
  `code`, `a`, `br`, `img`), decoding entities. Element nesting is capped at
  `kMaxHtmlNesting` (60 including the synthetic root): deeper elements are flattened into
  the deepest allowed parent, so their content is preserved while the tree stays shallow
  enough for the recursive block walker and the recursive node destructor. In Markdown
  headings only a closing `#` sequence preceded by whitespace is stripped, so `# C#` keeps
  its text. A list item containing a nested table or `pre` walks that nested block directly
  (the item text is not emitted twice).
* Rendering goes through the public API: headings call `set_heading_level`, lists call
  `set_list(type, level)`, tables call `add_table`, `set_header_row`, `set_borders`,
  `set_column_widths` and header-cell `set_background_color`, code blocks get monospace
  runs with paragraph shading/border, quotes get italic runs, left border and indent,
  links call `add_hyperlink` / `add_internal_hyperlink`.

### 19.6 Export

`document_export.cpp` walks top-level body blocks (`w:p`, `w:tbl`, collected by
`collect_export_blocks`, which descends into block-level `w:sdt` / `w:sdtContent` content
controls) and extracts inline runs
from `w:r`/`w:hyperlink`/`w:ins`/`w:sdt` (skipping `w:del`/`w:moveFrom`) with run
properties (bold/italic/underline/strike/monospace) and hyperlink targets resolved from
`m_hyperlinks`. `to_markdown` emits GFM paragraphs, `#` headings (`heading_offset` is
always added and the result clamped to 1..6), `-`/`1.` list items with two-space
indentation per level, pipe tables; text is escaped for a lossless round trip: inline
specials (backslash, backtick, `*`, `_`, `[`, `]`, `<`, `>`, `~`, `&`) everywhere and block
markers at the start of a line (`#`, `-`, `+`, `1.` / `1)` followed by whitespace) are
backslash-escaped (an escaped `\&` is not decoded as an entity on import, so literal
`&amp;`/`&lt;`/`&#...;` text survives the round trip); table cells are escaped the same way
(`|` becomes `\|`, line breaks become `<br>`). `to_html` emits a full document or fragment (`html_full_document`),
`<ul>/<ol>/<li>` tracked with a per-level stack of open list types (tags stay balanced even
when the first item is nested), `<table>` with `<thead>` when the first row is marked as a
header (`w:tblHeader` toggle semantics), and inline tags; `to_json` writes `title`,
`blocks` (heading / paragraph / list_item / table, each paragraph with `runs`), `headings`,
`links`, and `lists`, with optional 2-space pretty printing. JSON strings escape quotes,
backslashes and control characters.

### 19.7 Comments 2.0

* `Document::Impl` keeps `m_comments_extended_doc` (`word/commentsExtended.xml`,
  `w15:commentsEx`). Each comment paragraph gets a unique `w14:paraId` (8 hex digits,
  collision-checked against a cached registry of known paraIds); the `w15:commentEx` entry
  stores `w15:paraId`, optional `w15:paraIdParent` (thread root) and `w15:done`.
* A lazy threading index (`CommentCache`: comment node by id, paraId -> comment id, parent
  and done maps, commentEx by paraId, anchor paragraph per comment reference) is built once
  on first use and updated incrementally by `add_comment`, `add_comment_reply`,
  `set_comment_resolved` and `ensure_comment_para_id`; it is invalidated on load, pruning
  during save, comment stripping, template rendering, revision resolution inside the
  comments part, and every body/DOM structural mutation (`invalidate_dom_caches()` and the
  `invalidate_comment_cache()` bridge: `remove_paragraph`, `remove_table`, `clear`,
  table row removal/merge, `TableCell::set_text`, `Paragraph::set_text`,
  `Paragraph::remove_run`, header/footer clearing, assembly/template removals), so cached
  anchor paragraph handles never outlive the DOM nodes or comment reference markers they
  point to.
  Replies, resolution and `comments()` are therefore O(1) amortized instead of rescanning
  all comments and the body per call.
* `add_comment_reply(parent_id, ...)` resolves the thread root through the `paraIdParent`
  map, anchors the reply at the end of the parent comment's reference paragraph
  (`commentRangeStart`/`commentRangeEnd`/`commentReference` with a new id), creates the
  `w:comment`, ensures the root entry and appends the reply entry with `paraIdParent`.
  Before mutating the DOM it verifies that the anchor paragraph still belongs to a live
  part of this document (body, header/footer, footnote or endnote); a removed anchor makes
  the call fail with `-1` and `InvalidArgument` instead of attaching the reply to a
  detached node (where it would disappear on save).
* `set_comment_resolved(id, bool)` writes `w15:done` on the thread root's entry;
  `is_comment_resolved(id)` reads it. `comments()` fills `CommentInfo::parent_id`
  (`-1` for top-level, thread root id for replies) and `resolved` from
  `commentsExtended`; attributes are matched by local name to tolerate foreign prefixes.
* Saving writes the part with relationship
  `http://schemas.microsoft.com/office/2011/relationships/commentsExtended` and content
  type `application/vnd.openxmlformats-officedocument.wordprocessingml.commentsExtended+xml`;
  loading reads the optional part; save snapshots capture it for rollback; pruning and
  `accept_all_revisions_and_strip_comments()` drop orphaned entries/parts.
* The part is a Word 2013+ extension (`w14`/`w15`); the `w14:paraId` attribute in
  `comments.xml` is intentionally outside strict ECMA-376 XSD (Word's own threaded files
  fail strict XSD for the same reason; the deep validator treats it as an extension part).

### 19.8 `Document::compare`

1. The result starts as `DocumentToolkit::full_clone(modified)`: a complete copy of the
   package state (body, headers/footers, footnotes/endnotes, comments + commentsExtended,
   styles, numbering, media with lazy source entries materialized, charts, hyperlinks,
   relationships, content types, properties and ID counters). The diff touches only the
   body; the rest of the package stays as in `modified`. Direct body blocks of `original`
   and `modified` are collected and signed (`P|heading|list_type|list_level|text|structure`
   for paragraphs, `T|...` cell text plus per-paragraph structure for tables, flattened
   text for other elements). The inline structure fingerprint (`append_inline_structure`)
   records element names/attributes of everything that is not plain text or formatting:
   hyperlinks with their relationship target resolved to the URL (or internal anchor),
   simple fields (`w:instr`), complex fields (`w:fldChar`/`w:instrText`), bookmark names,
   comment anchors, drawings/images/charts with resolved relationship targets, and
   tracked-change wrappers (without id/author/date). Run boundaries and run properties are
   ignored, so formatting-only differences still take the equal-pair `rPrChange` path,
   while the same visible text with a different inline structure (e.g. plain text vs
   hyperlink, or a hyperlink whose URL changed) gets different signatures and takes the
   structural replacement path — rejecting all revisions then restores the original.
2. `diff_signatures` aligns blocks with an LCS DP (prefix/suffix trimming; O(N*M) cell
   cap 4,000,000, linear delete+insert fallback beyond it).
   For every equal pair (`=`, same text and paragraph layout) formatting is compared:
   `FormattingCompare` builds cached, order-independent canonical serializations of
   `w:rPr` (excluding `w:rPrChange`) and `w:pPr` (excluding `w:rPr`, `w:sectPr`,
   `w:pPrChange`). A differing `w:pPr` adds `<w:pPrChange>` to the modified paragraph
   (`attach_ppr_change`, old snapshot without rPr/sectPr); for plain paragraphs differing
   run properties rebuild the modified runs with `<w:rPrChange>` holding the original run
   properties (`diff_paragraph_formatting`); equal tables run the same comparison per
   cell/paragraph when row/cell/paragraph structure matches
   (`diff_equal_table_formatting`). Paragraphs containing an inline `w:sectPr` are left
   untouched by formatting comparison.
3. In each non-equal hunk, deleted and inserted blocks are paired:
   * `paragraph_is_plain_text()` accepts paragraphs whose direct content is only `w:r`
     runs with `w:t`/`w:tab`/`w:cr`/line-break `w:br` (and `w:proofErr`); property
     subtrees (`w:pPr`, `w:rPr`, any styles/alignment/spacing/character formatting) are
     allowed and preserved. Paired paragraphs (and table cell paragraph pairs) must also
     share the same paragraph layout (`same_paragraph_layout`: heading level, list type,
     list level) - a layout difference takes the structural delete+insert path, so
     rejecting all revisions restores the original heading/list properties. Hyperlinks,
     fields, drawings, tracked-change wrappers, bookmarks, comment anchors, page/column
     breaks and inline `w:sectPr` make a paragraph non-plain (structural replacement path). Plain paragraphs go through
     `rebuild_paragraph_with_diff`: word tokens (`isalnum`/non-ASCII runs, whitespace runs,
     single punctuation) are diffed with an LCS; each equal/insert/delete token is emitted
     as runs split along the styled `rPr` segments it covers (`append_diff_token`), so
     formatting of equal text across differently formatted runs is preserved. The run
     properties of the modified segments are snapshotted into a temporary document before
     the old content is freed (the segments reference runs removed by the rebuild). Equal
     tokens whose canonical original/modified run properties differ get `<w:rPrChange>`
     with the original properties; insertions are wrapped in `w:ins`, deletions in `w:del`
     with `w:delText`; a differing `w:pPr` adds `<w:pPrChange>` to the modified paragraph.
   * tables with equal row/cell structure are diffed cell by cell with the paragraph
     algorithm; structural mismatches fall back to a tracked deleted copy of the original
     table plus tracked inserted content of the modified table. Table insertions/deletions
     mark every row with `w:trPr/w:ins` or `w:trPr/w:del` in addition to the paragraph
     content wrappers: accepting/rejecting a row revision removes the whole row (and the
     table once it has no rows).
   * unmatched deletions copy the original block before the hunk cursor
     (`DocumentToolkit::copy_nodes_into`) and mark it with `delete_paragraph_tracked` /
     tracked row/cell deletions; unmatched insertions wrap content in `w:ins`, mark the
     paragraph mark (`w:pPr/w:rPr/w:ins`) and rows of inserted tables.
   * content wrapping (`wrap_paragraph_content`) keeps `w:hyperlink`, `w:fldSimple` and
     `w:subDoc` containers outside the revision wrapper and wraps their run content
     recursively inside the container (`<w:hyperlink><w:ins>…</w:ins></w:hyperlink>`):
     `CT_RunTrackChange` does not allow `w:hyperlink`/`w:fldSimple` as direct children, so
     the result stays XSD-valid; several wrappers preserve the original content order.
4. Revision ids come from `Document::next_revision_id()` (blocks copied from `original`
   get fresh ids through the shared copy pass); author/date come from
   `CompareOptions::tracked`. Accepting all revisions yields `modified`, rejecting all
   restores `original` (including formatting restored from `w:rPrChange`/`w:pPrChange`);
   trailing removed/added paragraphs and inserted/deleted tables are removed entirely in
   the corresponding resolution. The result carries the full package of `modified`
   (headers/footers, footnotes/endnotes, comments, styles, numbering, media, charts,
   properties). Limitations: run formatting changes inside non-plain paragraphs
   (hyperlinks, fields, drawings) and the paragraph-mark `w:pPr/w:rPr` are not tracked;
   formatting of tables whose row/cell structure differs is not compared.
