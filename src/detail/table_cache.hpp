#pragma once

// Table structure cache: list of direct <w:tr> children and a lazy per-row cell index
// (prefix sums of w:gridSpan). Stored in Document::Impl: the public Table/TableRow/
// TableCell wrappers have a fixed size (two pointers, see test_abi_isolation) and no
// fields of their own for the cache.
//
// Without the cache, every Table::insert_row/remove_row call rebuilds the table row list
// (O(n) per call — O(n^2) for a series), and Table::cell(r, c) reaches the row and
// scans the row's cells every time (O(r + c) per call — O(n^3) to fill n x n).
//
// The cache is built only where it pays off: tables shorter than kUncachedRowIndexLimit do not
// enter the cache and are resolved by direct DOM traversal; for a table that is not cached (m_hint),
// traversal is cheaper than building the cache until the requested row index reaches the threshold.
//
// Invariants:
//  - cache rows and cells are pointers to live DOM nodes. Any removal, move, or
//    reload of nodes outside Table::insert_row/remove_row must invalidate the cache
//    (invalidate_table_structure_cache / Document::Impl::invalidate_dom_caches), otherwise the cache
//    points to a destroyed node;
//  - a change in the composition of row cells or their w:gridSpan is marked by calling note_cells_changed():
//    cell indices are rebuilt lazily on the next access to the row;
//  - reads (const methods Table::cell / row_count) run under a shared lock and write nothing;
//    DOM and cache changes in Table::insert_row/remove_row run under a unique lock,
//    so a reader never sees a cache that diverges from the DOM;
//  - m_hint is an atomic mirror of the slot nodes. It is read without locking as a hint that "the table
//    may be in the cache"; any decision based on it is rechecked under the lock, so
//    a stale hint only affects the choice of path, not the result;
//  - wrappers without an anchor (Table(handle) without Document) modify rows and cells directly in the DOM and
//    cannot reach the document cache. Each such mutation is announced by a global counter
//    (note_untracked_table_mutation), and a cache built before the last announcement is considered
//    unreliable and discarded. Removed pugixml nodes are not reused and keep their old
//    fields, so a "dead" node cannot be detected by its data — stale entries must
//    not exist in the cache by construction.

#include "pugixml.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <shared_mutex>
#include <vector>

namespace ooxpress {

// Vendored pugixml lives in ooxpress_pugi; inside detail the name pugi is an alias (CORRECTIONS.md item 8)
namespace pugi = ooxpress_pugi::pugi;
class Document;
} // namespace ooxpress

namespace ooxpress::detail {

class DocumentAnchor;

// Row lookups with an index below this threshold on a table not in the cache are cheaper
// by direct DOM traversal than building the cache; tables up to the threshold do not enter the cache
inline constexpr std::size_t kUncachedRowIndexLimit = 8;

// gridSpan of a cell from the raw <w:tc> node (1 if w:gridSpan is missing or corrupted) — same
// logic as TableCell::grid_span(), but without creating a wrapper (each wrapper atomically
// retains the anchor)
[[nodiscard]] inline std::size_t grid_span_of(pugi::xml_node tc) noexcept {
    pugi::xml_node gs = tc.child("w:tcPr").child("w:gridSpan");
    return gs ? static_cast<std::size_t>(std::clamp(gs.attribute("w:val").as_int(1), 1, 1024)) : 1;
}

// Cell in a row index
struct CachedCell {
    pugi::xml_node tc;
    std::size_t start_col = 0; // first logical column of the cell
};

// Table row in the cache
struct CachedRow {
    pugi::xml_node tr;
    // Row cell index sorted by start_col. Valid while cell_stamp matches
    // the current generation TableStructureCache::cell_generation
    std::vector<CachedCell> cells;
    std::size_t total_cols = 0; // total logical columns in the row (sum of gridSpan)
    std::uint64_t cell_stamp = 0;
};

// Cache of a single table
struct CachedTable {
    pugi::xml_node table; // empty node — slot is free
    std::deque<CachedRow> rows;
};

// Result of resolving a cell coordinate through the cache
enum class CacheCellLookup {
    Found,          // out_tc — <w:tc> node
    RowOutOfRange,  // row is out of table bounds
    ColOutOfRange,  // column is out of row bounds
    Unavailable,    // cache is not used (below threshold / not enough memory) — the caller resolves
                    // the coordinate via the DOM
};

class TableStructureCache {
public:
    mutable std::shared_mutex mutex;

    // Clears the cache completely. Mandatory after any removal / move / reload of DOM nodes
    // outside Table::insert_row/remove_row (otherwise the cache points to a destroyed node). Requires a unique lock
    void clear() noexcept;

    // Cells of some row changed (composition or w:gridSpan): cell indices of all tables
    // are rebuilt lazily on the next access. No lock needed
    void note_cells_changed() noexcept {
        m_cell_generation.fetch_add(1, std::memory_order_relaxed);
    }

    // ——— Methods with their own locking (or without it) ———

    // Lock-free hint: the table may be in the cache (mirror of the slots). false guarantees
    // that the table is not cached only for a single-threaded scenario; for any value the result
    // of the other methods does not depend on the hint
    [[nodiscard]] bool may_contain(pugi::xml_node table) const noexcept {
        const void* key = table.internal_object();
        return m_hint[0].load(std::memory_order_acquire) == key ||
               m_hint[1].load(std::memory_order_acquire) == key;
    }

    // Number of rows of the table from an already built cache without building it; false — the cache for table is unavailable
    // (not in the slots, stale, or busy with a writer). Does not throw
    [[nodiscard]] bool try_row_count(pugi::xml_node table, std::size_t& out_count) const noexcept;

    // Cell (row, col) of table table via the cache: a ready index is read under a shared lock,
    // a missing table cache / row index is built under a unique lock
    [[nodiscard]] CacheCellLookup lookup_cell(pugi::xml_node table,
                                              std::size_t row,
                                              std::size_t col,
                                              pugi::xml_node& out_tc);

    // ——— Below: the caller holds the mutex lock (shared for const methods, unique for the rest) ———

    // Cache of table table if present and consistent with the DOM; otherwise nullptr. O(1) check by edges:
    // the first and last cache rows are the first and last <w:tr> of the table (cache pointers
    // are not dereferenced). In debug builds the whole row chain is additionally checked
    [[nodiscard]] const CachedTable* find(pugi::xml_node table) const noexcept;

    // Cache of table table; rebuilt on mismatch with the DOM, built if absent, but only
    // for tables at least kUncachedRowIndexLimit rows tall. nullptr — cache not used (table
    // below threshold / not enough memory; the caller works via the DOM)
    [[nodiscard]] CachedTable* ensure(pugi::xml_node table) noexcept;

    // Current cell index of the row or nullptr (row outside the cache / not enough memory —
    // the row index remains stale)
    [[nodiscard]] const std::vector<CachedCell>* ensure_row_index(CachedTable& cached,
                                                                  std::size_t row) noexcept;

    // Cell covering logical column col in a built row index; nullptr — column
    // is out of row bounds. The index must be current (ensure_row_index / cell_stamp)
    [[nodiscard]] static const CachedCell* find_cell(const CachedRow& row, std::size_t col) noexcept;

    // Width of cell idx in columns (by the next index entry or row total_cols)
    [[nodiscard]] static std::size_t cell_span(const std::vector<CachedCell>& cells,
                                               const CachedCell& idx,
                                               std::size_t total_cols) noexcept;

private:
    // Cache of table in the slots without DOM check
    [[nodiscard]] CachedTable* slot_of(pugi::xml_node table) noexcept;
    [[nodiscard]] const CachedTable* slot_of(pugi::xml_node table) const noexcept;

    // Cache check against the DOM (see find)
    [[nodiscard]] bool is_consistent(const CachedTable& cached) const noexcept;

    // Cache was built at a different value of the global mutation counter via wrappers without an anchor
    [[nodiscard]] bool outdated_by_untracked() const noexcept;

    // Part of lookup_cell with a unique lock already held
    [[nodiscard]] CacheCellLookup lookup_cell_locked(pugi::xml_node table,
                                                     std::size_t row,
                                                     std::size_t col,
                                                     pugi::xml_node& out_tc) noexcept;

    // Builds the cache of table table in slot slot_idx from the DOM. false — not enough memory (slot reset)
    bool rebuild(std::size_t slot_idx, pugi::xml_node table) noexcept;

    std::array<CachedTable, 2> m_slots; // m_slots[m_mru] — the most recently used table;
                                         // the second slot holds a nested table (cell(r,c).tables()[...])
    std::array<std::atomic<const void*>, 2> m_hint{}; // mirror of m_slots[i].table
    std::size_t m_mru = 0;
    // Cell structure generation: row indices with cell_stamp < generation are rebuilt lazily.
    // Atomic, since note_cells_changed() is called without a lock (including under a shared lock)
    std::atomic<std::uint64_t> m_cell_generation{1};
    // Value of untracked_table_mutation_count() at the time the cache was built (see the class comment)
    std::uint64_t m_untracked_stamp = 0;
};

// Table structure cache of owner doc (nullptr — moved-from Document). Bridge between table.cpp
// and Document::Impl (PIMPL is defined only in document.cpp)
[[nodiscard]] TableStructureCache* table_structure_cache(Document* doc) noexcept;

// Reset of the table structure cache of document doc — see TableStructureCache::clear()
void invalidate_table_structure_cache(Document* doc) noexcept;

// Marks a change in the composition of row cells or their w:gridSpan: for an anchor with an owner — by the
// index generation in its cache; for a wrapper without an anchor — by a global announcement
void note_table_cells_changed(const DocumentAnchor& anchor) noexcept;

// A wrapper without an anchor inserted or removed a table row: all caches built before this
// announcement are unreliable. Called without locks; the counter is process-global
void note_untracked_table_mutation() noexcept;

// Number of note_untracked_table_mutation announcements since process start
[[nodiscard]] std::uint64_t untracked_table_mutation_count() noexcept;

} // namespace ooxpress::detail
