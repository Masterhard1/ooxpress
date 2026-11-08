#pragma once

#include "docxlite/export.hpp"
#include "docxlite/types.hpp"
#include "pugixml.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace docxlite::detail {

// Мост между непрозрачным дескриптором публичного API (XmlNodeHandle) и pugi::xml_node
[[nodiscard]] inline XmlNodeHandle to_handle(pugi::xml_node node) noexcept {
    return XmlNodeHandle{node.internal_object()};
}

[[nodiscard]] inline pugi::xml_node to_node(XmlNodeHandle handle) noexcept {
    return pugi::xml_node{static_cast<pugi::xml_node_struct*>(handle.internal_ptr)};
}

// C++20 концепт для арифметических типов (целых и вещественных)
template <typename T>
concept Arithmetic = std::integral<T> || std::floating_point<T>;

// C++20 концепт для функций ранжирования XML-тегов по XSD-последовательностям
template <typename Fn>
concept TagRanker = std::regular_invocable<Fn, const char*> &&
                    std::convertible_to<std::invoke_result_t<Fn, const char*>, int>;

// Конвертация единиц измерения ECMA-376 (inline noexcept для переносимости между GCC/Clang/MSVC)
template <Arithmetic T>
inline long long pt_to_twip(T pt) noexcept {
    return static_cast<long long>(std::round(static_cast<double>(pt) * 20.0));
}

inline double twip_to_pt(long long twip) noexcept {
    return static_cast<double>(twip) / 20.0;
}

template <Arithmetic T>
inline long long px_to_emu(T px) noexcept {
    return static_cast<long long>(std::round(static_cast<double>(px) * 9525.0));
}

inline double emu_to_px(long long emu) noexcept {
    return static_cast<double>(emu) / 9525.0;
}

template <Arithmetic T>
inline long long pt_to_emu(T pt) noexcept {
    return static_cast<long long>(std::round(static_cast<double>(pt) * 12700.0));
}

inline double emu_to_pt(long long emu) noexcept {
    return static_cast<double>(emu) / 12700.0;
}

template <Arithmetic T>
inline long long pt_to_eighth_pt(T pt) noexcept {
    return static_cast<long long>(std::round(static_cast<double>(pt) * 8.0));
}

template <Arithmetic T>
inline long long pct_to_fiftieths(T pct) noexcept {
    return static_cast<long long>(std::round(static_cast<double>(pct) * 50.0));
}

inline double fiftieths_to_pct(long long val) noexcept {
    return static_cast<double>(val) / 50.0;
}

// Обобщенная сортировка дочерних узлов DOM-дерева с проверкой концепта TagRanker
template <TagRanker RankFn>
inline void sort_children_by_rank(pugi::xml_node parent, RankFn rank_fn) {
    if (!parent) return;
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = parent.first_child(); c; c = c.next_sibling()) {
        children.push_back(c);
    }
    if (children.size() <= 1) return;
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return rank_fn(a.name()) < rank_fn(b.name());
    });
    for (pugi::xml_node c : children) {
        parent.append_move(c);
    }
}

// Потокобезопасные генераторы уникальных ID для объектов DrawingML (wp:docPr) и закладок (w:bookmarkStart)
[[nodiscard]] std::size_t generate_unique_drawing_id() noexcept;
[[nodiscard]] int generate_unique_bookmark_id() noexcept;

// Строковые и конверсионные утилиты
[[nodiscard]] std::string_view clean_hex(std::string_view hex) noexcept;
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
pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* name);

pugi::xml_node ensure_pPr(pugi::xml_node p);
pugi::xml_node ensure_rPr(pugi::xml_node r);
pugi::xml_node ensure_tcPr(pugi::xml_node tc);
pugi::xml_node ensure_trPr(pugi::xml_node tr);
pugi::xml_node ensure_tblPr(pugi::xml_node tbl);
pugi::xml_node ensure_tblGrid(pugi::xml_node tbl);

[[nodiscard]] bool check_openxml_toggle(pugi::xml_node node) noexcept;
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

// Сериализация XML и вспомогательные функции документа
struct StringXmlWriter : pugi::xml_writer {
    std::string xml;
    void write(const void* data, size_t size) override {
        xml.append(static_cast<const char*>(data), size);
    }
};

[[nodiscard]] std::string serialize_xml_doc(const pugi::xml_document& doc, std::size_t reserve_bytes = 4096);
void collect_math_text(pugi::xml_node node, std::string& out);
[[nodiscard]] bool uses_list_numbering(const pugi::xml_document& doc);
[[nodiscard]] bool uses_dynamic_fields(const pugi::xml_document& doc);

} // namespace docxlite::detail