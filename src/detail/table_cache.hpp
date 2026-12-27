#pragma once

// Кэш структуры таблицы: список прямых детей <w:tr> и ленивый индекс ячеек по строкам
// (префиксные суммы w:gridSpan). Хранится в Document::Impl: публичные обёртки Table/TableRow/
// TableCell имеют фиксированный размер (два указателя, см. test_abi_isolation) и собственных
// полей для кэша не имеют.
//
// Без кэша каждый вызов Table::insert_row/remove_row заново собирает список строк таблицы
// (O(n) на вызов — O(n^2) на серию), а Table::cell(r, c) каждый раз доходит до строки и
// сканирует ячейки строки (O(r + c) на вызов — O(n^3) на заполнение n x n).
//
// Кэш строится только там, где он окупается: таблицы высотой меньше kUncachedRowIndexLimit в кэш
// не попадают и разрешаются прямым обходом DOM; для таблицы, которой нет в кэше (подсказка m_hint),
// обход дешевле построения, пока запрошенный индекс строки не дошёл до порога.
//
// Инварианты:
//  - строки и ячейки кэша — указатели на живые узлы DOM. Любое удаление, перемещение или
//    перезагрузка узлов вне Table::insert_row/remove_row обязана сбросить кэш
//    (invalidate_table_structure_cache / Document::Impl::invalidate_dom_caches), иначе кэш
//    укажет на разрушенный узел;
//  - изменение состава ячеек строки или их w:gridSpan отмечается вызовом note_cells_changed():
//    индексы ячеек перестраиваются лениво при следующем обращении к строке;
//  - чтение (const-методы Table::cell / row_count) идёт под shared-блокировкой и ничего не
//    пишет; изменение DOM и кэша в Table::insert_row/remove_row выполняется под unique-блокировкой,
//    чтобы читатель не увидел кэш, разошедшийся с DOM;
//  - m_hint — атомарное зеркало узлов слотов. Читается без блокировки как подсказка «таблица
//    может быть в кэше»; любое решение по ней перепроверяется под блокировкой, поэтому
//    устаревшая подсказка влияет только на выбор пути, но не на результат;
//  - обёртки без якоря (Table(handle) без Document) меняют строки и ячейки напрямую в DOM и до
//    кэша документа добраться не могут. Каждая такая мутация объявляется глобальным счётчиком
//    (note_untracked_table_mutation), а кэш, построенный раньше последнего объявления, считается
//    недостоверным и отбрасывается. Удалённые узлы pugixml не переиспользуются и хранят прежние
//    поля, поэтому обнаружить «мёртвый» узел по его данным нельзя — устаревших записей в кэше
//    не должно быть по построению.

#include "pugixml.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <shared_mutex>
#include <vector>

namespace docxlite {

// Vendored pugixml живет в docxlite_pugi; внутри detail имя pugi — alias (пункт 8 CORRECTIONS.md)
namespace pugi = docxlite_pugi::pugi;
class Document;
} // namespace docxlite

namespace docxlite::detail {

class DocumentAnchor;

// Запросы к строкам с индексом меньше этого порога на таблице, которой нет в кэше, дешевле
// прямого обхода DOM, чем построение кэша; таблицы высотой до порога в кэш не попадают
inline constexpr std::size_t kUncachedRowIndexLimit = 8;

// gridSpan ячейки по сырому узлу <w:tc> (1, если w:gridSpan отсутствует или повреждён) — та же
// логика, что у TableCell::grid_span(), но без создания обёртки (каждая обёртка атомарно
// захватывает якорь)
[[nodiscard]] inline std::size_t grid_span_of(pugi::xml_node tc) noexcept {
    pugi::xml_node gs = tc.child("w:tcPr").child("w:gridSpan");
    return gs ? static_cast<std::size_t>(std::clamp(gs.attribute("w:val").as_int(1), 1, 1024)) : 1;
}

// Ячейка в индексе строки
struct CachedCell {
    pugi::xml_node tc;
    std::size_t start_col = 0; // первая логическая колонка ячейки
};

// Строка таблицы в кэше
struct CachedRow {
    pugi::xml_node tr;
    // Индекс ячеек строки, отсортированный по start_col. Актуален, пока cell_stamp совпадает
    // с текущим поколением TableStructureCache::cell_generation
    std::vector<CachedCell> cells;
    std::size_t total_cols = 0; // всего логических колонок в строке (сумма gridSpan)
    std::uint64_t cell_stamp = 0;
};

// Кэш одной таблицы
struct CachedTable {
    pugi::xml_node table; // пустой узел — слот свободен
    std::deque<CachedRow> rows;
};

// Результат разрешения координаты ячейки через кэш
enum class CacheCellLookup {
    Found,          // out_tc — узел <w:tc>
    RowOutOfRange,  // строка за пределами таблицы
    ColOutOfRange,  // колонка за пределами строки
    Unavailable,    // кэш не используется (ниже порога / не хватило памяти) — вызывающий разрешает
                    // координату по DOM
};

class TableStructureCache {
public:
    mutable std::shared_mutex mutex;

    // Очищает кэш целиком. Обязателен после любого удаления / перемещения / перезагрузки узлов DOM
    // вне Table::insert_row/remove_row (иначе кэш укажет на разрушенный узел). Требует unique-блокировки
    void clear() noexcept;

    // Ячейки какой-либо строки изменились (состав или w:gridSpan): индексы ячеек всех таблиц
    // перестраиваются лениво при следующем обращении. Блокировка не нужна
    void note_cells_changed() noexcept {
        m_cell_generation.fetch_add(1, std::memory_order_relaxed);
    }

    // ——— Методы с собственной блокировкой (или без неё) ———

    // Подсказка без блокировки: таблица может быть в кэше (зеркало слотов). false гарантирует,
    // что кэша таблицы нет только для однопоточного сценария; при любом значении результат
    // остальных методов не зависит от подсказки
    [[nodiscard]] bool may_contain(pugi::xml_node table) const noexcept {
        const void* key = table.internal_object();
        return m_hint[0].load(std::memory_order_acquire) == key ||
               m_hint[1].load(std::memory_order_acquire) == key;
    }

    // Число строк таблицы по готовому кэшу без его построения; false — кэш для table недоступен
    // (нет в слотах, устарел или занят писателем). Не бросает исключений
    [[nodiscard]] bool try_row_count(pugi::xml_node table, std::size_t& out_count) const noexcept;

    // Ячейка (row, col) таблицы table через кэш: готовый индекс читается под shared-блокировкой,
    // недостающий кэш таблицы / индекс строки достраивается под unique-блокировкой
    [[nodiscard]] CacheCellLookup lookup_cell(pugi::xml_node table,
                                              std::size_t row,
                                              std::size_t col,
                                              pugi::xml_node& out_tc);

    // ——— Ниже: вызывающий держит блокировку mutex (shared для const-методов, unique для остальных) ———

    // Кэш таблицы table, если он есть и сходится с DOM; иначе nullptr. Сверка O(1) по краям:
    // первая и последняя строки кэша — первая и последняя <w:tr> таблицы (указатели кэша
    // не разыменовываются). В отладочных сборках дополнительно проверяется вся цепочка строк
    [[nodiscard]] const CachedTable* find(pugi::xml_node table) const noexcept;

    // Кэш таблицы table; при расхождении с DOM перестраивается, при отсутствии — строится, но только
    // для таблиц высотой не меньше kUncachedRowIndexLimit. nullptr — кэш не используется (таблица
    // ниже порога / не хватило памяти; вызывающий работает по DOM)
    [[nodiscard]] CachedTable* ensure(pugi::xml_node table) noexcept;

    // Актуальный индекс ячеек строки или nullptr (строка вне кэша / не хватило памяти —
    // индекс строки остаётся устаревшим)
    [[nodiscard]] const std::vector<CachedCell>* ensure_row_index(CachedTable& cached,
                                                                  std::size_t row) noexcept;

    // Ячейка, покрывающая логическую колонку col, в построенном индексе строки; nullptr — колонка
    // за пределами строки. Индекс обязан быть актуальным (ensure_row_index / cell_stamp)
    [[nodiscard]] static const CachedCell* find_cell(const CachedRow& row, std::size_t col) noexcept;

    // Ширина ячейки idx в колонках (по следующей записи индекса или total_cols строки)
    [[nodiscard]] static std::size_t cell_span(const std::vector<CachedCell>& cells,
                                               const CachedCell& idx,
                                               std::size_t total_cols) noexcept;

private:
    // Кэш table в слотах без сверки с DOM
    [[nodiscard]] CachedTable* slot_of(pugi::xml_node table) noexcept;
    [[nodiscard]] const CachedTable* slot_of(pugi::xml_node table) const noexcept;

    // Сверка кэша с DOM (см. find)
    [[nodiscard]] bool is_consistent(const CachedTable& cached) const noexcept;

    // Кэш построен при другом значении глобального счётчика мутаций через обёртки без якоря
    [[nodiscard]] bool outdated_by_untracked() const noexcept;

    // Часть lookup_cell при уже взятой unique-блокировке
    [[nodiscard]] CacheCellLookup lookup_cell_locked(pugi::xml_node table,
                                                     std::size_t row,
                                                     std::size_t col,
                                                     pugi::xml_node& out_tc) noexcept;

    // Строит кэш таблицы table в слоте slot_idx по DOM. false — не хватило памяти (слот сброшен)
    bool rebuild(std::size_t slot_idx, pugi::xml_node table) noexcept;

    std::array<CachedTable, 2> m_slots; // m_slots[m_mru] — последняя использованная таблица;
                                         // второй слот держит вложенную таблицу (cell(r,c).tables()[...])
    std::array<std::atomic<const void*>, 2> m_hint{}; // зеркало m_slots[i].table
    std::size_t m_mru = 0;
    // Поколение структуры ячеек: индексы строк с cell_stamp < поколения перестраиваются лениво.
    // Атомарный, так как note_cells_changed() вызывается без блокировки (в т.ч. под shared)
    std::atomic<std::uint64_t> m_cell_generation{1};
    // Значение untracked_table_mutation_count() на момент постройки кэша (см. класс-комментарий)
    std::uint64_t m_untracked_stamp = 0;
};

// Кэш структуры таблиц владельца doc (nullptr — перемещённый Document). Мост между table.cpp
// и Document::Impl (PIMPL определён только в document.cpp)
[[nodiscard]] TableStructureCache* table_structure_cache(Document* doc) noexcept;

// Сброс кэша структуры таблиц документа doc — см. TableStructureCache::clear()
void invalidate_table_structure_cache(Document* doc) noexcept;

// Отмечает изменение состава ячеек строки или их w:gridSpan: у якоря с владельцем — поколением
// индексов в его кэше; у обёртки без якоря — глобальным объявлением
void note_table_cells_changed(const DocumentAnchor& anchor) noexcept;

// Обёртка без якоря вставила или удалила строку таблицы: все кэши, построенные раньше этого
// объявления, недостоверны. Вызывается без блокировок; счётчик глобальный для процесса
void note_untracked_table_mutation() noexcept;

// Число объявлений note_untracked_table_mutation с начала работы процесса
[[nodiscard]] std::uint64_t untracked_table_mutation_count() noexcept;

} // namespace docxlite::detail
