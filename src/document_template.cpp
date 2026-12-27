// Шаблонизатор: replace_text/replace_all, табличный Mail-Merge и render_template
// (подстановка {{...}}-плейсхолдеров, включая DrawingML/VML).
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace docxlite {

using namespace detail;

namespace {

// Однопроходная замена списка плейсхолдеров в строке: все вхождения собираются по позициям
// ИСХОДНОЙ строки (как в Paragraph::replace_all), а собранная строка формируется за один
// проход. Подставленные значения никогда не сканируются повторно — second-order раскрытие
// «значение {{k1}} содержит {{k2}}» невозможно независимо от порядка пар
[[nodiscard]] std::size_t replace_all_pairs_in_string(
    std::string& str,
    std::span<const std::pair<std::string_view, std::string_view>> pairs) {
    if (str.empty() || pairs.empty()) return 0;

    struct MatchEntry {
        std::size_t pos = 0;
        std::size_t length = 0;
        std::size_t pair_index = 0;
    };
    std::vector<MatchEntry> matches;
    for (std::size_t pi = 0; pi < pairs.size(); ++pi) {
        const auto& [ph, repl] = pairs[pi];
        if (ph.empty()) continue;
        // Замена со встроенным NUL не выполняется (плейсхолдер остаётся на месте) — та же
        // семантика, что и в Paragraph::replace_all
        if (repl.find('\0') != std::string_view::npos) continue;
        std::size_t search_pos = 0;
        while ((search_pos = str.find(ph, search_pos)) != std::string::npos) {
            matches.push_back(MatchEntry{.pos = search_pos, .length = ph.size(), .pair_index = pi});
            search_pos += ph.size();
        }
    }
    if (matches.empty()) return 0;

    std::sort(matches.begin(), matches.end(), [](const MatchEntry& a, const MatchEntry& b) {
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.length > b.length;
    });

    std::string result;
    result.reserve(str.size());
    std::size_t current_end = 0;
    std::size_t copy_pos = 0;
    std::size_t count = 0;
    for (const auto& m : matches) {
        if (m.pos < current_end) continue; // пересекается с уже принятым матчем
        result.append(str, copy_pos, m.pos - copy_pos);
        result.append(pairs[m.pair_index].second);
        copy_pos = m.pos + m.length;
        current_end = copy_pos;
        ++count;
    }
    result.append(str, copy_pos, str.size() - copy_pos);
    str = std::move(result);
    return count;
}

// Безопасная итеративная замена плейсхолдеров в DrawingML (<a:t>) и VML (<v:textpath string="..."/>) без XPath
[[nodiscard]] bool is_inside_cloned_row(pugi::xml_node node,
                                        const std::unordered_set<const void*>& cloned_rows) noexcept {
    if (cloned_rows.empty()) return false;
    for (pugi::xml_node cur = node; cur; cur = cur.parent()) {
        if (std::strcmp(cur.name(), "w:tr") == 0 && cloned_rows.contains(cur.internal_object())) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::size_t replace_in_drawing_and_vml(
    pugi::xml_node root,
    std::span<const std::pair<std::string_view, std::string_view>> pairs,
    const std::unordered_set<const void*>* skip_rows = nullptr) {
    if (!root || pairs.empty()) return 0;
    std::size_t count = 0;

    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (skip_rows && is_inside_cloned_row(cur, *skip_rows)) return;
        std::string_view name = cur.name();
        if (name == "a:t") {
            std::string val = cur.child_value();
            const std::size_t c = replace_all_pairs_in_string(val, pairs);
            if (c > 0) {
                count += c;
                cur.text().set(val.c_str());
            }
        } else if (name == "v:textpath") {
            if (pugi::xml_attribute attr = cur.attribute("string")) {
                std::string val = attr.as_string();
                const std::size_t c = replace_all_pairs_in_string(val, pairs);
                if (c > 0) {
                    count += c;
                    attr.set_value(val.c_str());
                }
            }
        }
    });

    return count;
}

[[nodiscard]] std::string coalesce_and_extract_row_text(pugi::xml_node tr, const detail::DocumentAnchor& anchor) {
    std::string result;
    for (pugi::xml_node tc : tr.children("w:tc")) {
        for (pugi::xml_node p : tc.children("w:p")) {
            Paragraph para(to_handle(p), anchor);
            para.coalesce_runs();
            result += para.text();
            result += '\n';
        }
    }
    return result;
}

// Перегенерирует уникальные ID в клонированной строке таблицы: wp:docPr/@id, pic:cNvPr/@id
// и пары w:bookmarkStart/w:bookmarkEnd. Без этого все копии строки содержат одинаковые ID
// drawing-объектов и закладок, и Word считает документ повреждённым.
void regenerate_cloned_row_ids(pugi::xml_node tr, const detail::DocumentAnchor& anchor) {
    if (!tr) return;
    Document* doc = detail::anchor_get_owner(anchor.raw_block());

    // Старый id закладки -> новый (для согласованного обновления bookmarkEnd)
    std::unordered_map<std::string, std::string> bookmark_id_map;

    for_each_descendant(tr, [&](pugi::xml_node cur) {
        std::string_view name = cur.name();
        if (name == "wp:docPr" || name == "pic:cNvPr") {
            const std::size_t uid = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
            ensure_attr(cur, "id").set_value(static_cast<unsigned long long>(uid));
        } else if (name == "w:bookmarkStart") {
            pugi::xml_attribute old_id = cur.attribute("w:id");
            if (!old_id) return;
            const int new_id = doc ? doc->next_bookmark_id() : generate_unique_bookmark_id();
            bookmark_id_map[old_id.as_string()] = std::to_string(new_id);
            ensure_attr(cur, "w:id").set_value(new_id);
        }
    });

    if (!bookmark_id_map.empty()) {
        for_each_descendant(tr, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "w:bookmarkEnd") != 0) return;
            pugi::xml_attribute old_id = cur.attribute("w:id");
            if (!old_id) return;
            if (auto it = bookmark_id_map.find(old_id.as_string()); it != bookmark_id_map.end()) {
                ensure_attr(cur, "w:id").set_value(it->second.c_str());
            }
        });
    }
}

[[nodiscard]] std::size_t replace_in_table_rows(
    std::span<const pugi::xml_node> rows,
    std::string_view open_tag,
    std::string_view close_tag,
    const TemplateRowData& row_data,
    const std::unordered_map<std::string, std::string>* global_fallbacks,
    const detail::DocumentAnchor& anchor) {
    std::size_t count = 0;

    std::vector<std::string> braced_storage;
    braced_storage.reserve(row_data.size() + (global_fallbacks ? global_fallbacks->size() : 0));

    std::vector<std::pair<std::string_view, std::string_view>> primary_pairs;
    primary_pairs.reserve(row_data.size() + (global_fallbacks ? global_fallbacks->size() : 0));

    std::vector<std::pair<std::string_view, std::string_view>> fallback_prefix_pairs;
    StringSet seen_braced_keys;

    for (const auto& [key, val] : row_data) {
        if (key.empty()) continue;
        if (key.starts_with("{{") && key.ends_with("}}")) {
            primary_pairs.emplace_back(key, val);
            seen_braced_keys.insert(key);
        } else {
            braced_storage.push_back(std::format("{{{{{}}}}}", key));
            primary_pairs.emplace_back(braced_storage.back(), val);
            seen_braced_keys.insert(braced_storage.back());
            if (key.front() == '$' || key.front() == '%' || key.front() == '@') {
                fallback_prefix_pairs.emplace_back(key, val);
            }
        }
    }

    if (global_fallbacks) {
        for (const auto& [gkey, gval] : *global_fallbacks) {
            if (gkey.empty() || seen_braced_keys.contains(gkey)) continue;
            primary_pairs.emplace_back(gkey, gval);
        }
    }

    std::vector<std::pair<std::string_view, std::string_view>> tag_cleanup_pairs;
    if (!open_tag.empty()) tag_cleanup_pairs.emplace_back(open_tag, "");
    if (!close_tag.empty()) tag_cleanup_pairs.emplace_back(close_tag, "");

    // Основные и fallback-подстановки передаются ЕДИНЫМ списком в один вызов replace_all:
    // матчинг идёт по позициям исходного текста (Paragraph::replace_all и
    // replace_all_pairs_in_string), поэтому значение, подставленное для одного ключа,
    // не сканируется повторно — second-order injection («{{email}}» = «ceo@domain.com»,
    // «@domain» = «INJECTED» => «ceoINJECTED.com») невозможна. В абзаце могут соседствовать
    // и {{key}}, и $key — срабатывание одного не отменяет другое, оба матчатся независимо
    std::vector<std::pair<std::string_view, std::string_view>> substitution_pairs;
    substitution_pairs.reserve(primary_pairs.size() + fallback_prefix_pairs.size());
    substitution_pairs.insert(substitution_pairs.end(), primary_pairs.begin(), primary_pairs.end());
    substitution_pairs.insert(substitution_pairs.end(), fallback_prefix_pairs.begin(), fallback_prefix_pairs.end());

    for (pugi::xml_node tr : rows) {
        for (pugi::xml_node p_node : collect_descendant_paragraphs(tr)) {
            Paragraph para(to_handle(p_node), anchor);
            if (!tag_cleanup_pairs.empty()) {
                (void)para.replace_all(tag_cleanup_pairs);
            }
            if (!substitution_pairs.empty()) {
                count += para.replace_all(substitution_pairs);
            }
        }
        // Данные строки подставляются и в текст DrawingML/VML (надписи, WordArt),
        // который не является содержимым абзацев.
        if (!substitution_pairs.empty()) {
            count += replace_in_drawing_and_vml(tr, substitution_pairs);
        }

        for (pugi::xml_node tc : tr.children("w:tc")) {
            if (pugi::xml_node tcPr = tc.child("w:tcPr")) {
                sort_tcPr(tcPr);
            }
            if (!tc.last_child() || std::strcmp(tc.last_child().name(), "w:p") != 0) {
                tc.append_child("w:p");
            }
        }
        if (pugi::xml_node trPr = tr.child("w:trPr")) {
            sort_trPr(trPr);
        }
    }
    return count;
}

// Безопасный рекурсивный обход таблиц без кеширования удаляемых вложенных <w:tbl> (защита от Heap UAF)
[[nodiscard]] std::size_t process_table_mail_merge_in_node(
    pugi::xml_node node,
    std::string_view open_tag,
    std::string_view close_tag,
    std::span<const TemplateRowData> rows_data,
    const std::unordered_map<std::string, std::string>* global_fallbacks,
    std::unordered_set<const void*>* out_cloned_rows,
    const detail::DocumentAnchor& anchor,
    std::size_t depth = 0) {
    if (!node || depth >= kMaxDomDepth) return 0;

    std::size_t total_cloned_rows = 0;

    if (std::strcmp(node.name(), "w:tbl") == 0) {
        pugi::xml_node tbl = node;
        for (pugi::xml_node tr = tbl.child("w:tr"); tr;) {
            const std::string row_text = coalesce_and_extract_row_text(tr, anchor);
            const std::size_t open_pos = row_text.find(open_tag);
            if (open_pos == std::string::npos) {
                tr = tr.next_sibling("w:tr");
                continue;
            }

            pugi::xml_node end_tr;
            if (row_text.find(close_tag, open_pos + open_tag.size()) != std::string::npos) {
                end_tr = tr;
            } else {
                for (pugi::xml_node scan = tr.next_sibling("w:tr"); scan; scan = scan.next_sibling("w:tr")) {
                    const std::string scan_text = coalesce_and_extract_row_text(scan, anchor);
                    if (scan_text.find(close_tag) != std::string::npos) {
                        end_tr = scan;
                        break;
                    }
                }
            }

            if (!end_tr) {
                tr = tr.next_sibling("w:tr");
                continue;
            }

            std::vector<pugi::xml_node> template_rows;
            for (pugi::xml_node curr = tr;; curr = curr.next_sibling("w:tr")) {
                template_rows.push_back(curr);
                if (curr == end_tr) break;
            }

            pugi::xml_node next_after_block = end_tr.next_sibling("w:tr");

            for (const auto& item_map : rows_data) {
                std::vector<pugi::xml_node> cloned_group;
                cloned_group.reserve(template_rows.size());

                for (pugi::xml_node tmpl_tr : template_rows) {
                    pugi::xml_node cloned_tr = tbl.insert_copy_before(tmpl_tr, tr);
                    regenerate_cloned_row_ids(cloned_tr, anchor);
                    cloned_group.push_back(cloned_tr);
                    if (out_cloned_rows) {
                        out_cloned_rows->insert(cloned_tr.internal_object());
                    }
                }

                (void)replace_in_table_rows(cloned_group, open_tag, close_tag, item_map, global_fallbacks, anchor);
                total_cloned_rows += cloned_group.size();
            }

            for (pugi::xml_node tmpl_tr : template_rows) {
                // Tombstone удаляемых строк шаблона: обёртки на их узлы становятся невалидными
                anchor_retire_subtree(anchor.raw_block(), tmpl_tr);
                tbl.remove_child(tmpl_tr);
            }

            if (!tbl.child("w:tr")) {
                pugi::xml_node fallback_tr = tbl.append_child("w:tr");
                std::size_t col_count = 1;
                if (pugi::xml_node grid = tbl.child("w:tblGrid")) {
                    std::size_t grid_cols = 0;
                    for ([[maybe_unused]] pugi::xml_node col : grid.children("w:gridCol")) {
                        ++grid_cols;
                    }
                    if (grid_cols > 0) col_count = grid_cols;
                }
                for (std::size_t c = 0; c < col_count; ++c) {
                    fallback_tr.append_child("w:tc").append_child("w:p");
                }
            }

            tr = next_after_block;
        }
    }

    // Рекурсивно спускаемся в дочерние узлы уже после модификации строк текущей таблицы
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        total_cloned_rows += process_table_mail_merge_in_node(
            child, open_tag, close_tag, rows_data, global_fallbacks, out_cloned_rows, anchor, depth + 1);
    }

    return total_cloned_rows;
}

} // namespace

std::string Document::get_text() const {
    std::string text;
    if (!m_impl || !m_impl->m_body) return text;
    collect_block_container_text(m_impl->m_body, self_anchor(), text);
    return text;
}

std::size_t Document::replace_text(std::string_view placeholder, std::string_view replacement) {
    if (!m_impl || placeholder.empty()) return 0;
    std::unordered_map<std::string, std::string> single_map{
        {std::string(placeholder), std::string(replacement)}
    };
    return replace_all(single_map);
}

std::size_t Document::replace_all(const std::unordered_map<std::string, std::string>& replacements) {
    if (!m_impl || replacements.empty()) return 0;

    std::size_t total_replaced = 0;
    std::vector<std::pair<std::string_view, std::string_view>> pairs;
    pairs.reserve(replacements.size());
    for (const auto& [k, v] : replacements) {
        if (!k.empty()) pairs.emplace_back(k, v);
    }
    if (pairs.empty()) return 0;

    auto process_root = [&](pugi::xml_node root) {
        if (!root) return;
        for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
            total_replaced += Paragraph(to_handle(p_node), self_anchor()).replace_all(pairs);
        }
        total_replaced += replace_in_drawing_and_vml(root, pairs);
    };

    process_root(m_impl->m_body);

    for (auto& entry : m_impl->m_header_footers) {
        if (entry.xml_doc) {
            process_root(*entry.xml_doc);
        }
    }

    if (m_impl->m_has_footnotes_doc) {
        process_root(m_impl->m_footnotes_doc);
    }
    if (m_impl->m_has_endnotes_doc) {
        process_root(m_impl->m_endnotes_doc);
    }
    if (m_impl->m_has_comments_doc) {
        process_root(m_impl->m_comments_doc);
    }

    return total_replaced;
}

std::size_t Document::merge_table_rows(std::string_view block_name,
                                       std::span<const TemplateRowData> rows_data) {
    if (!m_impl || block_name.empty()) return 0;
    // Табличный Merge клонирует и удаляет <w:tr> напрямую в DOM — кэш структуры таблиц устаревает
    m_impl->m_table_cache.clear();

    std::string clean_name(block_name);
    if (clean_name.starts_with("{{#") && clean_name.ends_with("}}")) {
        clean_name = clean_name.substr(3, clean_name.size() - 5);
    } else if (clean_name.starts_with("{{") && clean_name.ends_with("}}")) {
        clean_name = clean_name.substr(2, clean_name.size() - 4);
    }

    if (clean_name.empty()) return 0;

    const std::string open_tag = std::format("{{{{#{}}}}}", clean_name);
    const std::string close_tag = std::format("{{{{/{}}}}}", clean_name);

    std::size_t total_cloned = 0;
    if (m_impl->m_body) {
        total_cloned += process_table_mail_merge_in_node(
            m_impl->m_body, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor());
    }
    for (auto& entry : m_impl->m_header_footers) {
        if (entry.xml_doc) {
            total_cloned += process_table_mail_merge_in_node(
                *entry.xml_doc, open_tag, close_tag, rows_data, nullptr, nullptr, self_anchor());
        }
    }
    // Строки шаблона удалены из DOM: сбрасываем кэш структуры таблиц и инкрементируем
    // эпоху DOM (обёртки на удалённые строки/ячейки становятся висячими)
    m_impl->invalidate_dom_caches();
    return total_cloned;
}

std::size_t Document::render_template(
    const std::unordered_map<std::string, std::string>& global_replacements,
    const std::unordered_map<std::string, std::vector<TemplateRowData>>& table_blocks) {
    if (!m_impl) return 0;
    // Табличные блоки клонируют и удаляют <w:tr> напрямую в DOM — кэш структуры таблиц устаревает
    m_impl->m_table_cache.clear();
    std::size_t total_ops = 0;
    std::unordered_set<const void*> cloned_rows;

    // 1. Клонируем табличные блоки с одновременной однопроходной подстановкой полей строки и глобальных полей
    // (предотвращает Second-Order Template Injection, когда данные строки содержат текст вида {{global_key}})
    for (const auto& [block_name, rows] : table_blocks) {
        if (block_name.empty()) continue;
        std::string clean_name(block_name);
        if (clean_name.starts_with("{{#") && clean_name.ends_with("}}")) {
            clean_name = clean_name.substr(3, clean_name.size() - 5);
        } else if (clean_name.starts_with("{{") && clean_name.ends_with("}}")) {
            clean_name = clean_name.substr(2, clean_name.size() - 4);
        }
        if (clean_name.empty()) continue;

        const std::string open_tag = std::format("{{{{#{}}}}}", clean_name);
        const std::string close_tag = std::format("{{{{/{}}}}}", clean_name);

        if (m_impl->m_body) {
            total_ops += process_table_mail_merge_in_node(
                m_impl->m_body, open_tag, close_tag, rows, &global_replacements, &cloned_rows, self_anchor());
        }
        for (auto& entry : m_impl->m_header_footers) {
            if (entry.xml_doc) {
                total_ops += process_table_mail_merge_in_node(
                    *entry.xml_doc, open_tag, close_tag, rows, &global_replacements, &cloned_rows, self_anchor());
            }
        }
    }

    // Строки шаблона удалены из DOM: сбрасываем кэш структуры таблиц и инкрементируем
    // эпоху DOM (обёртки на удалённые строки/ячейки становятся висячими)
    m_impl->invalidate_dom_caches();

    // 2. Выполняем глобальную замену во всех остальных узлах документа, пропуская уже заполненные клонированные строки
    if (!global_replacements.empty()) {
        std::vector<std::pair<std::string_view, std::string_view>> pairs;
        pairs.reserve(global_replacements.size());
        for (const auto& [k, v] : global_replacements) {
            if (!k.empty()) pairs.emplace_back(k, v);
        }
        if (!pairs.empty()) {
            auto process_root = [&](pugi::xml_node root) {
                if (!root) return;
                for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
                    if (!is_inside_cloned_row(p_node, cloned_rows)) {
                        total_ops += Paragraph(to_handle(p_node), self_anchor()).replace_all(pairs);
                    }
                }
                // Клонированные строки уже заполнены данными строки — глобальная замена
                // в их DrawingML/VML не выполняется (защита от Second-Order Template Injection).
                total_ops += replace_in_drawing_and_vml(root, pairs, &cloned_rows);
            };

            process_root(m_impl->m_body);
            for (auto& entry : m_impl->m_header_footers) {
                if (entry.xml_doc) process_root(*entry.xml_doc);
            }
            if (m_impl->m_has_footnotes_doc) process_root(m_impl->m_footnotes_doc);
            if (m_impl->m_has_endnotes_doc)  process_root(m_impl->m_endnotes_doc);
            if (m_impl->m_has_comments_doc)  process_root(m_impl->m_comments_doc);
        }
    }

    return total_ops;
}

} // namespace docxlite
