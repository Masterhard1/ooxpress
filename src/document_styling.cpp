// Formatting: styles and list numbering, page color, and watermarks.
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

namespace ooxpress {

using namespace detail;

namespace {

// Next unused positive int ID: max + 1, or the lowest free positive ID when max is INT_MAX
[[nodiscard]] int next_free_positive_id(const std::vector<int>& used) noexcept {
    int max_id = 0;
    for (const int id : used) {
        if (id > max_id) max_id = id;
    }
    if (max_id < std::numeric_limits<int>::max()) return max_id + 1;
    std::unordered_set<int> taken;
    for (const int id : used) {
        if (id > 0) taken.insert(id);
    }
    for (int candidate = 1; candidate < std::numeric_limits<int>::max(); ++candidate) {
        if (!taken.contains(candidate)) return candidate;
    }
    return 0;
}

// First element child of root with one of the two names (empty node if none)
[[nodiscard]] pugi::xml_node first_child_named(pugi::xml_node root, const char* a, const char* b) noexcept {
    for (pugi::xml_node c : root.children()) {
        if (std::strcmp(c.name(), a) == 0 || std::strcmp(c.name(), b) == 0) return c;
    }
    return pugi::xml_node{};
}

} // namespace

void Document::Impl::ensure_styles_initialized() {
    if (m_has_styles_doc && find_child_by_local_name(m_styles_doc, "styles")) return;
    m_styles_doc.load_string(kDefaultStylesXml);
    m_has_styles_doc = true;
    invalidate_style_heading_cache();
}

namespace {

// Built-in heading style ids written by Word: "Heading1".."Heading9"
[[nodiscard]] int heading_level_from_style_id(std::string_view id) noexcept {
    if (id.size() == 8 && id.starts_with("Heading") && id[7] >= '1' && id[7] <= '9') {
        return id[7] - '0';
    }
    return 0;
}

// Localized/integer style ids of Word documents keep the built-in English name "heading N"
[[nodiscard]] int heading_level_from_style_name(std::string_view name) noexcept {
    if (name.size() != 9 || !ascii_iequals(name.substr(0, 8), "heading ")) return 0;
    const char digit = name[8];
    return (digit >= '1' && digit <= '9') ? digit - '0' : 0;
}

[[nodiscard]] int heading_level_from_outline_lvl(int val) noexcept {
    return (val >= 0 && val <= 8) ? val + 1 : 0;
}

[[nodiscard]] bool styles_contain_style_id(pugi::xml_node styles, std::string_view style_id) noexcept {
    for (pugi::xml_node s : styles.children("w:style")) {
        if (s.attribute("w:styleId").as_string() == style_id) return true;
    }
    return false;
}

} // namespace

int Document::Impl::resolve_style_heading_level_impl(std::string_view style_id) const noexcept {
    if (style_id.empty()) return 0;
    if (const int builtin = heading_level_from_style_id(style_id); builtin > 0) return builtin;
    if (!m_has_styles_doc) return 0;
    try {
        if (m_style_heading_cache_ready) {
            if (auto it = m_style_heading_cache.find(style_id); it != m_style_heading_cache.end()) {
                return it->second;
            }
        }
        int level = 0;
        if (pugi::xml_node styles = find_child_by_local_name(m_styles_doc, "styles")) {
            // Walk the w:basedOn chain: name "heading N" wins, then outlineLvl, then the base style
            std::string cur(style_id);
            for (int depth = 0; depth < 10 && !cur.empty(); ++depth) {
                pugi::xml_node st;
                for (pugi::xml_node s : styles.children("w:style")) {
                    if (s.attribute("w:styleId").as_string() == cur) {
                        st = s;
                        break;
                    }
                }
                if (!st) break;
                const int from_name = heading_level_from_style_name(
                    st.child("w:name").attribute("w:val").as_string());
                if (from_name > 0) {
                    level = from_name;
                    break;
                }
                if (pugi::xml_node ol = st.child("w:pPr").child("w:outlineLvl")) {
                    const int raw = ol.attribute("w:val").as_int(9);
                    if (raw >= 0 && raw <= 9) {
                        level = heading_level_from_outline_lvl(raw); // 9 = body text
                        break;
                    }
                }
                const std::string_view based_on = st.child("w:basedOn").attribute("w:val").as_string();
                if (based_on.empty() || based_on == cur) break;
                cur.assign(based_on);
            }
        }
        m_style_heading_cache_ready = true;
        m_style_heading_cache.insert_or_assign(std::string(style_id), level);
        return level;
    } catch (...) {
        return 0;
    }
}

std::string Document::Impl::ensure_heading_style_id_impl(int level) {
    level = std::clamp(level, 1, 9);
    std::string preferred = std::format("Heading{}", level);
    // Levels 7..9 are absent from the default styles.xml written on save (it contains only
    // Heading1..6): materialize the stylesheet first so the missing HeadingN style can be
    // created instead of writing a dangling pStyle reference (L-9)
    if (level > 6) {
        ensure_styles_initialized();
    }
    if (!m_has_styles_doc) return preferred; // the default styles.xml written on save contains Heading1..6
    pugi::xml_node styles = find_child_by_local_name(m_styles_doc, "styles");
    if (!styles) return preferred;
    try {
        if (styles_contain_style_id(styles, preferred)) return preferred;
        // A Word document stores built-in headings under integer/localized styleIds ("1".."6")
        // with the name "heading N": reuse the style that already defines this heading level
        for (pugi::xml_node s : styles.children("w:style")) {
            if (s.attribute("w:type").as_string() == std::string_view("character")) continue;
            const std::string_view sid = s.attribute("w:styleId").as_string();
            if (!sid.empty() && resolve_style_heading_level_impl(sid) == level) {
                return std::string(sid);
            }
        }
        // No style of this level exists: create the canonical HeadingN style so the pStyle reference
        // written by set_heading_level() resolves in word/styles.xml
        pugi::xml_node st = styles.append_child("w:style");
        ensure_attr(st, "w:type") = "paragraph";
        ensure_attr(st, "w:styleId") = preferred.c_str();
        const std::string display_name = std::format("heading {}", level);
        ensure_attr(st.append_child("w:name"), "w:val") = display_name.c_str();
        if (styles_contain_style_id(styles, "Normal")) {
            ensure_attr(st.append_child("w:basedOn"), "w:val") = "Normal";
        }
        st.append_child("w:qFormat");
        pugi::xml_node pPr = st.append_child("w:pPr");
        ensure_attr(pPr.append_child("w:outlineLvl"), "w:val").set_value(level - 1);
        sort_pPr(pPr);
        invalidate_style_heading_cache();
        return preferred;
    } catch (...) {
        return preferred;
    }
}

namespace detail {

int resolve_style_heading_level(Document* doc, std::string_view style_id) noexcept {
    if (style_id.empty()) return 0;
    if (const int builtin = heading_level_from_style_id(style_id); builtin > 0) return builtin;
    if (!doc || !doc->m_impl) return 0;
    return doc->m_impl->resolve_style_heading_level_impl(style_id);
}

std::string ensure_heading_style_id(Document* doc, int level) {
    level = std::clamp(level, 1, 9);
    if (!doc || !doc->m_impl) return std::format("Heading{}", level);
    return doc->m_impl->ensure_heading_style_id_impl(level);
}

} // namespace detail

namespace {

[[nodiscard]] std::string hierarchical_lvl_text(int max_level) {
    std::string out;
    for (int i = 0; i <= max_level; ++i) {
        if (i > 0) out.push_back('.');
        out += std::format("%{}", i + 1);
    }
    out.push_back('.');
    return out;
}

void append_list_levels(pugi::xml_node abstract_num, bool numbered) {
    for (int lvl = 0; lvl <= 8; ++lvl) {
        pugi::xml_node lvl_node = abstract_num.append_child("w:lvl");
        ensure_attr(lvl_node, "w:ilvl").set_value(lvl);
        ensure_attr(lvl_node.append_child("w:start"), "w:val") = "1";
        ensure_attr(lvl_node.append_child("w:numFmt"), "w:val") = numbered ? "decimal" : "bullet";
        const std::string lvl_text = numbered ? hierarchical_lvl_text(lvl) : std::string("•");
        ensure_attr(lvl_node.append_child("w:lvlText"), "w:val") = lvl_text.c_str();
        ensure_attr(lvl_node.append_child("w:lvlJc"), "w:val") = "left";
        pugi::xml_node lvl_pPr = lvl_node.append_child("w:pPr");
        pugi::xml_node ind = ensure_child(lvl_pPr, "w:ind");
        ensure_attr(ind, "w:left").set_value(720 * (lvl + 1));
        ensure_attr(ind, "w:hanging").set_value(360);
    }
}

} // namespace

void Document::Impl::ensure_numbering_doc_initialized() {
    if (m_has_numbering_doc) return;
    m_numbering_doc.reset();
    pugi::xml_node decl = m_numbering_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";
    pugi::xml_node root = m_numbering_doc.append_child("w:numbering");
    ensure_attr(root, "xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";

    pugi::xml_node bullet_abs = root.append_child("w:abstractNum");
    ensure_attr(bullet_abs, "w:abstractNumId") = "0";
    ensure_attr(bullet_abs.append_child("w:multiLevelType"), "w:val") = "hybridMultilevel";
    append_list_levels(bullet_abs, false);

    pugi::xml_node decimal_abs = root.append_child("w:abstractNum");
    ensure_attr(decimal_abs, "w:abstractNumId") = "1";
    ensure_attr(decimal_abs.append_child("w:multiLevelType"), "w:val") = "hybridMultilevel";
    append_list_levels(decimal_abs, true);

    pugi::xml_node num_bullet = root.append_child("w:num");
    ensure_attr(num_bullet, "w:numId") = "1";
    ensure_attr(num_bullet.append_child("w:abstractNumId"), "w:val") = "0";
    pugi::xml_node num_decimal = root.append_child("w:num");
    ensure_attr(num_decimal, "w:numId") = "2";
    ensure_attr(num_decimal.append_child("w:abstractNumId"), "w:val") = "1";
    m_has_numbering_doc = true;
    invalidate_numbering_cache();
}

int Document::Impl::ensure_builtin_list_numid(bool numbered) {
    // Document without word/numbering.xml: on save, the default numbering.xml of ooxpress will be generated
    // with numId 1 = bullet and numId 2 = decimal — use them.
    if (!m_has_numbering_doc) return numbered ? 2 : 1;
    return ensure_list_definition_ex(numbered, false);
}

namespace {

// Level 0 format of an abstractNum definition: "bullet" for bulleted, otherwise numbered
[[nodiscard]] bool abstract_num_is_numbered(pugi::xml_node abstract_num) {
    for (pugi::xml_node lvl : abstract_num.children("w:lvl")) {
        if (lvl.attribute("w:ilvl").as_int(0) != 0) continue;
        return !(lvl.child("w:numFmt").attribute("w:val").as_string() == std::string_view("bullet"));
    }
    return false;
}

[[nodiscard]] bool abstract_num_is_multilevel(pugi::xml_node abstract_num) {
    const std::string expected0 = hierarchical_lvl_text(0);
    const std::string expected1 = hierarchical_lvl_text(1);
    const std::string expected2 = hierarchical_lvl_text(2);
    bool ok0 = false, ok1 = false, ok2 = false;
    for (pugi::xml_node lvl : abstract_num.children("w:lvl")) {
        const int ilvl = lvl.attribute("w:ilvl").as_int(0);
        const std::string_view txt = lvl.child("w:lvlText").attribute("w:val").as_string();
        if (ilvl == 0 && txt == expected0) ok0 = true;
        if (ilvl == 1 && txt == expected1) ok1 = true;
        if (ilvl == 2 && txt == expected2) ok2 = true;
    }
    return ok0 && ok1 && ok2;
}

} // namespace

void Document::Impl::build_numbering_cache() const noexcept {
    invalidate_numbering_cache();
    try {
        if (pugi::xml_node numbering_root = find_child_by_local_name(m_numbering_doc, "numbering")) {
            std::unordered_map<std::string, pugi::xml_node> abstract_by_id;
            for (pugi::xml_node abstract_num : numbering_root.children("w:abstractNum")) {
                abstract_by_id.emplace(std::string(abstract_num.attribute("w:abstractNumId").as_string()), abstract_num);
            }
            for (pugi::xml_node num : numbering_root.children("w:num")) {
                const int num_id = num.attribute("w:numId").as_int(0);
                if (num_id <= 0) continue;
                const std::string abstract_id(num.child("w:abstractNumId").attribute("w:val").as_string());
                const auto it = abstract_by_id.find(abstract_id);
                if (it == abstract_by_id.end()) continue;
                NumberingInfo info;
                info.numbered = abstract_num_is_numbered(it->second);
                info.multilevel = abstract_num_is_multilevel(it->second);
                if (m_numbering_cache.emplace(num_id, info).second) {
                    if (!info.numbered && m_first_bullet_num_id == 0) m_first_bullet_num_id = num_id;
                    if (info.numbered && m_first_numbered_num_id == 0) m_first_numbered_num_id = num_id;
                    if (info.numbered && info.multilevel && m_first_multilevel_num_id == 0) {
                        m_first_multilevel_num_id = num_id;
                    }
                }
            }
        }
    } catch (...) {
        // Partial cache is still usable: missing entries fall back to creation of a new definition
    }
    m_numbering_cache_ready = true;
}

bool Document::Impl::lookup_numbering_info(int num_id, NumberingInfo& out) const noexcept {
    if (!m_numbering_cache_ready) build_numbering_cache();
    const auto it = m_numbering_cache.find(num_id);
    if (it == m_numbering_cache.end()) return false;
    out = it->second;
    return true;
}

int Document::Impl::ensure_list_definition_ex(bool numbered, bool multilevel) {
    if (!m_has_numbering_doc) {
        // Implicit ooxpress defaults already contain a hierarchical decimal definition for numId 2
        if (!multilevel) return numbered ? 2 : 1;
        ensure_numbering_doc_initialized();
    }

    pugi::xml_node numbering_root = find_child_by_local_name(m_numbering_doc, "numbering");
    if (!numbering_root) {
        numbering_root = ensure_root_element(m_numbering_doc, "w:numbering", "numbering");
    }
    ensure_attr(numbering_root, "xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";

    // 1) Look for an already existing numId pointing to a definition of the required type.
    // The numId -> {numbered, multilevel} mapping is cached: repeated set_list() calls no longer
    // walk num x abstractNum x lvl on every call
    if (!m_numbering_cache_ready) build_numbering_cache();
    const int existing_num_id = multilevel
        ? (numbered ? m_first_multilevel_num_id : 0)
        : (numbered ? m_first_numbered_num_id : m_first_bullet_num_id);
    if (existing_num_id > 0) {
        return existing_num_id;
    }

    // 2) Not found — add a new definition in the style of the default numbering.xml of ooxpress
    std::vector<int> used_abstract_ids;
    std::vector<int> used_num_ids;
    for (pugi::xml_node abstract_num : numbering_root.children("w:abstractNum")) {
        used_abstract_ids.push_back(abstract_num.attribute("w:abstractNumId").as_int(0));
    }
    for (pugi::xml_node num : numbering_root.children("w:num")) {
        used_num_ids.push_back(num.attribute("w:numId").as_int(0));
    }
    const int new_abstract_id = next_free_positive_id(used_abstract_ids);
    const int new_num_id = next_free_positive_id(used_num_ids);
    if (new_abstract_id <= 0 || new_num_id <= 0) {
        set_error(ErrorCode::InvalidArgument, "no free numbering ID available in word/numbering.xml");
        return 0;
    }

    // Per CT_Numbering, root children go strictly in the order numPicBullet*, abstractNum*, num*, numIdMacAtCleanup?:
    // the new <w:abstractNum> is inserted before the first <w:num>, not appended to the end of root
    pugi::xml_node abstract_num;
    if (pugi::xml_node anchor = first_child_named(numbering_root, "w:num", "w:numIdMacAtCleanup")) {
        abstract_num = numbering_root.insert_child_before("w:abstractNum", anchor);
    } else {
        abstract_num = numbering_root.append_child("w:abstractNum");
    }
    ensure_attr(abstract_num, "w:abstractNumId").set_value(new_abstract_id);
    ensure_attr(abstract_num.append_child("w:multiLevelType"), "w:val") = "hybridMultilevel";
    append_list_levels(abstract_num, numbered);

    // <w:num> is placed before the closing <w:numIdMacAtCleanup/>, if present (same CT_Numbering)
    pugi::xml_node num;
    if (pugi::xml_node cleanup = numbering_root.child("w:numIdMacAtCleanup")) {
        num = numbering_root.insert_child_before("w:num", cleanup);
    } else {
        num = numbering_root.append_child("w:num");
    }
    ensure_attr(num, "w:numId").set_value(new_num_id);
    ensure_attr(num.append_child("w:abstractNumId"), "w:val").set_value(new_abstract_id);
    invalidate_numbering_cache();
    return new_num_id;
}

int Document::ensure_multilevel_list_definition() {
    if (!m_impl) return 0;
    return m_impl->ensure_list_definition_ex(true, true);
}

bool Document::restart_list_numbering(Paragraph target_paragraph) {
    if (!m_impl) return false;
    if (!target_paragraph || target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph is invalid or belongs to another document");
        return false;
    }
    pugi::xml_node p_node = to_node(target_paragraph.raw_handle());
    pugi::xml_node num_pr = p_node.child("w:pPr").child("w:numPr");
    pugi::xml_node num_id_node = num_pr.child("w:numId");
    const int old_num_id = num_id_node ? num_id_node.attribute("w:val").as_int(0) : 0;
    if (old_num_id <= 0) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph is not a list item");
        return false;
    }

    m_impl->ensure_numbering_doc_initialized();
    pugi::xml_node numbering_root = find_child_by_local_name(m_impl->m_numbering_doc, "numbering");
    if (!numbering_root) {
        m_impl->set_error(ErrorCode::InvalidArgument, "word/numbering.xml has no numbering root");
        return false;
    }

    pugi::xml_node old_num;
    std::vector<int> used_num_ids;
    for (pugi::xml_node num : numbering_root.children("w:num")) {
        const int num_id = num.attribute("w:numId").as_int(0);
        used_num_ids.push_back(num_id);
        if (num_id == old_num_id) old_num = num;
    }
    if (!old_num) {
        m_impl->set_error(ErrorCode::InvalidArgument, "list numId is not defined in word/numbering.xml");
        return false;
    }
    const int new_num_id = next_free_positive_id(used_num_ids);
    if (new_num_id <= 0) {
        m_impl->set_error(ErrorCode::InvalidArgument, "no free numId available in word/numbering.xml");
        return false;
    }

    const int level = std::clamp(num_pr.child("w:ilvl").attribute("w:val").as_int(0), 0, 8);

    pugi::xml_node new_num;
    if (pugi::xml_node cleanup = numbering_root.child("w:numIdMacAtCleanup")) {
        new_num = numbering_root.insert_child_before("w:num", cleanup);
    } else {
        new_num = numbering_root.append_child("w:num");
    }
    ensure_attr(new_num, "w:numId").set_value(new_num_id);
    const std::string_view abstract_id = old_num.child("w:abstractNumId").attribute("w:val").as_string();
    ensure_attr(new_num.append_child("w:abstractNumId"), "w:val") = abstract_id;
    pugi::xml_node lvl_override = new_num.append_child("w:lvlOverride");
    ensure_attr(lvl_override, "w:ilvl").set_value(level);
    ensure_attr(lvl_override.append_child("w:startOverride"), "w:val") = "1";

    ensure_attr(num_id_node, "w:val").set_value(new_num_id);
    m_impl->invalidate_numbering_cache();
    for (pugi::xml_node sib = p_node.next_sibling(); sib; sib = sib.next_sibling()) {
        if (std::strcmp(sib.name(), "w:p") != 0) break;
        pugi::xml_node sib_num_pr = sib.child("w:pPr").child("w:numPr");
        pugi::xml_node sib_num_id = sib_num_pr.child("w:numId");
        if (!sib_num_id || sib_num_id.attribute("w:val").as_int(0) != old_num_id) break;
        ensure_attr(sib_num_id, "w:val").set_value(new_num_id);
    }
    m_impl->set_error(ErrorCode::Success, "");
    return true;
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

void Document::set_language(std::string_view bcp47_tag) {
    if (!m_impl) return;
    const std::string_view tag = trim_ascii_whitespace(bcp47_tag);
    if (!tag.empty() && !is_valid_language_tag(tag)) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "invalid BCP 47 language tag (allowed: ASCII letters, digits, hyphen; 1..64 chars)");
        return;
    }

    // Default run properties in word/styles.xml: w:docDefaults/w:rPrDefault/w:rPr/w:lang
    if (m_impl->m_has_styles_doc || !tag.empty()) {
        if (!tag.empty()) m_impl->ensure_styles_initialized();
        if (pugi::xml_node styles = find_child_by_local_name(m_impl->m_styles_doc, "styles")) {
            pugi::xml_node docDefaults = styles.child("w:docDefaults");
            if (!docDefaults && !tag.empty()) docDefaults = styles.prepend_child("w:docDefaults");
            if (docDefaults) {
                pugi::xml_node rPrDefault = tag.empty() ? docDefaults.child("w:rPrDefault")
                                                        : ensure_child(docDefaults, "w:rPrDefault");
                if (rPrDefault) {
                    pugi::xml_node rPr = tag.empty() ? rPrDefault.child("w:rPr") : ensure_child(rPrDefault, "w:rPr");
                    if (rPr) {
                        if (tag.empty()) {
                            rPr.remove_child("w:lang");
                        } else {
                            pugi::xml_node lang = ensure_child(rPr, "w:lang");
                            set_attr_utf8(lang, "w:val", tag);
                            set_attr_utf8(lang, "w:eastAsia", tag);
                            set_attr_utf8(lang, "w:bidi", tag);
                        }
                        sort_rPr(rPr);
                    }
                }
            }
        }
    }

    // Mirror in word/settings.xml w:themeFontLang (created only when a language is set)
    if (m_impl->m_has_settings_doc || !tag.empty()) {
        if (!m_impl->m_has_settings_doc) {
            m_impl->m_settings_doc.load_string(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>");
            m_impl->m_has_settings_doc = true;
        }
        if (pugi::xml_node settings = find_child_by_local_name(m_impl->m_settings_doc, "settings")) {
            if (tag.empty()) {
                settings.remove_child("w:themeFontLang");
            } else {
                pugi::xml_node theme_lang = ensure_child(settings, "w:themeFontLang");
                set_attr_utf8(theme_lang, "w:val", tag);
                set_attr_utf8(theme_lang, "w:eastAsia", tag);
                sort_settings(settings);
            }
        }
    }
    m_impl->set_error(ErrorCode::Success, "");
}

std::string Document::language() const {
    if (!m_impl) return {};
    if (m_impl->m_has_styles_doc) {
        pugi::xml_node styles = find_child_by_local_name(m_impl->m_styles_doc, "styles");
        pugi::xml_node lang = styles.child("w:docDefaults").child("w:rPrDefault").child("w:rPr").child("w:lang");
        if (lang) {
            const std::string_view val = lang.attribute("w:val").as_string();
            if (!val.empty()) return std::string(val);
        }
    }
    if (m_impl->m_has_settings_doc) {
        pugi::xml_node tfl = find_child_by_local_name(m_impl->m_settings_doc, "settings").child("w:themeFontLang");
        if (tfl) {
            const std::string_view val = tfl.attribute("w:val").as_string();
            if (!val.empty()) return std::string(val);
        }
    }
    return {};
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

    // Complete content rebuild: when updating an existing style, old children
    // (including a stale <w:rPr>) are removed, and the CT_Style XSD order
    // (name → basedOn → qFormat → pPr → rPr) is guaranteed by insertion order.
    st_node.remove_children();

    const std::string display_name = style_def.name.empty() ? style_def.style_id : style_def.name;
    set_attr_utf8(st_node.append_child("w:name"), "w:val", display_name);

    // ECMA-376 §17.7.4.3: a character style can only be based on another character
    // style, so basedOn="Normal" (a paragraph style) is not written for it.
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
        // w:spacing/@before/@after are unsigned ST_TwipsMeasure (XSD): negative and NaN values
        // are clamped to 0 exactly like Paragraph::set_spacing()
        ensure_attr(sp, "w:before").set_value(pt_to_twip(clamp_unsigned_spacing_pt(style_def.space_before_pt)));
        ensure_attr(sp, "w:after").set_value(pt_to_twip(clamp_unsigned_spacing_pt(style_def.space_after_pt)));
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
    m_impl->invalidate_style_heading_cache();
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

            AnchorBlock* const anchor_block = m_impl->m_active_anchor.raw_block();
            // A run left with only <w:rPr> (set_watermark always creates it) has no content
            auto run_has_only_properties = [](pugi::xml_node run) noexcept {
                for (pugi::xml_node c = run.first_child(); c; c = c.next_sibling()) {
                    if (std::strcmp(c.name(), "w:rPr") != 0) return false;
                }
                return true;
            };
            for (pugi::xml_node shape : wm_shapes) {
                pugi::xml_node pict = shape.parent();
                pugi::xml_node r = pict ? pict.parent() : pugi::xml_node();
                pugi::xml_node p = r ? r.parent() : pugi::xml_node();
                if (pict && std::strcmp(pict.name(), "w:pict") == 0) {
                    // The watermark shape may carry a text box with a table held by the table cache
                    if (subtree_contains_table(shape)) {
                        invalidate_table_structure_cache(m_impl->m_self);
                    }
                    // Tombstone every removed node BEFORE removal: wrappers on the shape/TextBox,
                    // run and paragraph become invalid (H-1)
                    anchor_retire_subtree(anchor_block, shape);
                    pict.remove_child(shape);
                    if (!pict.first_child()) {
                        anchor_retire_subtree(anchor_block, pict);
                        r.remove_child(pict);
                        if (r && run_has_only_properties(r)) {
                            anchor_retire_subtree(anchor_block, r);
                            p.remove_child(r);
                            if (p && (!p.first_child() || (p.first_child() == p.child("w:pPr") && !p.first_child().next_sibling()))) {
                                anchor_retire_subtree(anchor_block, p);
                                if (pugi::xml_node parent = p.parent()) parent.remove_child(p);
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
    // Check BEFORE clear_watermark() and watermark construction: v:textpath/@string is written
    // via c_str() and would be silently truncated at an embedded '\0'
    if (report_embedded_nul(opt.text, m_impl->m_active_anchor)) return;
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

    // The watermark is placed into the headers/footers of EVERY section: clear_watermark() clears all
    // sections, while inserting only into last_section() left the other sections without the watermark
    // (visually the watermark disappeared on all pages except those belonging to the last section).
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

} // namespace ooxpress
