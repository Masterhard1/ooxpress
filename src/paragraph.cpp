#include "docxlite/paragraph.hpp"
#include "docxlite/document.hpp"
#include "detail/xml_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace docxlite {

using namespace detail;

Paragraph::Paragraph(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_handle(handle), m_doc_anchor(doc ? doc->self_anchor() : nullptr) {}

namespace {

struct TextNodeSegment {
    pugi::xml_node t_node; // Пустой узел означает разделительный токен (<w:br/> или <w:tab/>)
    std::string text;
    std::size_t start_offset = 0;
    std::size_t end_offset = 0;
    bool modified = false;
    bool has_multiline_replacement = false;
};

// Проверяет, содержит ли узел <w:r> нетекстовые элементы, препятствующие удалению или слиянию
[[nodiscard]] bool has_non_text_run_children(pugi::xml_node r) noexcept {
    for (pugi::xml_node c : r.children()) {
        std::string_view name = c.name();
        if (name != "w:rPr" && name != "w:t") {
            return true;
        }
    }
    return false;
}

// Проверяет, состоит ли <w:r> исключительно из <w:rPr> и одного/нескольких <w:t>
[[nodiscard]] bool is_pure_text_run(pugi::xml_node r) noexcept {
    if (!r || std::strcmp(r.name(), "w:r") != 0) return false;
    bool has_t = false;
    for (pugi::xml_node c : r.children()) {
        std::string_view name = c.name();
        if (name == "w:t") {
            has_t = true;
        } else if (name != "w:rPr") {
            return false;
        }
    }
    return has_t;
}

// Сравнивает два XML-поддерева (например, <w:rPr>) на структурную и атрибутивную эквивалентность
[[nodiscard]] bool xml_nodes_equal(pugi::xml_node a, pugi::xml_node b) noexcept {
    if (!a && !b) return true;
    if (!a || !b) return false;
    if (std::strcmp(a.name(), b.name()) != 0) return false;
    if (std::strcmp(a.value(), b.value()) != 0) return false;

    auto attr_a = a.attributes();
    auto attr_b = b.attributes();
    if (!std::equal(attr_a.begin(), attr_a.end(), attr_b.begin(), attr_b.end(),
                    [](pugi::xml_attribute x, pugi::xml_attribute y) noexcept {
                        return std::strcmp(x.name(), y.name()) == 0 &&
                               std::strcmp(x.value(), y.value()) == 0;
                    })) {
        return false;
    }

    pugi::xml_node ca = a.first_child();
    pugi::xml_node cb = b.first_child();
    while (ca && cb) {
        if (!xml_nodes_equal(ca, cb)) return false;
        ca = ca.next_sibling();
        cb = cb.next_sibling();
    }
    return !ca && !cb;
}

// Схлапывает несколько <w:t> внутри одного чистого текстового рана в единственный <w:t>
void merge_t_nodes_in_run(pugi::xml_node r) noexcept {
    pugi::xml_node first_t = r.child("w:t");
    if (!first_t) return;

    pugi::xml_node next_t = first_t.next_sibling("w:t");
    if (!next_t) {
        std::string_view sv = first_t.child_value();
        if (needs_xml_space_preserve(sv)) {
            ensure_attr(first_t, "xml:space") = "preserve";
        } else {
            first_t.remove_attribute("xml:space");
        }
        return;
    }

    std::string combined = first_t.child_value();
    while (next_t) {
        pugi::xml_node to_remove = next_t;
        next_t = next_t.next_sibling("w:t");
        combined += to_remove.child_value();
        r.remove_child(to_remove);
    }

    first_t.text().set(combined.c_str());
    if (needs_xml_space_preserve(combined)) {
        ensure_attr(first_t, "xml:space") = "preserve";
    } else {
        first_t.remove_attribute("xml:space");
    }
}

// Заменяет одиночный узел <w:t>, содержащий символы '\n', на последовательность <w:t> и <w:br/>
void set_t_node_text_with_breaks(pugi::xml_node t_node, std::string_view text) noexcept {
    pugi::xml_node r = t_node.parent();
    if (!r) return;

    const std::size_t first_nl = text.find('\n');
    if (first_nl == std::string_view::npos) {
        t_node.text().set(text.data(), text.size());
        if (needs_xml_space_preserve(text)) {
            ensure_attr(t_node, "xml:space") = "preserve";
        } else {
            t_node.remove_attribute("xml:space");
        }
        return;
    }

    pugi::xml_node cursor = t_node;
    std::size_t start = 0;
    bool first_part = true;

    while (start <= text.size()) {
        const std::size_t pos = text.find('\n', start);
        std::string_view part = (pos == std::string_view::npos)
            ? text.substr(start)
            : text.substr(start, pos - start);

        pugi::xml_node current_t;
        if (first_part) {
            current_t = t_node;
            first_part = false;
        } else {
            current_t = r.insert_child_after("w:t", cursor);
        }

        current_t.text().set(part.data(), part.size());
        if (needs_xml_space_preserve(part)) {
            ensure_attr(current_t, "xml:space") = "preserve";
        } else {
            current_t.remove_attribute("xml:space");
        }
        cursor = current_t;

        if (pos != std::string_view::npos) {
            cursor = r.insert_child_after("w:br", cursor);
            start = pos + 1;
        } else {
            break;
        }
    }
}

// Рекурсивно очищает параграф и вложенные inline-контейнеры (например, w:hyperlink)
// от <w:proofErr>, маркеров ревизий rsid и склеивает соседние раны с одинаковым <w:rPr>
void coalesce_container_runs(pugi::xml_node container) noexcept {
    if (!container) return;

    for (pugi::xml_node child = container.first_child(); child;) {
        pugi::xml_node next = child.next_sibling();
        std::string_view name = child.name();

        if (name == "w:proofErr") {
            container.remove_child(child);
        } else if (name == "w:r") {
            child.remove_attribute("w:rsidR");
            child.remove_attribute("w:rsidRPr");
            child.remove_attribute("w:rsidDel");
            if (pugi::xml_node rPr = child.child("w:rPr")) {
                rPr.remove_child("w:lang");
            }
        } else if (name == "w:hyperlink" || name == "w:ins" || name == "w:smartTag" || name == "w:fldSimple") {
            coalesce_container_runs(child);
        }
        child = next;
    }

    for (pugi::xml_node curr = container.first_child(); curr;) {
        if (!is_pure_text_run(curr)) {
            curr = curr.next_sibling();
            continue;
        }

        merge_t_nodes_in_run(curr);
        pugi::xml_node next = curr.next_sibling();

        while (next && is_pure_text_run(next)) {
            if (xml_nodes_equal(curr.child("w:rPr"), next.child("w:rPr"))) {
                merge_t_nodes_in_run(next);
                std::string combined = curr.child("w:t").child_value();
                combined += next.child("w:t").child_value();

                pugi::xml_node t = curr.child("w:t");
                t.text().set(combined.c_str());
                if (needs_xml_space_preserve(combined)) {
                    ensure_attr(t, "xml:space") = "preserve";
                } else {
                    t.remove_attribute("xml:space");
                }

                pugi::xml_node to_delete = next;
                next = next.next_sibling();
                container.remove_child(to_delete);
            } else {
                break;
            }
        }
        curr = next;
    }
}

// Рекурсивно извлекает полный видимый текст абзаца из всех inline-контейнеров
// (<w:r>, <w:hyperlink>, <w:fldSimple>, <w:ins>, <w:sdtContent>, <w:smartTag>, <m:oMath>),
// пропуская удаленный текст (<w:del>, <w:moveFrom>), инструкции полей (<w:instrText>) и текстовые поля фигур
void collect_paragraph_visible_text(pugi::xml_node current, std::string& out) {
    for (pugi::xml_node c : current.children()) {
        std::string_view name = c.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" || name == "w:pict") {
            continue;
        }

        if (name == "w:t") {
            out += c.child_value();
        } else if (name == "w:br" || name == "w:cr") {
            out += '\n';
        } else if (name == "w:tab") {
            out += '\t';
        } else if (name == "m:oMath" || name == "m:oMathPara") {
            collect_math_text(c, out);
        } else {
            collect_paragraph_visible_text(c, out);
        }
    }
}

// Рекурсивно собирает собственные сегменты <w:t> абзаца и фиксирует разделители <w:br/> и <w:tab/>
// в виртуальном буфере, чтобы текст до и после <w:br/> не склеивался при поиске подстрок
void collect_paragraph_segments(pugi::xml_node current,
                                std::vector<TextNodeSegment>& segments,
                                std::string& virtual_text) {
    for (pugi::xml_node child : current.children()) {
        std::string_view name = child.name();
        if (name == "w:pPr" || name == "w:rPr" || name == "w:del" || name == "w:moveFrom" ||
            name == "w:instrText" || name == "w:delText" ||
            name == "wps:txbx" || name == "w:txbxContent" || name == "w:drawing" ||
            name == "w:pict" || name == "m:oMath" || name == "m:oMathPara") {
            continue;
        }

        if (name == "w:t") {
            std::string val = child.child_value();
            const std::size_t start = virtual_text.size();
            virtual_text += val;
            segments.push_back(TextNodeSegment{
                .t_node = child,
                .text = std::move(val),
                .start_offset = start,
                .end_offset = virtual_text.size(),
                .modified = false,
                .has_multiline_replacement = false
            });
        } else if (name == "w:br" || name == "w:cr" || name == "w:tab") {
            const char sep = (name == "w:tab") ? '\t' : '\n';
            const std::size_t start = virtual_text.size();
            virtual_text.push_back(sep);
            segments.push_back(TextNodeSegment{
                .t_node = pugi::xml_node{},
                .text = std::string(1, sep),
                .start_offset = start,
                .end_offset = virtual_text.size(),
                .modified = false,
                .has_multiline_replacement = false
            });
        } else {
            collect_paragraph_segments(child, segments, virtual_text);
        }
    }
}

} // namespace

std::string Paragraph::text() const {
    std::string res;
    if (pugi::xml_node node = to_node(m_handle)) {
        collect_paragraph_visible_text(node, res);
    }
    return res;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node r : node.children("w:r")) {
        res.emplace_back(to_handle(r));
    }
    return res;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    pugi::xml_node r = node.append_child("w:r");
    TextRun run(to_handle(r));
    if (!text.empty()) run.set_text(text);
    run.set_style(style);
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    pugi::xml_node node = to_node(m_handle);
    return node.remove_child(to_node(run.raw_handle()));
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = node.child("w:pPr");
    if (pPr) {
        for (pugi::xml_node c = node.first_child(); c;) {
            pugi::xml_node next = c.next_sibling();
            if (c != pPr) node.remove_child(c);
            c = next;
        }
    } else {
        while (pugi::xml_node c = node.first_child()) {
            node.remove_child(c);
        }
    }
    add_run(text, style);
}

void Paragraph::coalesce_runs() noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    node.remove_attribute("w:rsidR");
    node.remove_attribute("w:rsidRPr");
    node.remove_attribute("w:rsidRDefault");
    node.remove_attribute("w:rsidP");
    coalesce_container_runs(node);
}

std::size_t Paragraph::replace_text(std::string_view placeholder, std::string_view replacement) {
    pugi::xml_node node = to_node(m_handle);
    if (!node || placeholder.empty()) return 0;

    // 1. Предварительный проход нормализации: удаляем <w:proofErr/> и склеиваем соседние раны с одинаковым <w:rPr>
    coalesce_runs();

    // 2. Собираем единый логический текстовый буфер абзаца (включая разделители <w:br/> и <w:tab/>)
    std::vector<TextNodeSegment> segments;
    std::string virtual_text;
    collect_paragraph_segments(node, segments, virtual_text);
    if (segments.empty()) return 0;

    // 3. Находим все непересекающиеся вхождения плейсхолдера в исходном логическом буфере
    std::vector<std::size_t> match_positions;
    std::size_t search_pos = 0;
    while (search_pos <= virtual_text.size()) {
        const std::size_t pos = virtual_text.find(placeholder, search_pos);
        if (pos == std::string::npos) break;
        match_positions.push_back(pos);
        search_pos = pos + placeholder.size();
    }

    if (match_positions.empty()) return 0;

    const bool replacement_has_newline = (replacement.find('\n') != std::string_view::npos);
    std::size_t replaced_count = 0;

    // 4. Применяем замены от конца к началу, чтобы локальные смещения внутри сегментов оставались валидными
    for (auto it = match_positions.rbegin(); it != match_positions.rend(); ++it) {
        const std::size_t match_pos = *it;
        const std::size_t match_end = match_pos + placeholder.size();

        std::size_t first_seg_idx = segments.size();
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].t_node && segments[i].end_offset > match_pos && segments[i].start_offset < match_end) {
                first_seg_idx = i;
                break;
            }
        }

        if (first_seg_idx == segments.size()) continue;
        ++replaced_count;

        for (std::size_t i = first_seg_idx; i < segments.size(); ++i) {
            auto& seg = segments[i];
            if (seg.start_offset >= match_end) break;
            if (seg.end_offset <= match_pos || !seg.t_node) continue;

            const std::size_t overlap_start = std::max(seg.start_offset, match_pos);
            const std::size_t overlap_end = std::min(seg.end_offset, match_end);
            const std::size_t local_start = overlap_start - seg.start_offset;
            const std::size_t local_count = overlap_end - overlap_start;

            if (i == first_seg_idx) {
                seg.text.replace(local_start, local_count, replacement);
                if (replacement_has_newline) {
                    seg.has_multiline_replacement = true;
                }
            } else {
                seg.text.erase(local_start, local_count);
            }
            seg.modified = true;
        }
    }

    // 5. Записываем модифицированные сегменты обратно в DOM с обработкой '\n' -> <w:br/> и xml:space="preserve"
    for (const auto& seg : segments) {
        if (!seg.modified || !seg.t_node) continue;

        pugi::xml_node t = seg.t_node;
        pugi::xml_node r = t.parent();

        if (seg.text.empty()) {
            r.remove_child(t);
            if (r && !has_non_text_run_children(r) && !r.child("w:t")) {
                r.parent().remove_child(r);
            }
        } else if (seg.has_multiline_replacement) {
            set_t_node_text_with_breaks(t, seg.text);
        } else {
            t.text().set(seg.text.c_str());
            if (needs_xml_space_preserve(seg.text)) {
                ensure_attr(t, "xml:space") = "preserve";
            } else {
                t.remove_attribute("xml:space");
            }
        }
    }

    return replaced_count;
}

// Оптимизация (пункт 4.3): пакетная замена набора плейсхолдеров за один проход по абзацу
std::size_t Paragraph::replace_all(std::span<const std::pair<std::string_view, std::string_view>> replacements) {
    pugi::xml_node node = to_node(m_handle);
    if (!node || replacements.empty()) return 0;

    // 1. Единый предварительный проход нормализации на весь пакет ключей
    coalesce_runs();

    // 2. Единый сбор сегментов и логического буфера абзаца
    std::vector<TextNodeSegment> segments;
    std::string virtual_text;
    collect_paragraph_segments(node, segments, virtual_text);
    if (segments.empty()) return 0;

    // Структура найденного вхождения одного из плейсхолдеров
    struct MatchEntry {
        std::size_t pos = 0;
        std::size_t length = 0;
        std::string_view replacement;
    };
    std::vector<MatchEntry> all_matches;

    for (const auto& [ph, repl] : replacements) {
        if (ph.empty()) continue;
        std::size_t search_pos = 0;
        while (search_pos <= virtual_text.size()) {
            const std::size_t pos = virtual_text.find(ph, search_pos);
            if (pos == std::string::npos) break;
            all_matches.push_back(MatchEntry{.pos = pos, .length = ph.size(), .replacement = repl});
            search_pos = pos + ph.size();
        }
    }

    if (all_matches.empty()) return 0;

    // Сортируем все найденные вхождения по позиции в тексте
    std::sort(all_matches.begin(), all_matches.end(), [](const MatchEntry& a, const MatchEntry& b) {
        return a.pos < b.pos;
    });

    // Фильтруем возможные перекрывающиеся вхождения (берем первое встреченное)
    std::vector<MatchEntry> non_overlapping;
    non_overlapping.reserve(all_matches.size());
    std::size_t current_end = 0;
    for (const auto& m : all_matches) {
        if (m.pos >= current_end) {
            non_overlapping.push_back(m);
            current_end = m.pos + m.length;
        }
    }

    // 3. Применяем замены с конца текста к началу
    std::size_t total_replaced = 0;
    for (auto it = non_overlapping.rbegin(); it != non_overlapping.rend(); ++it) {
        const std::size_t match_pos = it->pos;
        const std::size_t match_end = match_pos + it->length;
        const std::string_view repl = it->replacement;
        const bool replacement_has_newline = (repl.find('\n') != std::string_view::npos);

        std::size_t first_seg_idx = segments.size();
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].t_node && segments[i].end_offset > match_pos && segments[i].start_offset < match_end) {
                first_seg_idx = i;
                break;
            }
        }

        if (first_seg_idx == segments.size()) continue;
        ++total_replaced;

        for (std::size_t i = first_seg_idx; i < segments.size(); ++i) {
            auto& seg = segments[i];
            if (seg.start_offset >= match_end) break;
            if (seg.end_offset <= match_pos || !seg.t_node) continue;

            const std::size_t overlap_start = std::max(seg.start_offset, match_pos);
            const std::size_t overlap_end = std::min(seg.end_offset, match_end);
            const std::size_t local_start = overlap_start - seg.start_offset;
            const std::size_t local_count = overlap_end - overlap_start;

            if (i == first_seg_idx) {
                seg.text.replace(local_start, local_count, repl);
                if (replacement_has_newline) {
                    seg.has_multiline_replacement = true;
                }
            } else {
                seg.text.erase(local_start, local_count);
            }
            seg.modified = true;
        }
    }

    // 4. Записываем результат обратно в DOM
    for (const auto& seg : segments) {
        if (!seg.modified || !seg.t_node) continue;

        pugi::xml_node t = seg.t_node;
        pugi::xml_node r = t.parent();

        if (seg.text.empty()) {
            r.remove_child(t);
            if (r && !has_non_text_run_children(r) && !r.child("w:t")) {
                r.parent().remove_child(r);
            }
        } else if (seg.has_multiline_replacement) {
            set_t_node_text_with_breaks(t, seg.text);
        } else {
            t.text().set(seg.text.c_str());
            if (needs_xml_space_preserve(seg.text)) {
                ensure_attr(t, "xml:space") = "preserve";
            } else {
                t.remove_attribute("xml:space");
            }
        }
    }

    return total_replaced;
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = to_node(m_handle).child("w:pPr").child("w:jc");
    return jc ? jc_val_to_alignment(jc.attribute("w:val").as_string()) : Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = alignment_to_jc_val(align);
    sort_pPr(pPr);
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node style = to_node(m_handle).child("w:pPr").child("w:pStyle");
    if (!style) return 0;
    std::string_view val = style.attribute("w:val").as_string();
    if (val.starts_with("Heading") && val.size() == 8 && val[7] >= '1' && val[7] <= '9') {
        return val[7] - '0';
    }
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (level <= 0) {
        pPr.remove_child("w:pStyle");
        pPr.remove_child("w:outlineLvl");
    } else {
        const int clamped = std::clamp(level, 1, 6);
        const std::string heading_id = std::format("Heading{}", clamped);
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val") = heading_id.c_str();
        ensure_attr(ensure_child(pPr, "w:outlineLvl"), "w:val").set_value(clamped - 1);
    }
    sort_pPr(pPr);
}

std::string Paragraph::style_id() const {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return {};
    pugi::xml_node st = node.child("w:pPr").child("w:pStyle");
    return st ? st.attribute("w:val").as_string() : "";
}

void Paragraph::set_style_id(std::string_view id) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (id.empty()) {
        pPr.remove_child("w:pStyle");
    } else {
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val").set_value(id.data(), id.size());
    }
    sort_pPr(pPr);
}

int Paragraph::add_footnote(std::string_view text, const TextStyle& style) {
    if (Document* doc = document()) {
        return doc->add_footnote(*this, text, style);
    }
    return -1;
}

int Paragraph::add_endnote(std::string_view text, const TextStyle& style) {
    if (Document* doc = document()) {
        return doc->add_endnote(*this, text, style);
    }
    return -1;
}

int Paragraph::add_comment(std::string_view text,
                           std::string_view author,
                           std::string_view initials,
                           std::string_view date_iso8601) {
    if (Document* doc = document()) {
        return doc->add_comment(*this, text, author, initials, date_iso8601);
    }
    return -1;
}

ListType Paragraph::list_type() const noexcept {
    pugi::xml_node numPr = to_node(m_handle).child("w:pPr").child("w:numPr");
    if (!numPr) return ListType::None;
    return (numPr.child("w:numId").attribute("w:val").as_int() == 2)
        ? ListType::Numbered
        : ListType::Bulleted;
}

int Paragraph::list_level() const noexcept {
    pugi::xml_node numPr = to_node(m_handle).child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:ilvl").attribute("w:val").as_int(0) : 0;
}

void Paragraph::set_list(ListType type, int level) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (type == ListType::None) {
        pPr.remove_child("w:numPr");
        return;
    }
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::clamp(level, 0, 8));
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value((type == ListType::Numbered) ? 2 : 1);
    sort_pPr(pPr);
}

TextRun Paragraph::add_shape(const ShapeInfo& shape) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(shape.height_pt));

    Document* doc = document();
    const std::size_t docpr_id = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(docpr_id));
    ensure_attr(docPr, "name") = "Vector Shape";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    ensure_child(wsp, "wps:cNvSpPr");

    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    ensure_attr(off, "x") = "0";
    ensure_attr(off, "y") = "0";
    pugi::xml_node ext = xfrm.append_child("a:ext");
    ensure_attr(ext, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(ext, "cy").set_value(pt_to_emu(shape.height_pt));

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    const char* geom = "rect";
    if (shape.type == ShapeType::RoundedRectangle) geom = "roundRect";
    else if (shape.type == ShapeType::Ellipse) geom = "ellipse";
    else if (shape.type == ShapeType::Line) geom = "line";
    ensure_attr(prstGeom, "prst") = geom;
    prstGeom.append_child("a:avLst");

    auto fill_hex = clean_hex(shape.fill_color_hex);
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.data(), fill_hex.size());

    auto stroke_hex = clean_hex(shape.stroke_color_hex);
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(shape.stroke_weight_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(stroke_hex.data(), stroke_hex.size());

    if (!shape.text.empty()) {
        pugi::xml_node txbx = wsp.append_child("wps:txbx");
        txbx.append_child("w:txbxContent")
            .append_child("w:p")
            .append_child("w:r")
            .append_child("w:t")
            .text()
            .set(shape.text.data(), shape.text.size());
    }

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns") = "91440";
    bodyPr.append_attribute("tIns") = "45720";
    bodyPr.append_attribute("rIns") = "91440";
    bodyPr.append_attribute("bIns") = "45720";
    bodyPr.append_attribute("anchor") = "t";

    return TextRun(to_handle(r));
}

TextBox Paragraph::add_text_box(const TextBoxOptions& opt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextBox{};
    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(opt.height_pt));

    Document* doc = document();
    const std::size_t docpr_id = doc ? doc->next_docpr_id() : generate_unique_drawing_id();
    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(docpr_id));
    ensure_attr(docPr, "name") = "Text Box";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.microsoft.com/office/word/2010/wordprocessingShape";

    pugi::xml_node wsp = graphicData.append_child("wps:wsp");
    pugi::xml_node cNvSpPr = ensure_child(wsp, "wps:cNvSpPr");
    cNvSpPr.append_attribute("txBox") = "1";

    pugi::xml_node spPr = wsp.append_child("wps:spPr");

    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    ensure_attr(off, "x") = "0";
    ensure_attr(off, "y") = "0";
    pugi::xml_node ext = xfrm.append_child("a:ext");
    ensure_attr(ext, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(ext, "cy").set_value(pt_to_emu(opt.height_pt));

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    ensure_attr(prstGeom, "prst") = opt.rounded_corners ? "roundRect" : "rect";
    prstGeom.append_child("a:avLst");

    auto fill_hex = clean_hex(opt.fill_color_hex);
    pugi::xml_node solidFill = spPr.append_child("a:solidFill");
    ensure_attr(solidFill.append_child("a:srgbClr"), "val").set_value(fill_hex.data(), fill_hex.size());

    auto border_hex = clean_hex(opt.border_color_hex);
    pugi::xml_node ln = spPr.append_child("a:ln");
    ensure_attr(ln, "w").set_value(pt_to_emu(opt.border_size_pt));
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val")
        .set_value(border_hex.data(), border_hex.size());

    pugi::xml_node content = wsp.append_child("wps:txbx").append_child("w:txbxContent");

    const long long ins_emu = pt_to_emu(opt.internal_margin_pt);
    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns").set_value(ins_emu);
    bodyPr.append_attribute("tIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("rIns").set_value(ins_emu);
    bodyPr.append_attribute("bIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("anchor") = "t";

    return TextBox(to_handle(wsp), to_handle(content), m_doc_anchor);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> res;
    pugi::xml_node node = to_node(m_handle);
    for (const pugi::xpath_node& xp : node.select_nodes(".//wps:wsp")) {
        pugi::xml_node shape = xp.node();
        pugi::xml_node content = shape.child("wps:txbx").child("w:txbxContent");
        if (content) res.emplace_back(to_handle(shape), to_handle(content), m_doc_anchor);
    }
    return res;
}

Equation Paragraph::add_equation() {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return Equation{};
    pugi::xml_node oMath = node.append_child("m:oMath");
    return Equation(to_handle(oMath));
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> res;
    pugi::xml_node node = to_node(m_handle);
    for (pugi::xml_node eq : node.children("m:oMath")) {
        res.emplace_back(to_handle(eq));
    }
    return res;
}

TextRun Paragraph::add_symbol(Symbol sym, const TextStyle& style) {
    return add_run(symbol_to_utf8(sym), style);
}

TextRun Paragraph::add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style) {
    TextRun run = add_run("", style);
    run.set_symbol(font_name, char_hex);
    return run;
}

std::vector<ImageInfo> Paragraph::images() const {
    std::vector<ImageInfo> res;
    for (const auto& r : runs()) {
        if (r.has_image()) res.push_back(r.image_info());
    }
    return res;
}

std::vector<ShapeInfo> Paragraph::shapes() const {
    std::vector<ShapeInfo> res;
    for (const auto& r : runs()) {
        if (r.has_shape()) res.push_back(r.shape_info());
    }
    return res;
}

std::vector<ChartInfo> Paragraph::charts() const {
    std::vector<ChartInfo> res;
    for (const auto& r : runs()) {
        if (r.has_chart()) res.push_back(r.chart_info());
    }
    return res;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    ensure_attr(sp, "w:before").set_value(pt_to_twip(before_pt));
    ensure_attr(sp, "w:after").set_value(pt_to_twip(after_pt));
    ensure_attr(sp, "w:line").set_value(safe_scale_round(line_multiplier, 240.0, 24LL, 31680LL));
    ensure_attr(sp, "w:lineRule") = "auto";
    sort_pPr(pPr);
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    switch (rule) {
        case LineSpacingRule::Multiple:
            ensure_attr(sp, "w:line").set_value(safe_scale_round(value, 240.0, 24LL, 31680LL));
            ensure_attr(sp, "w:lineRule") = "auto";
            break;
        case LineSpacingRule::Exact:
            ensure_attr(sp, "w:line").set_value(pt_to_twip(value));
            ensure_attr(sp, "w:lineRule") = "exact";
            break;
        case LineSpacingRule::AtLeast:
            ensure_attr(sp, "w:line").set_value(pt_to_twip(value));
            ensure_attr(sp, "w:lineRule") = "atLeast";
            break;
    }
    sort_pPr(pPr);
}

void Paragraph::set_shading(std::string_view hex_color, ThemeColor theme_color) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    pugi::xml_node shd = ensure_child(pPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    auto clean = clean_hex(hex_color);
    ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
    if (theme_color != ThemeColor::None) {
        ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme_color);
    }
    sort_pPr(pPr);
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    pugi::xml_node pbdr = ensure_child(pPr, "w:pBdr");
    const char* tag = "w:bottom";
    switch (pos) {
        case BorderPosition::Top:     tag = "w:top"; break;
        case BorderPosition::Bottom:  tag = "w:bottom"; break;
        case BorderPosition::Left:    tag = "w:left"; break;
        case BorderPosition::Right:   tag = "w:right"; break;
        case BorderPosition::Between: tag = "w:between"; break;
    }
    pugi::xml_node b = ensure_child(pbdr, tag);
    write_border_node(b, border, /*include_space=*/true);
    sort_borders_node(pbdr);
    sort_pPr(pPr);
}

void Paragraph::clear_borders() {
    pugi::xml_node pPr = to_node(m_handle).child("w:pPr");
    if (pPr) pPr.remove_child("w:pBdr");
}

void Paragraph::add_page_break() {
    add_break(BreakType::Page);
}

void Paragraph::add_break(BreakType type) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node r = node.append_child("w:r");
    pugi::xml_node br = r.append_child("w:br");
    switch (type) {
        case BreakType::Page:         ensure_attr(br, "w:type") = "page"; break;
        case BreakType::Column:       ensure_attr(br, "w:type") = "column"; break;
        case BreakType::TextWrapping: ensure_attr(br, "w:type") = "textWrapping"; break;
    }
}

bool Paragraph::has_page_break() const noexcept {
    pugi::xml_node node = to_node(m_handle);
    if (check_openxml_toggle(node.child("w:pPr").child("w:pageBreakBefore"))) return true;
    for (pugi::xml_node r : node.children("w:r")) {
        for (pugi::xml_node br : r.children("w:br")) {
            if (std::strcmp(br.attribute("w:type").as_string(), "page") == 0) return true;
        }
    }
    return false;
}

void Paragraph::set_page_break_before(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (enable) ensure_child(pPr, "w:pageBreakBefore");
    else pPr.remove_child("w:pageBreakBefore");
    sort_pPr(pPr);
}

bool Paragraph::page_break_before() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:pageBreakBefore"));
}

void Paragraph::set_keep_with_next(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (enable) ensure_child(pPr, "w:keepNext");
    else pPr.remove_child("w:keepNext");
    sort_pPr(pPr);
}

bool Paragraph::keep_with_next() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:keepNext"));
}

void Paragraph::set_keep_lines_together(bool enable) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    if (enable) ensure_child(pPr, "w:keepLines");
    else pPr.remove_child("w:keepLines");
    sort_pPr(pPr);
}

bool Paragraph::keep_lines_together() const noexcept {
    return check_openxml_toggle(to_node(m_handle).child("w:pPr").child("w:keepLines"));
}

int Paragraph::add_bookmark(std::string_view name, int bookmark_id) {
    pugi::xml_node node = to_node(m_handle);
    if (!node || name.empty()) return -1;
    Document* doc = document();
    const int id = (bookmark_id >= 0)
        ? bookmark_id
        : (doc ? doc->next_bookmark_id() : generate_unique_bookmark_id());

    pugi::xml_node bm_start = node.append_child("w:bookmarkStart");
    ensure_attr(bm_start, "w:id").set_value(id);
    ensure_attr(bm_start, "w:name").set_value(name.data(), name.size());

    pugi::xml_node bm_end = node.append_child("w:bookmarkEnd");
    ensure_attr(bm_end, "w:id").set_value(id);
    return id;
}

TextRun Paragraph::add_bookmarked_run(std::string_view bookmark_name,
                                      std::string_view text,
                                      const TextStyle& style,
                                      int bookmark_id) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    Document* doc = document();
    const int id = (bookmark_id >= 0)
        ? bookmark_id
        : (doc ? doc->next_bookmark_id() : generate_unique_bookmark_id());

    if (!bookmark_name.empty()) {
        pugi::xml_node bm_start = node.append_child("w:bookmarkStart");
        ensure_attr(bm_start, "w:id").set_value(id);
        ensure_attr(bm_start, "w:name").set_value(bookmark_name.data(), bookmark_name.size());
    }

    TextRun run = add_run(text, style);

    if (!bookmark_name.empty()) {
        pugi::xml_node bm_end = node.append_child("w:bookmarkEnd");
        ensure_attr(bm_end, "w:id").set_value(id);
    }
    return run;
}

std::vector<BookmarkInfo> Paragraph::bookmarks() const {
    std::vector<BookmarkInfo> res;
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node bm : node.children("w:bookmarkStart")) {
        BookmarkInfo info;
        info.id = bm.attribute("w:id").as_int(0);
        info.name = bm.attribute("w:name").as_string();
        if (!info.name.empty()) {
            res.push_back(std::move(info));
        }
    }
    return res;
}

TextRun Paragraph::add_internal_hyperlink(std::string_view anchor,
                                          std::string_view text,
                                          const TextStyle& style,
                                          std::string_view tooltip) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    if (!anchor.empty() && anchor.front() == '#') {
        anchor.remove_prefix(1);
    }

    pugi::xml_node hl_node = node.append_child("w:hyperlink");
    ensure_attr(hl_node, "w:anchor").set_value(anchor.data(), anchor.size());
    if (!tooltip.empty()) {
        ensure_attr(hl_node, "w:tooltip").set_value(tooltip.data(), tooltip.size());
    }
    ensure_attr(hl_node, "w:history") = "1";

    TextRun run(to_handle(hl_node.append_child("w:r")));
    run.set_text(text);

    TextStyle link_style = style;
    if (link_style.color_hex.empty() && link_style.theme_color == ThemeColor::None) {
        link_style.color_hex = "0563C1";
    }
    link_style.underline = true;
    run.set_style(link_style);
    return run;
}

TextRun Paragraph::add_external_hyperlink_with_rel(std::string_view rel_id,
                                                   std::string_view text,
                                                   const TextStyle& style,
                                                   std::string_view tooltip) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};

    pugi::xml_node hl_node = node.append_child("w:hyperlink");
    ensure_attr(hl_node, "r:id").set_value(rel_id.data(), rel_id.size());
    if (!tooltip.empty()) {
        ensure_attr(hl_node, "w:tooltip").set_value(tooltip.data(), tooltip.size());
    }
    ensure_attr(hl_node, "w:history") = "1";

    TextRun run(to_handle(hl_node.append_child("w:r")));
    run.set_text(text);

    TextStyle link_style = style;
    if (link_style.color_hex.empty() && link_style.theme_color == ThemeColor::None) {
        link_style.color_hex = "0563C1";
    }
    link_style.underline = true;
    run.set_style(link_style);
    return run;
}

std::vector<HyperlinkInfo> Paragraph::hyperlinks() const {
    std::vector<HyperlinkInfo> res;
    pugi::xml_node node = to_node(m_handle);
    if (!node) return res;
    for (pugi::xml_node hl : node.children("w:hyperlink")) {
        HyperlinkInfo info;
        info.relationship_id = hl.attribute("r:id").as_string();
        info.anchor = hl.attribute("w:anchor").as_string();
        info.tooltip = hl.attribute("w:tooltip").as_string();
        for (const pugi::xpath_node& t : hl.select_nodes(".//w:t")) {
            info.text += t.node().child_value();
        }
        res.push_back(std::move(info));
    }
    return res;
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    pugi::xml_node fld = node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "PAGE";
    TextRun run(to_handle(fld.append_child("w:r")));
    run.set_text("1");
    run.set_style(style);
    return run;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return TextRun{};
    pugi::xml_node fld = node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "NUMPAGES";
    TextRun run(to_handle(fld.append_child("w:r")));
    run.set_text("1");
    run.set_style(style);
    return run;
}

void Paragraph::add_page_number_fields(std::string_view prefix,
                                        std::string_view infix,
                                        std::string_view suffix,
                                        const TextStyle& style) {
    if (!prefix.empty()) add_run(prefix, style);
    add_page_number(style);
    if (!infix.empty()) add_run(infix, style);
    add_total_pages(style);
    if (!suffix.empty()) add_run(suffix, style);
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node node = to_node(m_handle);
    if (!node) return;
    pugi::xml_node pPr = ensure_pPr(node);
    pugi::xml_node ind = ensure_child(pPr, "w:ind");
    if (left_pt > 0.0) ensure_attr(ind, "w:left").set_value(pt_to_twip(left_pt));
    else ind.remove_attribute("w:left");

    if (right_pt > 0.0) ensure_attr(ind, "w:right").set_value(pt_to_twip(right_pt));
    else ind.remove_attribute("w:right");

    if (first_line_pt > 0.0) {
        ensure_attr(ind, "w:firstLine").set_value(pt_to_twip(first_line_pt));
        ind.remove_attribute("w:hanging");
    } else if (first_line_pt < 0.0) {
        ensure_attr(ind, "w:hanging").set_value(pt_to_twip(-first_line_pt));
        ind.remove_attribute("w:firstLine");
    } else {
        ind.remove_attribute("w:firstLine");
        ind.remove_attribute("w:hanging");
    }
    sort_pPr(pPr);
}

} // namespace docxlite