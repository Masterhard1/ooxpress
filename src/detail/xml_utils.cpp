#include "xml_utils.hpp"
#include "docxlite/paragraph.hpp"
#include "docxlite/table.hpp"

#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <format>
#include <mutex>
#include <utility>

namespace docxlite::detail {

namespace {
std::atomic<std::size_t> g_drawing_id{100};
std::atomic<int> g_bookmark_id{1};

std::mutex g_anchor_pool_mutex;
// std::deque гарантирует стабильность адресов элементов при push_back
std::deque<Document*> g_anchor_pool;
} // namespace

Document** allocate_document_anchor(Document* initial_owner) noexcept {
    try {
        std::lock_guard<std::mutex> lock(g_anchor_pool_mutex);
        g_anchor_pool.push_back(initial_owner);
        return &g_anchor_pool.back();
    } catch (...) {
        return nullptr;
    }
}

std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string normalize_opc_target(std::string_view target, std::string_view default_dir) {
    while (!target.empty() && target.front() == '/') {
        target.remove_prefix(1);
    }
    if (target.empty()) return {};
    if (default_dir.empty()) return std::string(target);

    if (target.starts_with(default_dir) &&
        target.size() > default_dir.size() &&
        target[default_dir.size()] == '/') {
        return std::string(target);
    }
    if (target.starts_with("../")) {
        target.remove_prefix(3);
        return std::string(target);
    }
    std::string res;
    res.reserve(default_dir.size() + 1 + target.size());
    res.append(default_dir);
    res.push_back('/');
    res.append(target);
    return res;
}

double parse_double_invariant(std::string_view sv, double default_val) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    if (sv.empty()) return default_val;
    if (sv.front() == '+') sv.remove_prefix(1);

    double result = default_val;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), result);
    if (ec == std::errc{} && std::isfinite(result)) {
        return result;
    }
    return default_val;
}

// Итеративный обход дерева в глубину без рекурсии и без выделения памяти в куче (O(1) RAM)
pugi::xml_node find_descendant(pugi::xml_node root, const char* tag_name) noexcept {
    if (!root || !tag_name) return pugi::xml_node{};

    pugi::xml_node cur = root.first_child();
    std::size_t depth = 1;

    while (cur && cur != root) {
        if (std::strcmp(cur.name(), tag_name) == 0) {
            return cur;
        }
        if (depth < kMaxDomDepth && cur.first_child()) {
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
    return pugi::xml_node{};
}

std::size_t generate_unique_drawing_id() noexcept {
    return g_drawing_id.fetch_add(1, std::memory_order_relaxed) + 1;
}

void ensure_min_drawing_id(std::size_t min_id) noexcept {
    std::size_t cur = g_drawing_id.load(std::memory_order_relaxed);
    while (cur < min_id && !g_drawing_id.compare_exchange_weak(cur, min_id, std::memory_order_relaxed)) {
    }
}

int generate_unique_bookmark_id() noexcept {
    return g_bookmark_id.fetch_add(1, std::memory_order_relaxed);
}

void ensure_min_bookmark_id(int min_id) noexcept {
    int cur = g_bookmark_id.load(std::memory_order_relaxed);
    while (cur < min_id && !g_bookmark_id.compare_exchange_weak(cur, min_id, std::memory_order_relaxed)) {
    }
}

std::string_view clean_hex(std::string_view hex) noexcept {
    while (!hex.empty() && std::isspace(static_cast<unsigned char>(hex.front()))) {
        hex.remove_prefix(1);
    }
    while (!hex.empty() && std::isspace(static_cast<unsigned char>(hex.back()))) {
        hex.remove_suffix(1);
    }
    if (!hex.empty() && hex.front() == '#') {
        hex.remove_prefix(1);
    }
    return hex;
}

std::string sanitize_hex_color(std::string_view hex, std::string_view fallback) {
    hex = clean_hex(hex);
    if (hex.empty() || ascii_iequals(hex, "auto")) {
        return std::string(fallback);
    }
    auto is_hex_char = [](char c) noexcept {
        return std::isxdigit(static_cast<unsigned char>(c)) != 0;
    };
    if (hex.size() == 6 && std::all_of(hex.begin(), hex.end(), is_hex_char)) {
        std::string res(hex);
        for (char& c : res) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        return res;
    }
    if (hex.size() == 3 && std::all_of(hex.begin(), hex.end(), is_hex_char)) {
        std::string res;
        res.reserve(6);
        for (char c : hex) {
            const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            res.push_back(up);
            res.push_back(up);
        }
        return res;
    }
    return std::string(fallback);
}

std::string sanitize_bookmark_name(std::string_view name) {
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) {
        name.remove_prefix(1);
    }
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) {
        name.remove_suffix(1);
    }
    if (name.empty()) return {};

    std::string res;
    res.reserve(std::min<std::size_t>(name.size(), 40));
    for (char c : name) {
        if (res.size() >= 40) break;
        const auto uc = static_cast<unsigned char>(c);
        if (std::isspace(uc) || c == '"' || c == '\'' || c == '<' || c == '>' || c == '&') {
            res.push_back('_');
        } else {
            res.push_back(c);
        }
    }
    if (!res.empty() && std::isdigit(static_cast<unsigned char>(res.front()))) {
        res.insert(res.begin(), '_');
        if (res.size() > 40) res.resize(40);
    }
    return res;
}

std::string current_iso8601_utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
#if defined(_WIN32)
    gmtime_s(&utc_tm, &t);
#else
    gmtime_r(&t, &utc_tm);
#endif
    return std::format("{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}Z",
                       utc_tm.tm_year + 1900,
                       utc_tm.tm_mon + 1,
                       utc_tm.tm_mday,
                       utc_tm.tm_hour,
                       utc_tm.tm_min,
                       utc_tm.tm_sec);
}

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string_view local_name(std::string_view qname) noexcept {
    const std::size_t colon = qname.find(':');
    return (colon == std::string_view::npos) ? qname : qname.substr(colon + 1);
}

std::string escape_xml(std::string_view s) {
    std::string res;
    res.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '&':  res.append("&amp;"); break;
            case '<':  res.append("&lt;"); break;
            case '>':  res.append("&gt;"); break;
            case '"':  res.append("&quot;"); break;
            case '\'': res.append("&apos;"); break;
            default:   res.push_back(c); break;
        }
    }
    return res;
}

bool needs_xml_space_preserve(std::string_view s) noexcept {
    if (s.empty()) return false;
    if (s.front() == ' ' || s.back() == ' ' || s.front() == '\t' || s.back() == '\t') {
        return true;
    }
    return s.find("  ") != std::string_view::npos || s.find('\t') != std::string_view::npos;
}

std::string_view symbol_to_utf8(Symbol sym) noexcept {
    switch (sym) {
        case Symbol::Degree:            return "°";
        case Symbol::PlusMinus:         return "±";
        case Symbol::Micro:             return "µ";
        case Symbol::Multiplication:    return "×";
        case Symbol::Division:          return "÷";
        case Symbol::Infinity:          return "∞";
        case Symbol::SquareRoot:        return "√";
        case Symbol::AlmostEqual:       return "≈";
        case Symbol::NotEqual:          return "≠";
        case Symbol::LessOrEqual:       return "≤";
        case Symbol::GreaterOrEqual:    return "≥";
        case Symbol::ArrowRight:        return "→";
        case Symbol::ArrowLeft:         return "←";
        case Symbol::ArrowUpDown:       return "↕";
        case Symbol::Checkmark:          return "✓";
        case Symbol::BallotBoxCheck:    return "☑";
        case Symbol::BallotBoxCross:    return "☒";
        case Symbol::Copyright:         return "©";
        case Symbol::Registered:        return "®";
        case Symbol::Trademark:         return "™";
        case Symbol::Euro:              return "€";
        case Symbol::Pound:             return "£";
        case Symbol::Yen:               return "¥";
        case Symbol::Ruble:             return "₽";
        case Symbol::EmDash:            return "—";
        case Symbol::EnDash:            return "–";
        case Symbol::NonBreakingSpace:  return "\xC2\xA0";
        case Symbol::Pilcrow:           return "¶";
        case Symbol::Section:           return "§";
        case Symbol::Bullet:            return "•";
        case Symbol::GreekAlpha:        return "α";
        case Symbol::GreekBeta:         return "β";
        case Symbol::GreekPi:            return "π";
        case Symbol::GreekDelta:        return "Δ";
        case Symbol::GreekSigma:        return "Σ";
        case Symbol::GreekOmega:        return "Ω";
    }
    return "";
}

const char* border_style_to_string(BorderStyle style) noexcept {
    switch (style) {
        case BorderStyle::None:   return "none";
        case BorderStyle::Single: return "single";
        case BorderStyle::Double: return "double";
        case BorderStyle::Dotted: return "dotted";
        case BorderStyle::Dashed: return "dashed";
        case BorderStyle::Thick:  return "thick";
        case BorderStyle::Wave:   return "wave";
    }
    return "single";
}

BorderStyle string_to_border_style(std::string_view val) noexcept {
    if (val == "none" || val == "nil") return BorderStyle::None;
    if (val == "double") return BorderStyle::Double;
    if (val == "dotted") return BorderStyle::Dotted;
    if (val == "dashed") return BorderStyle::Dashed;
    if (val == "thick")  return BorderStyle::Thick;
    if (val == "wave")   return BorderStyle::Wave;
    return BorderStyle::Single;
}

const char* theme_color_to_string(ThemeColor color) noexcept {
    switch (color) {
        case ThemeColor::Dark1:             return "dark1";
        case ThemeColor::Light1:            return "light1";
        case ThemeColor::Dark2:             return "dark2";
        case ThemeColor::Light2:            return "light2";
        case ThemeColor::Accent1:           return "accent1";
        case ThemeColor::Accent2:           return "accent2";
        case ThemeColor::Accent3:           return "accent3";
        case ThemeColor::Accent4:           return "accent4";
        case ThemeColor::Accent5:           return "accent5";
        case ThemeColor::Accent6:           return "accent6";
        case ThemeColor::Hyperlink:         return "hyperlink";
        case ThemeColor::FollowedHyperlink: return "followedHyperlink";
        case ThemeColor::None:              return "";
    }
    return "";
}

ThemeColor string_to_theme_color(std::string_view val) noexcept {
    if (val == "dark1") return ThemeColor::Dark1;
    if (val == "light1") return ThemeColor::Light1;
    if (val == "dark2") return ThemeColor::Dark2;
    if (val == "light2") return ThemeColor::Light2;
    if (val == "accent1") return ThemeColor::Accent1;
    if (val == "accent2") return ThemeColor::Accent2;
    if (val == "accent3") return ThemeColor::Accent3;
    if (val == "accent4") return ThemeColor::Accent4;
    if (val == "accent5") return ThemeColor::Accent5;
    if (val == "accent6") return ThemeColor::Accent6;
    if (val == "hyperlink") return ThemeColor::Hyperlink;
    if (val == "followedHyperlink") return ThemeColor::FollowedHyperlink;
    return ThemeColor::None;
}

const char* section_break_to_string(SectionBreakType type) noexcept {
    switch (type) {
        case SectionBreakType::NextPage:   return "nextPage";
        case SectionBreakType::Continuous: return "continuous";
        case SectionBreakType::EvenPage:   return "evenPage";
        case SectionBreakType::OddPage:    return "oddPage";
    }
    return "nextPage";
}

const char* alignment_to_jc_val(Alignment align) noexcept {
    switch (align) {
        case Alignment::Left:    return "left";
        case Alignment::Center:  return "center";
        case Alignment::Right:   return "right";
        case Alignment::Justify: return "both";
    }
    return "left";
}

Alignment jc_val_to_alignment(std::string_view val) noexcept {
    if (val == "center") return Alignment::Center;
    if (val == "right" || val == "end") return Alignment::Right;
    if (val == "both" || val == "distribute") return Alignment::Justify;
    return Alignment::Left;
}

pugi::xml_node ensure_child(pugi::xml_node parent, const char* name) {
    pugi::xml_node c = parent.child(name);
    return c ? c : parent.append_child(name);
}

pugi::xml_node find_child_by_local_name(pugi::xml_node parent, std::string_view expected_local) noexcept {
    for (pugi::xml_node c : parent.children()) {
        if (c.type() == pugi::node_element && local_name(c.name()) == expected_local) {
            return c;
        }
    }
    return pugi::xml_node{};
}

pugi::xml_node ensure_root_element(pugi::xml_document& doc, const char* default_qname, std::string_view expected_local) {
    if (pugi::xml_node found = find_child_by_local_name(doc, expected_local)) {
        return found;
    }
    for (pugi::xml_node c : doc.children()) {
        if (c.type() == pugi::node_element) {
            return c;
        }
    }
    return doc.append_child(default_qname);
}

pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* name) {
    pugi::xml_attribute a = node.attribute(name);
    return a ? a : node.append_attribute(name);
}

pugi::xml_node ensure_pPr(pugi::xml_node p) {
    pugi::xml_node pPr = p.child("w:pPr");
    return pPr ? pPr : p.prepend_child("w:pPr");
}

pugi::xml_node ensure_rPr(pugi::xml_node r) {
    pugi::xml_node rPr = r.child("w:rPr");
    return rPr ? rPr : r.prepend_child("w:rPr");
}

pugi::xml_node ensure_tcPr(pugi::xml_node tc) {
    pugi::xml_node tcPr = tc.child("w:tcPr");
    return tcPr ? tcPr : tc.prepend_child("w:tcPr");
}

pugi::xml_node ensure_trPr(pugi::xml_node tr) {
    pugi::xml_node trPr = tr.child("w:trPr");
    return trPr ? trPr : tr.prepend_child("w:trPr");
}

pugi::xml_node ensure_tblPr(pugi::xml_node tbl) {
    pugi::xml_node tblPr = tbl.child("w:tblPr");
    return tblPr ? tblPr : tbl.prepend_child("w:tblPr");
}

pugi::xml_node ensure_tblGrid(pugi::xml_node tbl) {
    pugi::xml_node grid = tbl.child("w:tblGrid");
    if (grid) return grid;
    pugi::xml_node tblPr = tbl.child("w:tblPr");
    if (tblPr) {
        return tbl.insert_child_after("w:tblGrid", tblPr);
    }
    return tbl.prepend_child("w:tblGrid");
}

bool check_openxml_toggle(pugi::xml_node node) noexcept {
    if (!node) return false;
    pugi::xml_attribute attr = node.attribute("w:val");
    if (!attr) return true;
    std::string_view val = attr.as_string();
    return !(val == "0" || val == "false" || val == "off" || val == "none");
}

void write_border_node(pugi::xml_node b, const Border& border, bool include_space) {
    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(pt_to_eighth_pt(border.size_pt));
    if (include_space) {
        ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(std::max(0.0, border.space_pt))));
    } else {
        ensure_attr(b, "w:space").set_value(0);
    }
    const std::string clean = sanitize_hex_color(border.color_hex, "auto");
    ensure_attr(b, "w:color").set_value(clean.c_str());
}

void init_table_structure(pugi::xml_node t, std::size_t rows, std::size_t cols) {
    pugi::xml_node pr = ensure_tblPr(t);
    pugi::xml_node tblW = ensure_child(pr, "w:tblW");
    ensure_attr(tblW, "w:w") = "0";
    ensure_attr(tblW, "w:type") = "auto";

    pugi::xml_node b = ensure_child(pr, "w:tblBorders");
    const char* bds[] = {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"};
    for (const char* bd : bds) {
        pugi::xml_node node = ensure_child(b, bd);
        ensure_attr(node, "w:val") = "single";
        ensure_attr(node, "w:sz").set_value(4);
        ensure_attr(node, "w:space").set_value(0);
        ensure_attr(node, "w:color") = "D3D3D3";
    }
    sort_borders_node(b);
    sort_tblPr(pr);

    pugi::xml_node grid = ensure_tblGrid(t);
    while (pugi::xml_node gc = grid.first_child()) grid.remove_child(gc);
    long long default_col_w = (cols > 0) ? pt_to_twip(450.0 / static_cast<double>(cols)) : 2400;
    if (default_col_w < 720) default_col_w = 1440;
    for (std::size_t c = 0; c < cols; ++c) {
        pugi::xml_node gc = grid.append_child("w:gridCol");
        ensure_attr(gc, "w:w").set_value(default_col_w);
    }

    for (std::size_t r = 0; r < rows; ++r) {
        pugi::xml_node tr = t.append_child("w:tr");
        for (std::size_t c = 0; c < cols; ++c) {
            pugi::xml_node tc = tr.append_child("w:tc");
            pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
            pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
            ensure_attr(tcW, "w:w").set_value(default_col_w);
            ensure_attr(tcW, "w:type") = "dxa";
            tc.append_child("w:p");
        }
    }
}

void sort_rPr(pugi::xml_node rPr) {
    sort_children_by_rank(rPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:rStyle") == 0)          return 10;
        if (std::strcmp(name, "w:rFonts") == 0)          return 20;
        if (std::strcmp(name, "w:b") == 0)               return 30;
        if (std::strcmp(name, "w:bCs") == 0)             return 35;
        if (std::strcmp(name, "w:i") == 0)               return 40;
        if (std::strcmp(name, "w:iCs") == 0)             return 45;
        if (std::strcmp(name, "w:caps") == 0)            return 50;
        if (std::strcmp(name, "w:smallCaps") == 0)       return 55;
        if (std::strcmp(name, "w:strike") == 0)          return 60;
        if (std::strcmp(name, "w:dstrike") == 0)         return 65;
        if (std::strcmp(name, "w:outline") == 0)         return 70;
        if (std::strcmp(name, "w:shadow") == 0)          return 75;
        if (std::strcmp(name, "w:emboss") == 0)          return 80;
        if (std::strcmp(name, "w:imprint") == 0)         return 85;
        if (std::strcmp(name, "w:noProof") == 0)         return 90;
        if (std::strcmp(name, "w:snapToGrid") == 0)      return 95;
        if (std::strcmp(name, "w:vanish") == 0)          return 100;
        if (std::strcmp(name, "w:webHidden") == 0)       return 105;
        if (std::strcmp(name, "w:color") == 0)           return 110;
        if (std::strcmp(name, "w:spacing") == 0)         return 115;
        if (std::strcmp(name, "w:w") == 0)               return 120;
        if (std::strcmp(name, "w:kern") == 0)            return 125;
        if (std::strcmp(name, "w:position") == 0)        return 130;
        if (std::strcmp(name, "w:sz") == 0)              return 140;
        if (std::strcmp(name, "w:szCs") == 0)            return 145;
        if (std::strcmp(name, "w:highlight") == 0)       return 150;
        if (std::strcmp(name, "w:u") == 0)               return 160;
        if (std::strcmp(name, "w:effect") == 0)          return 165;
        if (std::strcmp(name, "w:bdr") == 0)             return 170;
        if (std::strcmp(name, "w:shd") == 0)             return 180;
        if (std::strcmp(name, "w:fitText") == 0)         return 185;
        if (std::strcmp(name, "w:vertAlign") == 0)       return 190;
        if (std::strcmp(name, "w:rtl") == 0)             return 195;
        if (std::strcmp(name, "w:cs") == 0)              return 200;
        if (std::strcmp(name, "w:em") == 0)              return 205;
        if (std::strcmp(name, "w:lang") == 0)            return 210;
        if (std::strcmp(name, "w:eastAsianLayout") == 0) return 215;
        if (std::strcmp(name, "w:specVanish") == 0)      return 220;
        if (std::strcmp(name, "w:oMath") == 0)           return 225;
        if (std::strcmp(name, "w:rPrChange") == 0)       return 230;
        return 999;
    });
}

void sort_pPr(pugi::xml_node pPr) {
    sort_children_by_rank(pPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:pStyle") == 0)              return 10;
        if (std::strcmp(name, "w:keepNext") == 0)            return 20;
        if (std::strcmp(name, "w:keepLines") == 0)           return 30;
        if (std::strcmp(name, "w:pageBreakBefore") == 0)     return 40;
        if (std::strcmp(name, "w:framePr") == 0)             return 50;
        if (std::strcmp(name, "w:widowControl") == 0)        return 60;
        if (std::strcmp(name, "w:numPr") == 0)               return 70;
        if (std::strcmp(name, "w:suppressLineNumbers") == 0) return 80;
        if (std::strcmp(name, "w:pBdr") == 0)                return 90;
        if (std::strcmp(name, "w:shd") == 0)                 return 100;
        if (std::strcmp(name, "w:tabs") == 0)                return 110;
        if (std::strcmp(name, "w:suppressAutoHyphens") == 0) return 120;
        if (std::strcmp(name, "w:kinsoku") == 0)             return 130;
        if (std::strcmp(name, "w:wordWrap") == 0)            return 140;
        if (std::strcmp(name, "w:overflowPunct") == 0)       return 150;
        if (std::strcmp(name, "w:topLinePunct") == 0)        return 160;
        if (std::strcmp(name, "w:autoSpaceDE") == 0)         return 170;
        if (std::strcmp(name, "w:autoSpaceDN") == 0)         return 180;
        if (std::strcmp(name, "w:bidi") == 0)                return 190;
        if (std::strcmp(name, "w:adjustRightInd") == 0)      return 200;
        if (std::strcmp(name, "w:snapToGrid") == 0)          return 210;
        if (std::strcmp(name, "w:spacing") == 0)             return 220;
        if (std::strcmp(name, "w:ind") == 0)                 return 230;
        if (std::strcmp(name, "w:contextualSpacing") == 0)   return 240;
        if (std::strcmp(name, "w:mirrorIndents") == 0)       return 250;
        if (std::strcmp(name, "w:suppressOverlap") == 0)     return 260;
        if (std::strcmp(name, "w:jc") == 0)                  return 270;
        if (std::strcmp(name, "w:textDirection") == 0)       return 280;
        if (std::strcmp(name, "w:textAlignment") == 0)       return 290;
        if (std::strcmp(name, "w:textboxTightWrap") == 0)    return 300;
        if (std::strcmp(name, "w:outlineLvl") == 0)          return 310;
        if (std::strcmp(name, "w:divId") == 0)               return 320;
        if (std::strcmp(name, "w:cnfStyle") == 0)            return 330;
        if (std::strcmp(name, "w:rPr") == 0)                 return 340;
        if (std::strcmp(name, "w:sectPr") == 0)              return 350;
        if (std::strcmp(name, "w:pPrChange") == 0)           return 360;
        return 999;
    });
}

void sort_borders_node(pugi::xml_node bdr) {
    sort_children_by_rank(bdr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)     return 1;
        if (std::strcmp(name, "w:start") == 0)   return 2;
        if (std::strcmp(name, "w:left") == 0)    return 3;
        if (std::strcmp(name, "w:bottom") == 0)  return 4;
        if (std::strcmp(name, "w:end") == 0)     return 5;
        if (std::strcmp(name, "w:right") == 0)   return 6;
        if (std::strcmp(name, "w:insideH") == 0) return 7;
        if (std::strcmp(name, "w:insideV") == 0) return 8;
        if (std::strcmp(name, "w:between") == 0) return 9;
        if (std::strcmp(name, "w:bar") == 0)     return 10;
        if (std::strcmp(name, "w:tl2br") == 0)   return 11;
        if (std::strcmp(name, "w:tr2bl") == 0)   return 12;
        return 20;
    });
}

void sort_cell_margins_node(pugi::xml_node mar) {
    sort_children_by_rank(mar, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:start") == 0)  return 2;
        if (std::strcmp(name, "w:left") == 0)   return 3;
        if (std::strcmp(name, "w:bottom") == 0) return 4;
        if (std::strcmp(name, "w:end") == 0)    return 5;
        if (std::strcmp(name, "w:right") == 0)  return 6;
        return 10;
    });
}

void sort_tcPr(pugi::xml_node tcPr) {
    sort_children_by_rank(tcPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:cnfStyle") == 0)      return 10;
        if (std::strcmp(name, "w:tcW") == 0)           return 20;
        if (std::strcmp(name, "w:gridSpan") == 0)      return 30;
        if (std::strcmp(name, "w:hMerge") == 0)        return 40;
        if (std::strcmp(name, "w:vMerge") == 0)        return 50;
        if (std::strcmp(name, "w:tcBorders") == 0)     return 60;
        if (std::strcmp(name, "w:shd") == 0)           return 70;
        if (std::strcmp(name, "w:noWrap") == 0)        return 80;
        if (std::strcmp(name, "w:tcMar") == 0)         return 90;
        if (std::strcmp(name, "w:textDirection") == 0) return 100;
        if (std::strcmp(name, "w:tcFitText") == 0)     return 110;
        if (std::strcmp(name, "w:vAlign") == 0)        return 120;
        if (std::strcmp(name, "w:hideMark") == 0)      return 130;
        if (std::strcmp(name, "w:headers") == 0)       return 140;
        if (std::strcmp(name, "w:cellIns") == 0)       return 150;
        if (std::strcmp(name, "w:cellDel") == 0)       return 160;
        if (std::strcmp(name, "w:cellMerge") == 0)     return 170;
        if (std::strcmp(name, "w:tcPrChange") == 0)    return 180;
        return 999;
    });
}

void sort_trPr(pugi::xml_node trPr) {
    sort_children_by_rank(trPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:cnfStyle") == 0)       return 10;
        if (std::strcmp(name, "w:divId") == 0)          return 20;
        if (std::strcmp(name, "w:gridBefore") == 0)     return 30;
        if (std::strcmp(name, "w:gridAfter") == 0)      return 40;
        if (std::strcmp(name, "w:wBefore") == 0)        return 50;
        if (std::strcmp(name, "w:wAfter") == 0)         return 60;
        if (std::strcmp(name, "w:cantSplit") == 0)      return 70;
        if (std::strcmp(name, "w:trHeight") == 0)       return 80;
        if (std::strcmp(name, "w:tblHeader") == 0)      return 90;
        if (std::strcmp(name, "w:tblCellSpacing") == 0) return 100;
        if (std::strcmp(name, "w:tblInd") == 0)         return 110;
        if (std::strcmp(name, "w:jc") == 0)             return 120;
        if (std::strcmp(name, "w:hidden") == 0)         return 130;
        if (std::strcmp(name, "w:ins") == 0)            return 140;
        if (std::strcmp(name, "w:del") == 0)            return 150;
        if (std::strcmp(name, "w:trPrChange") == 0)     return 160;
        return 999;
    });
}

void sort_tblPr(pugi::xml_node tblPr) {
    sort_children_by_rank(tblPr, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:tblStyle") == 0)            return 10;
        if (std::strcmp(name, "w:tblpPr") == 0)              return 20;
        if (std::strcmp(name, "w:tblOverlap") == 0)          return 30;
        if (std::strcmp(name, "w:bidiVisual") == 0)          return 40;
        if (std::strcmp(name, "w:tblStyleRowBandSize") == 0) return 50;
        if (std::strcmp(name, "w:tblStyleColBandSize") == 0) return 60;
        if (std::strcmp(name, "w:tblW") == 0)                return 70;
        if (std::strcmp(name, "w:jc") == 0)                  return 80;
        if (std::strcmp(name, "w:tblCellSpacing") == 0)      return 90;
        if (std::strcmp(name, "w:tblInd") == 0)              return 100;
        if (std::strcmp(name, "w:tblBorders") == 0)          return 110;
        if (std::strcmp(name, "w:shd") == 0)                 return 120;
        if (std::strcmp(name, "w:tblLayout") == 0)           return 130;
        if (std::strcmp(name, "w:tblCellMar") == 0)          return 140;
        if (std::strcmp(name, "w:tblLook") == 0)             return 150;
        if (std::strcmp(name, "w:tblCaption") == 0)          return 160;
        if (std::strcmp(name, "w:tblDescription") == 0)      return 170;
        if (std::strcmp(name, "w:tblPrChange") == 0)         return 180;
        return 999;
    });
}

void sort_sect_pr(pugi::xml_node sect) {
    sort_children_by_rank(sect, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:headerReference") == 0) return 10;
        if (std::strcmp(name, "w:footerReference") == 0) return 20;
        if (std::strcmp(name, "w:footnotePr") == 0)      return 30;
        if (std::strcmp(name, "w:endnotePr") == 0)       return 40;
        if (std::strcmp(name, "w:type") == 0)            return 50;
        if (std::strcmp(name, "w:pgSz") == 0)            return 60;
        if (std::strcmp(name, "w:pgMar") == 0)           return 70;
        if (std::strcmp(name, "w:paperSrc") == 0)        return 80;
        if (std::strcmp(name, "w:pgBorders") == 0)       return 90;
        if (std::strcmp(name, "w:lnNumType") == 0)       return 100;
        if (std::strcmp(name, "w:pgNumType") == 0)       return 110;
        if (std::strcmp(name, "w:cols") == 0)            return 120;
        if (std::strcmp(name, "w:formProt") == 0)        return 130;
        if (std::strcmp(name, "w:vAlign") == 0)          return 140;
        if (std::strcmp(name, "w:noEndnote") == 0)       return 150;
        if (std::strcmp(name, "w:titlePg") == 0)         return 160;
        if (std::strcmp(name, "w:textDirection") == 0)   return 170;
        if (std::strcmp(name, "w:bidi") == 0)            return 180;
        if (std::strcmp(name, "w:rtlGutter") == 0)       return 190;
        if (std::strcmp(name, "w:docGrid") == 0)         return 200;
        if (std::strcmp(name, "w:printerSettings") == 0) return 210;
        if (std::strcmp(name, "w:sectPrChange") == 0)    return 220;
        return 999;
    });
}

void sort_pg_borders(pugi::xml_node borders) {
    sort_children_by_rank(borders, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:left") == 0)   return 2;
        if (std::strcmp(name, "w:bottom") == 0) return 3;
        if (std::strcmp(name, "w:right") == 0)  return 4;
        return 10;
    });
}

void sort_settings(pugi::xml_node settings) {
    sort_children_by_rank(settings, [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:writeProtection") == 0)                  return 10;
        if (std::strcmp(name, "w:view") == 0)                             return 20;
        if (std::strcmp(name, "w:zoom") == 0)                             return 30;
        if (std::strcmp(name, "w:removePersonalInformation") == 0)        return 40;
        if (std::strcmp(name, "w:removeDateAndTime") == 0)                return 45;
        if (std::strcmp(name, "w:doNotDisplayPageBoundaries") == 0)       return 50;
        if (std::strcmp(name, "w:displayBackgroundShape") == 0)           return 60;
        if (std::strcmp(name, "w:printPostScriptOverText") == 0)          return 65;
        if (std::strcmp(name, "w:printFractionalCharacterWidth") == 0)    return 70;
        if (std::strcmp(name, "w:printFormsData") == 0)                   return 75;
        if (std::strcmp(name, "w:embedTrueTypeFonts") == 0)               return 80;
        if (std::strcmp(name, "w:embedSystemFonts") == 0)                 return 85;
        if (std::strcmp(name, "w:saveSubsetFonts") == 0)                  return 90;
        if (std::strcmp(name, "w:saveFormsData") == 0)                    return 95;
        if (std::strcmp(name, "w:mirrorMargins") == 0)                    return 100;
        if (std::strcmp(name, "w:alignBordersAndEdges") == 0)             return 105;
        if (std::strcmp(name, "w:bordersDoNotSurroundHeader") == 0)       return 110;
        if (std::strcmp(name, "w:bordersDoNotSurroundFooter") == 0)       return 115;
        if (std::strcmp(name, "w:gutterAtTop") == 0)                      return 120;
        if (std::strcmp(name, "w:hideSpellingErrors") == 0)               return 125;
        if (std::strcmp(name, "w:hideGrammaticalErrors") == 0)            return 130;
        if (std::strcmp(name, "w:activeWritingStyle") == 0)               return 135;
        if (std::strcmp(name, "w:proofState") == 0)                       return 140;
        if (std::strcmp(name, "w:formsDesign") == 0)                      return 145;
        if (std::strcmp(name, "w:attachedTemplate") == 0)                 return 150;
        if (std::strcmp(name, "w:linkStyles") == 0)                       return 155;
        if (std::strcmp(name, "w:stylePaneFormatFilter") == 0)            return 160;
        if (std::strcmp(name, "w:stylePaneSortMethod") == 0)              return 165;
        if (std::strcmp(name, "w:documentType") == 0)                     return 170;
        if (std::strcmp(name, "w:mailMerge") == 0)                        return 175;
        if (std::strcmp(name, "w:revisionView") == 0)                     return 180;
        if (std::strcmp(name, "w:trackRevisions") == 0)                   return 185;
        if (std::strcmp(name, "w:doNotTrackMoves") == 0)                  return 190;
        if (std::strcmp(name, "w:doNotTrackFormatting") == 0)             return 195;
        if (std::strcmp(name, "w:documentProtection") == 0)               return 200;
        if (std::strcmp(name, "w:autoFormatOverride") == 0)               return 205;
        if (std::strcmp(name, "w:styleLockTheme") == 0)                   return 210;
        if (std::strcmp(name, "w:styleLockQFSet") == 0)                   return 215;
        if (std::strcmp(name, "w:defaultTabStop") == 0)                   return 220;
        if (std::strcmp(name, "w:autoHyphenation") == 0)                  return 225;
        if (std::strcmp(name, "w:consecutiveHyphenLimit") == 0)           return 230;
        if (std::strcmp(name, "w:hyphenationZone") == 0)                  return 235;
        if (std::strcmp(name, "w:doNotHyphenateCaps") == 0)               return 240;
        if (std::strcmp(name, "w:showEnvelope") == 0)                     return 245;
        if (std::strcmp(name, "w:summaryLength") == 0)                    return 250;
        if (std::strcmp(name, "w:clickAndTypeStyle") == 0)                return 255;
        if (std::strcmp(name, "w:defaultTableStyle") == 0)                return 260;
        if (std::strcmp(name, "w:evenAndOddHeaders") == 0)                return 270;
        if (std::strcmp(name, "w:bookFoldRevPrinting") == 0)              return 275;
        if (std::strcmp(name, "w:bookFoldPrinting") == 0)                 return 280;
        if (std::strcmp(name, "w:bookFoldPrintingSheets") == 0)           return 285;
        if (std::strcmp(name, "w:drawingGridHorizontalSpacing") == 0)     return 290;
        if (std::strcmp(name, "w:drawingGridVerticalSpacing") == 0)       return 295;
        if (std::strcmp(name, "w:displayHorizontalDrawingGridEvery") == 0)return 300;
        if (std::strcmp(name, "w:displayVerticalDrawingGridEvery") == 0)  return 305;
        if (std::strcmp(name, "w:doNotUseMarginsForDrawingGridOrigin") == 0) return 310;
        if (std::strcmp(name, "w:drawingGridHorizontalOrigin") == 0)      return 315;
        if (std::strcmp(name, "w:drawingGridVerticalOrigin") == 0)        return 320;
        if (std::strcmp(name, "w:doNotShadeFormData") == 0)               return 325;
        if (std::strcmp(name, "w:noPunctuationKerning") == 0)             return 330;
        if (std::strcmp(name, "w:characterSpacingControl") == 0)          return 335;
        if (std::strcmp(name, "w:printTwoOnOne") == 0)                    return 340;
        if (std::strcmp(name, "w:strictFirstAndLastChars") == 0)          return 345;
        if (std::strcmp(name, "w:noLineBreaksAfter") == 0)                return 350;
        if (std::strcmp(name, "w:noLineBreaksBefore") == 0)               return 355;
        if (std::strcmp(name, "w:savePreviewPicture") == 0)               return 360;
        if (std::strcmp(name, "w:doNotValidateAgainstSchema") == 0)       return 365;
        if (std::strcmp(name, "w:saveInvalidXml") == 0)                   return 370;
        if (std::strcmp(name, "w:ignoreMixedContent") == 0)               return 375;
        if (std::strcmp(name, "w:alwaysShowPlaceholderText") == 0)        return 380;
        if (std::strcmp(name, "w:doNotDemarcateInvalidXml") == 0)         return 385;
        if (std::strcmp(name, "w:saveXmlDataOnly") == 0)                  return 390;
        if (std::strcmp(name, "w:useXSLTWhenSaving") == 0)                return 395;
        if (std::strcmp(name, "w:saveThroughXslt") == 0)                  return 400;
        if (std::strcmp(name, "w:showXMLTags") == 0)                      return 405;
        if (std::strcmp(name, "w:alwaysMergeEmptyNamespace") == 0)        return 410;
        if (std::strcmp(name, "w:updateFields") == 0)                     return 420;
        if (std::strcmp(name, "w:hdrShapeDefaults") == 0)                 return 430;
        if (std::strcmp(name, "w:footnotePr") == 0)                       return 440;
        if (std::strcmp(name, "w:endnotePr") == 0)                        return 450;
        if (std::strcmp(name, "w:compat") == 0)                           return 460;
        if (std::strcmp(name, "w:docVars") == 0)                          return 470;
        if (std::strcmp(name, "w:rsids") == 0)                            return 480;
        if (std::strcmp(name, "m:mathPr") == 0)                           return 490;
        if (std::strcmp(name, "w:attachedSchema") == 0)                   return 500;
        if (std::strcmp(name, "w:themeFontLang") == 0)                    return 510;
        if (std::strcmp(name, "w:clrSchemeMapping") == 0)                 return 520;
        if (std::strcmp(name, "w:doNotIncludeSubdocsInStats") == 0)       return 530;
        if (std::strcmp(name, "w:doNotAutoCompressPictures") == 0)        return 540;
        if (std::strcmp(name, "w:forceUpgrade") == 0)                     return 550;
        if (std::strcmp(name, "w:captions") == 0)                         return 560;
        if (std::strcmp(name, "w:readModeInkLockDown") == 0)              return 570;
        if (std::strcmp(name, "w:smartTagType") == 0)                     return 580;
        if (std::strcmp(name, "sl:schemaLibrary") == 0)                   return 590;
        if (std::strcmp(name, "w:shapeDefaults") == 0)                    return 600;
        if (std::strcmp(name, "w:doNotEmbedSmartTags") == 0)              return 610;
        if (std::strcmp(name, "w:decimalSymbol") == 0)                    return 620;
        if (std::strcmp(name, "w:listSeparator") == 0)                    return 630;
        return 900;
    });
}

void sort_app_props(pugi::xml_node props) {
    sort_children_by_rank(props, [](const char* name) noexcept -> int {
        std::string_view ln = local_name(name);
        if (ln == "Template")              return 10;
        if (ln == "Manager")               return 20;
        if (ln == "Company")               return 30;
        if (ln == "Pages")                 return 40;
        if (ln == "Words")                 return 50;
        if (ln == "Characters")            return 60;
        if (ln == "PresentationFormat")    return 70;
        if (ln == "Lines")                 return 80;
        if (ln == "Paragraphs")            return 90;
        if (ln == "Slides")                return 100;
        if (ln == "Notes")                 return 110;
        if (ln == "TotalTime")             return 120;
        if (ln == "HiddenSlides")          return 130;
        if (ln == "MMClips")               return 140;
        if (ln == "ScaleCrop")             return 150;
        if (ln == "HeadingPairs")          return 160;
        if (ln == "TitlesOfParts")         return 170;
        if (ln == "LinksUpToDate")         return 180;
        if (ln == "CharactersWithSpaces")  return 190;
        if (ln == "SharedDoc")             return 200;
        if (ln == "HyperlinkBase")         return 210;
        if (ln == "HLinks")                return 220;
        if (ln == "HyperlinksChanged")     return 230;
        if (ln == "DigSig")                return 240;
        if (ln == "Application")           return 250;
        if (ln == "AppVersion")            return 260;
        if (ln == "DocSecurity")           return 270;
        return 999;
    });
}

std::string serialize_xml_doc(const pugi::xml_document& doc, std::size_t reserve_bytes) {
    StringXmlWriter writer;
    writer.xml.reserve(reserve_bytes);
    doc.save(writer, "  ", pugi::format_default);
    return std::move(writer.xml);
}

// Итеративный сбор математического текста из <m:t> с защитой от глубокой рекурсии
void collect_math_text(pugi::xml_node root, std::string& out) {
    if (!root) return;
    if (std::strcmp(root.name(), "m:t") == 0) {
        out += root.child_value();
        return;
    }

    pugi::xml_node cur = root.first_child();
    std::size_t depth = 1;
    while (cur && cur != root) {
        if (std::strcmp(cur.name(), "m:t") == 0) {
            out += cur.child_value();
        }
        if (depth < kMaxDomDepth && std::strcmp(cur.name(), "m:t") != 0 && cur.first_child()) {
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

void collect_block_container_text(pugi::xml_node container,
                                  DocumentAnchorPtr anchor,
                                  std::string& out,
                                  std::size_t depth) {
    if (!container || depth >= kMaxDomDepth) return;
    for (pugi::xml_node child : container.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            Paragraph p(to_handle(child), anchor);
            out += p.text();
            out += '\n';
            for (const auto& tb : p.text_boxes()) {
                if (pugi::xml_node tb_content = to_node(tb.content_handle())) {
                    collect_block_container_text(tb_content, anchor, out, depth + 1);
                }
            }
        } else if (name == "w:tbl") {
            for (pugi::xml_node tr : child.children("w:tr")) {
                for (pugi::xml_node tc : tr.children("w:tc")) {
                    collect_block_container_text(tc, anchor, out, depth + 1);
                }
            }
        } else if (name == "w:sdt") {
            if (pugi::xml_node sdt_content = child.child("w:sdtContent")) {
                collect_block_container_text(sdt_content, anchor, out, depth + 1);
            }
        }
    }
}

bool uses_list_numbering(const pugi::xml_node& root) noexcept {
    return static_cast<bool>(find_descendant(root, "w:numPr"));
}

bool uses_dynamic_fields(const pugi::xml_node& root) noexcept {
    return static_cast<bool>(find_descendant(root, "w:fldSimple")) ||
           static_cast<bool>(find_descendant(root, "w:fldChar")) ||
           static_cast<bool>(find_descendant(root, "w:instrText"));
}

} // namespace docxlite::detail