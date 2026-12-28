#include "detail/table_cache.hpp"

#include "ooxpress/export.hpp"

#include <cassert>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <utility>

namespace ooxpress::detail {

namespace {

[[nodiscard]] bool is_row(pugi::xml_node node) noexcept {
    return node && std::strcmp(node.name(), "w:tr") == 0;
}

// Last direct <w:tr> child of the table via the DOM (traversal from the tail — O(1) for a typical table)
[[nodiscard]] pugi::xml_node last_row_in_dom(pugi::xml_node table) noexcept {
    for (pugi::xml_node c = table.last_child(); c; c = c.previous_sibling()) {
        if (is_row(c)) return c;
    }
    return pugi::xml_node{};
}

// The table is large enough for the cache: at least kUncachedRowIndexLimit rows
[[nodiscard]] bool is_cacheable(pugi::xml_node table) noexcept {
    std::size_t rows = 0;
    for ([[maybe_unused]] pugi::xml_node tr : table.children("w:tr")) {
        if (++rows >= kUncachedRowIndexLimit) return true;
    }
    return false;
}

// Counter of table structure mutations via wrappers without an anchor (see the class comment
// TableStructureCache). A function-local static instead of a global variable: no static
// destruction order issues and no DLL boundary problems inside the module
std::atomic<std::uint64_t>& untracked_table_mutations() noexcept {
    static std::atomic<std::uint64_t> counter{0};
    return counter;
}

} // namespace

bool TableStructureCache::outdated_by_untracked() const noexcept {
    return m_untracked_stamp != untracked_table_mutations().load(std::memory_order_relaxed);
}

void TableStructureCache::clear() noexcept {
    for (std::size_t i = 0; i < m_slots.size(); ++i) {
        m_slots[i].rows.clear();
        m_slots[i].table = pugi::xml_node{};
        m_hint[i].store(nullptr, std::memory_order_release);
    }
    m_mru = 0;
}

CachedTable* TableStructureCache::slot_of(pugi::xml_node table) noexcept {
    if (!table) return nullptr;
    for (CachedTable& slot : m_slots) {
        if (slot.table == table) return &slot;
    }
    return nullptr;
}

const CachedTable* TableStructureCache::slot_of(pugi::xml_node table) const noexcept {
    if (!table) return nullptr;
    for (const CachedTable& slot : m_slots) {
        if (slot.table == table) return &slot;
    }
    return nullptr;
}

bool TableStructureCache::is_consistent(const CachedTable& cached) const noexcept {
    if (cached.rows.empty()) return !cached.table.child("w:tr");
    if (cached.rows.front().tr != cached.table.child("w:tr")) return false;
    if (cached.rows.back().tr != last_row_in_dom(cached.table)) return false;

#ifndef NDEBUG
    // Full check: walk the live DOM nodes and compare only pointers with the cache
    pugi::xml_node cur = cached.table.child("w:tr");
    for (const CachedRow& row : cached.rows) {
        assert(cur == row.tr &&
               "TableStructureCache: row list diverged from DOM — invalidate_table_structure_cache() "
               "was not called after a DOM mutation outside Table::insert_row/remove_row");
        cur = cur.next_sibling("w:tr");
    }
    assert(!cur &&
           "TableStructureCache: DOM has rows missing from the cache — invalidate_table_structure_cache() "
           "was not called after a DOM mutation outside Table::insert_row/remove_row");
#endif
    return true;
}

const CachedTable* TableStructureCache::find(pugi::xml_node table) const noexcept {
    // After the cache was built, a wrapper without an anchor changed the rows of some table: the cache is unreliable.
    // Under a shared lock it cannot be cleared — simply report absence, the caller
    // will rebuild the cache under a unique lock (ensure)
    if (outdated_by_untracked()) return nullptr;
    const CachedTable* cached = slot_of(table);
    if (!cached || !is_consistent(*cached)) return nullptr;
    return cached;
}

bool TableStructureCache::rebuild(std::size_t slot_idx, pugi::xml_node table) noexcept {
    CachedTable& slot = m_slots[slot_idx];
    slot.rows.clear();
    slot.table = pugi::xml_node{};
    m_hint[slot_idx].store(nullptr, std::memory_order_release);
    try {
        for (pugi::xml_node tr : table.children("w:tr")) {
            slot.rows.push_back(CachedRow{.tr = tr});
        }
    } catch (...) {
        slot.rows.clear();
        return false;
    }
    slot.table = table;
    m_hint[slot_idx].store(table.internal_object(), std::memory_order_release);
    m_untracked_stamp = untracked_table_mutations().load(std::memory_order_relaxed);
    return true;
}

CachedTable* TableStructureCache::ensure(pugi::xml_node table) noexcept {
    if (!table) return nullptr;
    if (outdated_by_untracked()) {
        // A wrapper without an anchor changed the rows of some table: everything built earlier is unreliable
        clear();
        m_untracked_stamp = untracked_table_mutations().load(std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < m_slots.size(); ++i) {
        CachedTable& slot = m_slots[i];
        if (slot.table != table) continue;
        return is_consistent(slot) ? &slot : (rebuild(i, table) ? &slot : nullptr);
    }
    // Cache a new table only if it is not shorter than the threshold. Check before choosing the victim slot,
    // so that a small table does not evict the cache of another one
    if (!is_cacheable(table)) return nullptr;
    // Build in the least recently used slot — the second slot stays reserved for the nested
    // table (cell(r, c).tables()[...]), which is accessed alternately
    const std::size_t victim = m_mru ^ 1;
    if (!rebuild(victim, table)) return nullptr;
    m_mru = victim;
    return &m_slots[victim];
}

bool TableStructureCache::try_row_count(pugi::xml_node table, std::size_t& out_count) const noexcept {
    // try_to_lock: the method is called from the noexcept getter Table::row_count(); if a writer holds
    // the lock — just count rows via the DOM
    std::shared_lock<SharedMutex> lock(mutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    const CachedTable* cached = find(table);
    if (!cached) return false;
    out_count = cached->rows.size();
    return true;
}

CacheCellLookup TableStructureCache::lookup_cell(pugi::xml_node table,
                                                 std::size_t row,
                                                 std::size_t col,
                                                 pugi::xml_node& out_tc) {
    // 1) A ready row index is read under a shared lock — without writing to the cache
    {
        std::shared_lock<SharedMutex> lock(mutex);
        const CachedTable* cached = find(table);
        if (cached) {
            if (row >= cached->rows.size()) return CacheCellLookup::RowOutOfRange;
            const CachedRow& cached_row = cached->rows[row];
            if (cached_row.cell_stamp == m_cell_generation.load(std::memory_order_relaxed)) {
                const CachedCell* idx = find_cell(cached_row, col);
                if (!idx) return CacheCellLookup::ColOutOfRange;
                out_tc = idx->tc;
                return CacheCellLookup::Found;
            }
        }
    }
    // 2) No table cache or current row index — build under a unique lock
    std::unique_lock<SharedMutex> lock(mutex);
    return lookup_cell_locked(table, row, col, out_tc);
}

CacheCellLookup TableStructureCache::lookup_cell_locked(pugi::xml_node table,
                                                        std::size_t row,
                                                        std::size_t col,
                                                        pugi::xml_node& out_tc) noexcept {
    // A table not in the cache will be cached only if it is not shorter than the threshold
    CachedTable* cached = ensure(table);
    if (!cached) return CacheCellLookup::Unavailable;
    if (row >= cached->rows.size()) return CacheCellLookup::RowOutOfRange;
    if (!ensure_row_index(*cached, row)) return CacheCellLookup::Unavailable;
    const CachedCell* idx = find_cell(cached->rows[row], col);
    if (!idx) return CacheCellLookup::ColOutOfRange;
    out_tc = idx->tc;
    return CacheCellLookup::Found;
}

const std::vector<CachedCell>* TableStructureCache::ensure_row_index(CachedTable& cached,
                                                                     std::size_t row) noexcept {
    if (row >= cached.rows.size()) return nullptr;
    CachedRow& cached_row = cached.rows[row];
    const std::uint64_t generation = m_cell_generation.load(std::memory_order_relaxed);
    if (cached_row.cell_stamp == generation) return &cached_row.cells;
    try {
        std::vector<CachedCell> cells;
        std::size_t col = 0;
        for (pugi::xml_node tc : cached_row.tr.children("w:tc")) {
            cells.push_back(CachedCell{.tc = tc, .start_col = col});
            col += grid_span_of(tc);
        }
        cached_row.total_cols = col;
        cached_row.cells = std::move(cells);
        cached_row.cell_stamp = generation;
        return &cached_row.cells;
    } catch (...) {
        return nullptr; // row index remains stale (cell_stamp != generation)
    }
}

const CachedCell* TableStructureCache::find_cell(const CachedRow& row, std::size_t col) noexcept {
    const std::vector<CachedCell>& cells = row.cells;
    // Last index entry with start_col <= col
    const auto next = std::upper_bound(
        cells.begin(), cells.end(), col,
        [](std::size_t value, const CachedCell& entry) noexcept { return value < entry.start_col; });
    if (next == cells.begin()) return nullptr;
    const CachedCell* candidate = &*std::prev(next);
    const std::size_t end_col = (next != cells.end()) ? next->start_col : row.total_cols;
    return col < end_col ? candidate : nullptr;
}

std::size_t TableStructureCache::cell_span(const std::vector<CachedCell>& cells,
                                           const CachedCell& idx,
                                           std::size_t total_cols) noexcept {
    const CachedCell* next = &idx + 1;
    if (next != cells.data() + cells.size()) return next->start_col - idx.start_col;
    return total_cols - idx.start_col;
}

void note_table_cells_changed(const DocumentAnchor& anchor) noexcept {
    if (TableStructureCache* cache = table_structure_cache(anchor.owner())) {
        cache->note_cells_changed();
        return;
    }
    // Wrapper without an anchor: no way to reach the document cache — announce the change globally
    note_untracked_table_mutation();
}

void note_untracked_table_mutation() noexcept {
    untracked_table_mutations().fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t untracked_table_mutation_count() noexcept {
    return untracked_table_mutations().load(std::memory_order_relaxed);
}

} // namespace ooxpress::detail
