#include "detail/table_cache.hpp"

#include "docxlite/export.hpp"

#include <cassert>
#include <cstring>
#include <mutex>
#include <utility>

namespace docxlite::detail {

namespace {

[[nodiscard]] bool is_row(pugi::xml_node node) noexcept {
    return node && std::strcmp(node.name(), "w:tr") == 0;
}

// Последний прямой ребёнок <w:tr> таблицы по DOM (обход с хвоста — O(1) для типичной таблицы)
[[nodiscard]] pugi::xml_node last_row_in_dom(pugi::xml_node table) noexcept {
    for (pugi::xml_node c = table.last_child(); c; c = c.previous_sibling()) {
        if (is_row(c)) return c;
    }
    return pugi::xml_node{};
}

// Таблица достаточно велика для кэша: не меньше kUncachedRowIndexLimit строк
[[nodiscard]] bool is_cacheable(pugi::xml_node table) noexcept {
    std::size_t rows = 0;
    for ([[maybe_unused]] pugi::xml_node tr : table.children("w:tr")) {
        if (++rows >= kUncachedRowIndexLimit) return true;
    }
    return false;
}

// Счётчик мутаций структуры таблиц через обёртки без якоря (см. класс-комментарий
// TableStructureCache). Функция-локальный статический вместо глобальной переменной: нет
// порядка разрушения статических объектов и проблем с DLL-границами внутри модуля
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
    // Полная сверка: идём по живым узлам DOM и сравниваем с кэшем только указатели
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
    // После постройки кэша обёртка без якоря меняла строки какой-либо таблицы: кэш недостоверен.
    // Под shared-блокировкой его нельзя сбросить — просто сообщаем об отсутствии, вызывающий
    // перестроит кэш под unique-блокировкой (ensure)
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
        // Обёртка без якоря меняла строки какой-либо таблицы: всё, что построено раньше, недостоверно
        clear();
        m_untracked_stamp = untracked_table_mutations().load(std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < m_slots.size(); ++i) {
        CachedTable& slot = m_slots[i];
        if (slot.table != table) continue;
        return is_consistent(slot) ? &slot : (rebuild(i, table) ? &slot : nullptr);
    }
    // Новую таблицу кэшируем, только если она не ниже порога. Проверяем до выбора слота-жертвы,
    // чтобы маленькая таблица не вытеснила кэш другой
    if (!is_cacheable(table)) return nullptr;
    // Строим в наименее недавно использованном слоте — второй слот при этом остаётся за вложенной
    // таблицей (cell(r, c).tables()[...]), с которой чередуется обращение
    const std::size_t victim = m_mru ^ 1;
    if (!rebuild(victim, table)) return nullptr;
    m_mru = victim;
    return &m_slots[victim];
}

bool TableStructureCache::try_row_count(pugi::xml_node table, std::size_t& out_count) const noexcept {
    // try_to_lock: метод вызывается из noexcept-геттера Table::row_count(); если писатель держит
    // блокировку — просто считаем строки по DOM
    std::shared_lock<std::shared_mutex> lock(mutex, std::try_to_lock);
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
    // 1) Готовый индекс строки читается под shared-блокировкой — без записи в кэш
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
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
    // 2) Кэша таблицы или актуального индекса строки нет — строим под unique-блокировкой
    std::unique_lock<std::shared_mutex> lock(mutex);
    return lookup_cell_locked(table, row, col, out_tc);
}

CacheCellLookup TableStructureCache::lookup_cell_locked(pugi::xml_node table,
                                                        std::size_t row,
                                                        std::size_t col,
                                                        pugi::xml_node& out_tc) noexcept {
    // Таблица, которой нет в кэше, будет закэширована только если она не ниже порога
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
        return nullptr; // индекс строки остаётся устаревшим (cell_stamp != generation)
    }
}

const CachedCell* TableStructureCache::find_cell(const CachedRow& row, std::size_t col) noexcept {
    const std::vector<CachedCell>& cells = row.cells;
    // Последняя запись индекса с start_col <= col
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
    // Обёртка без якоря: до кэша документа не добраться — объявляем об изменении глобально
    note_untracked_table_mutation();
}

void note_untracked_table_mutation() noexcept {
    untracked_table_mutations().fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t untracked_table_mutation_count() noexcept {
    return untracked_table_mutations().load(std::memory_order_relaxed);
}

} // namespace docxlite::detail
