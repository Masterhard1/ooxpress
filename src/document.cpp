#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"
#include "detail/table_cache.hpp"
#include "detail/zip_archive.hpp"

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

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace docxlite {

using namespace detail;

namespace {

constexpr std::string_view kMainDocPart = "word/document.xml";

const char* kDefaultStylesXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
    "  <w:docDefaults>\n"
    "    <w:rPrDefault>\n"
    "      <w:rPr>\n"
    "        <w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:eastAsia=\"Calibri\" w:cs=\"Calibri\"/>\n"
    "        <w:sz w:val=\"22\"/>\n"
    "        <w:szCs w:val=\"22\"/>\n"
    "      </w:rPr>\n"
    "    </w:rPrDefault>\n"
    "    <w:pPrDefault/>\n"
    "  </w:docDefaults>\n"
    "  <w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\">\n"
    "    <w:name w:val=\"Normal\"/>\n"
    "    <w:qFormat/>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading1\">\n"
    "    <w:name w:val=\"heading 1\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"40\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading2\">\n"
    "    <w:name w:val=\"heading 2\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"160\" w:after=\"80\"/><w:outlineLvl w:val=\"1\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"32\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading3\">\n"
    "    <w:name w:val=\"heading 3\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"120\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"1F3763\"/><w:sz w:val=\"28\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading4\">\n"
    "    <w:name w:val=\"heading 4\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"100\" w:after=\"40\"/><w:outlineLvl w:val=\"3\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:i/><w:color w:val=\"2F5496\"/><w:sz w:val=\"24\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading5\">\n"
    "    <w:name w:val=\"heading 5\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"80\" w:after=\"40\"/><w:outlineLvl w:val=\"4\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:color w:val=\"2F5496\"/><w:sz w:val=\"22\"/></w:rPr>\n"
    "  </w:style>\n"
    "  <w:style w:type=\"paragraph\" w:styleId=\"Heading6\">\n"
    "    <w:name w:val=\"heading 6\"/>\n"
    "    <w:basedOn w:val=\"Normal\"/>\n"
    "    <w:pPr><w:spacing w:before=\"60\" w:after=\"40\"/><w:outlineLvl w:val=\"5\"/></w:pPr>\n"
    "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:i/><w:color w:val=\"1F3763\"/><w:sz w:val=\"20\"/></w:rPr>\n"
    "  </w:style>\n"
    "</w:styles>";

[[nodiscard]] std::string make_scoped_rel_key(std::string_view part_path, std::string_view rel_id) {
    std::string key;
    key.reserve(part_path.size() + 1 + rel_id.size());
    key.append(part_path);
    key.push_back('|');
    key.append(rel_id);
    return key;
}

[[nodiscard]] std::size_t extract_max_numeric_id(std::string_view s) noexcept {
    std::size_t max_val = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        if (std::isdigit(static_cast<unsigned char>(s[i]))) {
            std::size_t j = i;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) {
                ++j;
            }
            std::size_t val = 0;
            auto [ptr, ec] = std::from_chars(s.data() + i, s.data() + j, val);
            if (ec == std::errc{} && val > max_val) {
                max_val = val;
            }
            i = j;
        } else {
            ++i;
        }
    }
    return max_val;
}

// Ключ для хэш-индексов [Content_Types].xml: Extension/PartName сравниваются регистронезависимо
// (ascii_iequals), поэтому ключ нормализуется в нижний регистр ASCII
[[nodiscard]] std::string ascii_lower_key(std::string_view s) {
    std::string key;
    key.reserve(s.size());
    for (char c : s) {
        key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return key;
}

// Следующее значение int-счётчика ID без знакового переполнения (UB) на враждебном входе
[[nodiscard]] constexpr int next_id_saturating(int current) noexcept {
    return (current < std::numeric_limits<int>::max()) ? current + 1 : current;
}

// Разумные максимумы для принимаемых из файла ID (2^31 - 2):
// - знаковые счётчики (закладки, сноски, концевые сноски, комментарии) не загоняются в насыщение
//   враждебным w:id="2147483647", а при исчерпании диапазона ищут свободный ID по DOM;
// - счётчик docPr/rId (ST_DrawingElementId = xsd:unsignedInt <= UINT32_MAX) не загоняется
//   враждебным id="18446744073709551615" и не выходит за пределы unsignedInt
constexpr int kMaxAcceptedIntId = std::numeric_limits<int>::max() - 1;
constexpr std::size_t kMaxAcceptedDocPrId = static_cast<std::size_t>(kMaxAcceptedIntId);
constexpr std::size_t kMaxDocPrId = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());

constexpr void advance_int_id_counter(int& counter, int observed) noexcept {
    if (observed > 0 && observed < kMaxAcceptedIntId && observed >= counter) {
        counter = observed + 1;
    }
}

constexpr void advance_docpr_id_counter(std::size_t& counter, std::size_t observed) noexcept {
    if (observed > 0 && observed <= kMaxAcceptedDocPrId && observed >= counter) {
        counter = observed + 1;
    }
}

// Первый элементный ребёнок root с одним из двух имён (пустой узел, если такого нет)
[[nodiscard]] pugi::xml_node first_child_named(pugi::xml_node root, const char* a, const char* b) noexcept {
    for (pugi::xml_node c : root.children()) {
        if (std::strcmp(c.name(), a) == 0 || std::strcmp(c.name(), b) == 0) return c;
    }
    return pugi::xml_node{};
}

// Разбирает XML диаграммы (c:chartSpace) в ChartData: заголовок, тип, категории и серии.
// Итеративный обход без рекурсивного XPath (защита от Stack Overflow); невалидный XML даёт пустой ChartData
[[nodiscard]] ChartData parse_chart_xml(const std::string& xml) {
    ChartData cd;
    pugi::xml_document doc;
    if (!doc.load_string(xml.c_str())) return cd;

    if (pugi::xml_node title_node = find_descendant(doc, "c:title")) {
        std::string full_title;
        for_each_descendant(title_node, [&](pugi::xml_node cur) {
            if (std::strcmp(cur.name(), "a:t") == 0) {
                full_title += cur.child_value();
            }
        });
        if (full_title.empty()) {
            if (pugi::xml_node v = find_descendant(title_node, "c:v")) {
                full_title = v.child_value();
            }
        }
        cd.title = std::move(full_title);
    }

    if (find_descendant(doc, "c:lineChart")) cd.type = ChartType::Line;
    else if (find_descendant(doc, "c:pieChart")) cd.type = ChartType::Pie;
    else cd.type = ChartType::Bar;

    bool cats_loaded = false;
    for_each_descendant(doc, [&](pugi::xml_node ser) {
        if (std::strcmp(ser.name(), "c:ser") != 0) return;

        if (!cats_loaded) {
            if (pugi::xml_node cat = ser.child("c:cat")) {
                for_each_descendant(cat, [&](pugi::xml_node v) {
                    if (std::strcmp(v.name(), "c:v") == 0) {
                        cd.categories.push_back(v.child_value());
                    }
                });
                cats_loaded = true;
            }
        }

        ChartSeries cs;
        if (pugi::xml_node tx = ser.child("c:tx")) {
            if (pugi::xml_node v = find_descendant(tx, "c:v")) {
                cs.name = v.child_value();
            }
        }
        if (pugi::xml_node val_node = ser.child("c:val")) {
            for_each_descendant(val_node, [&](pugi::xml_node v) {
                if (std::strcmp(v.name(), "c:v") == 0) {
                    cs.values.push_back(parse_double_invariant(v.child_value(), 0.0));
                }
            });
        }
        cd.series.push_back(std::move(cs));
    });
    return cd;
}

[[nodiscard]] std::string to_word_relative_target(std::string_view resolved_archive_path) {
    if (resolved_archive_path.starts_with("word/")) {
        return std::string(resolved_archive_path.substr(5));
    }
    return std::format("../{}", resolved_archive_path);
}

// Ориентация страницы по <w:pgSz>: явный атрибут w:orient; если он отсутствует — по соотношению
// сторон (сторонние генераторы не всегда пишут w:orient, задавая альбомную страницу как w > h)
[[nodiscard]] PageOrientation orientation_of_pg_sz(pugi::xml_node sz) noexcept {
    if (!sz) return PageOrientation::Portrait;
    if (pugi::xml_attribute orient = sz.attribute("w:orient"); !orient.empty()) {
        return (orient.as_string() == std::string_view("landscape")) ? PageOrientation::Landscape
                                                                     : PageOrientation::Portrait;
    }
    return (sz.attribute("w:h").as_llong(16838) < sz.attribute("w:w").as_llong(11906))
        ? PageOrientation::Landscape
        : PageOrientation::Portrait;
}

[[nodiscard]] std::string mime_type_for_extension(std::string_view ext) {
    if (ascii_iequals(ext, "png"))  return "image/png";
    if (ascii_iequals(ext, "bmp"))  return "image/bmp";
    if (ascii_iequals(ext, "gif"))  return "image/gif";
    if (ascii_iequals(ext, "svg"))  return "image/svg+xml";
    if (ascii_iequals(ext, "tif") || ascii_iequals(ext, "tiff")) return "image/tiff";
    if (ascii_iequals(ext, "emf"))  return "image/x-emf";
    if (ascii_iequals(ext, "wmf"))  return "image/x-wmf";
    if (ascii_iequals(ext, "webp")) return "image/webp";
    return "image/jpeg";
}

void ensure_part_root_namespaces(pugi::xml_node root) {
    if (!root) return;
    auto add_ns = [&](const char* name, const char* val) {
        if (!root.attribute(name)) root.append_attribute(name) = val;
    };
    add_ns("xmlns:w", "http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    add_ns("xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    add_ns("xmlns:m", "http://schemas.openxmlformats.org/officeDocument/2006/math");
    add_ns("xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    add_ns("xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    add_ns("xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    add_ns("xmlns:wps", "http://schemas.microsoft.com/office/word/2010/wordprocessingShape");
    add_ns("xmlns:v", "urn:schemas-microsoft-com:vml");
    add_ns("xmlns:o", "urn:schemas-microsoft-com:office:office");
    add_ns("xmlns:w10", "urn:schemas-microsoft-com:office:word");
    add_ns("xmlns:c", "http://schemas.openxmlformats.org/drawingml/2006/chart");
}

void sanitize_revisions_and_comments_in_node(pugi::xml_node parent, std::size_t depth = 0) noexcept {
    if (!parent || depth >= kMaxDomDepth) return;

    for (pugi::xml_node child = parent.first_child(); child;) {
        pugi::xml_node next = child.next_sibling();
        std::string_view name = child.name();

        if (name == "w:del" || name == "w:moveFrom" ||
            name == "w:moveFromRangeStart" || name == "w:moveFromRangeEnd" ||
            name == "w:moveToRangeStart" || name == "w:moveToRangeEnd" ||
            name == "w:commentRangeStart" || name == "w:commentRangeEnd" ||
            name == "w:commentReference" || name == "w:proofErr" ||
            name.ends_with("Change")) {
            parent.remove_child(child);
            child = next;
            continue;
        }

        if (name == "w:ins" || name == "w:moveTo") {
            sanitize_revisions_and_comments_in_node(child, depth + 1);
            for (pugi::xml_node grand = child.first_child(); grand;) {
                pugi::xml_node gnext = grand.next_sibling();
                parent.insert_move_before(grand, child);
                grand = gnext;
            }
            parent.remove_child(child);
            child = next;
            continue;
        }

        sanitize_revisions_and_comments_in_node(child, depth + 1);

        if (name == "w:r") {
            bool has_content = false;
            for (pugi::xml_node rc : child.children()) {
                if (std::strcmp(rc.name(), "w:rPr") != 0) {
                    has_content = true;
                    break;
                }
            }
            if (!has_content) {
                parent.remove_child(child);
            }
        }

        child = next;
    }
}

[[nodiscard]] std::size_t replace_all_in_string(std::string& str,
                                                std::string_view from,
                                                std::string_view to) {
    if (from.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
        ++count;
    }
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
            bool changed = false;
            for (const auto& [placeholder, replacement] : pairs) {
                const std::size_t c = replace_all_in_string(val, placeholder, replacement);
                if (c > 0) {
                    count += c;
                    changed = true;
                }
            }
            if (changed) {
                cur.text().set(val.c_str());
            }
        } else if (name == "v:textpath") {
            if (pugi::xml_attribute attr = cur.attribute("string")) {
                std::string val = attr.as_string();
                bool changed = false;
                for (const auto& [placeholder, replacement] : pairs) {
                    const std::size_t c = replace_all_in_string(val, placeholder, replacement);
                    if (c > 0) {
                        count += c;
                        changed = true;
                    }
                }
                if (changed) {
                    attr.set_value(val.c_str());
                }
            }
        }
    });

    return count;
}

// Итеративный сбор всех абзацев <w:p> внутри корневого узла (замена рекурсивного XPath ".//w:p")
[[nodiscard]] std::vector<pugi::xml_node> collect_descendant_paragraphs(pugi::xml_node root) {
    std::vector<pugi::xml_node> paras;
    if (!root) return paras;
    for_each_descendant(root, [&](pugi::xml_node cur) {
        if (std::strcmp(cur.name(), "w:p") == 0) {
            paras.push_back(cur);
        }
    });
    return paras;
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

    for (pugi::xml_node tr : rows) {
        for (pugi::xml_node p_node : collect_descendant_paragraphs(tr)) {
            Paragraph para(to_handle(p_node), anchor);
            if (!tag_cleanup_pairs.empty()) {
                (void)para.replace_all(tag_cleanup_pairs);
            }
            if (!primary_pairs.empty()) {
                count += para.replace_all(primary_pairs);
            }
            // Фallback-ключи ($key, %key, @key) обрабатываются независимо: в абзаце могут
            // соседствовать и {{key}}, и $key — срабатывание одного не отменяет другое.
            if (!fallback_prefix_pairs.empty()) {
                count += para.replace_all(fallback_prefix_pairs);
            }
        }
        // Данные строки подставляются и в текст DrawingML/VML (надписи, WordArt),
        // который не является содержимым абзацев.
        if (!primary_pairs.empty()) {
            count += replace_in_drawing_and_vml(tr, primary_pairs);
        }
        if (!fallback_prefix_pairs.empty()) {
            count += replace_in_drawing_and_vml(tr, fallback_prefix_pairs);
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

// Удаляет связь по Id из XML-документа Relationships
void remove_rel_by_id(pugi::xml_document& rels_doc, std::string_view rel_id) {
    if (pugi::xml_node rels = find_child_by_local_name(rels_doc, "Relationships")) {
        for (pugi::xml_node r = rels.first_child(); r;) {
            pugi::xml_node next = r.next_sibling();
            if (local_name(r.name()) == "Relationship" && r.attribute("Id").as_string() == rel_id) {
                rels.remove_child(r);
            }
            r = next;
        }
    }
}

} // namespace

struct Document::Impl {
    Document* m_self = nullptr;
    detail::DocumentAnchor m_active_anchor;

    pugi::xml_document m_doc;
    pugi::xml_node m_body;
    // Кэш завершающей <w:sectPr> — прямого потомка <w:body> (по CT_Body всегда последний ребёнок).
    // Без него линейный поиск sectPr при каждой вставке абзаца даёт O(N^2) на больших документах.
    // Заполняется только в не-const методах (const-геттеры ничего не пишут); сбрасывается при
    // перезагрузке DOM и в любых мутациях списка прямых детей body.
    pugi::xml_node m_sect_pr;
    bool m_sect_pr_cached = false;
    // Кэш структуры таблиц (список <w:tr> + индекс ячеек) для Table::cell/insert_row/remove_row.
    // Содержит указатели на узлы DOM: сбрасывается вместе с кэшем sectPr при перезагрузке DOM
    // и в любых мутациях, удаляющих или перемещающих узлы вне Table::insert_row/remove_row
    // (инварианты — в detail/table_cache.hpp)
    detail::TableStructureCache m_table_cache;
    std::filesystem::path m_source_path;
    std::vector<std::byte> m_source_memory_archive;
    SecurityLimits m_security_limits{};
    bool m_pretty_print_xml = false;
    mutable std::mutex m_error_mutex;
    mutable std::mutex m_io_mutex;
    mutable ErrorInfo m_last_error_info;

    pugi::xml_document m_rels_doc;
    bool m_has_rels_doc = false;

    pugi::xml_document m_content_types_doc;
    bool m_has_content_types_doc = false;

    pugi::xml_document m_settings_doc;
    bool m_has_settings_doc = false;

    pugi::xml_document m_styles_doc;
    bool m_has_styles_doc = false;

    pugi::xml_document m_footnotes_doc;
    bool m_has_footnotes_doc = false;
    std::shared_ptr<pugi::xml_document> m_footnotes_rels_doc;

    pugi::xml_document m_endnotes_doc;
    bool m_has_endnotes_doc = false;
    std::shared_ptr<pugi::xml_document> m_endnotes_rels_doc;

    pugi::xml_document m_comments_doc;
    bool m_has_comments_doc = false;
    std::shared_ptr<pugi::xml_document> m_comments_rels_doc;

    pugi::xml_document m_core_props_doc;
    bool m_has_core_props_doc = false;

    pugi::xml_document m_app_props_doc;
    bool m_has_app_props_doc = false;

    DocProperties m_properties;
    bool m_update_fields_on_open = false;

    struct EmbeddedMedia {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string filename;
        std::string target_in_word;
        std::string archive_path;
        std::string content_type;
        std::string extension;
        std::vector<std::uint8_t> data;
        bool is_lazy_in_source = false;
        bool in_secondary_part = false;
    };

    struct EmbeddedChart {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string target_in_word;
        std::string archive_path;
        std::string xml_content;
        // Разобранные данные диаграммы. xml_content создаётся при загрузке / add_chart() и больше
        // не меняется, поэтому парсинг выполняется один раз; charts() и extract_chart_data() —
        // чистое чтение без повторного load_string и без записи в кэш из const-методов
        ChartData parsed;
        double width_px = 480.0;
        double height_px = 280.0;
        bool in_secondary_part = false;
    };

    struct EmbeddedHyperlink {
        std::string owner_part = std::string(kMainDocPart);
        std::string rel_id;
        std::string url;
        bool in_secondary_part = false;
    };

    struct PartRelationship {
        std::string rel_id;
        std::string type;
        std::string target;
        std::string target_mode;
    };

    struct HeaderFooterEntry {
        bool is_header = true;
        HeaderFooterType type = HeaderFooterType::Default;
        std::string rel_id;
        std::string filename;
        std::string archive_path;
        std::shared_ptr<pugi::xml_document> xml_doc;
        std::shared_ptr<pugi::xml_document> rels_doc;
        std::vector<PartRelationship> part_rels;
    };

    std::vector<EmbeddedMedia> m_media;
    std::vector<EmbeddedChart> m_charts;
    std::vector<EmbeddedHyperlink> m_hyperlinks;
    std::vector<HeaderFooterEntry> m_header_footers;
    std::vector<PartRelationship> m_footnotes_rels;
    std::vector<PartRelationship> m_endnotes_rels;
    std::vector<PartRelationship> m_comments_rels;
    StringSet m_removed_archive_files;
    // Ключи в m_known_rels: "part_path|rId" и (для быстрого поиска из main doc) "rId"
    StringMap<std::string> m_known_rels;
    std::size_t m_next_docpr_id = 100;
    int m_next_bookmark_id = 1;
    int m_next_footnote_id = 1;
    int m_next_endnote_id = 1;
    int m_next_comment_id = 1;
    // Подсказки для линейного поиска свободного ID при насыщении счётчика
    mutable std::size_t m_sat_docpr_hint = 100;
    mutable int m_sat_bookmark_hint = 1;
    mutable int m_sat_footnote_hint = 1;
    mutable int m_sat_endnote_hint = 1;
    mutable int m_sat_comment_hint = 1;
    bool m_different_odd_even = false;

    // Итеративный сбор всех занятых положительных int-ID по элементу/атрибуту во всех частях документа
    void collect_used_int_ids(const char* element_name,
                              const char* attr_name,
                              std::unordered_set<int>& out) const {
        auto scan_root = [&](pugi::xml_node root) {
            if (!root) return;
            for_each_descendant(root, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), element_name) == 0) {
                    const int id = cur.attribute(attr_name).as_int(0);
                    if (id > 0) out.insert(id);
                }
            });
        };
        scan_root(m_body);
        for (const auto& hf : m_header_footers) {
            if (hf.xml_doc) scan_root(*hf.xml_doc);
        }
        if (m_has_footnotes_doc) scan_root(m_footnotes_doc);
        if (m_has_endnotes_doc) scan_root(m_endnotes_doc);
        if (m_has_comments_doc) scan_root(m_comments_doc);
    }

    // Возвращает наименьший свободный положительный int-ID (< INT_MAX) без исключений (для noexcept API)
    [[nodiscard]] int allocate_free_int_id(int& sat_hint,
                                           const char* element_name,
                                           const char* attr_name) const noexcept {
        try {
            std::unordered_set<int> used;
            collect_used_int_ids(element_name, attr_name, used);
            constexpr int kMaxInt = std::numeric_limits<int>::max();
            const int start = std::clamp(sat_hint, 1, kMaxInt - 1);
            for (int cand = start; cand < kMaxInt; ++cand) {
                if (!used.contains(cand)) {
                    sat_hint = (cand < kMaxInt - 1) ? cand + 1 : 1;
                    return cand;
                }
            }
            for (int cand = 1; cand < start; ++cand) {
                if (!used.contains(cand)) {
                    sat_hint = cand + 1;
                    return cand;
                }
            }
            return 1;
        } catch (...) {
            return 1;
        }
    }

    // Возвращает наименьший свободный docPr/rId ID в диапазоне [100, UINT32_MAX] без исключений
    [[nodiscard]] std::size_t allocate_free_docpr_id() const noexcept {
        try {
            std::unordered_set<std::size_t> used;
            auto scan_drawing_root = [&](pugi::xml_node root) {
                if (!root) return;
                for_each_descendant(root, [&](pugi::xml_node cur) {
                    const std::string_view name = cur.name();
                    if (name == "wp:docPr" || name == "pic:cNvPr") {
                        const std::size_t id = cur.attribute("id").as_ullong(0);
                        if (id > 0) used.insert(id);
                    }
                });
            };
            scan_drawing_root(m_body);
            for (const auto& hf : m_header_footers) {
                if (hf.xml_doc) scan_drawing_root(*hf.xml_doc);
            }
            if (m_has_footnotes_doc) scan_drawing_root(m_footnotes_doc);
            if (m_has_endnotes_doc) scan_drawing_root(m_endnotes_doc);
            if (m_has_comments_doc) scan_drawing_root(m_comments_doc);

            for (const auto& m : m_media) {
                used.insert(extract_max_numeric_id(m.rel_id));
                used.insert(extract_max_numeric_id(m.filename));
            }
            for (const auto& c : m_charts) {
                used.insert(extract_max_numeric_id(c.rel_id));
                used.insert(extract_max_numeric_id(c.archive_path));
            }
            for (const auto& hl : m_hyperlinks) {
                used.insert(extract_max_numeric_id(hl.rel_id));
            }
            for (const auto& hf : m_header_footers) {
                used.insert(extract_max_numeric_id(hf.rel_id));
                used.insert(extract_max_numeric_id(hf.filename));
            }

            const std::size_t start = std::clamp<std::size_t>(m_sat_docpr_hint, 100, kMaxDocPrId);
            for (std::size_t cand = start; cand <= kMaxDocPrId; ++cand) {
                if (!used.contains(cand)) {
                    m_sat_docpr_hint = (cand < kMaxDocPrId) ? cand + 1 : 100;
                    return cand;
                }
            }
            for (std::size_t cand = 100; cand < start; ++cand) {
                if (!used.contains(cand)) {
                    m_sat_docpr_hint = cand + 1;
                    return cand;
                }
            }
            return 100;
        } catch (...) {
            return 100;
        }
    }

    pugi::xml_document m_numbering_doc;
    bool m_has_numbering_doc = false;

    void rotate_anchor() noexcept {
        if (m_active_anchor.has_anchor()) {
            anchor_set_owner(m_active_anchor.raw_block(), nullptr);
        }
        m_active_anchor = create_document_anchor(m_self);
    }

    void update_anchor_owner(Document* new_owner) noexcept {
        m_self = new_owner;
        if (m_active_anchor.has_anchor()) {
            anchor_set_owner(m_active_anchor.raw_block(), new_owner);
        }
    }

    // Запись диаграммы по rel_id, archive_path или target_in_word (nullptr — не найдена)
    [[nodiscard]] const EmbeddedChart* find_chart(std::string_view key) const noexcept {
        for (const auto& c : m_charts) {
            if (c.rel_id == key || c.archive_path == key || c.target_in_word == key) return &c;
        }
        return nullptr;
    }

    // Поиск завершающей sectPr с конца списка детей body (O(1) на типичном документе).
    // Не пишет кэш — безопасен для const-методов и noexcept-геттеров
    [[nodiscard]] pugi::xml_node find_sect_pr() const noexcept {
        if (m_sect_pr_cached) return m_sect_pr;
        for (pugi::xml_node c = m_body.last_child(); c; c = c.previous_sibling()) {
            if (std::strcmp(c.name(), "w:sectPr") == 0) return c;
        }
        return pugi::xml_node{};
    }

    // То же с заполнением кэша (в том числе результата «sectPr отсутствует»)
    [[nodiscard]] pugi::xml_node sect_pr() noexcept {
        if (!m_sect_pr_cached) {
            m_sect_pr = find_sect_pr();
            m_sect_pr_cached = true;
        }
        return m_sect_pr;
    }

    // Гарантирует наличие завершающей sectPr: при отсутствии добавляет её в конец body
    [[nodiscard]] pugi::xml_node ensure_sect_pr() {
        if (pugi::xml_node cached = sect_pr()) return cached;
        m_sect_pr = m_body.append_child("w:sectPr");
        m_sect_pr_cached = true;
        return m_sect_pr;
    }

    // Обязателен после любого удаления/перезагрузки узлов body: иначе кэш укажет на разрушенный узел
    void invalidate_sect_pr_cache() noexcept {
        m_sect_pr = pugi::xml_node{};
        m_sect_pr_cached = false;
    }

    // Обязателен после любого удаления/перемещения/перезагрузки узлов DOM вне
    // Table::insert_row/remove_row (тело документа, колонтитулы, Mail Merge): кэш структуры
    // таблиц хранит указатели на узлы <w:tbl>/<w:tr>/<w:tc>
    void invalidate_dom_caches() noexcept {
        invalidate_sect_pr_cache();
        m_table_cache.clear();
    }

    void reset_state();
    void ensure_namespaces();
    void ensure_body_initialized();
    void ensure_styles_initialized();
    // Возвращает numId существующего (или нового) определения списка нужного типа в word/numbering.xml
    int ensure_builtin_list_numid(bool numbered);
    void ensure_footnotes_initialized();
    void ensure_endnotes_initialized();
    void ensure_comments_initialized();
    void refresh_tables_of_contents();
    void purge_unused_resources();
    HeaderFooterEntry* find_owner_header_footer(pugi::xml_node node) noexcept;
    std::string detect_owner_part(pugi::xml_node target_node) const;
    bool register_relationship_for_node(pugi::xml_node target_node,
                                        std::string_view rel_id,
                                        std::string_view type,
                                        std::string_view target,
                                        std::string_view target_mode,
                                        std::string& out_owner_part);
    Header get_or_create_header_for_sect(pugi::xml_node sect, HeaderFooterType type);
    Footer get_or_create_footer_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool has_header_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept;
    bool has_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept;
    bool remove_header_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool remove_footer_for_sect(pugi::xml_node sect, HeaderFooterType type);
    bool load_from_zip_reader(ZipReaderGuard& reader, std::string_view source_label);
    bool write_to_zip_writer(ZipWriterGuard& writer, std::string_view target_label);
    void set_error(ErrorCode code, std::string_view msg, std::string_view target = "", int sys_code = 0) const;
};

Section::Section(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_sect_handle(handle), m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}) {}

void Section::set_page_orientation(PageOrientation orientation) {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    pugi::xml_node sz = ensure_child(sect, "w:pgSz");
    long long w = sz.attribute("w:w").as_llong(11906);
    long long h = sz.attribute("w:h").as_llong(16838);
    if (orientation == PageOrientation::Landscape) {
        if (w < h) std::swap(w, h);
        ensure_attr(sz, "w:orient") = "landscape";
    } else {
        if (w > h) std::swap(w, h);
        ensure_attr(sz, "w:orient") = "portrait";
    }
    ensure_attr(sz, "w:w").set_value(w);
    ensure_attr(sz, "w:h").set_value(h);
    sort_sect_pr(sect);
}

PageOrientation Section::page_orientation() const {
    if (!is_valid()) return PageOrientation::Portrait;
    return orientation_of_pg_sz(to_node(m_sect_handle).child("w:pgSz"));
}

void Section::set_page_size(PageSizePreset preset, PageOrientation orientation) {
    double w = 595.3, h = 841.9;
    switch (preset) {
        case PageSizePreset::A4:        w = 595.3;  h = 841.9;   break;
        case PageSizePreset::A3:        w = 841.9;  h = 1190.55; break;
        case PageSizePreset::A5:        w = 419.5;  h = 595.3;   break;
        case PageSizePreset::Letter:    w = 612.0;  h = 792.0;   break;
        case PageSizePreset::Legal:     w = 612.0;  h = 1008.0;  break;
        case PageSizePreset::Executive: w = 522.0;  h = 756.0;   break;
        case PageSizePreset::Custom:    return;
    }
    set_page_size(w, h, orientation);
}

void Section::set_page_size(double width_pt, double height_pt, PageOrientation orientation) {
    if (!is_valid()) return;
    // Отрицательные, NaN и запредельные значения клампятся в диапазон геометрии страницы
    width_pt = clamp_page_measure_pt(width_pt, kMinPageSizePt);
    height_pt = clamp_page_measure_pt(height_pt, kMinPageSizePt);
    pugi::xml_node sect = to_node(m_sect_handle);
    pugi::xml_node sz = ensure_child(sect, "w:pgSz");
    if (orientation == PageOrientation::Landscape) {
        if (width_pt < height_pt) std::swap(width_pt, height_pt);
        ensure_attr(sz, "w:orient") = "landscape";
    } else {
        if (width_pt > height_pt) std::swap(width_pt, height_pt);
        ensure_attr(sz, "w:orient") = "portrait";
    }
    ensure_attr(sz, "w:w").set_value(pt_to_twip(width_pt));
    ensure_attr(sz, "w:h").set_value(pt_to_twip(height_pt));
    sort_sect_pr(sect);
}

PageSize Section::page_size() const {
    PageSize res;
    if (!is_valid()) return res;
    pugi::xml_node sz = to_node(m_sect_handle).child("w:pgSz");
    if (!sz) return res;
    res.width_pt = twip_to_pt(sz.attribute("w:w").as_llong(11906));
    res.height_pt = twip_to_pt(sz.attribute("w:h").as_llong(16838));
    res.orientation = orientation_of_pg_sz(sz);
    return res;
}

void Section::set_page_margins(PageMarginPreset preset) {
    PageMargins m;
    switch (preset) {
        case PageMarginPreset::Normal:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 72.0, .right_pt = 72.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Narrow:
            m = {.top_pt = 36.0, .bottom_pt = 36.0, .left_pt = 36.0, .right_pt = 36.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Moderate:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 54.0, .right_pt = 54.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Wide:
            m = {.top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 144.0, .right_pt = 144.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0};
            break;
        case PageMarginPreset::Custom:
            return;
    }
    set_page_margins(m);
}

void Section::set_page_margins(const PageMargins& margins) {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    pugi::xml_node mar = ensure_child(sect, "w:pgMar");
    // Отрицательные, NaN и запредельные значения клампятся: поля — в [0 .. kMaxPageGeometryPt] pt
    const auto margin_twips = [](double pt) noexcept {
        return pt_to_twip(clamp_page_measure_pt(pt, kMinPageMarginPt));
    };
    ensure_attr(mar, "w:top").set_value(margin_twips(margins.top_pt));
    ensure_attr(mar, "w:bottom").set_value(margin_twips(margins.bottom_pt));
    ensure_attr(mar, "w:left").set_value(margin_twips(margins.left_pt));
    ensure_attr(mar, "w:right").set_value(margin_twips(margins.right_pt));
    ensure_attr(mar, "w:header").set_value(margin_twips(margins.header_pt));
    ensure_attr(mar, "w:footer").set_value(margin_twips(margins.footer_pt));
    ensure_attr(mar, "w:gutter").set_value(margin_twips(margins.gutter_pt));
    sort_sect_pr(sect);
}

void Section::set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    PageMargins m = page_margins();
    m.top_pt = top_pt;
    m.bottom_pt = bottom_pt;
    m.left_pt = left_pt;
    m.right_pt = right_pt;
    set_page_margins(m);
}

PageMargins Section::page_margins() const {
    PageMargins res;
    if (!is_valid()) return res;
    pugi::xml_node mar = to_node(m_sect_handle).child("w:pgMar");
    if (!mar) return res;
    res.top_pt = twip_to_pt(mar.attribute("w:top").as_llong(1440));
    res.bottom_pt = twip_to_pt(mar.attribute("w:bottom").as_llong(1440));
    res.left_pt = twip_to_pt(mar.attribute("w:left").as_llong(1440));
    res.right_pt = twip_to_pt(mar.attribute("w:right").as_llong(1440));
    res.header_pt = twip_to_pt(mar.attribute("w:header").as_llong(720));
    res.footer_pt = twip_to_pt(mar.attribute("w:footer").as_llong(720));
    res.gutter_pt = twip_to_pt(mar.attribute("w:gutter").as_llong(0));
    return res;
}

void Section::set_columns(int count, double spacing_pt, bool separator_line) {
    ColumnsConfig cfg{
        .count = std::max(1, count),
        .spacing_pt = spacing_pt,
        .separator_line = separator_line,
        .equal_width = true
    };
    set_columns(cfg);
}

void Section::set_columns(const ColumnsConfig& config) {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    pugi::xml_node cols = ensure_child(sect, "w:cols");
    ensure_attr(cols, "w:num").set_value(std::max(1, config.count));
    ensure_attr(cols, "w:space").set_value(pt_to_twip(config.spacing_pt));
    if (config.separator_line) ensure_attr(cols, "w:sep") = "1";
    else cols.remove_attribute("w:sep");
    if (config.equal_width) ensure_attr(cols, "w:equalWidth") = "1";
    else cols.remove_attribute("w:equalWidth");
    sort_sect_pr(sect);
}

ColumnsConfig Section::columns() const {
    ColumnsConfig res;
    if (!is_valid()) return res;
    pugi::xml_node cols = to_node(m_sect_handle).child("w:cols");
    if (!cols) return res;
    // w:sep / w:equalWidth — ST_OnOff атрибуты: допускают "1"/"0", "true"/"false", "on"/"off"
    auto attribute_toggle = [](pugi::xml_attribute a, bool default_val) noexcept {
        if (!a) return default_val;
        std::string_view v = a.as_string();
        if (v.empty()) return default_val;
        return !(v == "0" || v == "false" || v == "off" || v == "none");
    };
    res.count = cols.attribute("w:num").as_int(1);
    res.spacing_pt = twip_to_pt(cols.attribute("w:space").as_llong(720));
    res.separator_line = attribute_toggle(cols.attribute("w:sep"), false);
    res.equal_width = attribute_toggle(cols.attribute("w:equalWidth"), true);
    return res;
}

void Section::set_page_borders(const Border& border, PageBorderOffset offset) {
    set_page_border(BorderPosition::Top, border, offset);
    set_page_border(BorderPosition::Bottom, border, offset);
    set_page_border(BorderPosition::Left, border, offset);
    set_page_border(BorderPosition::Right, border, offset);
}

void Section::set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset) {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    pugi::xml_node pbdr = ensure_child(sect, "w:pgBorders");
    ensure_attr(pbdr, "w:offsetFrom") = (offset == PageBorderOffset::Page) ? "page" : "text";
    const char* tag = "w:top";
    switch (pos) {
        case BorderPosition::Top:     tag = "w:top"; break;
        case BorderPosition::Left:    tag = "w:left"; break;
        case BorderPosition::Bottom:  tag = "w:bottom"; break;
        case BorderPosition::Right:   tag = "w:right"; break;
        case BorderPosition::Between: return;
    }
    pugi::xml_node b = ensure_child(pbdr, tag);
    write_border_node(b, border, /*include_space=*/true);
    sort_pg_borders(pbdr);
    sort_sect_pr(sect);
}

void Section::clear_page_borders() {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    sect.remove_child("w:pgBorders");
    sort_sect_pr(sect);
}

Header Section::header(HeaderFooterType type) {
    Document* doc = document();
    if (!doc || !is_valid()) return Header{};
    pugi::xml_node sect = to_node(m_sect_handle);
    return doc->m_impl->get_or_create_header_for_sect(sect, type);
}

Footer Section::footer(HeaderFooterType type) {
    Document* doc = document();
    if (!doc || !is_valid()) return Footer{};
    pugi::xml_node sect = to_node(m_sect_handle);
    return doc->m_impl->get_or_create_footer_for_sect(sect, type);
}

bool Section::has_header(HeaderFooterType type) const noexcept {
    Document* doc = document();
    if (!doc || !is_valid()) return false;
    return doc->m_impl->has_header_for_sect(to_node(m_sect_handle), type);
}

bool Section::has_footer(HeaderFooterType type) const noexcept {
    Document* doc = document();
    if (!doc || !is_valid()) return false;
    return doc->m_impl->has_footer_for_sect(to_node(m_sect_handle), type);
}

bool Section::remove_header(HeaderFooterType type) {
    Document* doc = document();
    if (!doc || !is_valid()) return false;
    return doc->m_impl->remove_header_for_sect(to_node(m_sect_handle), type);
}

bool Section::remove_footer(HeaderFooterType type) {
    Document* doc = document();
    if (!doc || !is_valid()) return false;
    return doc->m_impl->remove_footer_for_sect(to_node(m_sect_handle), type);
}

void Section::set_different_first_page(bool different) {
    if (!is_valid()) return;
    pugi::xml_node sect = to_node(m_sect_handle);
    set_toggle_child(sect, "w:titlePg", different);
    sort_sect_pr(sect);
}

bool Section::different_first_page() const noexcept {
    if (!is_valid()) return false;
    pugi::xml_node sect = to_node(m_sect_handle);
    return sect && check_openxml_toggle(sect.child("w:titlePg"));
}

// Однопроходный итеративный сборщик неиспользуемых ресурсов OPC (без XPath и O(N^2))
void Document::Impl::purge_unused_resources() {
    if (!m_body) return;
    // Неиспользуемые части колонтитулов уничтожаются вместе со своими таблицами
    m_table_cache.clear();

    StringSet referenced_hf_rids;
    StringSet active_scoped_embeds;
    StringSet active_scoped_charts;
    StringSet active_scoped_links;
    std::unordered_set<int> active_fn_ids;
    std::unordered_set<int> active_en_ids;
    std::unordered_set<int> active_cm_ids;

    // 1. Один итеративный проход по основному документу
    for_each_descendant(m_doc, [&](pugi::xml_node cur) {
        std::string_view name = cur.name();
        if (name == "w:headerReference" || name == "w:footerReference") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                referenced_hf_rids.insert(attr.as_string());
            }
        } else if (name == "a:blip") {
            if (pugi::xml_attribute attr = cur.attribute("r:embed")) {
                active_scoped_embeds.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "v:imagedata") {
            pugi::xml_attribute attr = cur.attribute("r:id");
            if (!attr) attr = cur.attribute("r:embed");
            if (attr) {
                active_scoped_embeds.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "c:chart") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                active_scoped_charts.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "w:hyperlink") {
            if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                active_scoped_links.insert(make_scoped_rel_key(kMainDocPart, attr.as_string()));
            }
        } else if (name == "w:footnoteReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_fn_ids.insert(attr.as_int());
            }
        } else if (name == "w:endnoteReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_en_ids.insert(attr.as_int());
            }
        } else if (name == "w:commentReference") {
            if (pugi::xml_attribute attr = cur.attribute("w:id")) {
                active_cm_ids.insert(attr.as_int());
            }
        }
    });

    // 2. Удаляем неиспользуемые колонтитулы
    std::vector<std::string> candidate_removed_hf_paths;
    for (auto it = m_header_footers.begin(); it != m_header_footers.end();) {
        if (!referenced_hf_rids.contains(it->rel_id)) {
            candidate_removed_hf_paths.push_back(it->archive_path);
            // Записи с разными rId могут разделять одну часть (общий xml_doc). Связи части,
            // накопленные в удаляемой записи, передаём выживающей — иначе они потеряются при save
            for (auto& other : m_header_footers) {
                if (&other != &*it && other.xml_doc && other.xml_doc == it->xml_doc) {
                    other.part_rels.insert(other.part_rels.end(),
                                           std::make_move_iterator(it->part_rels.begin()),
                                           std::make_move_iterator(it->part_rels.end()));
                    break;
                }
            }
            m_removed_archive_files.insert(
                std::format("word/_rels/{}.rels", path_to_utf8(std::filesystem::path(it->filename).filename())));
            if (m_has_rels_doc) {
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            if (m_has_content_types_doc) {
                const std::string part_name = std::format("/{}", it->archive_path);
                pugi::xml_node types = find_child_by_local_name(m_content_types_doc, "Types");
                for (pugi::xml_node o = types.first_child(); o;) {
                    pugi::xml_node next = o.next_sibling();
                    if (local_name(o.name()) == "Override" &&
                        ascii_iequals(part_name, o.attribute("PartName").as_string())) {
                        types.remove_child(o);
                    }
                    o = next;
                }
            }
            it = m_header_footers.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_hf_paths;
    for (const auto& hf : m_header_footers) still_used_hf_paths.insert(hf.archive_path);
    for (const auto& cand : candidate_removed_hf_paths) {
        if (!still_used_hf_paths.contains(cand)) {
            m_removed_archive_files.insert(cand);
        }
    }

    // 3. Удаляем осиротевшие сноски/концевые сноски/комментарии ДО сканирования медиа
    // вторичных частей, чтобы медиафайлы удалённых сносок/комментариев не остались в архиве.
    // Ссылки собираются по всем частям (документ, колонтитулы, сноски, комментарии):
    // комментарий может быть заякорен в колонтитуле или в тексте сноски.
    auto prune_orphaned_notes_and_comments = [&]() -> std::size_t {
        active_fn_ids.clear();
        active_en_ids.clear();
        active_cm_ids.clear();

        auto collect_note_refs = [&](pugi::xml_node root) {
            if (!root) return;
            for_each_descendant(root, [&](pugi::xml_node cur) {
                std::string_view rname = cur.name();
                if (rname == "w:footnoteReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_fn_ids.insert(attr.as_int());
                } else if (rname == "w:endnoteReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_en_ids.insert(attr.as_int());
                } else if (rname == "w:commentReference") {
                    if (pugi::xml_attribute attr = cur.attribute("w:id")) active_cm_ids.insert(attr.as_int());
                }
            });
        };

        collect_note_refs(m_doc);
        for (const auto& hf : m_header_footers) {
            if (hf.xml_doc) collect_note_refs(*hf.xml_doc);
        }
        collect_note_refs(m_footnotes_doc);
        collect_note_refs(m_endnotes_doc);
        collect_note_refs(m_comments_doc);

        std::size_t removed_count = 0;
        if (m_has_footnotes_doc) {
            pugi::xml_node fn_root = m_footnotes_doc.child("w:footnotes");
            for (pugi::xml_node fn = fn_root.child("w:footnote"); fn;) {
                pugi::xml_node next = fn.next_sibling("w:footnote");
                const int id = fn.attribute("w:id").as_int(0);
                if (id > 0 && !active_fn_ids.contains(id)) {
                    fn_root.remove_child(fn);
                    ++removed_count;
                }
                fn = next;
            }
        }
        if (m_has_endnotes_doc) {
            pugi::xml_node en_root = m_endnotes_doc.child("w:endnotes");
            for (pugi::xml_node en = en_root.child("w:endnote"); en;) {
                pugi::xml_node next = en.next_sibling("w:endnote");
                const int id = en.attribute("w:id").as_int(0);
                if (id > 0 && !active_en_ids.contains(id)) {
                    en_root.remove_child(en);
                    ++removed_count;
                }
                en = next;
            }
        }
        if (m_has_comments_doc) {
            pugi::xml_node cm_root = m_comments_doc.child("w:comments");
            for (pugi::xml_node cm = cm_root.child("w:comment"); cm;) {
                pugi::xml_node next = cm.next_sibling("w:comment");
                const int id = cm.attribute("w:id").as_int(0);
                if (!active_cm_ids.contains(id)) {
                    cm_root.remove_child(cm);
                    ++removed_count;
                }
                cm = next;
            }
        }
        return removed_count;
    };
    // Повторяем до фикспоинта: удаление сноски может сделать осиротевшей ссылку внутри неё
    for (int prune_pass = 0; prune_pass < 8 && prune_orphaned_notes_and_comments() > 0; ++prune_pass) {}

    // 4. Собираем активные связи вторичных частей и чистим их part_rels + загруженные rels_doc
    auto scan_secondary_part = [&](std::string_view part_path,
                                   const pugi::xml_node& root,
                                   std::vector<PartRelationship>& part_rels,
                                   const std::shared_ptr<pugi::xml_document>& rels_doc) {
        if (!root) return;
        StringSet local_embeds, local_charts, local_links;
        for_each_descendant(root, [&](pugi::xml_node cur) {
            std::string_view name = cur.name();
            if (name == "a:blip") {
                if (pugi::xml_attribute attr = cur.attribute("r:embed")) {
                    local_embeds.insert(attr.as_string());
                }
            } else if (name == "v:imagedata") {
                pugi::xml_attribute attr = cur.attribute("r:id");
                if (!attr) attr = cur.attribute("r:embed");
                if (attr) local_embeds.insert(attr.as_string());
            } else if (name == "c:chart") {
                if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                    local_charts.insert(attr.as_string());
                }
            } else if (name == "w:hyperlink") {
                if (pugi::xml_attribute attr = cur.attribute("r:id")) {
                    local_links.insert(attr.as_string());
                }
            }
        });

        for (const auto& id : local_embeds) active_scoped_embeds.insert(make_scoped_rel_key(part_path, id));
        for (const auto& id : local_charts) active_scoped_charts.insert(make_scoped_rel_key(part_path, id));
        for (const auto& id : local_links)  active_scoped_links.insert(make_scoped_rel_key(part_path, id));

        std::erase_if(part_rels, [&](const PartRelationship& pr) {
            return !local_embeds.contains(pr.rel_id) &&
                   !local_charts.contains(pr.rel_id) &&
                   !local_links.contains(pr.rel_id);
        });

        // Удаляем осиротевшие image/chart/hyperlink связи из загруженного rels_doc части,
        // чтобы не оставлять битые ссылки на удаленные медиафайлы
        if (rels_doc) {
            if (pugi::xml_node rels = find_child_by_local_name(*rels_doc, "Relationships")) {
                for (pugi::xml_node r = rels.first_child(); r;) {
                    pugi::xml_node next = r.next_sibling();
                    if (local_name(r.name()) == "Relationship") {
                        std::string_view rtype = r.attribute("Type").as_string();
                        std::string_view rid = r.attribute("Id").as_string();
                        if ((rtype.ends_with("/image") && !local_embeds.contains(rid)) ||
                            (rtype.ends_with("/chart") && !local_charts.contains(rid)) ||
                            (rtype.ends_with("/hyperlink") && !local_links.contains(rid))) {
                            rels.remove_child(r);
                        }
                    }
                    r = next;
                }
            }
        }
    };

    for (auto& hf : m_header_footers) {
        if (hf.xml_doc) {
            scan_secondary_part(hf.archive_path, *hf.xml_doc, hf.part_rels, hf.rels_doc);
        }
    }
    if (m_has_footnotes_doc) {
        scan_secondary_part("word/footnotes.xml", m_footnotes_doc, m_footnotes_rels, m_footnotes_rels_doc);
    }
    if (m_has_endnotes_doc) {
        scan_secondary_part("word/endnotes.xml", m_endnotes_doc, m_endnotes_rels, m_endnotes_rels_doc);
    }
    if (m_has_comments_doc) {
        scan_secondary_part("word/comments.xml", m_comments_doc, m_comments_rels, m_comments_rels_doc);
    }

    // 5. Очистка неиспользуемых медиафайлов с учетом области видимости (owner_part, rel_id)
    std::vector<std::string> removed_media_paths;
    for (auto it = m_media.begin(); it != m_media.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_embeds.contains(scoped_key)) {
            removed_media_paths.push_back(it->archive_path);
            if (m_has_rels_doc && !it->in_secondary_part) {
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_media.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_media_paths;
    still_used_media_paths.reserve(m_media.size());
    for (const auto& m : m_media) still_used_media_paths.insert(m.archive_path);
    for (const auto& path : removed_media_paths) {
        if (!still_used_media_paths.contains(path)) {
            m_removed_archive_files.insert(path);
        }
    }

    // 6. Очистка неиспользуемых диаграмм
    std::vector<std::string> removed_chart_paths;
    for (auto it = m_charts.begin(); it != m_charts.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_charts.contains(scoped_key)) {
            removed_chart_paths.push_back(it->archive_path);
            if (m_has_rels_doc && !it->in_secondary_part) {
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_charts.erase(it);
        } else {
            ++it;
        }
    }

    StringSet still_used_chart_paths;
    still_used_chart_paths.reserve(m_charts.size());
    for (const auto& c : m_charts) still_used_chart_paths.insert(c.archive_path);
    for (const auto& path : removed_chart_paths) {
        if (!still_used_chart_paths.contains(path)) {
            m_removed_archive_files.insert(path);
            if (m_has_content_types_doc) {
                const std::string part_name = std::format("/{}", path);
                pugi::xml_node types = find_child_by_local_name(m_content_types_doc, "Types");
                for (pugi::xml_node o = types.first_child(); o;) {
                    pugi::xml_node next = o.next_sibling();
                    if (local_name(o.name()) == "Override" &&
                        ascii_iequals(part_name, o.attribute("PartName").as_string())) {
                        types.remove_child(o);
                    }
                    o = next;
                }
            }
        }
    }

    // 7. Очистка неиспользуемых гиперссылок
    for (auto it = m_hyperlinks.begin(); it != m_hyperlinks.end();) {
        const std::string scoped_key = make_scoped_rel_key(it->owner_part, it->rel_id);
        if (!active_scoped_links.contains(scoped_key)) {
            if (m_has_rels_doc && !it->in_secondary_part) {
                remove_rel_by_id(m_rels_doc, it->rel_id);
            }
            m_known_rels.erase(scoped_key);
            it = m_hyperlinks.erase(it);
        } else {
            ++it;
        }
    }

    // 8. Пересборка быстрых алиасов "rId" (ключи без "part_path|"): снятые scoped-ключи удалены
    // выше, поэтому extract_image_data / extract_chart_data больше не разрешают удалённые связи
    {
        StringMap<std::string> rebuilt_aliases;
        for (const auto& [key, target] : m_known_rels) {
            const std::size_t sep = key.find('|');
            if (sep == std::string::npos) continue;
            if (key.compare(0, sep, kMainDocPart) == 0) {
                rebuilt_aliases.insert_or_assign(key.substr(sep + 1), target);
            } else {
                rebuilt_aliases.emplace(key.substr(sep + 1), target);
            }
        }
        for (const auto& [rid, target] : rebuilt_aliases) {
            m_known_rels.insert_or_assign(rid, target);
        }
    }
}

Document::Impl::HeaderFooterEntry* Document::Impl::find_owner_header_footer(pugi::xml_node node) noexcept {
    if (!node) return nullptr;
    pugi::xml_node root = find_child_by_local_name(node.root(), "hdr");
    if (!root) root = find_child_by_local_name(node.root(), "ftr");
    if (!root) return nullptr;
    for (auto& entry : m_header_footers) {
        if (entry.xml_doc &&
            (find_child_by_local_name(*entry.xml_doc, "hdr") == root ||
             find_child_by_local_name(*entry.xml_doc, "ftr") == root)) {
            return &entry;
        }
    }
    return nullptr;
}

std::string Document::Impl::detect_owner_part(pugi::xml_node target_node) const {
    if (!target_node) return std::string(kMainDocPart);
    pugi::xml_node doc_root = target_node.root();
    if (pugi::xml_node hf_root = find_child_by_local_name(doc_root, "hdr")) {
        for (const auto& entry : m_header_footers) {
            if (entry.xml_doc && find_child_by_local_name(*entry.xml_doc, "hdr") == hf_root) {
                return entry.archive_path;
            }
        }
    }
    if (pugi::xml_node hf_root = find_child_by_local_name(doc_root, "ftr")) {
        for (const auto& entry : m_header_footers) {
            if (entry.xml_doc && find_child_by_local_name(*entry.xml_doc, "ftr") == hf_root) {
                return entry.archive_path;
            }
        }
    }
    if (m_has_footnotes_doc && doc_root == m_footnotes_doc.root()) return "word/footnotes.xml";
    if (m_has_endnotes_doc && doc_root == m_endnotes_doc.root())   return "word/endnotes.xml";
    if (m_has_comments_doc && doc_root == m_comments_doc.root())   return "word/comments.xml";
    return std::string(kMainDocPart);
}

bool Document::Impl::register_relationship_for_node(pugi::xml_node target_node,
                                                    std::string_view rel_id,
                                                    std::string_view type,
                                                    std::string_view target,
                                                    std::string_view target_mode,
                                                    std::string& out_owner_part) {
    out_owner_part = detect_owner_part(target_node);
    m_known_rels[make_scoped_rel_key(out_owner_part, rel_id)] = std::string(target);
    if (out_owner_part == kMainDocPart || !m_known_rels.contains(rel_id)) {
        m_known_rels[std::string(rel_id)] = std::string(target);
    }

    PartRelationship pr{
        .rel_id = std::string(rel_id),
        .type = std::string(type),
        .target = std::string(target),
        .target_mode = std::string(target_mode)
    };

    if (auto* hf = find_owner_header_footer(target_node)) {
        hf->part_rels.push_back(std::move(pr));
        return true;
    }

    if (target_node) {
        pugi::xml_node doc_root = target_node.root();
        if (m_has_footnotes_doc && doc_root == m_footnotes_doc.root()) {
            m_footnotes_rels.push_back(std::move(pr));
            return true;
        }
        if (m_has_endnotes_doc && doc_root == m_endnotes_doc.root()) {
            m_endnotes_rels.push_back(std::move(pr));
            return true;
        }
        if (m_has_comments_doc && doc_root == m_comments_doc.root()) {
            m_comments_rels.push_back(std::move(pr));
            return true;
        }
    }
    return false;
}

Header Document::Impl::get_or_create_header_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");

    for (pugi::xml_node ref : sect.children("w:headerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            std::string_view r_id = ref.attribute("r:id").as_string();
            for (auto& entry : m_header_footers) {
                if (entry.is_header && entry.rel_id == r_id && entry.xml_doc) {
                    pugi::xml_node hdr = ensure_root_element(*entry.xml_doc, "w:hdr", "hdr");
                    ensure_part_root_namespaces(hdr);
                    return Header(to_handle(hdr), m_self->self_anchor());
                }
            }
        }
    }

    const std::size_t uid = m_self->next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = true;
    entry.type = type;
    entry.rel_id = std::format("rIdHdr{}", uid);
    entry.filename = std::format("header{}.xml", uid);
    entry.archive_path = std::format("word/{}", entry.filename);
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node hdr = entry.xml_doc->append_child("w:hdr");
    ensure_part_root_namespaces(hdr);

    m_removed_archive_files.erase(entry.archive_path);
    m_removed_archive_files.erase(std::format("word/_rels/{}.rels", entry.filename));

    pugi::xml_node ref = sect.append_child("w:headerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);

    m_header_footers.push_back(std::move(entry));
    return Header(to_handle(hdr), m_self->self_anchor());
}

Footer Document::Impl::get_or_create_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");

    for (pugi::xml_node ref : sect.children("w:footerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            std::string_view r_id = ref.attribute("r:id").as_string();
            for (auto& entry : m_header_footers) {
                if (!entry.is_header && entry.rel_id == r_id && entry.xml_doc) {
                    pugi::xml_node ftr = ensure_root_element(*entry.xml_doc, "w:ftr", "ftr");
                    ensure_part_root_namespaces(ftr);
                    return Footer(to_handle(ftr), m_self->self_anchor());
                }
            }
        }
    }

    const std::size_t uid = m_self->next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = false;
    entry.type = type;
    entry.rel_id = std::format("rIdFtr{}", uid);
    entry.filename = std::format("footer{}.xml", uid);
    entry.archive_path = std::format("word/{}", entry.filename);
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node ftr = entry.xml_doc->append_child("w:ftr");
    ensure_part_root_namespaces(ftr);

    m_removed_archive_files.erase(entry.archive_path);
    m_removed_archive_files.erase(std::format("word/_rels/{}.rels", entry.filename));

    pugi::xml_node ref = sect.append_child("w:footerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);

    m_header_footers.push_back(std::move(entry));
    return Footer(to_handle(ftr), m_self->self_anchor());
}

bool Document::Impl::has_header_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    for (pugi::xml_node ref : sect.children("w:headerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) return true;
    }
    return false;
}

bool Document::Impl::has_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) const noexcept {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    for (pugi::xml_node ref : sect.children("w:footerReference")) {
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) return true;
    }
    return false;
}

bool Document::Impl::remove_header_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    bool removed = false;
    for (pugi::xml_node ref = sect.child("w:headerReference"); ref;) {
        pugi::xml_node next = ref.next_sibling("w:headerReference");
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            sect.remove_child(ref);
            removed = true;
        }
        ref = next;
    }
    if (removed) {
    }
    return removed;
}

bool Document::Impl::remove_footer_for_sect(pugi::xml_node sect, HeaderFooterType type) {
    if (!sect) return false;
    const char* type_str = (type == HeaderFooterType::FirstPage)
        ? "first"
        : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    bool removed = false;
    for (pugi::xml_node ref = sect.child("w:footerReference"); ref;) {
        pugi::xml_node next = ref.next_sibling("w:footerReference");
        if (std::strcmp(ref.attribute("w:type").as_string(), type_str) == 0) {
            sect.remove_child(ref);
            removed = true;
        }
        ref = next;
    }
    if (removed) {
    }
    return removed;
}

Document::Document() : m_impl(std::make_unique<Impl>()) {
    m_impl->m_self = this;
    create_empty(); // create_empty() сам вызывает reset_state() -> rotate_anchor() ровно 1 раз
}

Document::~Document() {
    if (m_impl) {
        m_impl->update_anchor_owner(nullptr);
    }
}

Document::Document(Document&& other) noexcept : m_impl(std::move(other.m_impl)) {
    if (m_impl) {
        m_impl->update_anchor_owner(this);
    }
}

Document& Document::operator=(Document&& other) noexcept {
    if (this != &other) {
        if (m_impl) {
            m_impl->update_anchor_owner(nullptr);
        }
        m_impl = std::move(other.m_impl);
        if (m_impl) {
            m_impl->update_anchor_owner(this);
        }
    }
    return *this;
}

detail::DocumentAnchor Document::self_anchor() const noexcept {
    return m_impl ? m_impl->m_active_anchor : detail::DocumentAnchor{};
}

// Мост между Table (table.cpp) и Document::Impl: PIMPL определён только в этом файле
detail::TableStructureCache* detail::table_structure_cache(Document* doc) noexcept {
    // moved-from Document (m_impl == nullptr) и документы без Impl кэша не имеют
    return (doc && doc->m_impl) ? &doc->m_impl->m_table_cache : nullptr;
}

void detail::invalidate_table_structure_cache(Document* doc) noexcept {
    if (doc && doc->m_impl) doc->m_impl->m_table_cache.clear();
}

std::size_t Document::next_docpr_id() noexcept {
    if (!m_impl) return 0;
    if (m_impl->m_next_docpr_id <= kMaxDocPrId) {
        const std::size_t id = m_impl->m_next_docpr_id++;
        ensure_min_drawing_id(id);
        return id;
    }
    const std::size_t id = m_impl->allocate_free_docpr_id();
    ensure_min_drawing_id(id);
    return id;
}

int Document::next_bookmark_id() noexcept {
    if (!m_impl) return -1;
    if (m_impl->m_next_bookmark_id < std::numeric_limits<int>::max()) {
        const int id = m_impl->m_next_bookmark_id++;
        ensure_min_bookmark_id(id);
        return id;
    }
    const int id = m_impl->allocate_free_int_id(m_impl->m_sat_bookmark_hint, "w:bookmarkStart", "w:id");
    ensure_min_bookmark_id(id);
    return id;
}

int Document::next_footnote_id() noexcept {
    if (!m_impl) return -1;
    if (m_impl->m_next_footnote_id < std::numeric_limits<int>::max()) {
        return m_impl->m_next_footnote_id++;
    }
    return m_impl->allocate_free_int_id(m_impl->m_sat_footnote_hint, "w:footnote", "w:id");
}

int Document::next_endnote_id() noexcept {
    if (!m_impl) return -1;
    if (m_impl->m_next_endnote_id < std::numeric_limits<int>::max()) {
        return m_impl->m_next_endnote_id++;
    }
    return m_impl->allocate_free_int_id(m_impl->m_sat_endnote_hint, "w:endnote", "w:id");
}

int Document::next_comment_id() noexcept {
    if (!m_impl) return -1;
    if (m_impl->m_next_comment_id < std::numeric_limits<int>::max()) {
        return m_impl->m_next_comment_id++;
    }
    return m_impl->allocate_free_int_id(m_impl->m_sat_comment_hint, "w:comment", "w:id");
}

void Document::set_security_limits(const SecurityLimits& limits) noexcept {
    if (!m_impl) return;
    m_impl->m_security_limits = limits;
}

const SecurityLimits& Document::security_limits() const noexcept {
    static const SecurityLimits kEmptyLimits{};
    return m_impl ? m_impl->m_security_limits : kEmptyLimits;
}

void Document::set_pretty_print_xml(bool enable) noexcept {
    if (!m_impl) return;
    m_impl->m_pretty_print_xml = enable;
}

bool Document::pretty_print_xml() const noexcept {
    return m_impl && m_impl->m_pretty_print_xml;
}

void Document::report_error(ErrorCode code, std::string_view msg) const {
    if (!m_impl) return;
    m_impl->set_error(code, msg);
}

std::string Document::last_error() const {
    if (!m_impl) return "Документ перемещён (moved-from)";
    std::lock_guard<std::mutex> lock(m_impl->m_error_mutex);
    return m_impl->m_last_error_info.message;
}

ErrorCode Document::last_error_code() const noexcept {
    if (!m_impl) return ErrorCode::InvalidArgument;
    // noexcept-метод: mutex::lock() мог бы бросить std::system_error и завершить процесс.
    // Берём мьютекс через try_lock; если он занят потоком, который в этот момент пишет новую
    // ошибку, читаем значение напрямую — гонка даёт лишь устаревший код диагностического геттера
    {
        std::unique_lock<std::mutex> lock(m_impl->m_error_mutex, std::try_to_lock);
        if (lock.owns_lock()) {
            return m_impl->m_last_error_info.code;
        }
    }
    return m_impl->m_last_error_info.code;
}

ErrorInfo Document::last_error_info() const {
    if (!m_impl) {
        return ErrorInfo{.code = ErrorCode::InvalidArgument, .message = "Документ перемещён (moved-from)"};
    }
    std::lock_guard<std::mutex> lock(m_impl->m_error_mutex);
    return m_impl->m_last_error_info;
}

void Document::set_update_fields_on_open(bool enable) noexcept {
    if (!m_impl) return;
    m_impl->m_update_fields_on_open = enable;
}

bool Document::update_fields_on_open() const noexcept {
    return m_impl && m_impl->m_update_fields_on_open;
}

int Document::ensure_list_definition(ListType type) {
    if (!m_impl) return 0;
    return m_impl->ensure_builtin_list_numid(type == ListType::Numbered);
}

bool Document::list_numid_is_numbered(int num_id) const {
    if (!m_impl || num_id <= 0) return false;
    if (m_impl->m_has_numbering_doc) {
        if (pugi::xml_node numbering_root = find_child_by_local_name(m_impl->m_numbering_doc, "numbering")) {
            for (pugi::xml_node num : numbering_root.children("w:num")) {
                if (num.attribute("w:numId").as_int(0) != num_id) continue;
                const std::string_view abstract_id = num.child("w:abstractNumId").attribute("w:val").as_string();
                for (pugi::xml_node abstract_num : numbering_root.children("w:abstractNum")) {
                    if (abstract_num.attribute("w:abstractNumId").as_string() != abstract_id) continue;
                    for (pugi::xml_node lvl : abstract_num.children("w:lvl")) {
                        if (lvl.attribute("w:ilvl").as_int(0) != 0) continue;
                        return !(lvl.child("w:numFmt").attribute("w:val").as_string() == std::string_view("bullet"));
                    }
                    break;
                }
                break;
            }
        }
    }
    // Без numbering.xml дефолтный numbering.xml DocxLite использует numId 1 = bullet, 2 = decimal
    return num_id == 2;
}

void Document::set_properties(const DocProperties& props) {
    if (!m_impl) return;
    auto clean_xml_field = [](std::string& field) {
        bool has_c0 = false;
        for (char c : field) {
            if (is_invalid_xml_char(c)) {
                has_c0 = true;
                break;
            }
        }
        if (has_c0 || !is_valid_utf8_xml(field)) {
            field = sanitize_xml_utf8(field);
        }
    };
    m_impl->m_properties = props;
    auto& p = m_impl->m_properties;
    clean_xml_field(p.title);
    clean_xml_field(p.subject);
    clean_xml_field(p.author);
    clean_xml_field(p.keywords);
    clean_xml_field(p.description);
    clean_xml_field(p.last_modified_by);
    clean_xml_field(p.category);
    clean_xml_field(p.company);
    clean_xml_field(p.application);
    clean_xml_field(p.app_version);
    clean_xml_field(p.created_iso8601);
    clean_xml_field(p.modified_iso8601);
}

const DocProperties& Document::properties() const noexcept {
    static const DocProperties kEmptyProperties{};
    return m_impl ? m_impl->m_properties : kEmptyProperties;
}

void Document::Impl::ensure_namespaces() {
    pugi::xml_node root = ensure_root_element(m_doc, "w:document", "document");
    ensure_part_root_namespaces(root);
}

void Document::Impl::ensure_body_initialized() {
    if (!m_body) {
        pugi::xml_node root = ensure_root_element(m_doc, "w:document", "document");
        m_body = root.child("w:body");
        if (!m_body) {
            m_body = root.append_child("w:body");
        }
        ensure_namespaces();
    }
}

void Document::Impl::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    std::lock_guard<std::mutex> lock(m_error_mutex);
    m_last_error_info.code = code;
    m_last_error_info.message = msg;
    m_last_error_info.target_path = target;
    m_last_error_info.system_code = sys_code;
}

void Document::Impl::reset_state() {
    rotate_anchor();
    set_error(ErrorCode::Success, "");
    m_doc.reset();
    m_body = pugi::xml_node{};
    invalidate_dom_caches();
    m_header_footers.clear();
    m_footnotes_rels.clear();
    m_endnotes_rels.clear();
    m_comments_rels.clear();
    m_footnotes_rels_doc.reset();
    m_endnotes_rels_doc.reset();
    m_comments_rels_doc.reset();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_removed_archive_files.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_styles_doc.reset();
    m_has_styles_doc = false;
    m_footnotes_doc.reset();
    m_has_footnotes_doc = false;
    m_endnotes_doc.reset();
    m_has_endnotes_doc = false;
    m_comments_doc.reset();
    m_has_comments_doc = false;
    m_core_props_doc.reset();
    m_has_core_props_doc = false;
    m_app_props_doc.reset();
    m_has_app_props_doc = false;
    m_properties = DocProperties{};
    m_update_fields_on_open = false;
    m_numbering_doc.reset();
    m_has_numbering_doc = false;
    m_next_docpr_id = 100;
    m_next_bookmark_id = 1;
    m_next_footnote_id = 1;
    m_next_endnote_id = 1;
    m_next_comment_id = 1;
    m_sat_docpr_hint = 100;
    m_sat_bookmark_hint = 1;
    m_sat_footnote_hint = 1;
    m_sat_endnote_hint = 1;
    m_sat_comment_hint = 1;
    m_different_odd_even = false;
}

bool Document::Impl::load_from_zip_reader(ZipReaderGuard& reader, std::string_view source_label) {
    const mz_uint num_entries = mz_zip_reader_get_num_files(reader.ptr());
    if (num_entries > m_security_limits.max_archive_entries) {
        set_error(ErrorCode::DecompressionLimitExceeded,
                  "Превышено максимально допустимое число файлов в ZIP-архиве",
                  source_label);
        return false;
    }

    auto extract_xml_part = [&](const char* archive_path, pugi::xml_document& target_doc, bool mandatory) -> bool {
        int idx = mz_zip_reader_locate_file(reader.ptr(), archive_path, nullptr, 0);
        if (idx < 0) {
            if (mandatory) {
                set_error(ErrorCode::MissingDocumentXml,
                          std::format("В архиве отсутствует обязательный файл {}", archive_path),
                          source_label);
            }
            return false;
        }
        std::size_t sz = 0;
        ErrorCode err = ErrorCode::Success;
        std::string err_msg;
        ExtractedPartBuffer buf = reader.extract_part_safe(idx, m_security_limits, sz, err, err_msg);
        if (!buf) {
            set_error(err, err_msg, source_label);
            return false;
        }
        pugi::xml_parse_result res = target_doc.load_buffer(
            buf.get(), sz, pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single);
        if (!res) {
            set_error(ErrorCode::XmlParseError, res.description(), source_label);
            return false;
        }
        return true;
    };

    if (!extract_xml_part("word/document.xml", m_doc, /*mandatory=*/true)) {
        return false;
    }

    pugi::xml_node doc_root = find_child_by_local_name(m_doc, "document");
    m_body = doc_root ? find_child_by_local_name(doc_root, "body") : pugi::xml_node{};
    invalidate_dom_caches();
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "Тег w:document/w:body отсутствует", source_label);
        return false;
    }
    ensure_namespaces();

    auto try_load_optional_xml = [&](const char* path, pugi::xml_document& doc_out, bool& flag_out) -> bool {
        int idx = mz_zip_reader_locate_file(reader.ptr(), path, nullptr, 0);
        if (idx < 0) return true;
        if (!extract_xml_part(path, doc_out, /*mandatory=*/false)) {
            return false;
        }
        flag_out = true;
        return true;
    };

    if (!try_load_optional_xml("[Content_Types].xml", m_content_types_doc, m_has_content_types_doc)) return false;
    if (!try_load_optional_xml("word/settings.xml", m_settings_doc, m_has_settings_doc)) return false;
    if (!try_load_optional_xml("word/styles.xml", m_styles_doc, m_has_styles_doc)) return false;
    if (!try_load_optional_xml("word/numbering.xml", m_numbering_doc, m_has_numbering_doc)) return false;
    if (!try_load_optional_xml("word/footnotes.xml", m_footnotes_doc, m_has_footnotes_doc)) return false;
    if (!try_load_optional_xml("word/endnotes.xml", m_endnotes_doc, m_has_endnotes_doc)) return false;
    if (!try_load_optional_xml("word/comments.xml", m_comments_doc, m_has_comments_doc)) return false;
    if (!try_load_optional_xml("docProps/core.xml", m_core_props_doc, m_has_core_props_doc)) return false;
    if (!try_load_optional_xml("docProps/app.xml", m_app_props_doc, m_has_app_props_doc)) return false;

    // Загружаем .rels для сносок, концевых сносок и комментариев, чтобы сохранять их при Round-Trip
    auto try_load_secondary_rels = [&](const char* rels_path,
                                       std::string_view owner_part,
                                       std::shared_ptr<pugi::xml_document>& out_doc) -> bool {
        int idx = mz_zip_reader_locate_file(reader.ptr(), rels_path, nullptr, 0);
        if (idx < 0) return true;
        auto doc_ptr = std::make_shared<pugi::xml_document>();
        if (!extract_xml_part(rels_path, *doc_ptr, /*mandatory=*/false)) {
            return false;
        }
        pugi::xml_node rels_root = find_child_by_local_name(*doc_ptr, "Relationships");
        for (pugi::xml_node r : rels_root.children()) {
            if (local_name(r.name()) != "Relationship") continue;
            std::string rid = r.attribute("Id").as_string();
            std::string rtype = r.attribute("Type").as_string();
            std::string rtarget = r.attribute("Target").as_string();
            std::string rmode = r.attribute("TargetMode").as_string();

            std::string resolved;
            if (rmode != "External") {
                if (!resolve_safe_opc_target(rtarget, "word", resolved)) {
                    set_error(ErrorCode::SecurityViolation,
                              std::format("Обнаружен небезопасный путь Target в связях {}: {}", rels_path, rtarget),
                              source_label);
                    return false;
                }
            }
            const std::size_t rid_num = extract_max_numeric_id(rid);
            advance_docpr_id_counter(m_next_docpr_id, rid_num);

            m_known_rels[make_scoped_rel_key(owner_part, rid)] = rtarget;
            if (!m_known_rels.contains(rid)) {
                m_known_rels[rid] = rtarget;
            }
            if (rmode != "External" && rtype.ends_with("/image")) {
                EmbeddedMedia m;
                m.owner_part = std::string(owner_part);
                m.rel_id = rid;
                m.archive_path = resolved;
                m.target_in_word = to_word_relative_target(resolved);
                m.filename = path_to_utf8(std::filesystem::path(resolved).filename());
                m.extension = sanitize_media_extension(path_to_utf8(std::filesystem::path(resolved).extension()));
                m.content_type = mime_type_for_extension(m.extension);
                m.is_lazy_in_source = true;
                m.in_secondary_part = true;
                m_media.push_back(std::move(m));
            }
        }
        out_doc = std::move(doc_ptr);
        return true;
    };

    if (m_has_footnotes_doc &&
        !try_load_secondary_rels("word/_rels/footnotes.xml.rels", "word/footnotes.xml", m_footnotes_rels_doc)) {
        return false;
    }
    if (m_has_endnotes_doc &&
        !try_load_secondary_rels("word/_rels/endnotes.xml.rels", "word/endnotes.xml", m_endnotes_rels_doc)) {
        return false;
    }
    if (m_has_comments_doc &&
        !try_load_secondary_rels("word/_rels/comments.xml.rels", "word/comments.xml", m_comments_rels_doc)) {
        return false;
    }

    if (m_has_settings_doc) {
        if (pugi::xml_node settings_root = find_child_by_local_name(m_settings_doc, "settings")) {
            if (check_openxml_toggle(find_child_by_local_name(settings_root, "evenAndOddHeaders"))) {
                m_different_odd_even = true;
            }
            if (check_openxml_toggle(find_child_by_local_name(settings_root, "updateFields"))) {
                m_update_fields_on_open = true;
            }
        }
    }

    if (m_has_core_props_doc) {
        if (pugi::xml_node cp = find_child_by_local_name(m_core_props_doc, "coreProperties")) {
            // Отсутствующие в исходном документе поля сбрасываются в пустое значение,
            // чтобы при сохранении не затирать метаданные дефолтами "DocxLite".
            if (pugi::xml_node n = find_child_by_local_name(cp, "title"))          m_properties.title = n.child_value();
            else m_properties.title.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "subject"))        m_properties.subject = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "creator"))        m_properties.author = n.child_value();
            else m_properties.author.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "keywords"))       m_properties.keywords = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "description"))    m_properties.description = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "lastModifiedBy")) m_properties.last_modified_by = n.child_value();
            else m_properties.last_modified_by.clear();
            if (pugi::xml_node n = find_child_by_local_name(cp, "revision"))       m_properties.revision = n.text().as_int(1);
            if (pugi::xml_node n = find_child_by_local_name(cp, "category"))       m_properties.category = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "created"))        m_properties.created_iso8601 = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(cp, "modified"))       m_properties.modified_iso8601 = n.child_value();
        }
    }

    if (m_has_app_props_doc) {
        if (pugi::xml_node ap = find_child_by_local_name(m_app_props_doc, "Properties")) {
            if (pugi::xml_node n = find_child_by_local_name(ap, "Company"))     m_properties.company = n.child_value();
            else m_properties.company.clear();
            if (pugi::xml_node n = find_child_by_local_name(ap, "Application")) m_properties.application = n.child_value();
            if (pugi::xml_node n = find_child_by_local_name(ap, "AppVersion"))  m_properties.app_version = n.child_value();
        }
    }

    // Один итеративный проход по m_body вместо рекурсивных XPath для сбора ID закладок, docPr, sectPr и размеров диаграмм
    StringMap<HeaderFooterType> hf_type_by_rid;
    StringMap<std::pair<double, double>> chart_size_by_rid;

    auto scan_ids_in_subtree = [&](pugi::xml_node root) {
        for_each_descendant(root, [&](pugi::xml_node cur) {
            std::string_view name = cur.name();
            if (name == "w:bookmarkStart") {
                const int bm_id = cur.attribute("w:id").as_int(0);
                advance_int_id_counter(m_next_bookmark_id, bm_id);
            } else if (name == "wp:docPr" || name == "pic:cNvPr") {
                const std::size_t did = cur.attribute("id").as_ullong(0);
                advance_docpr_id_counter(m_next_docpr_id, did);
            } else if (name == "w:headerReference" || name == "w:footerReference") {
                std::string_view rid = cur.attribute("r:id").as_string();
                if (!rid.empty()) {
                    std::string_view t = cur.attribute("w:type").as_string();
                    HeaderFooterType hft = HeaderFooterType::Default;
                    if (t == "first") hft = HeaderFooterType::FirstPage;
                    else if (t == "even") hft = HeaderFooterType::EvenPages;
                    hf_type_by_rid[std::string(rid)] = hft;
                }
            } else if (name == "c:chart") {
                std::string_view rid = cur.attribute("r:id").as_string();
                if (!rid.empty() && !chart_size_by_rid.contains(rid)) {
                    pugi::xml_node parent_run = cur.parent();
                    while (parent_run && std::strcmp(parent_run.name(), "w:r") != 0) {
                        parent_run = parent_run.parent();
                    }
                    if (parent_run) {
                        TextRun tr(to_handle(parent_run), m_self->self_anchor());
                        ChartInfo ci = tr.chart_info();
                        if (ci.width_px > 0.0 && ci.height_px > 0.0) {
                            chart_size_by_rid[std::string(rid)] = {ci.width_px, ci.height_px};
                        }
                    }
                }
            }
        });
    };
    scan_ids_in_subtree(m_body);

    if (m_has_footnotes_doc) {
        for (pugi::xml_node fn : m_footnotes_doc.child("w:footnotes").children("w:footnote")) {
            const int id = fn.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_footnote_id, id);
        }
        scan_ids_in_subtree(m_footnotes_doc);
    }
    if (m_has_endnotes_doc) {
        for (pugi::xml_node en : m_endnotes_doc.child("w:endnotes").children("w:endnote")) {
            const int id = en.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_endnote_id, id);
        }
        scan_ids_in_subtree(m_endnotes_doc);
    }
    if (m_has_comments_doc) {
        for (pugi::xml_node cm : m_comments_doc.child("w:comments").children("w:comment")) {
            const int id = cm.attribute("w:id").as_int(0);
            advance_int_id_counter(m_next_comment_id, id);
        }
        scan_ids_in_subtree(m_comments_doc);
    }

    if (!try_load_optional_xml("word/_rels/document.xml.rels", m_rels_doc, m_has_rels_doc)) return false;
    if (m_has_rels_doc) {
        pugi::xml_node rels_root = find_child_by_local_name(m_rels_doc, "Relationships");
        for (pugi::xml_node rel : rels_root.children()) {
            if (local_name(rel.name()) != "Relationship") continue;
            std::string id = rel.attribute("Id").as_string();
            std::string type = rel.attribute("Type").as_string();
            std::string target = rel.attribute("Target").as_string();
            std::string mode = rel.attribute("TargetMode").as_string();

            std::string resolved_path;
            if (mode != "External") {
                if (!resolve_safe_opc_target(target, "word", resolved_path)) {
                    set_error(ErrorCode::SecurityViolation,
                              std::format("Обнаружен небезопасный путь Target в связях OPC: {}", target),
                              source_label);
                    return false;
                }
            }

            m_known_rels[make_scoped_rel_key(kMainDocPart, id)] = target;
            m_known_rels[id] = target;
            const std::size_t id_num = extract_max_numeric_id(id);
            advance_docpr_id_counter(m_next_docpr_id, id_num);
            const std::size_t tgt_num = extract_max_numeric_id(target);
            advance_docpr_id_counter(m_next_docpr_id, tgt_num);

            if (mode == "External" && type.ends_with("/hyperlink")) {
                m_hyperlinks.push_back({std::string(kMainDocPart), id, target, false});
            } else if (mode != "External" && type.ends_with("/image")) {
                EmbeddedMedia m;
                m.owner_part = std::string(kMainDocPart);
                m.rel_id = id;
                m.archive_path = resolved_path;
                m.target_in_word = to_word_relative_target(resolved_path);
                m.filename = path_to_utf8(std::filesystem::path(resolved_path).filename());
                m.extension = sanitize_media_extension(path_to_utf8(std::filesystem::path(resolved_path).extension()));
                m.content_type = mime_type_for_extension(m.extension);
                m.is_lazy_in_source = true;
                m_media.push_back(std::move(m));
            } else if (type.ends_with("/header") || type.ends_with("/footer")) {
                HeaderFooterEntry hf;
                hf.is_header = type.ends_with("/header");
                hf.rel_id = id;
                hf.archive_path = resolved_path;
                hf.filename = to_word_relative_target(resolved_path);
                if (auto it = hf_type_by_rid.find(id); it != hf_type_by_rid.end()) {
                    hf.type = it->second;
                }

                // Несколько связей (с разными rId) легально могут указывать на одну и ту же часть
                // колонтитула. Такая запись разделяет DOM и .rels с уже загруженной: правки через
                // любую из связей видны остальным, а при сохранении часть пишется в архив один раз
                // (повторяющиеся имена записей строгие ZIP-парсеры считают повреждением архива)
                const HeaderFooterEntry* shared_entry = nullptr;
                for (const auto& existing : m_header_footers) {
                    if (existing.is_header == hf.is_header &&
                        existing.archive_path == resolved_path && existing.xml_doc) {
                        shared_entry = &existing;
                        break;
                    }
                }

                if (shared_entry) {
                    hf.xml_doc = shared_entry->xml_doc;
                    hf.rels_doc = shared_entry->rels_doc;
                    m_header_footers.push_back(std::move(hf));
                } else {
                    hf.xml_doc = std::make_shared<pugi::xml_document>();
                    int hf_idx = mz_zip_reader_locate_file(reader.ptr(), hf.archive_path.c_str(), nullptr, 0);
                    if (hf_idx >= 0) {
                        if (!extract_xml_part(hf.archive_path.c_str(), *hf.xml_doc, /*mandatory=*/false)) {
                            return false;
                        }
                        const std::string hf_rels_path = std::format(
                            "word/_rels/{}.rels",
                            path_to_utf8(std::filesystem::path(hf.filename).filename()));
                        if (!try_load_secondary_rels(hf_rels_path.c_str(), hf.archive_path, hf.rels_doc)) {
                            return false;
                        }
                        scan_ids_in_subtree(*hf.xml_doc);
                        m_header_footers.push_back(std::move(hf));
                    }
                }
            } else if (type.ends_with("/chart")) {
                EmbeddedChart ch;
                ch.owner_part = std::string(kMainDocPart);
                ch.rel_id = id;
                ch.archive_path = resolved_path;
                ch.target_in_word = to_word_relative_target(resolved_path);
                int ch_idx = mz_zip_reader_locate_file(reader.ptr(), ch.archive_path.c_str(), nullptr, 0);
                if (ch_idx >= 0) {
                    std::size_t ch_sz = 0;
                    ErrorCode err = ErrorCode::Success;
                    std::string err_msg;
                    ExtractedPartBuffer ch_buf = reader.extract_part_safe(ch_idx, m_security_limits, ch_sz, err, err_msg);
                    if (!ch_buf) {
                        set_error(err, err_msg, source_label);
                        return false;
                    }
                    std::string_view raw_chart_xml(static_cast<const char*>(ch_buf.get()), ch_sz);
                    if (is_valid_utf8_xml(raw_chart_xml)) {
                        ch.xml_content.assign(raw_chart_xml);
                    } else {
                        ch.xml_content = sanitize_utf8_xml(raw_chart_xml);
                    }
                    if (auto it = chart_size_by_rid.find(id); it != chart_size_by_rid.end()) {
                        ch.width_px = it->second.first;
                        ch.height_px = it->second.second;
                    }
                    ch.parsed = parse_chart_xml(ch.xml_content);
                    ch.parsed.width_px = ch.width_px;
                    ch.parsed.height_px = ch.height_px;
                    m_charts.push_back(std::move(ch));
                }
            }
        }
    }

    ensure_min_drawing_id(m_next_docpr_id);
    ensure_min_bookmark_id(m_next_bookmark_id);

    set_error(ErrorCode::Success, "");
    return true;
}

bool Document::open(const std::filesystem::path& file_path) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_path = file_path;
    m_impl->m_source_memory_archive.clear();

    const std::string path_u8 = path_to_utf8(file_path);
    std::error_code fs_ec;
    if (!std::filesystem::exists(file_path, fs_ec)) {
        m_impl->set_error(ErrorCode::FileNotFound, "Файл не найден по указанному пути", path_u8, ENOENT);
        return false;
    }

    ZipReaderGuard reader;
    // errno мог остаться от предыдущих вызовов (например, от file_size внутри open_file,
    // упавшего до fopen): без сброса FileAccessDenied ставился по чужому коду ошибки
    errno = 0;
    if (!reader.open_file(file_path)) {
        // Файл, занятый другой программой (например, открытым в Word), даёт EACCES/EBUSY —
        // это отказ доступа к файлу, а не повреждённый ZIP-архив.
        const int open_errno = errno;
        const bool access_problem = (open_errno == EACCES) ||
                                    (open_errno == EAGAIN) ||
                                    (open_errno == EWOULDBLOCK)
#if defined(EBUSY)
                                    || (open_errno == EBUSY)
#endif
            ;
        if (access_problem) {
            m_impl->set_error(ErrorCode::FileAccessDenied,
                              "Не удалось открыть DOCX файл (доступ запрещен или файл занят другой программой)",
                              path_u8,
                              open_errno);
            return false;
        }
        m_impl->set_error(ErrorCode::InvalidZipArchive,
                          "Не удалось открыть DOCX архив (файл поврежден или заблокирован)",
                          path_u8,
                          open_errno);
        return false;
    }

    return m_impl->load_from_zip_reader(reader, path_u8);
}

bool Document::open_from_memory(std::span<const std::byte> buffer) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive.assign(buffer.begin(), buffer.end());

    if (buffer.empty()) {
        m_impl->set_error(ErrorCode::InvalidZipArchive, "Передан пустой буфер памяти для открытия DOCX", "<memory>");
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_memory(m_impl->m_source_memory_archive)) {
        m_impl->m_source_memory_archive.clear();
        m_impl->set_error(ErrorCode::InvalidZipArchive, "Не удалось инициализировать ZIP-архив из буфера памяти", "<memory>");
        return false;
    }

    return m_impl->load_from_zip_reader(reader, "<memory>");
}

bool Document::open_from_memory(std::span<const std::uint8_t> buffer) {
    return open_from_memory(std::as_bytes(buffer));
}

bool Document::open_from_memory(std::vector<std::byte>&& buffer) {
    if (!m_impl) return false;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive = std::move(buffer);

    if (m_impl->m_source_memory_archive.empty()) {
        m_impl->set_error(ErrorCode::InvalidZipArchive, "Передан пустой буфер памяти для открытия DOCX", "<memory>");
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_memory(m_impl->m_source_memory_archive)) {
        m_impl->m_source_memory_archive.clear();
        m_impl->set_error(ErrorCode::InvalidZipArchive, "Не удалось инициализировать ZIP-архив из буфера памяти", "<memory>");
        return false;
    }

    return m_impl->load_from_zip_reader(reader, "<memory>");
}

void Document::create_empty() {
    if (!m_impl) return;
    m_impl->reset_state();
    m_impl->m_source_path.clear();
    m_impl->m_source_memory_archive.clear();

    pugi::xml_node decl = m_impl->m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc = m_impl->m_doc.append_child("w:document");
    m_impl->m_body = doc.append_child("w:body");

    pugi::xml_node sect = m_impl->m_body.append_child("w:sectPr");
    pugi::xml_node sz = sect.append_child("w:pgSz");
    ensure_attr(sz, "w:w") = "11906";
    ensure_attr(sz, "w:h") = "16838";
    ensure_attr(sz, "w:orient") = "portrait";

    pugi::xml_node mar = sect.append_child("w:pgMar");
    ensure_attr(mar, "w:top") = "1440";
    ensure_attr(mar, "w:right") = "1440";
    ensure_attr(mar, "w:bottom") = "1440";
    ensure_attr(mar, "w:left") = "1440";
    ensure_attr(mar, "w:header") = "720";
    ensure_attr(mar, "w:footer") = "720";
    ensure_attr(mar, "w:gutter") = "0";
    m_impl->ensure_namespaces();
    m_impl->set_error(ErrorCode::Success, "");
}

std::vector<Section> Document::sections() {
    std::vector<Section> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node p : m_impl->m_body.children("w:p")) {
        if (pugi::xml_node sect = p.child("w:pPr").child("w:sectPr")) {
            res.emplace_back(to_handle(sect), self_anchor());
        }
    }
    if (pugi::xml_node body_sect = m_impl->sect_pr()) {
        res.emplace_back(to_handle(body_sect), self_anchor());
    }
    return res;
}

std::vector<Section> Document::sections() const {
    std::vector<Section> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node p : m_impl->m_body.children("w:p")) {
        if (pugi::xml_node sect = p.child("w:pPr").child("w:sectPr")) {
            res.emplace_back(to_handle(sect), self_anchor());
        }
    }
    if (pugi::xml_node body_sect = m_impl->find_sect_pr()) {
        res.emplace_back(to_handle(body_sect), self_anchor());
    }
    return res;
}

std::size_t Document::section_count() const noexcept {
    if (!m_impl || !m_impl->m_body) return 0;
    std::size_t count = 0;
    for (pugi::xml_node p : m_impl->m_body.children("w:p")) {
        if (p.child("w:pPr").child("w:sectPr")) {
            ++count;
        }
    }
    if (m_impl->find_sect_pr()) {
        ++count;
    }
    return count;
}

Section Document::section(std::size_t index) {
    auto all = sections();
    return (index < all.size()) ? all[index] : Section{};
}

Section Document::last_section() {
    if (!m_impl) return Section{};
    m_impl->ensure_body_initialized();
    return Section(to_handle(m_impl->ensure_sect_pr()), self_anchor());
}

Section Document::last_section() const {
    if (!m_impl || !m_impl->m_body) return Section{};
    return Section(to_handle(m_impl->find_sect_pr()), self_anchor());
}

void Document::clear() {
    if (!m_impl || !m_impl->m_body) return;
    pugi::xml_node sect = m_impl->sect_pr();
    for (pugi::xml_node c = m_impl->m_body.first_child(); c;) {
        pugi::xml_node next = c.next_sibling();
        if (c != sect) m_impl->m_body.remove_child(c);
        c = next;
    }
    // Удалены все таблицы тела документа (sectPr сохранён — кэш sectPr не трогаем)
    m_impl->m_table_cache.clear();
}

void Document::add_page_break() {
    Paragraph p = add_paragraph();
    p.add_page_break();
}

void Document::add_break(BreakType type) {
    Paragraph p = add_paragraph();
    p.add_break(type);
}

void Document::add_empty_page() {
    add_page_break();
    add_paragraph();
}

void Document::add_section_break(SectionBreakType type) {
    if (!m_impl) return;
    m_impl->ensure_body_initialized();
    pugi::xml_node body_sect = m_impl->ensure_sect_pr();

    Paragraph p = add_paragraph();
    pugi::xml_node pPr = ensure_pPr(to_node(p.raw_handle()));
    pugi::xml_node prev_sect = pPr.append_copy(body_sect);
    sort_sect_pr(prev_sect);
    sort_pPr(pPr);

    // Изолируем колонтитулы новой секции от предыдущей: убираем скопированные ссылки
    // w:headerReference/w:footerReference из body_sect. По ECMA-376 новая секция визуально
    // наследует их ("Link to Previous"), а при явном вызове header()/footer() получит свой XML.
    for (pugi::xml_node c = body_sect.first_child(); c;) {
        pugi::xml_node next = c.next_sibling();
        std::string_view cname = c.name();
        if (cname == "w:headerReference" || cname == "w:footerReference") {
            body_sect.remove_child(c);
        }
        c = next;
    }

    ensure_attr(ensure_child(body_sect, "w:type"), "w:val") = section_break_to_string(type);
    sort_sect_pr(body_sect);
}

void Document::add_section_break(PageOrientation new_orientation, SectionBreakType type) {
    if (!m_impl) return;
    add_section_break(type);
    set_page_orientation(new_orientation);
}

void Document::add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type) {
    if (!m_impl) return;
    add_section_break(type);
    set_page_size(new_preset, new_orientation);
}

void Document::set_page_borders(const Border& border, PageBorderOffset offset) {
    last_section().set_page_borders(border, offset);
}

void Document::set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset) {
    last_section().set_page_border(pos, border, offset);
}

void Document::clear_page_borders() {
    last_section().clear_page_borders();
}

void Document::set_page_orientation(PageOrientation orientation) {
    last_section().set_page_orientation(orientation);
}

PageOrientation Document::page_orientation() const {
    return last_section().page_orientation();
}

void Document::set_page_size(PageSizePreset preset, PageOrientation orientation) {
    last_section().set_page_size(preset, orientation);
}

void Document::set_page_size(double width_pt, double height_pt, PageOrientation orientation) {
    last_section().set_page_size(width_pt, height_pt, orientation);
}

PageSize Document::page_size() const {
    return last_section().page_size();
}

void Document::set_page_margins(PageMarginPreset preset) {
    last_section().set_page_margins(preset);
}

void Document::set_page_margins(const PageMargins& margins) {
    last_section().set_page_margins(margins);
}

void Document::set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    last_section().set_page_margins(top_pt, bottom_pt, left_pt, right_pt);
}

PageMargins Document::page_margins() const {
    return last_section().page_margins();
}

void Document::set_columns(int count, double spacing_pt, bool separator_line) {
    last_section().set_columns(count, spacing_pt, separator_line);
}

void Document::set_columns(const ColumnsConfig& config) {
    last_section().set_columns(config);
}

ColumnsConfig Document::columns() const {
    return last_section().columns();
}

Header Document::header(HeaderFooterType type) {
    return last_section().header(type);
}

Footer Document::footer(HeaderFooterType type) {
    return last_section().footer(type);
}

bool Document::has_header(HeaderFooterType type) const noexcept {
    return last_section().has_header(type);
}

bool Document::has_footer(HeaderFooterType type) const noexcept {
    return last_section().has_footer(type);
}

bool Document::remove_header(HeaderFooterType type) {
    return last_section().remove_header(type);
}

bool Document::remove_footer(HeaderFooterType type) {
    return last_section().remove_footer(type);
}

void Document::set_different_first_page(bool different) {
    last_section().set_different_first_page(different);
}

bool Document::different_first_page() const noexcept {
    return last_section().different_first_page();
}

void Document::set_different_odd_even_pages(bool different) {
    if (!m_impl) return;
    // evenAndOddHeaders живёт в word/settings.xml (см. write_to_zip_writer) — в w:sectPr ему нечего
    // делать, поэтому правка секций здесь не требуется: флаг применяется при сохранении
    m_impl->m_different_odd_even = different;
}

bool Document::different_odd_even_pages() const noexcept {
    return m_impl && m_impl->m_different_odd_even;
}

std::vector<Paragraph> Document::paragraphs() {
    std::vector<Paragraph> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node p : m_impl->m_body.children("w:p")) {
        res.emplace_back(to_handle(p), self_anchor());
    }
    return res;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node p : m_impl->m_body.children("w:p")) {
        res.emplace_back(to_handle(p), self_anchor());
    }
    return res;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!m_impl) return Paragraph{};
    // Текст со встроенным NUL — некорректный аргумент: вызов отклоняется целиком (невалидный
    // Paragraph + ErrorCode::InvalidArgument), абзац не создаётся — как и add_table(0, 0)
    if (report_embedded_nul(text, m_impl->m_active_anchor)) return Paragraph{};
    m_impl->ensure_body_initialized();
    pugi::xml_node sect = m_impl->sect_pr();
    pugi::xml_node p = sect
        ? m_impl->m_body.insert_child_before("w:p", sect)
        : m_impl->m_body.append_child("w:p");
    Paragraph para(to_handle(p), self_anchor());
    if (!text.empty()) para.add_run(text, style);
    return para;
}

Paragraph Document::insert_paragraph_before(const Paragraph& target, std::string_view text, const TextStyle& style) {
    if (!m_impl) return Paragraph{};
    if (!m_impl->m_body || !target) return add_paragraph(text, style);
    // target обязан быть прямым потомком body текущего документа: для абзаца из таблицы,
    // колонтитула или TextBox вставка невозможна (pugixml молча вернул бы пустой узел).
    if (to_node(target.raw_handle()).parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "Целевой абзац не является прямым потомком body текущего документа");
        return Paragraph{};
    }
    pugi::xml_node p = m_impl->m_body.insert_child_before("w:p", to_node(target.raw_handle()));
    Paragraph para(to_handle(p), self_anchor());
    if (!text.empty()) para.add_run(text, style);
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    if (!m_impl) return Paragraph{};
    if (!m_impl->m_body || !target) return add_paragraph(text, style);
    // См. insert_paragraph_before: target обязан быть прямым потомком body.
    if (to_node(target.raw_handle()).parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "Целевой абзац не является прямым потомком body текущего документа");
        return Paragraph{};
    }
    pugi::xml_node p = m_impl->m_body.insert_child_after("w:p", to_node(target.raw_handle()));
    Paragraph para(to_handle(p), self_anchor());
    if (!text.empty()) para.add_run(text, style);
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) {
    if (!m_impl || !m_impl->m_body || !target) return false;
    const bool ok = m_impl->m_body.remove_child(to_node(target.raw_handle()));
    // Дескриптор мог указывать на любой прямой потомок body (в т.ч. sectPr или таблицу) — сбрасываем кэши
    m_impl->invalidate_dom_caches();
    return ok;
}

std::vector<Table> Document::tables() {
    std::vector<Table> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node tbl : m_impl->m_body.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), self_anchor());
    }
    return res;
}

std::vector<Table> Document::tables() const {
    std::vector<Table> res;
    if (!m_impl || !m_impl->m_body) return res;
    for (pugi::xml_node tbl : m_impl->m_body.children("w:tbl")) {
        res.emplace_back(to_handle(tbl), self_anchor());
    }
    return res;
}

Table Document::add_table(size_t rows, size_t cols) {
    if (!m_impl) return Table{};
    if (!validate_table_dimensions(rows, cols, self_anchor(), &m_impl->m_security_limits)) {
        return Table{};
    }
    m_impl->ensure_body_initialized();
    pugi::xml_node sect = m_impl->sect_pr();
    pugi::xml_node t = sect
        ? m_impl->m_body.insert_child_before("w:tbl", sect)
        : m_impl->m_body.append_child("w:tbl");
    init_table_structure(t, rows, cols);
    return Table(to_handle(t), self_anchor());
}

bool Document::remove_table(const Table& target) {
    if (!m_impl || !m_impl->m_body || !target) return false;
    const bool ok = m_impl->m_body.remove_child(to_node(target.raw_handle()));
    // См. remove_paragraph: дескриптор мог указывать на любой прямой потомок body
    m_impl->invalidate_dom_caches();
    return ok;
}

void Document::add_cover_page(const CoverPageData& data) {
    if (!m_impl) return;
    set_different_first_page(true);
    Header h = header(HeaderFooterType::FirstPage);
    h.clear();
    h.add_paragraph();

    switch (data.style) {
        case CoverPageStyle::Modern: {
            auto p1 = add_paragraph();
            p1.set_spacing(100.0, 16.0);
            p1.set_alignment(Alignment::Left);
            p1.add_run(data.title, {.bold = true, .font_size_pt = 32.0, .color_hex = "1F4E79"});
            if (!data.subtitle.empty()) {
                auto p2 = add_paragraph(data.subtitle, {.font_size_pt = 16.0, .color_hex = "595959"});
                p2.set_spacing(0.0, 30.0);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.italic = true, .color_hex = "262626"});
                p_abs.set_border(BorderPosition::Left, {.style = BorderStyle::Single, .size_pt = 3.0, .color_hex = "2E75B5", .space_pt = 6.0});
                p_abs.set_indent(12.0);
                p_abs.set_spacing(16.0, 40.0);
            }
            auto p_info = add_paragraph();
            p_info.set_spacing(120.0, 4.0);
            if (!data.author.empty()) p_info.add_run(std::format("Автор: {}\n", data.author), {.bold = true});
            if (!data.organization.empty()) p_info.add_run(std::format("Организация: {}\n", data.organization));
            if (!data.date.empty()) p_info.add_run(std::format("Дата: {}", data.date));
            break;
        }
        case CoverPageStyle::Corporate: {
            if (!data.organization.empty()) {
                auto p_org = add_paragraph(data.organization, {.bold = true, .font_size_pt = 12.0, .color_hex = "1F4E79"});
                p_org.set_alignment(Alignment::Right);
                p_org.set_spacing(20.0, 100.0);
            }
            auto p_title = add_paragraph(data.title, {.bold = true, .font_size_pt = 28.0, .color_hex = "000000"});
            p_title.set_alignment(Alignment::Center);
            p_title.set_spacing(0.0, 12.0);
            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 30.0);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.italic = true, .font_size_pt = 11.0, .color_hex = "404040"});
                p_abs.set_alignment(Alignment::Center);
                p_abs.set_spacing(0.0, 30.0);
            }
            Table tbl = add_table(3, 2);
            tbl.cell(0, 0).set_text("Автор:", {.bold = true});
            tbl.cell(0, 1).set_text(data.author);
            tbl.cell(1, 0).set_text("Дата выпуска:", {.bold = true});
            tbl.cell(1, 1).set_text(data.date);
            tbl.cell(2, 0).set_text("Статус:", {.bold = true});
            tbl.cell(2, 1).set_text("Утверждено");
            break;
        }
        case CoverPageStyle::Elegant: {
            if (!data.organization.empty()) {
                auto p_org = add_paragraph(data.organization, {.font_size_pt = 11.0, .color_hex = "595959", .font_family = "Georgia"});
                p_org.set_alignment(Alignment::Center);
                p_org.set_spacing(40.0, 80.0);
            }
            auto p_title = add_paragraph(data.title, {.bold = true, .font_size_pt = 26.0, .color_hex = "1F3763", .font_family = "Georgia"});
            p_title.set_alignment(Alignment::Center);
            p_title.set_border(BorderPosition::Top, {.style = BorderStyle::Double, .size_pt = 1.5, .color_hex = "1F3763", .space_pt = 8.0});
            p_title.set_border(BorderPosition::Bottom, {.style = BorderStyle::Double, .size_pt = 1.5, .color_hex = "1F3763", .space_pt = 8.0});
            p_title.set_spacing(20.0, 20.0);
            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {.italic = true, .font_size_pt = 14.0, .color_hex = "595959", .font_family = "Georgia"});
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 40.0);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.font_size_pt = 11.0, .font_family = "Georgia"});
                p_abs.set_alignment(Alignment::Justify);
                p_abs.set_indent(36.0, 36.0, 0.0);
                p_abs.set_spacing(12.0, 60.0);
            }
            if (!data.author.empty() || !data.date.empty()) {
                auto p_meta = add_paragraph();
                p_meta.set_alignment(Alignment::Center);
                p_meta.set_spacing(80.0, 0.0);
                if (!data.author.empty()) p_meta.add_run(std::format("{}\n", data.author), {.bold = true, .font_family = "Georgia"});
                if (!data.date.empty()) p_meta.add_run(data.date, {.italic = true, .font_family = "Georgia"});
            }
            break;
        }
        case CoverPageStyle::Technical: {
            if (!data.organization.empty()) {
                auto p_org = add_paragraph(data.organization, {.bold = true, .font_size_pt = 11.0, .color_hex = "2F5597"});
                p_org.set_spacing(12.0, 40.0);
            }
            auto p_title = add_paragraph(data.title, {.bold = true, .font_size_pt = 24.0, .color_hex = "1F4E79"});
            p_title.set_spacing(40.0, 8.0);
            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {.font_size_pt = 13.0, .color_hex = "404040"});
                p_sub.set_spacing(0.0, 24.0);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.font_size_pt = 10.5, .color_hex = "1A1A1A"});
                p_abs.set_shading("F2F4F8");
                p_abs.set_border(BorderPosition::Left, {.style = BorderStyle::Thick, .size_pt = 3.0, .color_hex = "1F4E79", .space_pt = 6.0});
                p_abs.set_indent(12.0, 12.0, 0.0);
                p_abs.set_spacing(12.0, 40.0);
            }
            if (!data.author.empty() || !data.date.empty()) {
                auto p_meta = add_paragraph();
                p_meta.set_spacing(60.0, 0.0);
                if (!data.author.empty()) p_meta.add_run(std::format("Разработчик: {}\n", data.author), {.bold = true});
                if (!data.date.empty()) p_meta.add_run(std::format("Редакция от: {}", data.date));
            }
            break;
        }
        case CoverPageStyle::Minimalist: {
            auto p1 = add_paragraph(data.title, {.bold = true, .font_size_pt = 26.0, .color_hex = "2E75B5"});
            p1.set_spacing(140.0, 16.0);
            p1.set_alignment(Alignment::Center);
            if (!data.subtitle.empty()) {
                auto p2 = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p2.set_spacing(0.0, 30.0);
                p2.set_alignment(Alignment::Center);
            }
            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph(data.abstract_text, {.italic = true, .font_size_pt = 11.0, .color_hex = "595959"});
                p_abs.set_alignment(Alignment::Center);
                p_abs.set_spacing(0.0, 30.0);
            }
            if (!data.author.empty() || !data.organization.empty() || !data.date.empty()) {
                auto p3 = add_paragraph();
                p3.set_spacing(100.0, 0.0);
                p3.set_alignment(Alignment::Center);
                if (!data.author.empty()) p3.add_run(std::format("{}\n", data.author), {.bold = true});
                if (!data.organization.empty()) p3.add_run(std::format("{}\n", data.organization));
                if (!data.date.empty()) p3.add_run(data.date);
            }
            break;
        }
    }
    add_page_break();
}

void Document::add_table_of_contents(std::string_view title, int max_level, const TextStyle& title_style) {
    if (!m_impl) return;
    m_impl->ensure_body_initialized();
    const int clamped_level = std::clamp(max_level, 1, 9);

    // TOC как поле Word: без <w:updateFields w:val="true"/> в settings.xml Word
    // не пересчитает оглавление при открытии (см. документацию Document.hpp).
    m_impl->m_update_fields_on_open = true;

    pugi::xml_node sect = m_impl->sect_pr();
    pugi::xml_node sdt = sect
        ? m_impl->m_body.insert_child_before("w:sdt", sect)
        : m_impl->m_body.append_child("w:sdt");

    pugi::xml_node sdtPr = sdt.append_child("w:sdtPr");
    pugi::xml_node docPartObj = sdtPr.append_child("w:docPartObj");
    ensure_attr(docPartObj.append_child("w:docPartGallery"), "w:val") = "Table of Contents";
    docPartObj.append_child("w:docPartUnique");

    pugi::xml_node sdtContent = sdt.append_child("w:sdtContent");

    if (!title.empty()) {
        pugi::xml_node title_p = sdtContent.append_child("w:p");
        Paragraph title_para(to_handle(title_p), self_anchor());
        title_para.set_spacing(12.0, 6.0);
        title_para.set_keep_with_next(true);
        title_para.add_run(title, title_style);
    }

    pugi::xml_node toc_p = sdtContent.append_child("w:p");

    pugi::xml_node r_begin = toc_p.append_child("w:r");
    ensure_attr(r_begin.append_child("w:fldChar"), "w:fldCharType") = "begin";

    pugi::xml_node r_instr = toc_p.append_child("w:r");
    pugi::xml_node instr = r_instr.append_child("w:instrText");
    ensure_attr(instr, "xml:space") = "preserve";
    const std::string instr_str = std::format(" TOC \\o \"1-{}\" \\h \\z \\u ", clamped_level);
    instr.text().set(instr_str.c_str());

    pugi::xml_node r_sep = toc_p.append_child("w:r");
    ensure_attr(r_sep.append_child("w:fldChar"), "w:fldCharType") = "separate";

    pugi::xml_node r_placeholder = toc_p.append_child("w:r");
    TextRun placeholder_run(to_handle(r_placeholder), self_anchor());
    placeholder_run.set_text("Оглавление будет автоматически сформировано при открытии документа.");
    placeholder_run.set_italic(true);
    placeholder_run.set_color("595959");

    pugi::xml_node r_end = toc_p.append_child("w:r");
    ensure_attr(r_end.append_child("w:fldChar"), "w:fldCharType") = "end";
}

void Document::refresh_table_of_contents() {
    if (!m_impl) return;
    m_impl->refresh_tables_of_contents();
}

void Document::Impl::refresh_tables_of_contents() {
    if (!m_body) return;

    std::vector<pugi::xml_node> toc_sdts;
    for (pugi::xml_node child : m_body.children("w:sdt")) {
        pugi::xml_node gallery = child.child("w:sdtPr").child("w:docPartObj").child("w:docPartGallery");
        if (gallery && std::strcmp(gallery.attribute("w:val").as_string(), "Table of Contents") == 0) {
            toc_sdts.push_back(child);
        }
    }
    if (toc_sdts.empty()) return;

    struct CollectedHeading {
        int level = 1;
        int page = 1;
        std::string text;
        std::string anchor;
    };
    std::vector<CollectedHeading> headings;

    int current_page = 1;
    // Отложенный учёт разрывов разделов (ECMA-376 §17.6.22): w:type внутри pPr/w:sectPr
    // описывает, как НАЧИНАЕТСЯ секция, которую этот sectPr ЗАКРЫВАЕТ. Граница секции —
    // конец её последнего абзаца, поэтому прирост страницы относится к СЛЕДУЮЩЕЙ секции
    // и определяется ЕЁ собственным sectPr (следующим по документу). Заголовки текущей
    // секции буферизуются и корректируются, когда встречается её собственный sectPr.
    std::vector<std::size_t> pending_heading_indices;
    bool first_section = true;
    auto apply_section_start_type = [&](std::string_view sect_type) {
        if (first_section) {
            // У первой секции нет предыдущей — её w:type ни на что не влияет
            first_section = false;
        } else if (sect_type != "continuous") {
            for (const std::size_t idx : pending_heading_indices) {
                ++headings[idx].page;
            }
            ++current_page;
        }
        pending_heading_indices.clear();
    };

    for (pugi::xml_node child : m_body.children()) {
        std::string_view cname = child.name();
        if (cname == "w:p") {
            Paragraph para(to_handle(child), m_self->self_anchor());
            if (para.page_break_before()) {
                ++current_page;
            }

            const int lvl = para.heading_level();
            if (lvl >= 1 && lvl <= 9) {
                std::string htext = para.text();
                while (!htext.empty() && (htext.back() == '\n' || htext.back() == '\r')) {
                    htext.pop_back();
                }
                if (!htext.empty()) {
                    // Служебные закладки (например, _GoBack) не годятся для гиперссылки TOC:
                    // предпочитаем закладки _Toc*, иначе первую неслужебную.
                    std::string anchor;
                    std::string fallback_anchor;
                    for (pugi::xml_node bm : child.children("w:bookmarkStart")) {
                        std::string_view bname = bm.attribute("w:name").as_string();
                        if (bname.empty() || bname == "_GoBack") continue;
                        if (bname.starts_with("_Toc")) {
                            anchor = std::string(bname);
                            break;
                        }
                        if (fallback_anchor.empty()) {
                            fallback_anchor = std::string(bname);
                        }
                    }
                    if (anchor.empty()) anchor = std::move(fallback_anchor);
                    if (anchor.empty()) {
                        const int bm_id = m_self->next_bookmark_id();
                        anchor = std::format("_TocDocxLite{}", bm_id);
                        pugi::xml_node pPr = child.child("w:pPr");
                        pugi::xml_node bm_start = pPr
                            ? child.insert_child_after("w:bookmarkStart", pPr)
                            : child.prepend_child("w:bookmarkStart");
                        ensure_attr(bm_start, "w:id").set_value(bm_id);
                        ensure_attr(bm_start, "w:name") = anchor.c_str();

                        pugi::xml_node bm_end = child.append_child("w:bookmarkEnd");
                        ensure_attr(bm_end, "w:id").set_value(bm_id);
                    }
                    pending_heading_indices.push_back(headings.size());
                    headings.push_back(CollectedHeading{
                        .level = lvl,
                        .page = current_page,
                        .text = std::move(htext),
                        .anchor = std::move(anchor)
                    });
                }
            }

            for (pugi::xml_node r : child.children("w:r")) {
                for (pugi::xml_node br : r.children("w:br")) {
                    if (std::strcmp(br.attribute("w:type").as_string(), "page") == 0) {
                        ++current_page;
                    }
                }
            }
            if (pugi::xml_node sect = child.child("w:pPr").child("w:sectPr")) {
                apply_section_start_type(sect.child("w:type").attribute("w:val").as_string("nextPage"));
            }
        } else if (cname == "w:sectPr") {
            // Завершающая sectPr уровня body закрывает последнюю секцию документа
            apply_section_start_type(child.child("w:type").attribute("w:val").as_string("nextPage"));
        }
    }

    // Вычисляем реальную ширину текстовой области для правого таба номеров страниц
    auto compute_tab_pos_twips = [&](pugi::xml_node sdt_node) -> long long {
        pugi::xml_node sect;
        for (pugi::xml_node sib = sdt_node.next_sibling(); sib; sib = sib.next_sibling()) {
            if (std::strcmp(sib.name(), "w:p") == 0) {
                if (pugi::xml_node p_sect = sib.child("w:pPr").child("w:sectPr")) {
                    sect = p_sect;
                    break;
                }
            } else if (std::strcmp(sib.name(), "w:sectPr") == 0) {
                sect = sib;
                break;
            }
        }
        if (!sect) sect = find_sect_pr();
        long long page_w = 11906;
        long long left_m = 1440;
        long long right_m = 1440;
        if (sect) {
            if (pugi::xml_node sz = sect.child("w:pgSz")) {
                page_w = sz.attribute("w:w").as_llong(11906);
            }
            if (pugi::xml_node mar = sect.child("w:pgMar")) {
                left_m = mar.attribute("w:left").as_llong(1440);
                right_m = mar.attribute("w:right").as_llong(1440);
            }
        }
        return std::max<long long>(2880, page_w - left_m - right_m);
    };

    for (pugi::xml_node sdt : toc_sdts) {
        pugi::xml_node sdtContent = sdt.child("w:sdtContent");
        if (!sdtContent) continue;

        const long long tab_pos_twips = compute_tab_pos_twips(sdt);

        int max_level = 3;
        std::string instr_code = " TOC \\o \"1-3\" \\h \\z \\u ";
        if (pugi::xml_node instr_node = find_descendant(sdtContent, "w:instrText")) {
            std::string_view sv = instr_node.child_value();
            if (sv.find("TOC") != std::string_view::npos) {
                instr_code = std::string(sv);
                const std::size_t dash_pos = sv.find("1-");
                if (dash_pos != std::string_view::npos && dash_pos + 2 < sv.size()) {
                    const char d = sv[dash_pos + 2];
                    if (d >= '1' && d <= '9') {
                        max_level = d - '0';
                    }
                }
            }
        }

        std::vector<const CollectedHeading*> filtered;
        for (const auto& h : headings) {
            if (h.level <= max_level) {
                filtered.push_back(&h);
            }
        }

        pugi::xml_node first_p = sdtContent.child("w:p");
        bool first_is_title = false;
        if (first_p && !find_descendant(first_p, "w:fldChar") && !find_descendant(first_p, "w:instrText")) {
            first_is_title = true;
        }

        for (pugi::xml_node c = sdtContent.first_child(); c;) {
            pugi::xml_node next = c.next_sibling();
            if (!(first_is_title && c == first_p)) {
                sdtContent.remove_child(c);
            }
            c = next;
        }

        if (filtered.empty()) {
            // Заголовков под запрошенный уровень нет: вместо устаревших записей
            // оставляем поле TOC с заглушкой, чтобы Word мог пересчитать его при открытии.
            pugi::xml_node p = sdtContent.append_child("w:p");
            pugi::xml_node r_begin = p.append_child("w:r");
            ensure_attr(r_begin.append_child("w:fldChar"), "w:fldCharType") = "begin";

            pugi::xml_node r_instr = p.append_child("w:r");
            pugi::xml_node instr = r_instr.append_child("w:instrText");
            ensure_attr(instr, "xml:space") = "preserve";
            instr.text().set(instr_code.c_str());

            pugi::xml_node r_sep = p.append_child("w:r");
            ensure_attr(r_sep.append_child("w:fldChar"), "w:fldCharType") = "separate";

            TextRun placeholder_run(to_handle(p.append_child("w:r")), m_self->self_anchor());
            placeholder_run.set_text("Заголовки соответствующего уровня не найдены.");
            placeholder_run.set_italic(true);
            placeholder_run.set_color("595959");

            pugi::xml_node r_end = p.append_child("w:r");
            ensure_attr(r_end.append_child("w:fldChar"), "w:fldCharType") = "end";
            continue;
        }

        for (std::size_t i = 0; i < filtered.size(); ++i) {
            const CollectedHeading& h = *filtered[i];
            pugi::xml_node p = sdtContent.append_child("w:p");
            pugi::xml_node pPr = ensure_pPr(p);

            pugi::xml_node tabs = ensure_child(pPr, "w:tabs");
            pugi::xml_node tab = tabs.append_child("w:tab");
            ensure_attr(tab, "w:val") = "right";
            ensure_attr(tab, "w:leader") = "dot";
            ensure_attr(tab, "w:pos").set_value(tab_pos_twips);

            pugi::xml_node sp = ensure_child(pPr, "w:spacing");
            ensure_attr(sp, "w:before") = "60";
            ensure_attr(sp, "w:after") = "60";

            if (h.level > 1) {
                pugi::xml_node ind = ensure_child(pPr, "w:ind");
                ensure_attr(ind, "w:left").set_value((h.level - 1) * 240);
            }
            sort_pPr(pPr);

            if (i == 0) {
                pugi::xml_node r_begin = p.append_child("w:r");
                ensure_attr(r_begin.append_child("w:fldChar"), "w:fldCharType") = "begin";

                pugi::xml_node r_instr = p.append_child("w:r");
                pugi::xml_node instr = r_instr.append_child("w:instrText");
                ensure_attr(instr, "xml:space") = "preserve";
                instr.text().set(instr_code.c_str());

                pugi::xml_node r_sep = p.append_child("w:r");
                ensure_attr(r_sep.append_child("w:fldChar"), "w:fldCharType") = "separate";
            }

            pugi::xml_node hl = p.append_child("w:hyperlink");
            ensure_attr(hl, "w:anchor") = h.anchor.c_str();
            ensure_attr(hl, "w:history") = "1";

            TextRun title_run(to_handle(hl.append_child("w:r")), m_self->self_anchor());
            title_run.set_text(h.text);
            if (h.level == 1) {
                title_run.set_bold(true);
            }

            hl.append_child("w:r").append_child("w:tab");

            pugi::xml_node r_pg_begin = hl.append_child("w:r");
            ensure_attr(r_pg_begin.append_child("w:fldChar"), "w:fldCharType") = "begin";

            pugi::xml_node r_pg_instr = hl.append_child("w:r");
            pugi::xml_node pg_instr = r_pg_instr.append_child("w:instrText");
            ensure_attr(pg_instr, "xml:space") = "preserve";
            const std::string pageref_str = std::format(" PAGEREF {} \\h ", h.anchor);
            pg_instr.text().set(pageref_str.c_str());

            pugi::xml_node r_pg_sep = hl.append_child("w:r");
            ensure_attr(r_pg_sep.append_child("w:fldChar"), "w:fldCharType") = "separate";

            TextRun page_run(to_handle(hl.append_child("w:r")), m_self->self_anchor());
            page_run.set_text(std::to_string(h.page));
            if (h.level == 1) {
                page_run.set_bold(true);
            }

            pugi::xml_node r_pg_end = hl.append_child("w:r");
            ensure_attr(r_pg_end.append_child("w:fldChar"), "w:fldCharType") = "end";

            if (i + 1 == filtered.size()) {
                pugi::xml_node r_end = p.append_child("w:r");
                ensure_attr(r_end.append_child("w:fldChar"), "w:fldCharType") = "end";
            }
        }
    }
}

void Document::Impl::ensure_styles_initialized() {
    if (m_has_styles_doc && find_child_by_local_name(m_styles_doc, "styles")) return;
    m_styles_doc.load_string(kDefaultStylesXml);
    m_has_styles_doc = true;
}

int Document::Impl::ensure_builtin_list_numid(bool numbered) {
    // Документ без word/numbering.xml: при сохранении будет сгенерирован дефолтный
    // numbering.xml DocxLite с numId 1 = bullet и numId 2 = decimal — используем их.
    if (!m_has_numbering_doc) return numbered ? 2 : 1;

    pugi::xml_node numbering_root = find_child_by_local_name(m_numbering_doc, "numbering");
    if (!numbering_root) {
        numbering_root = ensure_root_element(m_numbering_doc, "w:numbering", "numbering");
    }
    ensure_attr(numbering_root, "xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";

    // Формат уровня 0 abstractNum-определения: "bullet" для маркированных, остальное — нумерованные
    auto abstract_num_is_numbered = [&](pugi::xml_node abstract_num) -> bool {
        for (pugi::xml_node lvl : abstract_num.children("w:lvl")) {
            if (lvl.attribute("w:ilvl").as_int(0) != 0) continue;
            return !(lvl.child("w:numFmt").attribute("w:val").as_string() == std::string_view("bullet"));
        }
        return false;
    };

    // 1) Ищем уже существующий numId, указывающий на определение нужного типа
    for (pugi::xml_node num : numbering_root.children("w:num")) {
        const int num_id = num.attribute("w:numId").as_int(0);
        if (num_id <= 0) continue;
        const std::string_view abstract_id = num.child("w:abstractNumId").attribute("w:val").as_string();
        for (pugi::xml_node abstract_num : numbering_root.children("w:abstractNum")) {
            if (abstract_num.attribute("w:abstractNumId").as_string() != abstract_id) continue;
            if (abstract_num_is_numbered(abstract_num) == numbered) {
                return num_id;
            }
            break;
        }
    }

    // 2) Не нашли — добавляем новое определение в стиле дефолтного numbering.xml DocxLite
    int max_abstract_id = 0;
    int max_num_id = 0;
    for (pugi::xml_node abstract_num : numbering_root.children("w:abstractNum")) {
        max_abstract_id = std::max(max_abstract_id, next_id_saturating(abstract_num.attribute("w:abstractNumId").as_int(0)));
    }
    for (pugi::xml_node num : numbering_root.children("w:num")) {
        max_num_id = std::max(max_num_id, next_id_saturating(num.attribute("w:numId").as_int(0)));
    }

    // По CT_Numbering дети корня идут строго в порядке numPicBullet*, abstractNum*, num*, numIdMacAtCleanup?:
    // новый <w:abstractNum> вставляется перед первым <w:num>, а не дописывается в конец корня
    pugi::xml_node abstract_num;
    if (pugi::xml_node anchor = first_child_named(numbering_root, "w:num", "w:numIdMacAtCleanup")) {
        abstract_num = numbering_root.insert_child_before("w:abstractNum", anchor);
    } else {
        abstract_num = numbering_root.append_child("w:abstractNum");
    }
    ensure_attr(abstract_num, "w:abstractNumId").set_value(max_abstract_id);
    ensure_attr(abstract_num.append_child("w:multiLevelType"), "w:val") = "hybridMultilevel";
    for (int lvl = 0; lvl <= 8; ++lvl) {
        pugi::xml_node lvl_node = abstract_num.append_child("w:lvl");
        ensure_attr(lvl_node, "w:ilvl").set_value(lvl);
        ensure_attr(lvl_node.append_child("w:start"), "w:val") = "1";
        ensure_attr(lvl_node.append_child("w:numFmt"), "w:val") = numbered ? "decimal" : "bullet";
        ensure_attr(lvl_node.append_child("w:lvlText"), "w:val") = numbered
            ? std::format("%{}.", lvl + 1).c_str()
            : "•";
        ensure_attr(lvl_node.append_child("w:lvlJc"), "w:val") = "left";
        pugi::xml_node lvl_pPr = lvl_node.append_child("w:pPr");
        pugi::xml_node ind = ensure_child(lvl_pPr, "w:ind");
        ensure_attr(ind, "w:left").set_value(720 * (lvl + 1));
        ensure_attr(ind, "w:hanging").set_value(360);
    }

    // <w:num> ставится перед замыкающим <w:numIdMacAtCleanup/>, если он есть (тот же CT_Numbering)
    pugi::xml_node num;
    if (pugi::xml_node cleanup = numbering_root.child("w:numIdMacAtCleanup")) {
        num = numbering_root.insert_child_before("w:num", cleanup);
    } else {
        num = numbering_root.append_child("w:num");
    }
    ensure_attr(num, "w:numId").set_value(max_num_id);
    ensure_attr(num.append_child("w:abstractNumId"), "w:val").set_value(max_abstract_id);
    return max_num_id;
}

void Document::set_default_font(std::string_view font_family, double font_size_pt, std::string_view color_hex) {
    if (!m_impl) return;
    m_impl->ensure_styles_initialized();
    pugi::xml_node styles = ensure_root_element(m_impl->m_styles_doc, "w:styles", "styles");
    pugi::xml_node docDefaults = styles.child("w:docDefaults");
    if (!docDefaults) docDefaults = styles.prepend_child("w:docDefaults");
    pugi::xml_node rPrDefault = ensure_child(docDefaults, "w:rPrDefault");
    pugi::xml_node rPr = ensure_child(rPrDefault, "w:rPr");

    if (!font_family.empty()) {
        pugi::xml_node rFonts = ensure_child(rPr, "w:rFonts");
        set_attr_utf8(rFonts, "w:ascii", font_family);
        set_attr_utf8(rFonts, "w:hAnsi", font_family);
        set_attr_utf8(rFonts, "w:eastAsia", font_family);
        set_attr_utf8(rFonts, "w:cs", font_family);
    }
    if (font_size_pt > 0.0) {
        const long long half_pts = safe_scale_round(font_size_pt, 2.0, 1LL, 3276LL);
        ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_pts);
        ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_pts);
    }
    if (!color_hex.empty()) {
        const std::string clean = sanitize_hex_color(color_hex, "auto");
        ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(clean.c_str());
    }
    sort_rPr(rPr);
}

TextStyle Document::default_font() const {
    TextStyle ts;
    if (!m_impl) return ts;
    if (!m_impl->m_has_styles_doc) {
        ts.font_family = "Calibri";
        ts.font_size_pt = 11.0;
        return ts;
    }
    pugi::xml_node styles = find_child_by_local_name(m_impl->m_styles_doc, "styles");
    pugi::xml_node rPr = styles.child("w:docDefaults").child("w:rPrDefault").child("w:rPr");
    if (!rPr) return ts;
    if (pugi::xml_node rf = rPr.child("w:rFonts")) {
        std::string_view ff = rf.attribute("w:ascii").as_string();
        if (ff.empty()) ff = rf.attribute("w:hAnsi").as_string();
        if (ff.empty()) ff = rf.attribute("w:cs").as_string();
        ts.font_family = ff.empty() ? "Calibri" : std::string(ff);
    }
    if (pugi::xml_node sz = rPr.child("w:sz")) {
        ts.font_size_pt = parse_double_invariant(sz.attribute("w:val").as_string("22"), 22.0) / 2.0;
    }
    if (pugi::xml_node col = rPr.child("w:color")) {
        ts.color_hex = col.attribute("w:val").as_string();
    }
    return ts;
}

void Document::add_style(const StyleDefinition& style_def) {
    if (!m_impl || style_def.style_id.empty()) return;
    m_impl->ensure_styles_initialized();
    pugi::xml_node styles = ensure_root_element(m_impl->m_styles_doc, "w:styles", "styles");

    pugi::xml_node st_node;
    for (pugi::xml_node s : styles.children("w:style")) {
        if (s.attribute("w:styleId").as_string() == style_def.style_id) {
            st_node = s;
            break;
        }
    }
    if (!st_node) {
        st_node = styles.append_child("w:style");
    }

    ensure_attr(st_node, "w:type") = style_def.is_character_style ? "character" : "paragraph";
    set_attr_utf8(st_node, "w:styleId", style_def.style_id);
    ensure_attr(st_node, "w:customStyle") = "1";

    // Полная пересборка содержимого: при обновлении существующего стиля старые дети
    // (в том числе устаревший <w:rPr>) удаляются, а порядок XSD-схемы CT_Style
    // (name → basedOn → qFormat → pPr → rPr) гарантируется порядком вставки.
    st_node.remove_children();

    const std::string display_name = style_def.name.empty() ? style_def.style_id : style_def.name;
    set_attr_utf8(st_node.append_child("w:name"), "w:val", display_name);

    // ECMA-376 §17.7.4.3: символьный стиль может основываться только на другом символьном
    // стиле, поэтому basedOn="Normal" (абзацевый стиль) для него не записывается.
    const bool based_on_valid = !style_def.based_on.empty() &&
                                !(style_def.is_character_style && ascii_iequals(style_def.based_on, "Normal"));
    if (based_on_valid) {
        set_attr_utf8(st_node.append_child("w:basedOn"), "w:val", style_def.based_on);
    }
    st_node.append_child("w:qFormat");

    if (!style_def.is_character_style) {
        pugi::xml_node pPr = st_node.append_child("w:pPr");
        ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = alignment_to_jc_val(style_def.alignment);
        pugi::xml_node sp = ensure_child(pPr, "w:spacing");
        ensure_attr(sp, "w:before").set_value(pt_to_twip(style_def.space_before_pt));
        ensure_attr(sp, "w:after").set_value(pt_to_twip(style_def.space_after_pt));
        ensure_attr(sp, "w:line").set_value(safe_scale_round(style_def.line_spacing_multiplier, 240.0, 24LL, 31680LL));
        ensure_attr(sp, "w:lineRule") = "auto";
        sort_pPr(pPr);
    }

    pugi::xml_node dummy_r = st_node.append_child("w:r");
    TextRun tr(to_handle(dummy_r), self_anchor());
    tr.set_style(style_def.text_style);
    if (pugi::xml_node generated_rPr = dummy_r.child("w:rPr")) {
        st_node.append_copy(generated_rPr);
    }
    st_node.remove_child(dummy_r);
}

bool Document::has_style(std::string_view style_id) const {
    if (!m_impl) return false;
    if (!m_impl->m_has_styles_doc) {
        return style_id == "Normal" ||
               (style_id.starts_with("Heading") && style_id.size() == 8 && style_id[7] >= '1' && style_id[7] <= '6');
    }
    pugi::xml_node styles = find_child_by_local_name(m_impl->m_styles_doc, "styles");
    for (pugi::xml_node s : styles.children("w:style")) {
        if (s.attribute("w:styleId").as_string() == style_id) return true;
    }
    return false;
}

void Document::Impl::ensure_footnotes_initialized() {
    if (m_has_footnotes_doc && m_footnotes_doc.child("w:footnotes")) return;
    m_footnotes_doc.reset();
    pugi::xml_node decl = m_footnotes_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_footnotes_doc.append_child("w:footnotes");
    ensure_part_root_namespaces(root);

    pugi::xml_node sep = root.append_child("w:footnote");
    sep.append_attribute("w:type") = "separator";
    sep.append_attribute("w:id") = "-1";
    sep.append_child("w:p").append_child("w:r").append_child("w:separator");

    pugi::xml_node csep = root.append_child("w:footnote");
    csep.append_attribute("w:type") = "continuationSeparator";
    csep.append_attribute("w:id") = "0";
    csep.append_child("w:p").append_child("w:r").append_child("w:continuationSeparator");

    m_has_footnotes_doc = true;
}

void Document::Impl::ensure_endnotes_initialized() {
    if (m_has_endnotes_doc && m_endnotes_doc.child("w:endnotes")) return;
    m_endnotes_doc.reset();
    pugi::xml_node decl = m_endnotes_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_endnotes_doc.append_child("w:endnotes");
    ensure_part_root_namespaces(root);

    pugi::xml_node sep = root.append_child("w:endnote");
    sep.append_attribute("w:type") = "separator";
    sep.append_attribute("w:id") = "-1";
    sep.append_child("w:p").append_child("w:r").append_child("w:separator");

    pugi::xml_node csep = root.append_child("w:endnote");
    csep.append_attribute("w:type") = "continuationSeparator";
    csep.append_attribute("w:id") = "0";
    csep.append_child("w:p").append_child("w:r").append_child("w:continuationSeparator");

    m_has_endnotes_doc = true;
}

void Document::Impl::ensure_comments_initialized() {
    if (m_has_comments_doc && m_comments_doc.child("w:comments")) return;
    m_comments_doc.reset();
    pugi::xml_node decl = m_comments_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node root = m_comments_doc.append_child("w:comments");
    ensure_part_root_namespaces(root);

    m_has_comments_doc = true;
}

int Document::add_footnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style) {
    if (!m_impl || !target_paragraph) return -1;
    m_impl->ensure_footnotes_initialized();
    const int id = next_footnote_id();

    pugi::xml_node r_ref = to_node(target_paragraph.raw_handle()).append_child("w:r");
    pugi::xml_node rPr = ensure_rPr(r_ref);
    ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(rPr);
    ensure_attr(r_ref.append_child("w:footnoteReference"), "w:id").set_value(id);

    pugi::xml_node fn = m_impl->m_footnotes_doc.child("w:footnotes").append_child("w:footnote");
    ensure_attr(fn, "w:id").set_value(id);
    pugi::xml_node p = fn.append_child("w:p");
    pugi::xml_node r_mark = p.append_child("w:r");
    pugi::xml_node mark_rPr = ensure_rPr(r_mark);
    ensure_attr(ensure_child(mark_rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(mark_rPr);
    r_mark.append_child("w:footnoteRef");

    Paragraph fn_para(to_handle(p), self_anchor());
    fn_para.add_run(std::format(" {}", text), style);
    return id;
}

int Document::add_endnote(Paragraph target_paragraph, std::string_view text, const TextStyle& style) {
    if (!m_impl || !target_paragraph) return -1;
    m_impl->ensure_endnotes_initialized();
    const int id = next_endnote_id();

    pugi::xml_node r_ref = to_node(target_paragraph.raw_handle()).append_child("w:r");
    pugi::xml_node rPr = ensure_rPr(r_ref);
    ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(rPr);
    ensure_attr(r_ref.append_child("w:endnoteReference"), "w:id").set_value(id);

    pugi::xml_node en = m_impl->m_endnotes_doc.child("w:endnotes").append_child("w:endnote");
    ensure_attr(en, "w:id").set_value(id);
    pugi::xml_node p = en.append_child("w:p");
    pugi::xml_node r_mark = p.append_child("w:r");
    pugi::xml_node mark_rPr = ensure_rPr(r_mark);
    ensure_attr(ensure_child(mark_rPr, "w:vertAlign"), "w:val") = "superscript";
    sort_rPr(mark_rPr);
    r_mark.append_child("w:endnoteRef");

    Paragraph en_para(to_handle(p), self_anchor());
    en_para.add_run(std::format(" {}", text), style);
    return id;
}

std::vector<NoteInfo> Document::footnotes() const {
    std::vector<NoteInfo> res;
    if (!m_impl || !m_impl->m_has_footnotes_doc) return res;
    for (pugi::xml_node fn : m_impl->m_footnotes_doc.child("w:footnotes").children("w:footnote")) {
        const int id = fn.attribute("w:id").as_int(-1);
        if (id <= 0) continue;
        std::string txt;
        for (pugi::xml_node p : fn.children("w:p")) {
            txt += Paragraph(to_handle(p), self_anchor()).text();
        }
        if (!txt.empty() && txt.front() == ' ') txt.erase(0, 1);
        res.push_back(NoteInfo{.id = id, .text = std::move(txt), .is_endnote = false});
    }
    return res;
}

std::vector<NoteInfo> Document::endnotes() const {
    std::vector<NoteInfo> res;
    if (!m_impl || !m_impl->m_has_endnotes_doc) return res;
    for (pugi::xml_node en : m_impl->m_endnotes_doc.child("w:endnotes").children("w:endnote")) {
        const int id = en.attribute("w:id").as_int(-1);
        if (id <= 0) continue;
        std::string txt;
        for (pugi::xml_node p : en.children("w:p")) {
            txt += Paragraph(to_handle(p), self_anchor()).text();
        }
        if (!txt.empty() && txt.front() == ' ') txt.erase(0, 1);
        res.push_back(NoteInfo{.id = id, .text = std::move(txt), .is_endnote = true});
    }
    return res;
}

int Document::add_comment(Paragraph target_paragraph,
                          std::string_view text,
                          std::string_view author,
                          std::string_view initials,
                          std::string_view date_iso8601) {
    if (!m_impl || !target_paragraph) return -1;
    m_impl->ensure_comments_initialized();
    const int id = next_comment_id();

    pugi::xml_node p_node = to_node(target_paragraph.raw_handle());
    pugi::xml_node pPr = p_node.child("w:pPr");
    pugi::xml_node start_node = pPr
        ? p_node.insert_child_after("w:commentRangeStart", pPr)
        : p_node.prepend_child("w:commentRangeStart");
    ensure_attr(start_node, "w:id").set_value(id);

    pugi::xml_node end_node = p_node.append_child("w:commentRangeEnd");
    ensure_attr(end_node, "w:id").set_value(id);

    pugi::xml_node ref_run = p_node.append_child("w:r");
    ensure_attr(ref_run.append_child("w:commentReference"), "w:id").set_value(id);

    pugi::xml_node cm = m_impl->m_comments_doc.child("w:comments").append_child("w:comment");
    ensure_attr(cm, "w:id").set_value(id);
    set_attr_utf8(cm, "w:author", author);
    set_attr_utf8(cm, "w:initials", initials);
    const std::string iso_date = date_iso8601.empty() ? current_iso8601_utc() : std::string(date_iso8601);
    set_attr_utf8(cm, "w:date", iso_date);

    Paragraph cm_para(to_handle(cm.append_child("w:p")), self_anchor());
    cm_para.add_run(text);
    return id;
}

std::vector<CommentInfo> Document::comments() const {
    std::vector<CommentInfo> res;
    if (!m_impl || !m_impl->m_has_comments_doc) return res;
    for (pugi::xml_node cm : m_impl->m_comments_doc.child("w:comments").children("w:comment")) {
        CommentInfo info;
        info.id = cm.attribute("w:id").as_int(0);
        info.author = cm.attribute("w:author").as_string();
        info.initials = cm.attribute("w:initials").as_string();
        info.date_iso8601 = cm.attribute("w:date").as_string();
        for (pugi::xml_node p : cm.children("w:p")) {
            if (!info.text.empty()) info.text += '\n';
            info.text += Paragraph(to_handle(p), self_anchor()).text();
        }
        res.push_back(std::move(info));
    }
    return res;
}

void Document::accept_all_revisions_and_strip_comments() {
    if (!m_impl) return;
    // sanitize удаляет и перемещает узлы во всех частях (тело, колонтитулы, сноски) — в том числе
    // строки и сами таблицы, на которые мог ссылаться кэш структуры таблиц
    m_impl->invalidate_dom_caches();
    if (m_impl->m_body) {
        sanitize_revisions_and_comments_in_node(m_impl->m_body);
        // Принятие правок меняет список прямых детей body (распаковка w:ins/w:moveTo)
        m_impl->invalidate_sect_pr_cache();
    }
    for (auto& hf : m_impl->m_header_footers) {
        if (hf.xml_doc) {
            sanitize_revisions_and_comments_in_node(*hf.xml_doc);
        }
    }
    // Сноски и концевые сноски тоже содержат правки и могут ссылаться на удаляемый
    // comments.xml — без обхода в них остаются непринятые ревизии и висячие ссылки.
    if (m_impl->m_has_footnotes_doc) {
        sanitize_revisions_and_comments_in_node(m_impl->m_footnotes_doc);
    }
    if (m_impl->m_has_endnotes_doc) {
        sanitize_revisions_and_comments_in_node(m_impl->m_endnotes_doc);
    }
    m_impl->m_comments_doc.reset();
    m_impl->m_has_comments_doc = false;
    m_impl->m_comments_rels.clear();
    m_impl->m_comments_rels_doc.reset();
    m_impl->m_removed_archive_files.insert("word/comments.xml");
    m_impl->m_removed_archive_files.insert("word/_rels/comments.xml.rels");

    if (m_impl->m_has_rels_doc) {
        pugi::xml_node rels = find_child_by_local_name(m_impl->m_rels_doc, "Relationships");
        for (pugi::xml_node r = rels.first_child(); r;) {
            pugi::xml_node next = r.next_sibling();
            std::string_view type = r.attribute("Type").as_string();
            if (type.ends_with("/comments")) {
                rels.remove_child(r);
            }
            r = next;
        }
    }
    if (m_impl->m_has_content_types_doc) {
        pugi::xml_node types = find_child_by_local_name(m_impl->m_content_types_doc, "Types");
        for (pugi::xml_node o = types.first_child(); o;) {
            pugi::xml_node next = o.next_sibling();
            if (ascii_iequals(o.attribute("PartName").as_string(), "/word/comments.xml")) {
                types.remove_child(o);
            }
            o = next;
        }
    }
}

void Document::set_page_color(std::string_view hex_color) {
    if (!m_impl) return;
    m_impl->ensure_body_initialized();
    pugi::xml_node root = find_child_by_local_name(m_impl->m_doc, "document");
    if (!root) return;
    pugi::xml_node bg = root.child("w:background");
    if (!bg) bg = root.insert_child_before("w:background", root.child("w:body"));
    const std::string clean = sanitize_hex_color(hex_color, "FFFFFF");
    ensure_attr(bg, "w:color").set_value(clean.c_str());
}

std::string Document::page_color() const {
    if (!m_impl || !m_impl->m_body) return "";
    pugi::xml_node root = find_child_by_local_name(m_impl->m_doc, "document");
    pugi::xml_node bg = root ? root.child("w:background") : pugi::xml_node{};
    return bg ? bg.attribute("w:color").as_string() : "";
}

void Document::clear_page_color() {
    if (!m_impl) return;
    if (pugi::xml_node root = find_child_by_local_name(m_impl->m_doc, "document")) {
        root.remove_child("w:background");
    }
}

void Document::clear_watermark() {
    if (!m_impl) return;
    for (auto& entry : m_impl->m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            pugi::xml_node hdr_root = find_child_by_local_name(*entry.xml_doc, "hdr");
            std::vector<pugi::xml_node> wm_shapes;
            for_each_descendant(*entry.xml_doc, [&](pugi::xml_node cur) {
                if (std::strcmp(cur.name(), "v:shape") == 0) {
                    std::string_view id = cur.attribute("id").as_string();
                    if (id.starts_with("PowerPlusWatermark")) {
                        wm_shapes.push_back(cur);
                    }
                }
            });

            for (pugi::xml_node shape : wm_shapes) {
                pugi::xml_node pict = shape.parent();
                pugi::xml_node r = pict ? pict.parent() : pugi::xml_node();
                pugi::xml_node p = r ? r.parent() : pugi::xml_node();
                if (pict && std::strcmp(pict.name(), "w:pict") == 0) {
                    pict.remove_child(shape);
                    if (!pict.first_child()) {
                        r.remove_child(pict);
                        if (r && !r.first_child()) {
                            p.remove_child(r);
                            if (p && (!p.first_child() || (p.first_child() == p.child("w:pPr") && !p.first_child().next_sibling()))) {
                                p.parent().remove_child(p);
                            }
                        }
                    }
                }
            }
            if (hdr_root && !hdr_root.child("w:p") && !hdr_root.child("w:tbl")) {
                hdr_root.append_child("w:p");
            }
        }
    }
}

bool Document::has_watermark() const {
    if (!m_impl) return false;
    for (const auto& entry : m_impl->m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            bool found = false;
            for_each_descendant(*entry.xml_doc, [&](pugi::xml_node cur) noexcept -> bool {
                if (std::strcmp(cur.name(), "v:shape") == 0) {
                    std::string_view id = cur.attribute("id").as_string();
                    if (id.starts_with("PowerPlusWatermark")) {
                        found = true;
                        return false;
                    }
                }
                return true;
            });
            if (found) return true;
        }
    }
    return false;
}

void Document::set_watermark(std::string_view text, std::string_view color_hex, WatermarkLayout layout) {
    if (!m_impl) return;
    WatermarkOptions opt;
    opt.text = text;
    opt.color_hex = color_hex;
    opt.layout = layout;
    set_watermark(opt);
}

void Document::set_watermark(const WatermarkOptions& opt) {
    if (!m_impl) return;
    clear_watermark();

    const std::string safe_font = sanitize_css_font_family(opt.font_family);

    auto inject_into_header = [&](Header h) {
        Paragraph p = h.add_paragraph();
        p.set_spacing(0.0, 0.0);

        pugi::xml_node r = to_node(p.add_run().raw_handle());
        ensure_child(r, "w:rPr").append_child("w:noProof");
        pugi::xml_node pict = r.append_child("w:pict");

        pugi::xml_node hdr_node = to_node(h.raw_handle());
        bool has_shapetype = false;
        for_each_descendant(hdr_node, [&](pugi::xml_node cur) noexcept -> bool {
            if (std::strcmp(cur.name(), "v:shapetype") == 0 &&
                std::strcmp(cur.attribute("id").as_string(), "_x0000_t136") == 0) {
                has_shapetype = true;
                return false;
            }
            return true;
        });

        if (!has_shapetype) {
            pugi::xml_node shapetype = pict.append_child("v:shapetype");
            ensure_attr(shapetype, "id") = "_x0000_t136";
            ensure_attr(shapetype, "coordsize") = "21600,21600";
            ensure_attr(shapetype, "o:spt") = "136";
            ensure_attr(shapetype, "adj") = "10800";
            ensure_attr(shapetype, "path") = "m@7,l@8,m@5,21600l@11,21600e";

            pugi::xml_node formulas = shapetype.append_child("v:formulas");
            const char* eqns[] = {
                "sum #0 0 10800", "prod #0 2 1", "sum 21600 0 @1", "sum 0 0 @2", "sum 21600 0 @3",
                "if @0 @3 0", "if @0 21600 @1", "if @0 0 @2", "if @0 @4 21600", "mid @5 @6",
                "mid @8 @5", "mid @7 @8", "mid @6 @7", "sum @6 0 @5"
            };
            for (const char* eq : eqns) {
                formulas.append_child("v:f").append_attribute("eqn") = eq;
            }

            pugi::xml_node path = shapetype.append_child("v:path");
            path.append_attribute("textpathok") = "t";
            path.append_attribute("o:connecttype") = "custom";
            path.append_attribute("o:connectlocs") = "@9,0;@10,10800;@11,21600;@12,10800";
            path.append_attribute("o:connectangles") = "270,180,90,0";

            pugi::xml_node textpath_el = shapetype.append_child("v:textpath");
            textpath_el.append_attribute("on") = "t";
            textpath_el.append_attribute("fitpath") = "t";

            pugi::xml_node handles = shapetype.append_child("v:handles");
            pugi::xml_node vh = handles.append_child("v:h");
            vh.append_attribute("position") = "#0,bottomRight";
            vh.append_attribute("xrange") = "6629,14971";

            pugi::xml_node lock = shapetype.append_child("o:lock");
            lock.append_attribute("v:ext") = "edit";
            lock.append_attribute("text") = "t";
            lock.append_attribute("shapetype") = "t";
        }

        pugi::xml_node shape = pict.append_child("v:shape");
        const std::string shape_id = std::format("PowerPlusWatermarkObject{}", next_docpr_id());
        ensure_attr(shape, "id") = shape_id.c_str();
        ensure_attr(shape, "o:spid") = "_x0000_s2049";
        ensure_attr(shape, "type") = "#_x0000_t136";
        ensure_attr(shape, "o:allowincell") = "f";
        ensure_attr(shape, "stroked") = "f";

        const double w_pt = std::isfinite(opt.width_pt) && opt.width_pt > 0.0 ? opt.width_pt : 480.0;
        const double h_pt = std::isfinite(opt.height_pt) && opt.height_pt > 0.0 ? opt.height_pt : 120.0;
        const std::string style_str = std::format(
            "position:absolute;margin-left:0;margin-top:0;"
            "width:{}pt;height:{}pt;"
            "z-index:-251657216;"
            "mso-position-horizontal:center;mso-position-horizontal-relative:margin;"
            "mso-position-vertical:center;mso-position-vertical-relative:margin;{}",
            w_pt,
            h_pt,
            opt.layout == WatermarkLayout::Diagonal ? "rotation:315;" : ""
        );
        ensure_attr(shape, "style") = style_str.c_str();

        const std::string clean_col = sanitize_hex_color(opt.color_hex, "C0C0C0");
        const std::string color = std::format("#{}", clean_col);
        ensure_attr(shape, "fillcolor") = color.c_str();

        pugi::xml_node fill = shape.append_child("v:fill");
        const double op_val = std::isfinite(opt.opacity) ? opt.opacity : 0.5;
        const int pct = std::clamp(static_cast<int>(std::round(op_val * 100.0)), 5, 100);
        const std::string opacity_str = std::format("{}%", pct);
        ensure_attr(fill, "opacity") = opacity_str.c_str();

        pugi::xml_node textpath = shape.append_child("v:textpath");
        const double fsize = (std::isfinite(opt.font_size_pt) && opt.font_size_pt > 0.0) ? opt.font_size_pt : 1.0;
        const std::string tp_style = std::format("font-family:\"{}\";font-size:{}pt", safe_font, fsize);
        ensure_attr(textpath, "style") = tp_style.c_str();
        ensure_attr(textpath, "string") = opt.text.c_str();

        pugi::xml_node wrap = shape.append_child("w10:wrap");
        ensure_attr(wrap, "anchorx") = "margin";
        ensure_attr(wrap, "anchory") = "margin";
    };

    // Водяной знак ставится в колонтитулы КАЖДОЙ секции: clear_watermark() чистит все
    // секции, а вставка только в last_section() оставляла остальные секции без знака
    // (визуально знак пропадал на всех страницах, кроме принадлежащих последней секции).
    for (Section& sect : sections()) {
        inject_into_header(sect.header(HeaderFooterType::Default));
        if (sect.different_first_page() || sect.has_header(HeaderFooterType::FirstPage)) {
            inject_into_header(sect.header(HeaderFooterType::FirstPage));
        }
        if (m_impl->m_different_odd_even || sect.has_header(HeaderFooterType::EvenPages)) {
            inject_into_header(sect.header(HeaderFooterType::EvenPages));
        }
    }
}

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

TextRun Document::add_hyperlink(Paragraph target_paragraph,
                                std::string_view text,
                                std::string_view url,
                                const TextStyle& style,
                                std::string_view tooltip) {
    if (!m_impl || !target_paragraph) return TextRun{};
    if (!url.empty() && url.front() == '#') {
        return add_internal_hyperlink(target_paragraph, text, url.substr(1), style, tooltip);
    }

    const std::size_t uid = next_docpr_id();
    Impl::EmbeddedHyperlink hl;
    hl.rel_id = std::format("rIdHl{}", uid);
    hl.url = sanitize_xml_utf8(url);

    pugi::xml_node target_p = to_node(target_paragraph.raw_handle());
    hl.in_secondary_part = m_impl->register_relationship_for_node(
        target_p,
        hl.rel_id,
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink",
        hl.url,
        "External",
        hl.owner_part
    );

    std::string rel_id_copy = hl.rel_id;
    m_impl->m_hyperlinks.push_back(std::move(hl));
    return target_paragraph.add_external_hyperlink_with_rel(rel_id_copy, text, style, tooltip);
}

Paragraph Document::add_hyperlink(std::string_view text,
                                  std::string_view url,
                                  const TextStyle& style,
                                  Alignment align,
                                  std::string_view tooltip) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_hyperlink(p, text, url, style, tooltip);
    return p;
}

TextRun Document::add_internal_hyperlink(Paragraph target_paragraph,
                                         std::string_view text,
                                         std::string_view anchor,
                                         const TextStyle& style,
                                         std::string_view tooltip) {
    if (!m_impl || !target_paragraph) return TextRun{};
    return target_paragraph.add_internal_hyperlink(anchor, text, style, tooltip);
}

Paragraph Document::add_internal_hyperlink(std::string_view text,
                                           std::string_view anchor,
                                           const TextStyle& style,
                                           Alignment align,
                                           std::string_view tooltip) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_internal_hyperlink(anchor, text, style, tooltip);
    return p;
}

int Document::add_bookmark(Paragraph target_paragraph, std::string_view bookmark_name) {
    if (!m_impl || !target_paragraph) return -1;
    const int id = next_bookmark_id();
    return target_paragraph.add_bookmark(bookmark_name, id);
}

std::vector<BookmarkInfo> Document::bookmarks() const {
    std::vector<BookmarkInfo> all;
    if (!m_impl || !m_impl->m_body) return all;
    for_each_descendant(m_impl->m_body, [&](pugi::xml_node bm) {
        if (std::strcmp(bm.name(), "w:bookmarkStart") == 0) {
            BookmarkInfo info;
            info.id = bm.attribute("w:id").as_int(0);
            info.name = bm.attribute("w:name").as_string();
            if (!info.name.empty()) {
                all.push_back(std::move(info));
            }
        }
    });
    return all;
}

std::vector<HyperlinkInfo> Document::hyperlinks() const {
    std::vector<HyperlinkInfo> all;
    if (!m_impl || !m_impl->m_body) return all;
    for (pugi::xml_node p_node : collect_descendant_paragraphs(m_impl->m_body)) {
        bool in_toc_sdt = false;
        for (pugi::xml_node anc = p_node.parent(); anc && anc != m_impl->m_body; anc = anc.parent()) {
            if (std::strcmp(anc.name(), "w:sdt") == 0) {
                pugi::xml_node gallery = anc.child("w:sdtPr").child("w:docPartObj").child("w:docPartGallery");
                if (gallery && std::strcmp(gallery.attribute("w:val").as_string(), "Table of Contents") == 0) {
                    in_toc_sdt = true;
                    break;
                }
            }
        }
        if (in_toc_sdt) continue;

        auto hls = Paragraph(to_handle(p_node), self_anchor()).hyperlinks();
        for (auto& info : hls) {
            if (!info.relationship_id.empty()) {
                const std::string scoped_key = make_scoped_rel_key(kMainDocPart, info.relationship_id);
                if (auto it = m_impl->m_known_rels.find(scoped_key); it != m_impl->m_known_rels.end()) {
                    info.url = it->second;
                } else if (auto it2 = m_impl->m_known_rels.find(info.relationship_id); it2 != m_impl->m_known_rels.end()) {
                    info.url = it2->second;
                } else {
                    for (const auto& emb : m_impl->m_hyperlinks) {
                        if (emb.owner_part == kMainDocPart && emb.rel_id == info.relationship_id) {
                            info.url = emb.url;
                            break;
                        }
                    }
                }
            }
            all.push_back(std::move(info));
        }
    }
    return all;
}

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px) {
    if (!m_impl) return false;
    const std::string path_u8 = path_to_utf8(image_path);
    std::ifstream f(image_path, std::ios::binary | std::ios::ate);
    if (!f) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "Не удалось открыть изображение", path_u8, errno);
        return false;
    }
    std::streamsize sz = f.tellg();
    if (sz <= 0) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "Файл изображения пуст", path_u8);
        return false;
    }
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(data.data()), sz)) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "Ошибка чтения файла изображения", path_u8, errno);
        return false;
    }
    const std::string ext_u8 = path_to_utf8(image_path.extension());
    return add_image_from_memory(target_paragraph, data.data(), data.size(), ext_u8, width_px, height_px);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    if (!p) return Paragraph{};
    p.set_alignment(align);
    if (!add_image(p, image_path, width_px, height_px)) {
        remove_paragraph(p);
        return Paragraph{};
    }
    return p;
}

bool Document::add_image_from_memory(Paragraph target_paragraph,
                                     const void* data,
                                     size_t size_bytes,
                                     std::string_view extension,
                                     double width_px,
                                     double height_px) {
    if (!m_impl) return false;
    if (!data || size_bytes == 0 || !target_paragraph) {
        m_impl->set_error(ErrorCode::InvalidArgument, "Некорректные данные или целевой абзац для вставки изображения");
        return false;
    }
    const std::size_t uid = next_docpr_id();
    Impl::EmbeddedMedia m;
    m.rel_id = std::format("rIdImg{}", uid);
    m.extension = sanitize_media_extension(extension);
    m.filename = std::format("image{}.{}", uid, m.extension);
    m.target_in_word = std::format("media/{}", m.filename);
    m.archive_path = std::format("word/{}", m.target_in_word);
    m.is_lazy_in_source = false;
    m.content_type = mime_type_for_extension(m.extension);

    const auto* pbytes = static_cast<const std::uint8_t*>(data);
    m.data.assign(pbytes, pbytes + size_bytes);

    m_impl->m_removed_archive_files.erase(m.archive_path);

    pugi::xml_node target_p = to_node(target_paragraph.raw_handle());
    m.in_secondary_part = m_impl->register_relationship_for_node(
        target_p,
        m.rel_id,
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image",
        m.target_in_word,
        "",
        m.owner_part
    );

    pugi::xml_node r = target_p.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(height_px));

    pugi::xml_node eff_ext = inline_node.append_child("wp:effectExtent");
    ensure_attr(eff_ext, "l") = "0";
    ensure_attr(eff_ext, "t") = "0";
    ensure_attr(eff_ext, "r") = "0";
    ensure_attr(eff_ext, "b") = "0";

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(docPr, "name") = m.filename.c_str();

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    pugi::xml_node locks = cNv.append_child("a:graphicFrameLocks");
    ensure_attr(locks, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    ensure_attr(locks, "noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node pic = graphicData.append_child("pic:pic");
    ensure_attr(pic, "xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node nvPicPr = pic.append_child("pic:nvPicPr");
    pugi::xml_node cNvPr = nvPicPr.append_child("pic:cNvPr");
    ensure_attr(cNvPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(cNvPr, "name") = m.filename.c_str();
    nvPicPr.append_child("pic:cNvPicPr");

    pugi::xml_node blipFill = pic.append_child("pic:blipFill");
    pugi::xml_node blip = blipFill.append_child("a:blip");
    ensure_attr(blip, "xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ensure_attr(blip, "r:embed") = m.rel_id.c_str();
    blipFill.append_child("a:stretch").append_child("a:fillRect");

    pugi::xml_node spPr = pic.append_child("pic:spPr");
    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    ensure_attr(off, "x") = "0";
    ensure_attr(off, "y") = "0";
    pugi::xml_node ext_node = xfrm.append_child("a:ext");
    ensure_attr(ext_node, "cx").set_value(px_to_emu(width_px));
    ensure_attr(ext_node, "cy").set_value(px_to_emu(height_px));
    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    prstGeom.append_attribute("prst") = "rect";
    prstGeom.append_child("a:avLst");

    m_impl->m_media.push_back(std::move(m));
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

std::vector<std::uint8_t> Document::extract_image_data(std::string_view rel_id_or_archive_path) const {
    if (!m_impl) return {};
    std::string resolved_archive_path;

    // rel_id уникален только внутри своей части OPC (document.xml, footnotes.xml, ...):
    // «rId1» может указывать на разные картинки в document.xml.rels и footnotes.xml.rels,
    // а footnotes.xml.rels загружается раньше. Приоритет — связи document.xml;
    // archive_path и target_in_word глобально уникальны и матчатся напрямую.
    const auto* preferred = static_cast<const Impl::EmbeddedMedia*>(nullptr);
    const auto* candidate = static_cast<const Impl::EmbeddedMedia*>(nullptr);
    for (const auto& m : m_impl->m_media) {
        if (m.archive_path == rel_id_or_archive_path || m.target_in_word == rel_id_or_archive_path) {
            preferred = &m;
            break;
        }
        if (m.rel_id == rel_id_or_archive_path) {
            if (m.owner_part == kMainDocPart) {
                preferred = &m;
            } else if (!candidate) {
                candidate = &m;
            }
        }
    }
    const auto* selected = preferred ? preferred : candidate;
    if (selected) {
        if (!selected->is_lazy_in_source && !selected->data.empty()) {
            return selected->data;
        }
        resolved_archive_path = selected->archive_path;
    }

    if (resolved_archive_path.empty()) {
        std::string_view target_sv = rel_id_or_archive_path;
        const std::string scoped_key = make_scoped_rel_key(kMainDocPart, rel_id_or_archive_path);
        if (auto it = m_impl->m_known_rels.find(scoped_key); it != m_impl->m_known_rels.end()) {
            target_sv = it->second;
        } else if (auto it2 = m_impl->m_known_rels.find(rel_id_or_archive_path); it2 != m_impl->m_known_rels.end()) {
            target_sv = it2->second;
        }

        const std::string_view base_dir = target_sv.starts_with("word/") ? std::string_view{} : std::string_view("word");
        if (!resolve_safe_opc_target(target_sv, base_dir, resolved_archive_path)) {
            return {};
        }
    }

    ZipReaderGuard reader;
    bool opened = false;
    std::error_code fs_ec;
    if (!m_impl->m_source_path.empty() && std::filesystem::exists(m_impl->m_source_path, fs_ec)) {
        opened = reader.open_file(m_impl->m_source_path);
    } else if (!m_impl->m_source_memory_archive.empty()) {
        opened = reader.open_memory(m_impl->m_source_memory_archive);
    }

    if (opened) {
        int idx = mz_zip_reader_locate_file(reader.ptr(), resolved_archive_path.c_str(), nullptr, 0);
        if (idx >= 0) {
            size_t sz = 0;
            ErrorCode err = ErrorCode::Success;
            std::string err_msg;
            ExtractedPartBuffer buf = reader.extract_part_safe(idx, m_impl->m_security_limits, sz, err, err_msg);
            if (buf) {
                const auto* p = static_cast<const std::uint8_t*>(buf.get());
                return std::vector<std::uint8_t>(p, p + sz);
            }
        }
    }
    return {};
}

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    if (!m_impl || !target_paragraph) return false;
    const std::size_t uid = next_docpr_id();
    Impl::EmbeddedChart c;
    c.rel_id = std::format("rIdChart{}", uid);
    std::string fname = std::format("chart{}.xml", uid);
    c.target_in_word = std::format("charts/{}", fname);
    c.archive_path = std::format("word/{}", c.target_in_word);
    c.width_px = chart.width_px;
    c.height_px = chart.height_px;

    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">\n"
        "  <c:chart>\n";

    if (!chart.title.empty()) {
        xml += std::format(
            "    <c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>{}</a:t></a:r></a:p></c:rich></c:tx>"
            "<c:layout/><c:overlay val=\"0\"/></c:title>\n"
            "    <c:autoTitleDeleted val=\"0\"/>\n",
            escape_xml(chart.title)
        );
    } else {
        xml += "    <c:autoTitleDeleted val=\"1\"/>\n";
    }

    xml += "    <c:plotArea>\n      <c:layout/>\n";

    if (chart.type == ChartType::Bar) {
        xml += "      <c:barChart>\n        <c:barDir val=\"col\"/><c:grouping val=\"clustered\"/><c:varyColors val=\"0\"/>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "      <c:lineChart>\n        <c:grouping val=\"standard\"/><c:varyColors val=\"0\"/>\n";
    } else {
        // По dml-chart.xsd (CT_PieChart): c:varyColors идет ДО c:ser, а c:firstSliceAng — строго ПОСЛЕ всех c:ser
        xml += "      <c:pieChart>\n        <c:varyColors val=\"1\"/>\n";
    }

    for (size_t s_idx = 0; s_idx < chart.series.size(); ++s_idx) {
        const auto& s = chart.series[s_idx];
        xml += std::format(
            "        <c:ser>\n"
            "          <c:idx val=\"{}\"/><c:order val=\"{}\"/>\n"
            "          <c:tx><c:v>{}</c:v></c:tx>\n"
            "          <c:cat><c:strLit><c:ptCount val=\"{}\"/>\n",
            s_idx, s_idx, escape_xml(s.name), chart.categories.size()
        );
        for (size_t i = 0; i < chart.categories.size(); ++i) {
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, escape_xml(chart.categories[i]));
        }
        xml += std::format(
            "          </c:strLit></c:cat>\n"
            "          <c:val><c:numLit><c:ptCount val=\"{}\"/>\n",
            s.values.size()
        );
        for (size_t i = 0; i < s.values.size(); ++i) {
            const double val = std::isfinite(s.values[i]) ? s.values[i] : 0.0;
            xml += std::format("            <c:pt idx=\"{}\"><c:v>{}</c:v></c:pt>\n", i, val);
        }
        xml += "          </c:numLit></c:val>\n        </c:ser>\n";
    }

    if (chart.type == ChartType::Bar) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:barChart>\n";
    } else if (chart.type == ChartType::Line) {
        xml += "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:lineChart>\n";
    } else {
        xml += "        <c:firstSliceAng val=\"0\"/>\n      </c:pieChart>\n";
    }

    if (chart.type != ChartType::Pie) {
        xml +=
            "      <c:catAx><c:axId val=\"1\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling>"
            "<c:delete val=\"0\"/><c:axPos val=\"b\"/><c:tickLblPos val=\"nextTo\"/>"
            "<c:crossAx val=\"2\"/><c:crosses val=\"autoZero\"/><c:auto val=\"1\"/><c:lblAlgn val=\"ctr\"/><c:lblOffset val=\"100\"/></c:catAx>\n"
            "      <c:valAx><c:axId val=\"2\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling>"
            "<c:delete val=\"0\"/><c:axPos val=\"l\"/><c:tickLblPos val=\"nextTo\"/>"
            "<c:crossAx val=\"1\"/><c:crosses val=\"autoZero\"/><c:crossBetween val=\"between\"/></c:valAx>\n";
    }

    xml +=
        "    </c:plotArea>\n"
        "    <c:legend><c:legendPos val=\"r\"/><c:layout/><c:overlay val=\"0\"/></c:legend>\n"
        "    <c:plotVisOnly val=\"1\"/>\n"
        "    <c:dispBlanksAs val=\"gap\"/>\n"
        "  </c:chart>\n"
        "</c:chartSpace>\n";

    if (is_valid_utf8_xml(xml)) {
        c.xml_content = std::move(xml);
    } else {
        c.xml_content = sanitize_utf8_xml(xml);
    }
    c.parsed = parse_chart_xml(c.xml_content);
    c.parsed.width_px = c.width_px;
    c.parsed.height_px = c.height_px;

    m_impl->m_removed_archive_files.erase(c.archive_path);

    pugi::xml_node target_p = to_node(target_paragraph.raw_handle());
    c.in_secondary_part = m_impl->register_relationship_for_node(
        target_p,
        c.rel_id,
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart",
        c.target_in_word,
        "",
        c.owner_part
    );

    pugi::xml_node r = target_p.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(chart.width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(chart.height_px));

    pugi::xml_node eff_ext = inline_node.append_child("wp:effectExtent");
    ensure_attr(eff_ext, "l") = "0";
    ensure_attr(eff_ext, "t") = "0";
    ensure_attr(eff_ext, "r") = "0";
    ensure_attr(eff_ext, "b") = "0";

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(docPr, "name") = "Chart";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    pugi::xml_node locks = cNv.append_child("a:graphicFrameLocks");
    ensure_attr(locks, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    ensure_attr(locks, "noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/chart";

    pugi::xml_node chartNode = graphicData.append_child("c:chart");
    ensure_attr(chartNode, "xmlns:c") = "http://schemas.openxmlformats.org/drawingml/2006/chart";
    ensure_attr(chartNode, "xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ensure_attr(chartNode, "r:id") = c.rel_id.c_str();

    m_impl->m_charts.push_back(std::move(c));
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

Paragraph Document::add_chart(const ChartData& chart, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_chart(p, chart);
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> all;
    if (!m_impl || !m_impl->m_body) return all;

    for (pugi::xml_node p_node : collect_descendant_paragraphs(m_impl->m_body)) {
        auto cs = Paragraph(to_handle(p_node), self_anchor()).charts();
        for (auto& info : cs) {
            for (const auto& emb : m_impl->m_charts) {
                if (emb.owner_part == kMainDocPart && emb.rel_id == info.relationship_id) {
                    info.archive_path = emb.archive_path;
                    break;
                }
            }
            if (const Impl::EmbeddedChart* emb = m_impl->find_chart(info.relationship_id)) {
                info.title = emb->parsed.title;
                info.type = emb->parsed.type;
            }
            all.push_back(std::move(info));
        }
    }
    return all;
}

ChartData Document::extract_chart_data(std::string_view rel_id_or_archive_path) const {
    if (!m_impl) return ChartData{};
    // Данные парсились один раз при создании записи (load_from_zip_reader / add_chart) —
    // здесь только поиск записи и копирование готового результата
    if (const Impl::EmbeddedChart* c = m_impl->find_chart(rel_id_or_archive_path)) {
        ChartData cd = c->parsed;
        cd.width_px = c->width_px;
        cd.height_px = c->height_px;
        return cd;
    }
    return ChartData{};
}

TextBox Document::add_text_box(const TextBoxOptions& options, Alignment align) {
    if (!m_impl) return TextBox{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_text_box(options);
}

Equation Document::add_equation(Alignment align) {
    if (!m_impl) return Equation{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_equation();
}

Paragraph Document::add_symbol(Symbol sym, const TextStyle& style, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_symbol(sym, style);
    return p;
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
}

bool Document::Impl::write_to_zip_writer(ZipWriterGuard& writer, std::string_view target_label) {
    std::lock_guard<std::mutex> io_lock(m_io_mutex);
    refresh_tables_of_contents();
    purge_unused_resources();

    ZipReaderGuard source_reader;
    bool source_opened = false;
    std::error_code fs_ec;
    if (!m_source_path.empty() && std::filesystem::exists(m_source_path, fs_ec)) {
        source_opened = source_reader.open_file(m_source_path);
    } else if (!m_source_memory_archive.empty()) {
        source_opened = source_reader.open_memory(m_source_memory_archive);
    }

    auto source_has_file = [&](const char* archive_entry) noexcept -> bool {
        if (!source_opened) return false;
        return mz_zip_reader_locate_file(source_reader.ptr(), archive_entry, nullptr, 0) >= 0;
    };

    StringSet written_files;
    written_files.reserve(64);
    for (const auto& rem_path : m_removed_archive_files) {
        written_files.insert(rem_path);
    }

    bool has_lists = uses_list_numbering(m_doc);
    // Включаем <w:updateFields w:val="true"/> только когда это явно запрошено (например, для TOC),
    // так как обычные поля PAGE / NUMPAGES в колонтитулах Word вычисляет сам без всплывающего окна
    const bool has_fields = m_update_fields_on_open;
    for (const auto& hf : m_header_footers) {
        if (hf.xml_doc && !has_lists && uses_list_numbering(*hf.xml_doc)) {
            has_lists = true;
        }
    }
    if (!has_lists && m_has_footnotes_doc) has_lists = uses_list_numbering(m_footnotes_doc);
    if (!has_lists && m_has_endnotes_doc)  has_lists = uses_list_numbering(m_endnotes_doc);
    if (!has_lists && m_has_comments_doc)  has_lists = uses_list_numbering(m_comments_doc);

    const bool pretty = m_pretty_print_xml;

    std::string doc_xml = serialize_xml_doc(m_doc, 16384, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/document.xml", doc_xml.data(), doc_xml.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/document.xml", target_label);
        return false;
    }
    written_files.insert("word/document.xml");

    auto write_secondary_part_rels = [&](std::string_view rels_archive_path,
                                         const std::shared_ptr<pugi::xml_document>& base_rels_doc,
                                         const std::vector<PartRelationship>& extra_rels) -> bool {
        if (extra_rels.empty() && !base_rels_doc) return true;
        pugi::xml_document part_rels_doc;
        if (base_rels_doc) {
            part_rels_doc.reset(*base_rels_doc);
        } else {
            pugi::xml_node decl = part_rels_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node root = ensure_root_element(part_rels_doc, "Relationships", "Relationships");
        if (!root.attribute("xmlns")) {
            root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
        }
        for (const auto& pr : extra_rels) {
            bool updated = false;
            for (pugi::xml_node r : root.children()) {
                if (local_name(r.name()) == "Relationship" && r.attribute("Id").as_string() == pr.rel_id) {
                    ensure_attr(r, "Type") = pr.type.c_str();
                    ensure_attr(r, "Target") = pr.target.c_str();
                    if (!pr.target_mode.empty()) ensure_attr(r, "TargetMode") = pr.target_mode.c_str();
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                pugi::xml_node r = root.append_child("Relationship");
                r.append_attribute("Id") = pr.rel_id.c_str();
                r.append_attribute("Type") = pr.type.c_str();
                r.append_attribute("Target") = pr.target.c_str();
                if (!pr.target_mode.empty()) {
                    r.append_attribute("TargetMode") = pr.target_mode.c_str();
                }
            }
        }
        std::string rels_str = serialize_xml_doc(part_rels_doc, 1024, pretty);
        std::string path_str(rels_archive_path);
        if (!mz_zip_writer_add_mem(writer.ptr(), path_str.c_str(), rels_str.data(), rels_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать связи части: {}", path_str), target_label);
            return false;
        }
        written_files.insert(std::move(path_str));
        return true;
    };

    for (const auto& entry : m_header_footers) {
        if (!entry.xml_doc) continue;
        // Часть, на которую ссылаются несколько связей (общий xml_doc), пишется в архив один раз:
        // дубликаты имён записей строгие ZIP-парсеры считают повреждением архива
        if (!written_files.insert(entry.archive_path).second) {
            continue;
        }
        pugi::xml_node hf_root = entry.xml_doc->first_child();
        while (hf_root && hf_root.type() != pugi::node_element) {
            hf_root = hf_root.next_sibling();
        }
        if (hf_root && !hf_root.child("w:p") && !hf_root.child("w:tbl")) {
            hf_root.append_child("w:p");
        }

        std::string xml = serialize_xml_doc(*entry.xml_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), entry.archive_path.c_str(), xml.data(), xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать колонтитул: {}", entry.archive_path), target_label);
            return false;
        }

        const std::string hf_rels_path = std::format(
            "word/_rels/{}.rels",
            path_to_utf8(std::filesystem::path(entry.filename).filename()));
        if (!write_secondary_part_rels(hf_rels_path, entry.rels_doc, entry.part_rels)) {
            return false;
        }
    }

    for (const auto& m : m_media) {
        if (written_files.contains(m.archive_path)) {
            continue;
        }
        if (m.is_lazy_in_source) {
            if (source_has_file(m.archive_path.c_str())) {
                continue;
            }
            if (m.data.empty()) {
                set_error(ErrorCode::MediaReadFailed,
                          std::format("Исходный архив недоступен для ленивого копирования медиа-ресурса: {}", m.archive_path),
                          target_label);
                return false;
            }
        }
        const mz_uint media_comp = choose_media_compression(m.extension);
        if (!mz_zip_writer_add_mem(writer.ptr(), m.archive_path.c_str(), m.data.data(), m.data.size(), media_comp)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать изображение: {}", m.archive_path), target_label);
            return false;
        }
        written_files.insert(m.archive_path);
    }

    for (const auto& c : m_charts) {
        if (written_files.contains(c.archive_path)) {
            continue;
        }
        if (!mz_zip_writer_add_mem(writer.ptr(), c.archive_path.c_str(), c.xml_content.data(), c.xml_content.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, std::format("Не удалось записать график: {}", c.archive_path), target_label);
            return false;
        }
        written_files.insert(c.archive_path);
    }

    if (m_has_footnotes_doc) {
        std::string fn_xml = serialize_xml_doc(m_footnotes_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/footnotes.xml", fn_xml.data(), fn_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/footnotes.xml", target_label);
            return false;
        }
        written_files.insert("word/footnotes.xml");
        if (!write_secondary_part_rels("word/_rels/footnotes.xml.rels", m_footnotes_rels_doc, m_footnotes_rels)) {
            return false;
        }
    }

    if (m_has_endnotes_doc) {
        std::string en_xml = serialize_xml_doc(m_endnotes_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/endnotes.xml", en_xml.data(), en_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/endnotes.xml", target_label);
            return false;
        }
        written_files.insert("word/endnotes.xml");
        if (!write_secondary_part_rels("word/_rels/endnotes.xml.rels", m_endnotes_rels_doc, m_endnotes_rels)) {
            return false;
        }
    }

    if (m_has_comments_doc) {
        std::string cm_xml = serialize_xml_doc(m_comments_doc, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/comments.xml", cm_xml.data(), cm_xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/comments.xml", target_label);
            return false;
        }
        written_files.insert("word/comments.xml");
        if (!write_secondary_part_rels("word/_rels/comments.xml.rels", m_comments_rels_doc, m_comments_rels)) {
            return false;
        }
    }

    // docProps/core.xml
    {
        pugi::xml_document core_doc;
        if (m_has_core_props_doc) {
            core_doc.reset(m_core_props_doc);
        } else {
            pugi::xml_node decl = core_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node cp = ensure_root_element(core_doc, "cp:coreProperties", "coreProperties");
        ensure_attr(cp, "xmlns:cp") = "http://schemas.openxmlformats.org/package/2006/metadata/core-properties";
        ensure_attr(cp, "xmlns:dc") = "http://purl.org/dc/elements/1.1/";
        ensure_attr(cp, "xmlns:dcterms") = "http://purl.org/dc/terms/";
        ensure_attr(cp, "xmlns:dcmitype") = "http://purl.org/dc/dcmitype/";
        ensure_attr(cp, "xmlns:xsi") = "http://www.w3.org/2001/XMLSchema-instance";

        auto upsert_core_el = [&](const char* qname, std::string_view loc) -> pugi::xml_node {
            if (pugi::xml_node existing = find_child_by_local_name(cp, loc)) return existing;
            return cp.append_child(qname);
        };

        upsert_core_el("dc:title", "title").text().set(m_properties.title.c_str());
        upsert_core_el("dc:subject", "subject").text().set(m_properties.subject.c_str());
        upsert_core_el("dc:creator", "creator").text().set(m_properties.author.c_str());
        upsert_core_el("cp:keywords", "keywords").text().set(m_properties.keywords.c_str());
        upsert_core_el("dc:description", "description").text().set(m_properties.description.c_str());
        upsert_core_el("cp:lastModifiedBy", "lastModifiedBy").text().set(m_properties.last_modified_by.c_str());
        upsert_core_el("cp:revision", "revision").text().set(std::max(1, m_properties.revision));
        if (!m_properties.category.empty() || find_child_by_local_name(cp, "category")) {
            upsert_core_el("cp:category", "category").text().set(m_properties.category.c_str());
        }

        const std::string now_iso = current_iso8601_utc();
        pugi::xml_node created = upsert_core_el("dcterms:created", "created");
        ensure_attr(created, "xsi:type") = "dcterms:W3CDTF";
        created.text().set(m_properties.created_iso8601.empty() ? now_iso.c_str() : m_properties.created_iso8601.c_str());

        pugi::xml_node modified = upsert_core_el("dcterms:modified", "modified");
        ensure_attr(modified, "xsi:type") = "dcterms:W3CDTF";
        modified.text().set(m_properties.modified_iso8601.empty() ? now_iso.c_str() : m_properties.modified_iso8601.c_str());

        std::string core_str = serialize_xml_doc(core_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "docProps/core.xml", core_str.data(), core_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать docProps/core.xml", target_label);
            return false;
        }
        written_files.insert("docProps/core.xml");
    }

    // docProps/app.xml (строгая сортировка CT_Properties по shared-documentPropertiesExtended.xsd)
    {
        pugi::xml_document app_doc;
        if (m_has_app_props_doc) {
            app_doc.reset(m_app_props_doc);
        } else {
            pugi::xml_node decl = app_doc.prepend_child(pugi::node_declaration);
            decl.append_attribute("version") = "1.0";
            decl.append_attribute("encoding") = "UTF-8";
            decl.append_attribute("standalone") = "yes";
        }
        pugi::xml_node props_node = ensure_root_element(app_doc, "Properties", "Properties");
        ensure_attr(props_node, "xmlns") = "http://schemas.openxmlformats.org/officeDocument/2006/extended-properties";
        ensure_attr(props_node, "xmlns:vt") = "http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes";

        auto upsert_app_el = [&](const char* name) -> pugi::xml_node {
            if (pugi::xml_node existing = find_child_by_local_name(props_node, name)) return existing;
            return props_node.append_child(name);
        };

        upsert_app_el("Company").text().set(m_properties.company.c_str());
        if (!find_child_by_local_name(props_node, "ScaleCrop")) {
            props_node.append_child("ScaleCrop").text().set("false");
        }
        upsert_app_el("Application").text().set(m_properties.application.empty() ? "DocxLite" : m_properties.application.c_str());
        upsert_app_el("AppVersion").text().set(m_properties.app_version.empty() ? "1.0" : m_properties.app_version.c_str());
        if (!find_child_by_local_name(props_node, "DocSecurity")) {
            props_node.append_child("DocSecurity").text().set(0);
        }
        sort_app_props(props_node);

        std::string app_str = serialize_xml_doc(app_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "docProps/app.xml", app_str.data(), app_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать docProps/app.xml", target_label);
            return false;
        }
        written_files.insert("docProps/app.xml");
    }

    // _rels/.rels: DocxLite всегда пишет docProps/core.xml и docProps/app.xml, поэтому
    // связи на них обязаны присутствовать и в существующем _rels/.rels исходного архива —
    // иначе Word не увидит метаданные документа.
    {
        pugi::xml_document root_rels_doc;
        bool have_root_rels = false;
        if (source_opened) {
            const int rrels_idx = mz_zip_reader_locate_file(source_reader.ptr(), "_rels/.rels", nullptr, 0);
            if (rrels_idx >= 0) {
                std::size_t rrels_sz = 0;
                ErrorCode rrels_err = ErrorCode::Success;
                std::string rrels_err_msg;
                ExtractedPartBuffer rrels_buf = source_reader.extract_part_safe(
                    rrels_idx, m_security_limits, rrels_sz, rrels_err, rrels_err_msg);
                if (rrels_buf) {
                    have_root_rels = root_rels_doc.load_buffer(
                        rrels_buf.get(),
                        rrels_sz,
                        pugi::parse_default | pugi::parse_declaration | pugi::parse_ws_pcdata_single);
                }
            }
        }
        if (!have_root_rels) {
            pugi::xml_node rrels_decl = root_rels_doc.prepend_child(pugi::node_declaration);
            rrels_decl.append_attribute("version") = "1.0";
            rrels_decl.append_attribute("encoding") = "UTF-8";
            rrels_decl.append_attribute("standalone") = "yes";

            root_rels_doc.append_child("Relationships");
        }

        pugi::xml_node rrels = ensure_root_element(root_rels_doc, "Relationships", "Relationships");
        if (!rrels.attribute("xmlns")) {
            ensure_attr(rrels, "xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
        }

        constexpr std::string_view kOfficeDocumentRelType =
            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument";
        constexpr std::string_view kCorePropertiesRelType =
            "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties";
        constexpr std::string_view kExtendedPropertiesRelType =
            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties";

        auto root_has_rel_of_type = [&](std::string_view type) {
            for (pugi::xml_node r : rrels.children("Relationship")) {
                if (r.attribute("Type").as_string() == type) return true;
            }
            return false;
        };
        // Следующий свободный rId среди существующих связей корня
        std::size_t next_root_rid = 1;
        for (pugi::xml_node r : rrels.children("Relationship")) {
            const std::size_t n = extract_max_numeric_id(r.attribute("Id").as_string());
            if (n >= next_root_rid) next_root_rid = n + 1;
        }
        auto add_root_rel = [&](const char* type, const char* tgt) {
            pugi::xml_node r = rrels.append_child("Relationship");
            ensure_attr(r, "Id") = std::format("rId{}", next_root_rid++).c_str();
            ensure_attr(r, "Type") = type;
            ensure_attr(r, "Target") = tgt;
        };
        if (!root_has_rel_of_type(kOfficeDocumentRelType)) {
            add_root_rel(kOfficeDocumentRelType.data(), "word/document.xml");
        }
        if (!root_has_rel_of_type(kCorePropertiesRelType)) {
            add_root_rel(kCorePropertiesRelType.data(), "docProps/core.xml");
        }
        if (!root_has_rel_of_type(kExtendedPropertiesRelType)) {
            add_root_rel(kExtendedPropertiesRelType.data(), "docProps/app.xml");
        }

        std::string rrels_str = serialize_xml_doc(root_rels_doc, 1024, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "_rels/.rels", rrels_str.data(), rrels_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать _rels/.rels", target_label);
            return false;
        }
        written_files.insert("_rels/.rels");
    }

    // word/settings.xml (строгая сортировка CT_Settings по wml.xsd)
    if (m_has_settings_doc) {
        pugi::xml_document settings_copy;
        settings_copy.reset(m_settings_doc);
        pugi::xml_node sroot = ensure_root_element(settings_copy, "w:settings", "settings");
        ensure_child(sroot, "w:displayBackgroundShape");
        if (m_different_odd_even) {
            ensure_child(sroot, "w:evenAndOddHeaders");
        } else {
            sroot.remove_child("w:evenAndOddHeaders");
        }
        if (has_fields) {
            ensure_attr(ensure_child(sroot, "w:updateFields"), "w:val") = "true";
        } else {
            sroot.remove_child("w:updateFields");
        }
        sort_settings(sroot);

        std::string settings_str = serialize_xml_doc(settings_copy, 2048, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings_str.data(), settings_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/settings.xml", target_label);
            return false;
        }
        written_files.insert("word/settings.xml");
    } else {
        std::string settings = std::format(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:displayBackgroundShape/>\n"
            "{}"
            "{}"
            "</w:settings>",
            m_different_odd_even ? "  <w:evenAndOddHeaders/>\n" : "",
            has_fields ? "  <w:updateFields w:val=\"true\"/>\n" : ""
        );
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings.data(), settings.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/settings.xml", target_label);
            return false;
        }
        written_files.insert("word/settings.xml");
    }

    if (m_has_styles_doc) {
        std::string styles_str = serialize_xml_doc(m_styles_doc, 4096, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", styles_str.data(), styles_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/styles.xml", target_label);
            return false;
        }
        written_files.insert("word/styles.xml");
    } else if (!source_has_file("word/styles.xml")) {
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", kDefaultStylesXml, std::strlen(kDefaultStylesXml), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать дефолтный word/styles.xml", target_label);
            return false;
        }
        written_files.insert("word/styles.xml");
    }

    if (m_has_numbering_doc) {
        // numbering.xml, загруженный из исходного файла (и дополненный ensure_list_definition()
        // при set_list()), сохраняется вместо вербатимной копии из исходного архива
        std::string num_str = serialize_xml_doc(m_numbering_doc, 4096, pretty);
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/numbering.xml", target_label);
            return false;
        }
        written_files.insert("word/numbering.xml");
    } else if (has_lists && !source_has_file("word/numbering.xml")) {
        std::string num_str =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:abstractNum w:abstractNumId=\"0\">\n"
            "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            num_str += std::format(
                "    <w:lvl w:ilvl=\"{}\">\n"
                "      <w:start w:val=\"1\"/>\n"
                "      <w:numFmt w:val=\"bullet\"/>\n"
                "      <w:lvlText w:val=\"•\"/>\n"
                "      <w:lvlJc w:val=\"left\"/>\n"
                "      <w:pPr><w:ind w:left=\"{}\" w:hanging=\"360\"/></w:pPr>\n"
                "    </w:lvl>\n",
                lvl, 720 * (lvl + 1)
            );
        }
        num_str +=
            "  </w:abstractNum>\n"
            "  <w:abstractNum w:abstractNumId=\"1\">\n"
            "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            num_str += std::format(
                "    <w:lvl w:ilvl=\"{}\">\n"
                "      <w:start w:val=\"1\"/>\n"
                "      <w:numFmt w:val=\"decimal\"/>\n"
                "      <w:lvlText w:val=\"%{}.\"/>\n"
                "      <w:lvlJc w:val=\"left\"/>\n"
                "      <w:pPr><w:ind w:left=\"{}\" w:hanging=\"360\"/></w:pPr>\n"
                "    </w:lvl>\n",
                lvl, lvl + 1, 720 * (lvl + 1)
            );
        }
        num_str +=
            "  </w:abstractNum>\n"
            "  <w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>\n"
            "  <w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>\n"
            "</w:numbering>";
        if (!mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/numbering.xml", target_label);
            return false;
        }
        written_files.insert("word/numbering.xml");
    }

    pugi::xml_document drels_doc;
    if (m_has_rels_doc) {
        drels_doc.reset(m_rels_doc);
    } else {
        pugi::xml_node drels_decl = drels_doc.prepend_child(pugi::node_declaration);
        drels_decl.append_attribute("version") = "1.0";
        drels_decl.append_attribute("encoding") = "UTF-8";
        drels_decl.append_attribute("standalone") = "yes";
    }
    pugi::xml_node drels = ensure_root_element(drels_doc, "Relationships", "Relationships");
    if (!drels.attribute("xmlns")) {
        drels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }

    // Хэш-индекс существующих связей: один проход вместо линейного скана на каждый апсерт
    // (сотни картинок/ссылок без индекса дают O(n^2) сравнений строк на каждый save)
    StringMap<pugi::xml_node> drels_by_id;
    drels_by_id.reserve(64);
    for (pugi::xml_node r : drels.children()) {
        if (local_name(r.name()) == "Relationship") {
            drels_by_id.emplace(r.attribute("Id").as_string(), r);
        }
    }

    auto upsert_doc_rel = [&](const char* id, const char* type, const char* tgt, const char* mode = nullptr) {
        if (auto it = drels_by_id.find(id); it != drels_by_id.end()) {
            ensure_attr(it->second, "Type") = type;
            ensure_attr(it->second, "Target") = tgt;
            if (mode) ensure_attr(it->second, "TargetMode") = mode;
            return;
        }
        pugi::xml_node r = drels.append_child("Relationship");
        r.append_attribute("Id") = id;
        r.append_attribute("Type") = type;
        r.append_attribute("Target") = tgt;
        if (mode) r.append_attribute("TargetMode") = mode;
        drels_by_id.emplace(id, r);
    };

    auto has_rel_by_type_suffix = [&](std::string_view suffix) noexcept -> bool {
        for (pugi::xml_node r : drels.children()) {
            if (local_name(r.name()) != "Relationship") continue;
            std::string_view t = r.attribute("Type").as_string();
            if (t.ends_with(suffix)) return true;
        }
        return false;
    };

    if (!has_rel_by_type_suffix("/styles")) {
        upsert_doc_rel("rIdStyles", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles", "styles.xml");
    }
    if (!has_rel_by_type_suffix("/settings")) {
        upsert_doc_rel("rIdSettings", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings", "settings.xml");
    }
    if ((has_lists || m_has_numbering_doc) && !has_rel_by_type_suffix("/numbering")) {
        upsert_doc_rel("rIdNumbering", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering", "numbering.xml");
    }
    if (m_has_footnotes_doc && !has_rel_by_type_suffix("/footnotes")) {
        upsert_doc_rel("rIdFootnotes", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes", "footnotes.xml");
    }
    if (m_has_endnotes_doc && !has_rel_by_type_suffix("/endnotes")) {
        upsert_doc_rel("rIdEndnotes", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/endnotes", "endnotes.xml");
    }
    if (m_has_comments_doc && !has_rel_by_type_suffix("/comments")) {
        upsert_doc_rel("rIdComments", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments", "comments.xml");
    }

    for (const auto& entry : m_header_footers) {
        const char* type = entry.is_header
            ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"
            : "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer";
        upsert_doc_rel(entry.rel_id.c_str(), type, entry.filename.c_str());
    }

    for (const auto& m : m_media) {
        if (!m.in_secondary_part) {
            upsert_doc_rel(m.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", m.target_in_word.c_str());
        }
    }

    for (const auto& c : m_charts) {
        if (!c.in_secondary_part) {
            upsert_doc_rel(c.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart", c.target_in_word.c_str());
        }
    }

    for (const auto& hl : m_hyperlinks) {
        if (!hl.in_secondary_part) {
            upsert_doc_rel(hl.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink", hl.url.c_str(), "External");
        }
    }

    std::string drels_str = serialize_xml_doc(drels_doc, 2048, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/_rels/document.xml.rels", drels_str.data(), drels_str.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать word/_rels/document.xml.rels", target_label);
        return false;
    }
    written_files.insert("word/_rels/document.xml.rels");

    pugi::xml_document ct_doc;
    if (m_has_content_types_doc) {
        ct_doc.reset(m_content_types_doc);
    } else {
        pugi::xml_node ct_decl = ct_doc.prepend_child(pugi::node_declaration);
        ct_decl.append_attribute("version") = "1.0";
        ct_decl.append_attribute("encoding") = "UTF-8";
        ct_decl.append_attribute("standalone") = "yes";
    }
    pugi::xml_node types = ensure_root_element(ct_doc, "Types", "Types");
    if (!types.attribute("xmlns")) {
        types.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }

    // Хэш-индексы Default/Override [Content_Types].xml (ключи в нижнем регистре — см. ascii_lower_key):
    // один проход вместо линейного скана на каждый апсерт
    StringMap<pugi::xml_node> defaults_by_ext;
    StringMap<pugi::xml_node> overrides_by_part;
    defaults_by_ext.reserve(32);
    overrides_by_part.reserve(64);
    for (pugi::xml_node d : types.children()) {
        if (local_name(d.name()) == "Default") {
            defaults_by_ext.emplace(ascii_lower_key(d.attribute("Extension").as_string()), d);
        } else if (local_name(d.name()) == "Override") {
            overrides_by_part.emplace(ascii_lower_key(d.attribute("PartName").as_string()), d);
        }
    }

    auto upsert_def = [&](std::string_view ext, std::string_view ct) {
        if (ext.empty() || ct.empty()) return;
        if (auto it = defaults_by_ext.find(ascii_lower_key(ext)); it != defaults_by_ext.end()) {
            ensure_attr(it->second, "ContentType").set_value(ct.data(), ct.size());
            return;
        }
        pugi::xml_node d = types.prepend_child("Default");
        d.append_attribute("Extension").set_value(ext.data(), ext.size());
        d.append_attribute("ContentType").set_value(ct.data(), ct.size());
        defaults_by_ext.emplace(ascii_lower_key(ext), d);
    };
    upsert_def("rels", "application/vnd.openxmlformats-package.relationships+xml");
    upsert_def("xml", "application/xml");
    upsert_def("png", "image/png");
    upsert_def("jpeg", "image/jpeg");
    upsert_def("jpg", "image/jpeg");
    upsert_def("bmp", "image/bmp");
    upsert_def("gif", "image/gif");

    for (const auto& m : m_media) {
        if (!m.extension.empty() && !m.content_type.empty()) {
            upsert_def(m.extension, m.content_type);
        }
    }

    auto upsert_over = [&](std::string_view part, std::string_view ct) {
        if (auto it = overrides_by_part.find(ascii_lower_key(part)); it != overrides_by_part.end()) {
            ensure_attr(it->second, "ContentType").set_value(ct.data(), ct.size());
            return;
        }
        pugi::xml_node o = types.append_child("Override");
        o.append_attribute("PartName").set_value(part.data(), part.size());
        o.append_attribute("ContentType").set_value(ct.data(), ct.size());
        overrides_by_part.emplace(ascii_lower_key(part), o);
    };
    upsert_over("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    upsert_over("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
    upsert_over("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
    if (has_lists || source_has_file("word/numbering.xml") || m_has_numbering_doc) {
        upsert_over("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
    }
    if (m_has_footnotes_doc) {
        upsert_over("/word/footnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml");
    }
    if (m_has_endnotes_doc) {
        upsert_over("/word/endnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml");
    }
    if (m_has_comments_doc) {
        upsert_over("/word/comments.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml");
    }
    upsert_over("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
    upsert_over("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");

    for (const auto& entry : m_header_footers) {
        std::string part = std::format("/{}", entry.archive_path);
        const char* ct = entry.is_header
            ? "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"
            : "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml";
        upsert_over(part, ct);
    }

    for (const auto& c : m_charts) {
        std::string part = std::format("/{}", c.archive_path);
        upsert_over(part, "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
    }

    std::string ct_str = serialize_xml_doc(ct_doc, 2048, pretty);
    if (!mz_zip_writer_add_mem(writer.ptr(), "[Content_Types].xml", ct_str.data(), ct_str.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать [Content_Types].xml", target_label);
        return false;
    }
    written_files.insert("[Content_Types].xml");

    if (source_opened) {
        mz_uint num_files = mz_zip_reader_get_num_files(source_reader.ptr());
        for (mz_uint i = 0; i < num_files; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(source_reader.ptr(), i, &stat)) {
                std::string_view fname_sv(stat.m_filename);
                if (!written_files.contains(fname_sv) && is_safe_opc_path(fname_sv)) {
                    if (!mz_zip_writer_add_from_zip_reader(writer.ptr(), source_reader.ptr(), i)) {
                        set_error(ErrorCode::ZipCompressionFailed,
                                  std::format("Не удалось скопировать файл из исходного архива: {}", stat.m_filename),
                                  target_label);
                        return false;
                    }
                    written_files.insert(std::string(fname_sv));
                }
            }
        }
        source_reader.close();
    }

    return true;
}

bool Document::save(const std::filesystem::path& file_path) {
    if (!m_impl) return false;
    std::filesystem::path target = file_path.empty() ? m_impl->m_source_path : file_path;
    if (target.empty()) {
        m_impl->set_error(ErrorCode::FileNotFound, "Целевой путь для сохранения не указан");
        return false;
    }

    const std::string target_u8 = path_to_utf8(target);
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path tmp_path = target;
    tmp_path += std::format(".tmp_{}_{}", static_cast<long long>(timestamp), reinterpret_cast<std::uintptr_t>(this));
    const std::string tmp_u8 = path_to_utf8(tmp_path);

    struct TmpFileGuard {
        std::filesystem::path path;
        bool released = false;
        ~TmpFileGuard() {
            if (!released) {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
        }
    } tmp_guard{tmp_path, false};

    ZipWriterGuard writer;
    if (!writer.open_file(tmp_path)) {
        m_impl->set_error(ErrorCode::FileAccessDenied, "Не удалось открыть временный файл для записи", tmp_u8, errno);
        return false;
    }

    if (!m_impl->write_to_zip_writer(writer, target_u8)) {
        return false;
    }

    if (!writer.finalize()) {
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "Не удалось финализировать ZIP-архив", tmp_u8);
        return false;
    }
    // Ошибка сброса буфера (ENOSPC и т.п.) — архив усечён; файл не переименовываем поверх целевого
    if (!writer.close()) {
        m_impl->set_error(ErrorCode::ZipFinalizationFailed,
                          "Не удалось записать архив на диск (ошибка сброса буфера файла)",
                          tmp_u8,
                          errno);
        return false;
    }

    // Атомарная замена целевого файла без окна потери данных
#ifdef _WIN32
    if (!MoveFileExW(tmp_path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD win_err = GetLastError();
        m_impl->set_error(
            ErrorCode::TempFileRenameFailed,
            "Не удалось атомарно заменить целевой файл (возможно, он открыт в Microsoft Word); временный файл удален",
            target_u8,
            static_cast<int>(win_err)
        );
        return false;
    }
#else
    std::error_code ec;
    std::filesystem::rename(tmp_path, target, ec);
    if (ec) {
        m_impl->set_error(
            ErrorCode::TempFileRenameFailed,
            "Не удалось атомарно заменить целевой файл (проверьте права доступа); временный файл удален",
            target_u8,
            ec.value()
        );
        return false;
    }
#endif

    tmp_guard.released = true;
    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

bool Document::save_to_memory(std::vector<std::byte>& out_buffer) {
    if (!m_impl) return false;
    ZipWriterGuard writer;
    if (!writer.open_vector(out_buffer, 32768)) {
        m_impl->set_error(ErrorCode::ZipCompressionFailed, "Не удалось инициализировать потоковый буфер памяти для записи ZIP", "<memory>");
        return false;
    }

    if (!m_impl->write_to_zip_writer(writer, "<memory>")) {
        out_buffer.clear();
        return false;
    }

    if (!writer.finalize()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "Не удалось финализировать ZIP-архив в памяти", "<memory>");
        return false;
    }
    if (!writer.close()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "Не удалось корректно закрыть ZIP-архив в памяти", "<memory>");
        return false;
    }

    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

bool Document::save_to_memory(std::vector<std::uint8_t>& out_buffer) {
    if (!m_impl) return false;
    ZipWriterGuard writer;
    if (!writer.open_vector(out_buffer, 32768)) {
        m_impl->set_error(ErrorCode::ZipCompressionFailed, "Не удалось инициализировать потоковый буфер памяти для записи ZIP", "<memory>");
        return false;
    }

    if (!m_impl->write_to_zip_writer(writer, "<memory>")) {
        out_buffer.clear();
        return false;
    }

    if (!writer.finalize()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "Не удалось финализировать ZIP-архив в памяти", "<memory>");
        return false;
    }
    if (!writer.close()) {
        out_buffer.clear();
        m_impl->set_error(ErrorCode::ZipFinalizationFailed, "Не удалось корректно закрыть ZIP-архив в памяти", "<memory>");
        return false;
    }

    m_impl->set_error(ErrorCode::Success, "");
    return true;
}

} // namespace docxlite