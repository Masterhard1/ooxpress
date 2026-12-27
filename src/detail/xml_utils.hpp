#pragma once

#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "pugixml.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace docxlite::detail {

// Vendored pugixml живет в docxlite_pugi (см. vendor/pugixml/pugixml.hpp); внутри
// docxlite::detail имя pugi — alias на изолированный namespace (CORRECTIONS.md, пункт 8)
namespace pugi = docxlite_pugi::pugi;

// Максимальная глубина обхода дерева XML для защиты от Stack Overflow DoS
inline constexpr std::size_t kMaxDomDepth = 256;

// Мост между непрозрачным дескриптором публичного API (XmlNodeHandle) и pugi::xml_node
[[nodiscard]] inline XmlNodeHandle to_handle(pugi::xml_node node) noexcept {
    return XmlNodeHandle{node.internal_object()};
}

[[nodiscard]] inline pugi::xml_node to_node(XmlNodeHandle handle) noexcept {
    return pugi::xml_node{static_cast<pugi::xml_node_struct*>(handle.internal_ptr)};
}

// Фабрика и обновление владельца для ref-counted якоря DocumentAnchor (без глобальных утечек памяти)
[[nodiscard]] DocumentAnchor create_document_anchor(Document* initial_owner) noexcept;
void anchor_set_owner(AnchorBlock* block, Document* new_owner) noexcept;

// Текущая эпоха DOM документа (см. dom_epoch в AnchorBlock) и её инкремент при структурных удалениях
[[nodiscard]] std::uint64_t anchor_dom_epoch(const AnchorBlock* block) noexcept;
void anchor_bump_dom_epoch(AnchorBlock* block) noexcept;

// Регистрирует все узлы поддерева как удалённые (tombstone с текущей эпохой DOM): обёртки,
// созданные до этого удаления и указывающие на узлы поддерева, становятся невалидными
void anchor_retire_subtree(AnchorBlock* block, pugi::xml_node subtree) noexcept;

// Прозрачный хешер и компаратор C++20 для гетерогенного поиска (Heterogeneous Lookup)
// в std::unordered_set и std::unordered_map без аллокации временных std::string
struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
    [[nodiscard]] std::size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
    [[nodiscard]] std::size_t operator()(const char* s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
};

using StringSet = std::unordered_set<std::string, TransparentStringHash, std::equal_to<>>;

template <typename ValueT>
using StringMap = std::unordered_map<std::string, ValueT, TransparentStringHash, std::equal_to<>>;

// Безопасная кроссплатформенная конвертация std::filesystem::path в UTF-8 std::string
[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& p);

// Безопасное разрешение и нормализация относительного OPC-пути Target относительно базового каталога
// (например, "../customXml/item1.xml" из "word" -> "customXml/item1.xml").
// Возвращает false при попытке выйти за пределы корня архива или при наличии запрещенных символов.
[[nodiscard]] bool resolve_safe_opc_target(std::string_view target,
                                           std::string_view base_dir,
                                           std::string& out_resolved);

// Удобная обертка нормализации OPC-пути (возвращает пустую строку, если путь небезопасен)
[[nodiscard]] std::string normalize_opc_target(std::string_view target, std::string_view default_dir = "word");

// Локаленезависимый парсинг вещественных чисел (игнорирует LC_NUMERIC)
[[nodiscard]] double parse_double_invariant(std::string_view sv, double default_val = 0.0) noexcept;

// C++20 концепт для арифметических типов (целых и вещественных)
template <typename T>
concept Arithmetic = std::integral<T> || std::floating_point<T>;

// C++20 концепт для функций ранжирования XML-тегов по XSD-последовательностям
template <typename Fn>
concept TagRanker = std::regular_invocable<Fn, const char*> &&
                    std::convertible_to<std::invoke_result_t<Fn, const char*>, int>;

// Безопасное масштабирование и округление вещественных величин с защитой от UB при NaN / Infinity / переполнении
[[nodiscard]] inline long long safe_scale_round(double val,
                                                double factor,
                                                long long min_allowed = -1'000'000'000'000LL,
                                                long long max_allowed =  1'000'000'000'000LL) noexcept {
    if (!std::isfinite(val)) return std::clamp(0LL, min_allowed, max_allowed);
    const double scaled = val * factor;
    if (!std::isfinite(scaled)) {
        return (scaled > 0.0) ? max_allowed : min_allowed;
    }
    const double clamped = std::clamp(scaled, static_cast<double>(min_allowed), static_cast<double>(max_allowed));
    return static_cast<long long>(std::llround(clamped));
}

// Конвертация единиц измерения ECMA-376
template <Arithmetic T>
inline long long pt_to_twip(T pt) noexcept {
    return safe_scale_round(static_cast<double>(pt), 20.0);
}

inline double twip_to_pt(long long twip) noexcept {
    return static_cast<double>(twip) / 20.0;
}

// Диапазон геометрии страницы при записи в w:pgSz / w:pgMar (пункты). Сторона страницы — не меньше
// 1 pt, поля и отступы колонтитулов могут быть нулевыми; верхняя граница общая. Схема допускает
// знаковые twips, но Word считает повреждением файл с отрицательными или запредельными значениями
inline constexpr double kMinPageSizePt = 1.0;
inline constexpr double kMinPageMarginPt = 0.0;
inline constexpr double kMaxPageGeometryPt = 100000.0;

// Клампинг длины в пунктах перед записью в w:pgSz / w:pgMar. NaN даёт нижнюю границу диапазона
// (std::clamp оставил бы NaN, и в атрибут ушёл бы 0)
[[nodiscard]] inline double clamp_page_measure_pt(double pt, double min_pt) noexcept {
    return std::isnan(pt) ? min_pt : std::clamp(pt, min_pt, kMaxPageGeometryPt);
}

template <Arithmetic T>
inline long long px_to_emu(T px) noexcept {
    return safe_scale_round(static_cast<double>(px), 9525.0, 0LL, 27'273'042'316'900LL);
}

inline double emu_to_px(long long emu) noexcept {
    return static_cast<double>(emu) / 9525.0;
}

template <Arithmetic T>
inline long long pt_to_emu(T pt) noexcept {
    return safe_scale_round(static_cast<double>(pt), 12700.0, 0LL, 27'273'042'316'900LL);
}

inline double emu_to_pt(long long emu) noexcept {
    return static_cast<double>(emu) / 12700.0;
}

template <Arithmetic T>
inline long long pt_to_eighth_pt(T pt) noexcept {
    return safe_scale_round(static_cast<double>(pt), 8.0, 0LL, 32767LL);
}

template <Arithmetic T>
inline long long pct_to_fiftieths(T pct) noexcept {
    return safe_scale_round(static_cast<double>(pct), 50.0, 0LL, 500000LL);
}

inline double fiftieths_to_pct(long long val) noexcept {
    return static_cast<double>(val) / 50.0;
}

// Итеративный безаллокационный обход всех потомков DOM с защитой от переполнения стека (kMaxDomDepth).
// Посетитель fn(pugi::xml_node) может возвращать void или bool (false = остановить обход).
// Внимание: fn не должен удалять текущий посещаемый узел или его предков во время обхода.
template <typename Fn>
inline void for_each_descendant(pugi::xml_node root, Fn&& fn, std::size_t max_depth = kMaxDomDepth) {
    if (!root) return;

    pugi::xml_node cur = root.first_child();
    std::size_t depth = 1;

    while (cur && cur != root) {
        if constexpr (std::is_convertible_v<std::invoke_result_t<Fn&, pugi::xml_node>, bool>) {
            if (!fn(cur)) return;
        } else {
            fn(cur);
        }

        if (depth < max_depth && cur.first_child()) {
            cur = cur.first_child();
            ++depth;
        } else if (cur.next_sibling()) {
            cur = cur.next_sibling();
        } else {
            while (cur && cur != root && !cur.next_sibling()) {
                cur = cur.parent();
                if (depth > 0) --depth;
            }
            if (cur && cur != root) {
                cur = cur.next_sibling();
            }
        }
    }
}

// Обобщенная сортировка дочерних узлов DOM-дерева с однократным предвычислением рангов
template <TagRanker RankFn>
inline void sort_children_by_rank(pugi::xml_node parent, RankFn rank_fn) {
    if (!parent) return;

    pugi::xml_node first = parent.first_child();
    if (!first || !first.next_sibling()) return;

    bool already_sorted = true;
    int prev_rank = rank_fn(first.name());
    for (pugi::xml_node c = first.next_sibling(); c; c = c.next_sibling()) {
        const int cur_rank = rank_fn(c.name());
        if (cur_rank < prev_rank) {
            already_sorted = false;
            break;
        }
        prev_rank = cur_rank;
    }
    if (already_sorted) return;

    struct RankedNode {
        pugi::xml_node node;
        int rank = 999;
    };

    std::vector<RankedNode> children;
    children.reserve(16);
    for (pugi::xml_node c = first; c; c = c.next_sibling()) {
        children.push_back(RankedNode{c, rank_fn(c.name())});
    }

    std::stable_sort(children.begin(), children.end(), [](const RankedNode& a, const RankedNode& b) noexcept {
        return a.rank < b.rank;
    });
    for (const auto& entry : children) {
        parent.append_move(entry.node);
    }
}

// Быстрый итеративный безаллокационный поиск первого вложенного узла по имени тега (защищен от глубокой рекурсии)
[[nodiscard]] pugi::xml_node find_descendant(pugi::xml_node root, const char* tag_name) noexcept;

// Содержит ли поддерево таблицу <w:tbl> (включая таблицы внутри TextBox). Определяет,
// требуется ли сброс кэша структуры таблиц и инкремент эпохи DOM при удалении поддерева
[[nodiscard]] bool subtree_contains_table(pugi::xml_node root) noexcept;

// Потокобезопасные генераторы уникальных ID для объектов DrawingML и закладок
[[nodiscard]] std::size_t generate_unique_drawing_id() noexcept;
void ensure_min_drawing_id(std::size_t min_id) noexcept;

[[nodiscard]] int generate_unique_bookmark_id() noexcept;
void ensure_min_bookmark_id(int min_id) noexcept;

// Строковые, временные и валидационные утилиты
[[nodiscard]] std::string_view clean_hex(std::string_view hex) noexcept;
[[nodiscard]] std::string sanitize_hex_color(std::string_view hex, std::string_view fallback = "auto");
[[nodiscard]] std::string sanitize_bookmark_name(std::string_view name);
[[nodiscard]] std::string sanitize_media_extension(std::string_view ext);
[[nodiscard]] std::string sanitize_css_font_family(std::string_view font);
[[nodiscard]] bool is_valid_highlight_color(std::string_view val) noexcept;
[[nodiscard]] std::string current_iso8601_utc();
[[nodiscard]] bool ascii_iequals(std::string_view a, std::string_view b) noexcept;
// Ключ в нижнем регистре ASCII для регистронезависимых OPC-путей (ECMA-376 Part 2):
// имена частей контейнера сверяются без учёта регистра (m_removed_archive_files, written_files)
[[nodiscard]] std::string ascii_lower_key(std::string_view s);
[[nodiscard]] std::string_view local_name(std::string_view qname) noexcept;

// Символ недопустим в XML 1.0 (production Char): управляющие C0, кроме \t, \n, \r.
// Такие символы запрещено записывать ни сырыми байтами, ни ссылками &#N; — Word и LibreOffice
// отказываются открывать файл
[[nodiscard]] constexpr bool is_invalid_xml_char(char c) noexcept {
    const auto uc = static_cast<unsigned char>(c);
    return uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r';
}

// Проверяет корректность UTF-8 по RFC 3629 и допустимость кодовых точек в XML 1.0 (Char):
// отвергает переполненные (overlong) последовательности, UTF-16-суррогаты (U+D800..U+DFFF),
// значения > U+10FFFF, усечённые/висячие байты и запрещённые в XML 1.0 не-символы U+FFFE/U+FFFF
[[nodiscard]] bool is_valid_utf8_xml(std::string_view s) noexcept;

// Заменяет невалидные UTF-8 последовательности (суррогаты, усечённые, overlong, > U+10FFFF,
// висячие байты продолжения) и не-символы U+FFFE/U+FFFF на U+FFFD ("\xEF\xBF\xBD")
[[nodiscard]] std::string sanitize_utf8_xml(std::string_view s);

// Дополнительно удаляет управляющие символы C0, недопустимые в XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F)
[[nodiscard]] std::string sanitize_xml_utf8(std::string_view s);

// Записывает строковый атрибут XML с гарантией валидного UTF-8 и без C0-символов
// (без лишних аллокаций на валидном входе)
void set_attr_utf8(pugi::xml_node node, const char* attr_name, std::string_view value);

// Верхние границы размерности таблицы при генерации через add_table():
// 63 колонки — жёсткий предел спецификации Microsoft Word;
// 100 000 строк / 1 000 000 ячеек — защита от OOM при произвольных аргументах (SIZE_MAX и т.п.)
inline constexpr std::size_t kMaxTableColumns = 63;
inline constexpr std::size_t kMaxTableRows = 100'000;
inline constexpr std::size_t kMaxTableCells = 1'000'000;

// Проверяет корректность размеров создаваемой таблицы (1 <= cols <= 63, 1 <= rows <= 100 000,
// rows * cols <= 1 000 000 и совместимость минимального XML-скелета с max_single_part_bytes).
// При нарушении регистрирует ErrorCode::InvalidArgument во владельце документа и возвращает false
[[nodiscard]] bool validate_table_dimensions(std::size_t rows,
                                             std::size_t cols,
                                             const DocumentAnchor& anchor,
                                             const SecurityLimits* limits = nullptr,
                                             std::string_view container_label = {});

// Проверяет текст на встроенный NUL. Узлы DOM хранят C-строки, и запись такого текста молча
// обрезалась бы до первого '\0', поэтому вызывающий метод обязан отклонить вызов, ничего не меняя.
// При наличии NUL регистрирует ErrorCode::InvalidArgument во владельце документа (если якорь
// привязан) и возвращает true; вызывается ДО любых мутаций DOM
bool report_embedded_nul(std::string_view text, const DocumentAnchor& anchor);

// Экранирует &, <, >, ", ' для вставки в текст элемента или значение атрибута.
// Управляющие символы, недопустимые в XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F), удаляются —
// так же ведут себя основные генераторы DOCX; \t, \n, \r допустимы и сохраняются
[[nodiscard]] std::string escape_xml(std::string_view s);
[[nodiscard]] bool needs_xml_space_preserve(std::string_view s) noexcept;

[[nodiscard]] std::string_view symbol_to_utf8(Symbol sym) noexcept;
[[nodiscard]] const char* border_style_to_string(BorderStyle style) noexcept;
[[nodiscard]] BorderStyle string_to_border_style(std::string_view val) noexcept;
[[nodiscard]] const char* theme_color_to_string(ThemeColor color) noexcept;
[[nodiscard]] ThemeColor string_to_theme_color(std::string_view val) noexcept;
[[nodiscard]] const char* section_break_to_string(SectionBreakType type) noexcept;
[[nodiscard]] const char* alignment_to_jc_val(Alignment align) noexcept;
[[nodiscard]] Alignment jc_val_to_alignment(std::string_view val) noexcept;

// Работа с DOM-узлами pugixml
pugi::xml_node ensure_child(pugi::xml_node parent, const char* name);
pugi::xml_node find_child_by_local_name(pugi::xml_node parent, std::string_view expected_local) noexcept;
pugi::xml_node ensure_root_element(pugi::xml_document& doc, const char* default_qname, std::string_view expected_local);
pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* name);

pugi::xml_node ensure_pPr(pugi::xml_node p);
pugi::xml_node ensure_rPr(pugi::xml_node r);
pugi::xml_node ensure_tcPr(pugi::xml_node tc);
pugi::xml_node ensure_trPr(pugi::xml_node tr);
pugi::xml_node ensure_tblPr(pugi::xml_node tbl);
pugi::xml_node ensure_tblGrid(pugi::xml_node tbl);

[[nodiscard]] bool check_openxml_toggle(pugi::xml_node node) noexcept;
// Включение/выключение OpenXML toggle-флага (w:b, w:i, w:titlePg и т.п.).
// enable=true: возвращает существующий узел, СНИМАЯ явный w:val="0"/"false" (из файла Word),
// либо создаёт новый узел; enable=false: удаляет узел целиком.
pugi::xml_node set_toggle_child(pugi::xml_node parent, const char* name, bool enable);
void write_border_node(pugi::xml_node b, const Border& border, bool include_space = true);
void init_table_structure(pugi::xml_node tbl, std::size_t rows, std::size_t cols);

// Сортировка дочерних узлов в строгом соответствии с XSD sequence стандарта ECMA-376
void sort_rPr(pugi::xml_node rPr);
void sort_pPr(pugi::xml_node pPr);
void sort_borders_node(pugi::xml_node bdr);
void sort_cell_margins_node(pugi::xml_node mar);
void sort_tcPr(pugi::xml_node tcPr);
void sort_trPr(pugi::xml_node trPr);
void sort_tblPr(pugi::xml_node tblPr);
void sort_sect_pr(pugi::xml_node sect);
void sort_pg_borders(pugi::xml_node borders);
void sort_settings(pugi::xml_node settings);
void sort_app_props(pugi::xml_node props);

// Сериализация XML и вспомогательные функции документа
struct StringXmlWriter : pugi::xml_writer {
    std::string xml;
    void write(const void* data, size_t size) override {
        xml.append(static_cast<const char*>(data), size);
    }
};

[[nodiscard]] std::string serialize_xml_doc(const pugi::xml_document& doc,
                                            std::size_t reserve_bytes = 4096,
                                            bool pretty_print = false);
void collect_math_text(pugi::xml_node node, std::string& out);
void collect_block_container_text(pugi::xml_node container,
                                  const DocumentAnchor& anchor,
                                  std::string& out,
                                  std::size_t depth = 0);
[[nodiscard]] bool uses_list_numbering(const pugi::xml_node& root) noexcept;
[[nodiscard]] bool uses_dynamic_fields(const pugi::xml_node& root) noexcept;

} // namespace docxlite::detail