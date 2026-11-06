#include "DocxLite.hpp"
#include "miniz.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace docxlite {

namespace {

constexpr mz_uint kZipCompression = 6;

// Конвертация единиц измерения ECMA-376 (inline noexcept для переносимости между GCC/Clang/MSVC)
inline long long pt_to_twip(double pt) noexcept { return static_cast<long long>(std::round(pt * 20.0)); }
inline double twip_to_pt(long long twip) noexcept { return static_cast<double>(twip) / 20.0; }
inline long long px_to_emu(double px) noexcept { return static_cast<long long>(std::round(px * 9525.0)); }
inline long long pt_to_emu(double pt) noexcept { return static_cast<long long>(std::round(pt * 12700.0)); }
inline long long pct_to_fiftieths(double pct) noexcept { return static_cast<long long>(std::round(pct * 50.0)); }
inline double fiftieths_to_pct(long long val) noexcept { return static_cast<double>(val) / 50.0; }

// Потокобезопасный генератор уникальных ID для DrawingML объектов (wp:docPr)
std::size_t generate_unique_drawing_id() noexcept {
    static std::atomic<std::size_t> s_id{300};
    return ++s_id;
}

std::string_view clean_hex(std::string_view hex) noexcept {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    return hex;
}

// Проверка необходимости сохранения пробелов по стандарту XML / ECMA-376
bool needs_xml_space_preserve(std::string_view s) noexcept {
    if (s.empty()) return false;
    if (s.front() == ' ' || s.back() == ' ' || s.front() == '\t' || s.back() == '\t') return true;
    if (s.find("  ") != std::string_view::npos || s.find('\t') != std::string_view::npos) return true;
    return false;
}

// Экранирование спецсимволов XML для безопасной генерации строковых шаблонов (ChartXML и др.)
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
        case Symbol::Checkmark:         return "✓";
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
        case Symbol::GreekPi:           return "π";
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

pugi::xml_node ensure_child(pugi::xml_node parent, const char* name) {
    pugi::xml_node c = parent.child(name);
    return c ? c : parent.append_child(name);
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

// Сортировка дочерних элементов <w:pPr> строго по XSD-схеме ECMA-376 §17.3.1.26
void sort_pPr(pugi::xml_node pPr) {
    if (!pPr) return;
    auto tag_rank = [](const char* name) noexcept -> int {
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
    };
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = pPr.first_child(); c; c = c.next_sibling()) {
        children.push_back(c);
    }
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return tag_rank(a.name()) < tag_rank(b.name());
    });
    for (pugi::xml_node c : children) {
        pPr.append_move(c);
    }
}

// Сортировка дочерних элементов <w:tcPr> строго по XSD-схеме ECMA-376 §17.4.66
void sort_tcPr(pugi::xml_node tcPr) {
    if (!tcPr) return;
    auto tag_rank = [](const char* name) noexcept -> int {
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
    };
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = tcPr.first_child(); c; c = c.next_sibling()) children.push_back(c);
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return tag_rank(a.name()) < tag_rank(b.name());
    });
    for (pugi::xml_node c : children) tcPr.append_move(c);
}

// Сортировка дочерних элементов <w:trPr> строго по XSD-схеме ECMA-376 §17.4.82
void sort_trPr(pugi::xml_node trPr) {
    if (!trPr) return;
    auto tag_rank = [](const char* name) noexcept -> int {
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
        if (std::strcmp(name, "w:jc") == 0)             return 110;
        if (std::strcmp(name, "w:hidden") == 0)         return 120;
        if (std::strcmp(name, "w:ins") == 0)            return 130;
        if (std::strcmp(name, "w:del") == 0)            return 140;
        if (std::strcmp(name, "w:trPrChange") == 0)     return 150;
        return 999;
    };
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = trPr.first_child(); c; c = c.next_sibling()) children.push_back(c);
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return tag_rank(a.name()) < tag_rank(b.name());
    });
    for (pugi::xml_node c : children) trPr.append_move(c);
}

// Сортировка дочерних элементов <w:tblPr> строго по XSD-схеме ECMA-376 §17.4.60
void sort_tblPr(pugi::xml_node tblPr) {
    if (!tblPr) return;
    auto tag_rank = [](const char* name) noexcept -> int {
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
    };
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = tblPr.first_child(); c; c = c.next_sibling()) children.push_back(c);
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return tag_rank(a.name()) < tag_rank(b.name());
    });
    for (pugi::xml_node c : children) tblPr.append_move(c);
}

void sort_borders_node(pugi::xml_node bdr) {
    if (!bdr) return;
    auto rank = [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)     return 1;
        if (std::strcmp(name, "w:left") == 0)    return 2;
        if (std::strcmp(name, "w:bottom") == 0)  return 3;
        if (std::strcmp(name, "w:right") == 0)   return 4;
        if (std::strcmp(name, "w:insideH") == 0) return 5;
        if (std::strcmp(name, "w:insideV") == 0) return 6;
        if (std::strcmp(name, "w:between") == 0) return 7;
        if (std::strcmp(name, "w:bar") == 0)     return 8;
        if (std::strcmp(name, "w:tl2br") == 0)   return 9;
        if (std::strcmp(name, "w:tr2bl") == 0)   return 10;
        return 20;
    };
    std::vector<pugi::xml_node> list;
    for (pugi::xml_node c = bdr.first_child(); c; c = c.next_sibling()) list.push_back(c);
    std::stable_sort(list.begin(), list.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return rank(a.name()) < rank(b.name());
    });
    for (pugi::xml_node c : list) bdr.append_move(c);
}

void sort_cell_margins_node(pugi::xml_node mar) {
    if (!mar) return;
    auto rank = [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:left") == 0)   return 2;
        if (std::strcmp(name, "w:bottom") == 0) return 3;
        if (std::strcmp(name, "w:right") == 0)  return 4;
        return 10;
    };
    std::vector<pugi::xml_node> list;
    for (pugi::xml_node c = mar.first_child(); c; c = c.next_sibling()) list.push_back(c);
    std::stable_sort(list.begin(), list.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return rank(a.name()) < rank(b.name());
    });
    for (pugi::xml_node c : list) mar.append_move(c);
}

// Гарантирует наличие <w:tblGrid> сразу после <w:tblPr> по стандарту ECMA-376 §17.4.48
pugi::xml_node ensure_tblGrid(pugi::xml_node tbl) {
    pugi::xml_node grid = tbl.child("w:tblGrid");
    if (grid) return grid;
    pugi::xml_node tblPr = tbl.child("w:tblPr");
    if (tblPr) {
        return tbl.insert_child_after("w:tblGrid", tblPr);
    }
    return tbl.prepend_child("w:tblGrid");
}

void init_table_structure(pugi::xml_node t, size_t rows, size_t cols) {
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
    sort_tblPr(pr);

    pugi::xml_node grid = ensure_tblGrid(t);
    while (pugi::xml_node gc = grid.first_child()) grid.remove_child(gc);
    long long default_col_w = (cols > 0) ? pt_to_twip(450.0 / static_cast<double>(cols)) : 2400;
    if (default_col_w < 720) default_col_w = 1440;
    for (size_t c = 0; c < cols; ++c) {
        pugi::xml_node gc = grid.append_child("w:gridCol");
        ensure_attr(gc, "w:w").set_value(default_col_w);
    }

    Table tbl(t);
    for (size_t r = 0; r < rows; ++r) {
        TableRow row = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) {
            TableCell cell = row.add_cell();
            pugi::xml_node tcW = ensure_child(ensure_tcPr(cell.raw_node()), "w:tcW");
            ensure_attr(tcW, "w:w").set_value(default_col_w);
            ensure_attr(tcW, "w:type") = "dxa";
        }
    }
}

bool check_openxml_toggle(pugi::xml_node node) noexcept {
    if (!node) return false;
    pugi::xml_attribute attr = node.attribute("w:val");
    if (!attr) return true;
    std::string_view val = attr.as_string();
    return !(val == "0" || val == "false" || val == "off" || val == "none");
}

struct MzFreeDeleter {
    void operator()(void* p) const noexcept {
        if (p) mz_free(p);
    }
};
using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

class ZipReaderGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;

public:
    ZipReaderGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipReaderGuard() { close(); }
    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;

    bool open_file(const std::filesystem::path& path) {
        close();
#ifdef _WIN32
        m_file = _wfopen(path.wstring().c_str(), L"rb");
#else
        m_file = std::fopen(path.string().c_str(), "rb");
#endif
        if (!m_file) return false;
        m_initialized = (mz_zip_reader_init_cfile(&m_zip, m_file, 0, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    void close() noexcept {
        if (m_initialized) {
            mz_zip_reader_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            std::fclose(m_file);
            m_file = nullptr;
        }
    }

    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

class ZipWriterGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;
    bool m_finalized = false;

public:
    ZipWriterGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipWriterGuard() { close(); }
    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;

    bool open_file(const std::filesystem::path& path) {
        close();
#ifdef _WIN32
        m_file = _wfopen(path.wstring().c_str(), L"wb");
#else
        m_file = std::fopen(path.string().c_str(), "wb");
#endif
        if (!m_file) return false;
        m_initialized = (mz_zip_writer_init_cfile(&m_zip, m_file, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    bool finalize() noexcept {
        if (m_initialized && !m_finalized) {
            m_finalized = (mz_zip_writer_finalize_archive(&m_zip) != 0);
            return m_finalized;
        }
        return m_finalized;
    }

    void close() noexcept {
        if (m_initialized) {
            mz_zip_writer_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        m_finalized = false;
    }

    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

struct StringXmlWriter : pugi::xml_writer {
    std::string xml;
    void write(const void* data, size_t size) override {
        xml.append(static_cast<const char*>(data), size);
    }
};

std::string serialize_xml_doc(const pugi::xml_document& doc, std::size_t reserve_bytes = 4096) {
    StringXmlWriter writer;
    writer.xml.reserve(reserve_bytes);
    doc.save(writer, "  ", pugi::format_default);
    return std::move(writer.xml);
}

void collect_math_text(pugi::xml_node node, std::string& out) {
    if (std::strcmp(node.name(), "m:t") == 0) {
        out += node.child_value();
        return;
    }
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        collect_math_text(child, out);
    }
}

void sort_sect_pr(pugi::xml_node sect) {
    if (!sect) return;
    auto tag_rank = [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:headerReference") == 0)   return 10;
        if (std::strcmp(name, "w:footerReference") == 0)   return 20;
        if (std::strcmp(name, "w:footnotePr") == 0)        return 30;
        if (std::strcmp(name, "w:endnotePr") == 0)         return 40;
        if (std::strcmp(name, "w:type") == 0)              return 50;
        if (std::strcmp(name, "w:pgSz") == 0)              return 60;
        if (std::strcmp(name, "w:pgMar") == 0)             return 70;
        if (std::strcmp(name, "w:paperSrc") == 0)          return 80;
        if (std::strcmp(name, "w:pgBorders") == 0)         return 90;
        if (std::strcmp(name, "w:lnNumType") == 0)         return 100;
        if (std::strcmp(name, "w:pgNumType") == 0)         return 110;
        if (std::strcmp(name, "w:cols") == 0)              return 120;
        if (std::strcmp(name, "w:formProt") == 0)          return 130;
        if (std::strcmp(name, "w:vAlign") == 0)            return 140;
        if (std::strcmp(name, "w:noEndnote") == 0)         return 150;
        if (std::strcmp(name, "w:titlePg") == 0)           return 160;
        if (std::strcmp(name, "w:textDirection") == 0)     return 170;
        if (std::strcmp(name, "w:bidi") == 0)              return 180;
        if (std::strcmp(name, "w:rtlGutter") == 0)         return 190;
        if (std::strcmp(name, "w:docGrid") == 0)           return 200;
        return 999;
    };
    std::vector<pugi::xml_node> children;
    for (pugi::xml_node c = sect.first_child(); c; c = c.next_sibling()) children.push_back(c);
    std::stable_sort(children.begin(), children.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return tag_rank(a.name()) < tag_rank(b.name());
    });
    for (pugi::xml_node c : children) sect.append_move(c);
}

void sort_pg_borders(pugi::xml_node borders) {
    if (!borders) return;
    auto rank = [](const char* name) noexcept -> int {
        if (std::strcmp(name, "w:top") == 0)    return 1;
        if (std::strcmp(name, "w:left") == 0)   return 2;
        if (std::strcmp(name, "w:bottom") == 0) return 3;
        if (std::strcmp(name, "w:right") == 0)  return 4;
        return 10;
    };
    std::vector<pugi::xml_node> list;
    for (pugi::xml_node c = borders.first_child(); c; c = c.next_sibling()) list.push_back(c);
    std::stable_sort(list.begin(), list.end(), [&](pugi::xml_node a, pugi::xml_node b) {
        return rank(a.name()) < rank(b.name());
    });
    for (pugi::xml_node c : list) borders.append_move(c);
}

bool uses_list_numbering(const pugi::xml_document& doc) {
    return static_cast<bool>(doc.select_node(".//w:numPr"));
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

} // anonymous namespace

// ============================================================================
// TextRun Implementation
// ============================================================================

std::string_view TextRun::text() const noexcept {
    pugi::xml_node t = m_node.child("w:t");
    return t ? t.child_value() : "";
}

void TextRun::set_text(std::string_view new_text) {
    while (pugi::xml_node n = m_node.child("w:t")) m_node.remove_child(n);
    while (pugi::xml_node n = m_node.child("w:br")) m_node.remove_child(n);
    if (new_text.empty()) return;

    size_t start = 0;
    while (start <= new_text.size()) {
        size_t pos = new_text.find('\n', start);
        std::string_view part = (pos == std::string_view::npos) ? new_text.substr(start) : new_text.substr(start, pos - start);
        pugi::xml_node t = m_node.append_child("w:t");
        t.text().set(part.data(), part.size());
        if (needs_xml_space_preserve(part)) {
            ensure_attr(t, "xml:space") = "preserve";
        }
        if (pos != std::string_view::npos) {
            m_node.append_child("w:br");
            start = pos + 1;
        } else {
            break;
        }
    }
}

TextStyle TextRun::style() const noexcept {
    TextStyle s;
    pugi::xml_node rPr = m_node.child("w:rPr");
    if (!rPr) return s;

    s.bold = check_openxml_toggle(rPr.child("w:b"));
    s.italic = check_openxml_toggle(rPr.child("w:i"));
    s.underline = check_openxml_toggle(rPr.child("w:u"));
    s.strikethrough = check_openxml_toggle(rPr.child("w:strike"));

    if (pugi::xml_node va = rPr.child("w:vertAlign")) {
        std::string_view val = va.attribute("w:val").as_string();
        if (val == "superscript") s.vert_align = VerticalAlign::Superscript;
        else if (val == "subscript") s.vert_align = VerticalAlign::Subscript;
    }
    if (pugi::xml_node sz = rPr.child("w:sz")) s.font_size_pt = sz.attribute("w:val").as_double() / 2.0;
    if (pugi::xml_node col = rPr.child("w:color")) {
        s.color_hex = col.attribute("w:val").as_string();
        s.theme_color = string_to_theme_color(col.attribute("w:themeColor").as_string());
        s.theme_shade = col.attribute("w:themeShade").as_string();
        s.theme_tint = col.attribute("w:themeTint").as_string();
    }
    if (pugi::xml_node f = rPr.child("w:rFonts")) s.font_family = f.attribute("w:ascii").as_string();
    if (pugi::xml_node h = rPr.child("w:highlight")) s.highlight_color = h.attribute("w:val").as_string();
    if (pugi::xml_node shd = rPr.child("w:shd")) s.background_hex = shd.attribute("w:fill").as_string();
    return s;
}

void TextRun::set_style(const TextStyle& s) {
    set_bold(s.bold);
    set_italic(s.italic);
    set_underline(s.underline);
    set_strikethrough(s.strikethrough);
    set_vertical_align(s.vert_align);
    if (s.font_size_pt > 0.0) set_font_size(s.font_size_pt);
    if (!s.color_hex.empty()) set_color(s.color_hex);
    if (s.theme_color != ThemeColor::None) set_theme_color(s.theme_color, s.theme_shade, s.theme_tint);
    if (!s.font_family.empty()) set_font_family(s.font_family);
    if (!s.highlight_color.empty()) set_highlight(s.highlight_color);
    if (!s.background_hex.empty()) set_background(s.background_hex);
}

bool TextRun::is_bold() const noexcept { return check_openxml_toggle(m_node.child("w:rPr").child("w:b")); }
void TextRun::set_bold(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (enable) ensure_child(rPr, "w:b"); else rPr.remove_child("w:b");
}

bool TextRun::is_italic() const noexcept { return check_openxml_toggle(m_node.child("w:rPr").child("w:i")); }
void TextRun::set_italic(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (enable) ensure_child(rPr, "w:i"); else rPr.remove_child("w:i");
}

bool TextRun::is_underline() const noexcept { return check_openxml_toggle(m_node.child("w:rPr").child("w:u")); }
void TextRun::set_underline(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (enable) ensure_attr(ensure_child(rPr, "w:u"), "w:val") = "single"; else rPr.remove_child("w:u");
}

bool TextRun::is_strikethrough() const noexcept { return check_openxml_toggle(m_node.child("w:rPr").child("w:strike")); }
void TextRun::set_strikethrough(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (enable) ensure_child(rPr, "w:strike"); else rPr.remove_child("w:strike");
}

VerticalAlign TextRun::vertical_align() const noexcept {
    pugi::xml_node va = m_node.child("w:rPr").child("w:vertAlign");
    if (!va) return VerticalAlign::Baseline;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "superscript") return VerticalAlign::Superscript;
    if (val == "subscript") return VerticalAlign::Subscript;
    return VerticalAlign::Baseline;
}

void TextRun::set_vertical_align(VerticalAlign align) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (align == VerticalAlign::Baseline) rPr.remove_child("w:vertAlign");
    else ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val") = (align == VerticalAlign::Superscript) ? "superscript" : "subscript";
}

double TextRun::font_size() const noexcept {
    pugi::xml_node sz = m_node.child("w:rPr").child("w:sz");
    return sz ? (sz.attribute("w:val").as_double() / 2.0) : 0.0;
}

void TextRun::set_font_size(double size_pt) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    long long half_pts = static_cast<long long>(std::round(size_pt * 2.0));
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(half_pts);
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(half_pts);
}

std::string_view TextRun::color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return c ? c.attribute("w:val").as_string() : "";
}

void TextRun::set_color(std::string_view hex_rgb) {
    hex_rgb = clean_hex(hex_rgb);
    pugi::xml_node rPr = ensure_rPr(m_node);
    ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(hex_rgb.data(), hex_rgb.size());
}

std::string_view TextRun::font_family() const noexcept {
    pugi::xml_node f = m_node.child("w:rPr").child("w:rFonts");
    return f ? f.attribute("w:ascii").as_string() : "";
}

void TextRun::set_font_family(std::string_view font_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    pugi::xml_node f = ensure_child(rPr, "w:rFonts");
    ensure_attr(f, "w:ascii").set_value(font_name.data(), font_name.size());
    ensure_attr(f, "w:hAnsi").set_value(font_name.data(), font_name.size());
    ensure_attr(f, "w:cs").set_value(font_name.data(), font_name.size());
}

std::string_view TextRun::highlight() const noexcept {
    pugi::xml_node h = m_node.child("w:rPr").child("w:highlight");
    return h ? h.attribute("w:val").as_string() : "";
}

void TextRun::set_highlight(std::string_view highlight_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (highlight_name.empty() || highlight_name == "none") rPr.remove_child("w:highlight");
    else ensure_attr(ensure_child(rPr, "w:highlight"), "w:val").set_value(highlight_name.data(), highlight_name.size());
}

ThemeColor TextRun::theme_color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return c ? string_to_theme_color(c.attribute("w:themeColor").as_string()) : ThemeColor::None;
}

void TextRun::set_theme_color(ThemeColor color, std::string_view shade, std::string_view tint) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    pugi::xml_node col = ensure_child(rPr, "w:color");
    ensure_attr(col, "w:val") = "auto";
    ensure_attr(col, "w:themeColor") = theme_color_to_string(color);
    if (!shade.empty()) {
        auto s = clean_hex(shade);
        ensure_attr(col, "w:themeShade").set_value(s.data(), s.size());
    }
    if (!tint.empty()) {
        auto t = clean_hex(tint);
        ensure_attr(col, "w:themeTint").set_value(t.data(), t.size());
    }
}

std::string_view TextRun::background() const noexcept {
    pugi::xml_node shd = m_node.child("w:rPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TextRun::set_background(std::string_view hex_rgb) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    pugi::xml_node shd = ensure_child(rPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    auto clean = clean_hex(hex_rgb);
    ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
}

void TextRun::add_break() { m_node.append_child("w:br"); }
void TextRun::add_tab() { m_node.append_child("w:tab"); }

bool TextRun::is_symbol() const noexcept { return static_cast<bool>(m_node.child("w:sym")); }
std::string TextRun::symbol_font() const noexcept {
    pugi::xml_node s = m_node.child("w:sym");
    return s ? s.attribute("w:font").as_string() : "";
}
std::string TextRun::symbol_char() const noexcept {
    pugi::xml_node s = m_node.child("w:sym");
    return s ? s.attribute("w:char").as_string() : "";
}
void TextRun::set_symbol(std::string_view font_name, std::string_view char_hex) {
    while (pugi::xml_node t = m_node.child("w:t")) m_node.remove_child(t);
    pugi::xml_node s = ensure_child(m_node, "w:sym");
    ensure_attr(s, "w:font").set_value(font_name.data(), font_name.size());
    auto ch = clean_hex(char_hex);
    ensure_attr(s, "w:char").set_value(ch.data(), ch.size());
}

bool TextRun::has_image() const noexcept { return static_cast<bool>(m_node.select_node(".//a:blip")); }
ImageInfo TextRun::image_info() const noexcept {
    ImageInfo info;
    pugi::xpath_node blip = m_node.select_node(".//a:blip");
    if (!blip) return info;
    info.relationship_id = blip.node().attribute("r:embed").as_string();
    pugi::xpath_node ext = m_node.select_node(".//wp:extent");
    if (ext) {
        info.width_px = ext.node().attribute("cx").as_double() / 9525.0;
        info.height_px = ext.node().attribute("cy").as_double() / 9525.0;
    }
    return info;
}

bool TextRun::has_shape() const noexcept { return static_cast<bool>(m_node.select_node(".//wps:wsp")); }
ShapeInfo TextRun::shape_info() const noexcept {
    ShapeInfo s;
    pugi::xpath_node wsp = m_node.select_node(".//wps:wsp");
    if (!wsp) return s;
    pugi::xpath_node ext = m_node.select_node(".//wp:extent");
    if (ext) {
        s.width_pt = ext.node().attribute("cx").as_double() / 12700.0;
        s.height_pt = ext.node().attribute("cy").as_double() / 12700.0;
    }
    return s;
}

bool TextRun::has_chart() const noexcept { return static_cast<bool>(m_node.select_node(".//c:chart")); }
ChartInfo TextRun::chart_info() const noexcept {
    ChartInfo info;
    pugi::xpath_node ch = m_node.select_node(".//c:chart");
    if (!ch) return info;
    info.relationship_id = ch.node().attribute("r:id").as_string();
    pugi::xpath_node ext = m_node.select_node(".//wp:extent");
    if (ext) {
        info.width_px = ext.node().attribute("cx").as_double() / 9525.0;
        info.height_px = ext.node().attribute("cy").as_double() / 9525.0;
    }
    return info;
}

// ============================================================================
// TextBox Implementation
// ============================================================================

std::string TextBox::text() const {
    std::string res;
    for (const auto& p : paragraphs()) { res += p.text(); res += "\n"; }
    return res;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> res;
    if (!m_content_node) return res;
    for (pugi::xml_node p : m_content_node.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_content_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> TextBox::tables() const {
    std::vector<Table> res;
    if (!m_content_node) return res;
    for (pugi::xml_node tbl : m_content_node.children("w:tbl")) res.emplace_back(tbl);
    return res;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    pugi::xml_node tbl = m_content_node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    return Table(tbl);
}

// ============================================================================
// Equation Implementation
// ============================================================================

Equation& Equation::add_text(std::string_view text) {
    pugi::xml_node r = m_node.append_child("m:r");
    r.append_child("m:t").text().set(text.data(), text.size());
    return *this;
}

Equation& Equation::add_fraction(std::string_view num, std::string_view den) {
    pugi::xml_node f = m_node.append_child("m:f");
    f.append_child("m:num").append_child("m:r").append_child("m:t").text().set(num.data(), num.size());
    f.append_child("m:den").append_child("m:r").append_child("m:t").text().set(den.data(), den.size());
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    pugi::xml_node rad = m_node.append_child("m:rad");
    pugi::xml_node radPr = rad.append_child("m:radPr");
    pugi::xml_node deg_node = rad.append_child("m:deg");
    pugi::xml_node e_node = rad.append_child("m:e");
    if (!degree.empty()) {
        deg_node.append_child("m:r").append_child("m:t").text().set(degree.data(), degree.size());
    } else {
        ensure_attr(radPr.append_child("m:degHide"), "m:val") = "1";
    }
    e_node.append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    return *this;
}

Equation& Equation::add_superscript(std::string_view base, std::string_view exponent) {
    pugi::xml_node sSup = m_node.append_child("m:sSup");
    sSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    pugi::xml_node sSub = m_node.append_child("m:sSub");
    sSub.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSub.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    pugi::xml_node sSubSup = m_node.append_child("m:sSubSup");
    sSubSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(base.data(), base.size());
    sSubSup.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(subscript.data(), subscript.size());
    sSubSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(exponent.data(), exponent.size());
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    pugi::xml_node d = m_node.append_child("m:d");
    d.append_child("m:e").append_child("m:r").append_child("m:t").text().set(expression.data(), expression.size());
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∫";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(integrand.data(), integrand.size());
    return *this;
}

Equation& Equation::add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term) {
    pugi::xml_node nary = m_node.append_child("m:nary");
    ensure_attr(nary.append_child("m:naryPr").append_child("m:chr"), "m:val") = "∑";
    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(lower_limit.data(), lower_limit.size());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(upper_limit.data(), upper_limit.size());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(term.data(), term.size());
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    pugi::xml_node m = m_node.append_child("m:m");
    size_t idx = 0;
    for (size_t r = 0; r < rows; ++r) {
        pugi::xml_node mr = m.append_child("m:mr");
        for (size_t c = 0; c < cols; ++c) {
            std::string_view val = (idx < cells.size()) ? std::string_view(cells[idx++]) : std::string_view{};
            mr.append_child("m:e").append_child("m:r").append_child("m:t").text().set(val.data(), val.size());
        }
    }
    return *this;
}

std::string Equation::to_text() const { std::string res; collect_math_text(m_node, res); return res; }
std::string Equation::raw_xml() const { StringXmlWriter writer; m_node.print(writer); return writer.xml; }

// ============================================================================
// Paragraph Implementation
// ============================================================================

std::string Paragraph::text() const {
    std::string res;
    for (pugi::xml_node c : m_node.children()) {
        std::string_view name = c.name();
        if (name == "w:r") {
            for (pugi::xml_node rc : c.children()) {
                std::string_view rcname = rc.name();
                if (rcname == "w:t") res += rc.child_value();
                else if (rcname == "w:br") res += '\n';
                else if (rcname == "w:tab") res += '\t';
            }
        } else if (name == "w:hyperlink") {
            for (const pugi::xpath_node& t : c.select_nodes(".//w:t")) res += t.node().child_value();
        } else if (name == "m:oMath") {
            collect_math_text(c, res);
        }
    }
    return res;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> res;
    for (pugi::xml_node r : m_node.children("w:r")) res.emplace_back(r);
    return res;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    pugi::xml_node r = m_node.append_child("w:r");
    TextRun run(r);
    if (!text.empty()) run.set_text(text);
    run.set_style(style);
    return run;
}

bool Paragraph::remove_run(const TextRun& run) { return m_node.remove_child(run.raw_node()); }

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    pugi::xml_node pPr = m_node.child("w:pPr");
    if (pPr) {
        for (pugi::xml_node c = m_node.first_child(); c; ) {
            pugi::xml_node next = c.next_sibling();
            if (c != pPr) m_node.remove_child(c);
            c = next;
        }
    } else {
        while (pugi::xml_node c = m_node.first_child()) m_node.remove_child(c);
    }
    add_run(text, style);
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = m_node.child("w:pPr").child("w:jc");
    if (!jc) return Alignment::Left;
    std::string_view val = jc.attribute("w:val").as_string();
    if (val == "center") return Alignment::Center;
    if (val == "right")  return Alignment::Right;
    if (val == "both")   return Alignment::Justify;
    return Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    const char* val = "left";
    switch (align) {
        case Alignment::Left:    val = "left"; break;
        case Alignment::Center:  val = "center"; break;
        case Alignment::Right:   val = "right"; break;
        case Alignment::Justify: val = "both"; break;
    }
    ensure_attr(ensure_child(pPr, "w:jc"), "w:val") = val;
    sort_pPr(pPr);
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node style = m_node.child("w:pPr").child("w:pStyle");
    if (!style) return 0;
    std::string_view val = style.attribute("w:val").as_string();
    if (val.starts_with("Heading") && val.size() > 7) return val[7] - '0';
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (level <= 0) {
        pPr.remove_child("w:pStyle");
        pPr.remove_child("w:outlineLvl");
    } else {
        int clamped = std::clamp(level, 1, 6);
        ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val") = ("Heading" + std::to_string(clamped)).c_str();
        ensure_attr(ensure_child(pPr, "w:outlineLvl"), "w:val").set_value(clamped - 1);
    }
    sort_pPr(pPr);
}

ListType Paragraph::list_type() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    if (!numPr) return ListType::None;
    return (numPr.child("w:numId").attribute("w:val").as_int() == 2) ? ListType::Numbered : ListType::Bulleted;
}

int Paragraph::list_level() const noexcept {
    pugi::xml_node numPr = m_node.child("w:pPr").child("w:numPr");
    return numPr ? numPr.child("w:ilvl").attribute("w:val").as_int(0) : 0;
}

void Paragraph::set_list(ListType type, int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (type == ListType::None) { pPr.remove_child("w:numPr"); return; }
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::clamp(level, 0, 8));
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value((type == ListType::Numbered) ? 2 : 1);
    sort_pPr(pPr);
}

TextRun Paragraph::add_shape(const ShapeInfo& shape) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(shape.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(shape.height_pt));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(generate_unique_drawing_id()));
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
    ensure_attr(off, "x") = "0"; ensure_attr(off, "y") = "0";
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
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val").set_value(stroke_hex.data(), stroke_hex.size());

    if (!shape.text.empty()) {
        pugi::xml_node txbx = wsp.append_child("wps:txbx");
        txbx.append_child("w:txbxContent").append_child("w:p").append_child("w:r").append_child("w:t").text().set(shape.text.data(), shape.text.size());
    }

    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns") = "91440";
    bodyPr.append_attribute("tIns") = "45720";
    bodyPr.append_attribute("rIns") = "91440";
    bodyPr.append_attribute("bIns") = "45720";
    bodyPr.append_attribute("anchor") = "t";

    return TextRun(r);
}

TextBox Paragraph::add_text_box(const TextBoxOptions& opt) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(pt_to_emu(opt.width_pt));
    ensure_attr(extent, "cy").set_value(pt_to_emu(opt.height_pt));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(generate_unique_drawing_id()));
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
    ensure_attr(off, "x") = "0"; ensure_attr(off, "y") = "0";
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
    ensure_attr(ln.append_child("a:solidFill").append_child("a:srgbClr"), "val").set_value(border_hex.data(), border_hex.size());

    pugi::xml_node content = wsp.append_child("wps:txbx").append_child("w:txbxContent");

    long long ins_emu = pt_to_emu(opt.internal_margin_pt);
    pugi::xml_node bodyPr = wsp.append_child("wps:bodyPr");
    bodyPr.append_attribute("wrap") = "square";
    bodyPr.append_attribute("lIns").set_value(ins_emu);
    bodyPr.append_attribute("tIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("rIns").set_value(ins_emu);
    bodyPr.append_attribute("bIns").set_value(ins_emu / 2);
    bodyPr.append_attribute("anchor") = "t";

    return TextBox(wsp, content);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> res;
    for (const pugi::xpath_node& xp : m_node.select_nodes(".//wps:wsp")) {
        pugi::xml_node shape = xp.node();
        pugi::xml_node content = shape.child("wps:txbx").child("w:txbxContent");
        if (content) res.emplace_back(shape, content);
    }
    return res;
}

Equation Paragraph::add_equation() {
    pugi::xml_node oMath = m_node.append_child("m:oMath");
    return Equation(oMath);
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> res;
    for (pugi::xml_node eq : m_node.children("m:oMath")) res.emplace_back(eq);
    return res;
}

TextRun Paragraph::add_symbol(Symbol sym, const TextStyle& style) { return add_run(symbol_to_utf8(sym), style); }

TextRun Paragraph::add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style) {
    TextRun run = add_run("", style);
    run.set_symbol(font_name, char_hex);
    return run;
}

std::vector<ImageInfo> Paragraph::images() const {
    std::vector<ImageInfo> res;
    for (auto r : runs()) if (r.has_image()) res.push_back(r.image_info());
    return res;
}

std::vector<ShapeInfo> Paragraph::shapes() const {
    std::vector<ShapeInfo> res;
    for (auto r : runs()) if (r.has_shape()) res.push_back(r.shape_info());
    return res;
}

std::vector<ChartInfo> Paragraph::charts() const {
    std::vector<ChartInfo> res;
    for (auto r : runs()) if (r.has_chart()) res.push_back(r.chart_info());
    return res;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    ensure_attr(sp, "w:before").set_value(pt_to_twip(before_pt));
    ensure_attr(sp, "w:after").set_value(pt_to_twip(after_pt));
    ensure_attr(sp, "w:line").set_value(static_cast<long long>(std::round(line_multiplier * 240.0)));
    ensure_attr(sp, "w:lineRule") = "auto";
    sort_pPr(pPr);
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node sp = ensure_child(pPr, "w:spacing");
    switch (rule) {
        case LineSpacingRule::Multiple:
            ensure_attr(sp, "w:line").set_value(static_cast<long long>(std::round(value * 240.0)));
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
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node shd = ensure_child(pPr, "w:shd");
    ensure_attr(shd, "w:val") = "clear";
    ensure_attr(shd, "w:color") = "auto";
    auto clean = clean_hex(hex_color);
    ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
    if (theme_color != ThemeColor::None) ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme_color);
    sort_pPr(pPr);
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node pPr = ensure_pPr(m_node);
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
    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(static_cast<long long>(std::round(border.size_pt * 8.0)));
    ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(border.space_pt)));
    auto clean = clean_hex(border.color_hex);
    ensure_attr(b, "w:color").set_value(clean.data(), clean.size());
    sort_borders_node(pbdr);
    sort_pPr(pPr);
}

void Paragraph::clear_borders() {
    pugi::xml_node pPr = m_node.child("w:pPr");
    if (pPr) pPr.remove_child("w:pBdr");
}

void Paragraph::add_page_break() {
    add_break(BreakType::Page);
}

void Paragraph::add_break(BreakType type) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node br = r.append_child("w:br");
    switch (type) {
        case BreakType::Page:         ensure_attr(br, "w:type") = "page"; break;
        case BreakType::Column:       ensure_attr(br, "w:type") = "column"; break;
        case BreakType::TextWrapping: ensure_attr(br, "w:type") = "textWrapping"; break;
    }
}

bool Paragraph::has_page_break() const noexcept {
    if (check_openxml_toggle(m_node.child("w:pPr").child("w:pageBreakBefore"))) return true;
    for (pugi::xml_node r : m_node.children("w:r")) {
        for (pugi::xml_node br : r.children("w:br")) {
            if (std::strcmp(br.attribute("w:type").as_string(), "page") == 0) return true;
        }
    }
    return false;
}

void Paragraph::set_page_break_before(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:pageBreakBefore");
    else pPr.remove_child("w:pageBreakBefore");
    sort_pPr(pPr);
}

bool Paragraph::page_break_before() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:pageBreakBefore"));
}

void Paragraph::set_keep_with_next(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:keepNext");
    else pPr.remove_child("w:keepNext");
    sort_pPr(pPr);
}

bool Paragraph::keep_with_next() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:keepNext"));
}

void Paragraph::set_keep_lines_together(bool enable) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (enable) ensure_child(pPr, "w:keepLines");
    else pPr.remove_child("w:keepLines");
    sort_pPr(pPr);
}

bool Paragraph::keep_lines_together() const noexcept {
    return check_openxml_toggle(m_node.child("w:pPr").child("w:keepLines"));
}

std::vector<HyperlinkInfo> Paragraph::hyperlinks() const {
    std::vector<HyperlinkInfo> res;
    for (pugi::xml_node hl : m_node.children("w:hyperlink")) {
        HyperlinkInfo info;
        info.relationship_id = hl.attribute("r:id").as_string();
        for (const pugi::xpath_node& t : hl.select_nodes(".//w:t")) info.text += t.node().child_value();
        res.push_back(std::move(info));
    }
    return res;
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "PAGE";
    TextRun run(fld.append_child("w:r"));
    run.set_text("1");
    run.set_style(style);
    return run;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    ensure_attr(fld, "w:instr") = "NUMPAGES";
    TextRun run(fld.append_child("w:r"));
    run.set_text("1");
    run.set_style(style);
    return run;
}

void Paragraph::add_page_number_fields(std::string_view prefix, std::string_view infix, std::string_view suffix, const TextStyle& style) {
    if (!prefix.empty()) add_run(prefix, style);
    add_page_number(style);
    if (!infix.empty()) add_run(infix, style);
    add_total_pages(style);
    if (!suffix.empty()) add_run(suffix, style);
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node ind = ensure_child(pPr, "w:ind");
    if (left_pt > 0.0) ensure_attr(ind, "w:left").set_value(pt_to_twip(left_pt)); else ind.remove_attribute("w:left");
    if (right_pt > 0.0) ensure_attr(ind, "w:right").set_value(pt_to_twip(right_pt)); else ind.remove_attribute("w:right");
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

// ============================================================================
// TableCell Implementation (Tables Pro)
// ============================================================================

std::string TableCell::text() const {
    std::string res;
    for (const auto& p : paragraphs()) {
        res += p.text();
        res += "\n";
    }
    return res;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    if (!m_node) return;
    while (pugi::xml_node p = m_node.child("w:p")) m_node.remove_child(p);
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> res;
    if (!m_node) return res;
    for (pugi::xml_node p : m_node.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!m_node) return Paragraph();
    // По ECMA-376 пустая ячейка создается с одним пустым <w:p/>.
    // Если в ячейке ровно один полностью пустой <w:p>, переиспользуем его.
    pugi::xml_node first_p = m_node.child("w:p");
    if (first_p && !first_p.next_sibling("w:p") && !first_p.first_child()) {
        Paragraph para(first_p);
        if (!text.empty()) para.add_run(text, style);
        return para;
    }

    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

void TableCell::set_grid_span(int span) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    if (span <= 1) {
        tcPr.remove_child("w:gridSpan");
    } else {
        ensure_attr(ensure_child(tcPr, "w:gridSpan"), "w:val").set_value(span);
    }
    sort_tcPr(tcPr);
}

int TableCell::grid_span() const noexcept {
    if (!m_node) return 1;
    pugi::xml_node gs = m_node.child("w:tcPr").child("w:gridSpan");
    return gs ? std::max(1, gs.attribute("w:val").as_int(1)) : 1;
}

void TableCell::set_vertical_merge(VerticalMergeType type) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    if (type == VerticalMergeType::None) {
        tcPr.remove_child("w:vMerge");
    } else {
        pugi::xml_node vm = ensure_child(tcPr, "w:vMerge");
        if (type == VerticalMergeType::Restart) {
            ensure_attr(vm, "w:val") = "restart";
        } else {
            vm.remove_attribute("w:val");
        }
    }
    sort_tcPr(tcPr);
}

VerticalMergeType TableCell::vertical_merge() const noexcept {
    if (!m_node) return VerticalMergeType::None;
    pugi::xml_node vm = m_node.child("w:tcPr").child("w:vMerge");
    if (!vm) return VerticalMergeType::None;
    std::string_view val = vm.attribute("w:val").as_string();
    if (val == "restart") return VerticalMergeType::Restart;
    return VerticalMergeType::Continue;
}

void TableCell::set_background_color(std::string_view hex_color, ThemeColor theme) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    if (hex_color.empty() && theme == ThemeColor::None) {
        tcPr.remove_child("w:shd");
    } else {
        pugi::xml_node shd = ensure_child(tcPr, "w:shd");
        ensure_attr(shd, "w:val") = "clear";
        ensure_attr(shd, "w:color") = "auto";
        auto clean = clean_hex(hex_color);
        if (!clean.empty()) {
            ensure_attr(shd, "w:fill").set_value(clean.data(), clean.size());
        } else {
            ensure_attr(shd, "w:fill") = "auto";
        }
        if (theme != ThemeColor::None) {
            ensure_attr(shd, "w:themeFill") = theme_color_to_string(theme);
        } else {
            shd.remove_attribute("w:themeFill");
        }
    }
    sort_tcPr(tcPr);
}

std::string TableCell::background_color() const {
    if (!m_node) return "";
    pugi::xml_node shd = m_node.child("w:tcPr").child("w:shd");
    return shd ? shd.attribute("w:fill").as_string() : "";
}

void TableCell::set_vertical_alignment(CellVerticalAlign align) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    const char* val = "top";
    switch (align) {
        case CellVerticalAlign::Top:    val = "top"; break;
        case CellVerticalAlign::Center: val = "center"; break;
        case CellVerticalAlign::Bottom: val = "bottom"; break;
    }
    ensure_attr(ensure_child(tcPr, "w:vAlign"), "w:val") = val;
    sort_tcPr(tcPr);
}

CellVerticalAlign TableCell::vertical_alignment() const noexcept {
    if (!m_node) return CellVerticalAlign::Top;
    pugi::xml_node va = m_node.child("w:tcPr").child("w:vAlign");
    if (!va) return CellVerticalAlign::Top;
    std::string_view val = va.attribute("w:val").as_string();
    if (val == "center") return CellVerticalAlign::Center;
    if (val == "bottom") return CellVerticalAlign::Bottom;
    return CellVerticalAlign::Top;
}

void TableCell::set_border(BorderPosition pos, const Border& border) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    pugi::xml_node tcBorders = ensure_child(tcPr, "w:tcBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tcBorders, tag);
        ensure_attr(b, "w:val") = border_style_to_string(border.style);
        ensure_attr(b, "w:sz").set_value(static_cast<long long>(std::round(border.size_pt * 8.0)));
        ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(border.space_pt)));
        auto clean = clean_hex(border.color_hex);
        ensure_attr(b, "w:color").set_value(clean.data(), clean.size());
    };

    switch (pos) {
        case BorderPosition::Top:     apply_tag("w:top"); break;
        case BorderPosition::Bottom:  apply_tag("w:bottom"); break;
        case BorderPosition::Left:    apply_tag("w:left"); break;
        case BorderPosition::Right:   apply_tag("w:right"); break;
        case BorderPosition::Between:
            apply_tag("w:insideH");
            apply_tag("w:insideV");
            break;
    }
    sort_borders_node(tcBorders);
    sort_tcPr(tcPr);
}

void TableCell::clear_borders() {
    if (!m_node) return;
    pugi::xml_node tcPr = m_node.child("w:tcPr");
    if (tcPr) tcPr.remove_child("w:tcBorders");
}

void TableCell::set_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    pugi::xml_node mar = ensure_child(tcPr, "w:tcMar");

    auto set_side = [&](const char* tag, double pt) {
        pugi::xml_node side = ensure_child(mar, tag);
        ensure_attr(side, "w:w").set_value(pt_to_twip(pt));
        ensure_attr(side, "w:type") = "dxa";
    };
    set_side("w:top", top_pt);
    set_side("w:left", left_pt);
    set_side("w:bottom", bottom_pt);
    set_side("w:right", right_pt);

    sort_cell_margins_node(mar);
    sort_tcPr(tcPr);
}

void TableCell::set_margins(const CellMargins& m) {
    set_margins(m.top_pt, m.bottom_pt, m.left_pt, m.right_pt);
}

CellMargins TableCell::margins() const noexcept {
    CellMargins res;
    if (!m_node) return res;
    pugi::xml_node mar = m_node.child("w:tcPr").child("w:tcMar");
    if (!mar) return res;
    if (pugi::xml_node n = mar.child("w:top"))    res.top_pt    = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:bottom")) res.bottom_pt = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:left"))   res.left_pt   = twip_to_pt(n.attribute("w:w").as_llong(108));
    if (pugi::xml_node n = mar.child("w:right"))  res.right_pt  = twip_to_pt(n.attribute("w:w").as_llong(108));
    return res;
}

void TableCell::set_no_wrap(bool enable) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    if (enable) ensure_child(tcPr, "w:noWrap");
    else tcPr.remove_child("w:noWrap");
    sort_tcPr(tcPr);
}

bool TableCell::no_wrap() const noexcept {
    if (!m_node) return false;
    return check_openxml_toggle(m_node.child("w:tcPr").child("w:noWrap"));
}

void TableCell::set_width(double width_pt, TableWidthType type) {
    if (!m_node) return;
    pugi::xml_node tcPr = ensure_tcPr(m_node);
    pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
    switch (type) {
        case TableWidthType::Auto:
            ensure_attr(tcW, "w:w") = "0";
            ensure_attr(tcW, "w:type") = "auto";
            break;
        case TableWidthType::Exact:
            ensure_attr(tcW, "w:w").set_value(pt_to_twip(width_pt));
            ensure_attr(tcW, "w:type") = "dxa";
            break;
        case TableWidthType::Percent:
            ensure_attr(tcW, "w:w").set_value(pct_to_fiftieths(width_pt));
            ensure_attr(tcW, "w:type") = "pct";
            break;
    }
    sort_tcPr(tcPr);
}

double TableCell::width() const noexcept {
    if (!m_node) return 0.0;
    pugi::xml_node tcW = m_node.child("w:tcPr").child("w:tcW");
    if (!tcW) return 0.0;
    std::string_view t = tcW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tcW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tcW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType TableCell::width_type() const noexcept {
    if (!m_node) return TableWidthType::Auto;
    pugi::xml_node tcW = m_node.child("w:tcPr").child("w:tcW");
    if (!tcW) return TableWidthType::Auto;
    std::string_view t = tcW.attribute("w:type").as_string();
    if (t == "dxa") return TableWidthType::Exact;
    if (t == "pct") return TableWidthType::Percent;
    return TableWidthType::Auto;
}

// ============================================================================
// TableRow Implementation (Tables Pro)
// ============================================================================

std::vector<TableCell> TableRow::cells() const {
    std::vector<TableCell> res;
    if (!m_node) return res;
    for (pugi::xml_node tc : m_node.children("w:tc")) res.emplace_back(tc);
    return res;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    if (!m_node) return TableCell();
    pugi::xml_node tc = m_node.append_child("w:tc");
    pugi::xml_node tcPr = ensure_child(tc, "w:tcPr");
    pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
    ensure_attr(tcW, "w:w") = "0";
    ensure_attr(tcW, "w:type") = "auto";
    pugi::xml_node p = tc.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return TableCell(tc);
}

void TableRow::set_header(bool is_header) {
    if (!m_node) return;
    pugi::xml_node trPr = ensure_trPr(m_node);
    if (is_header) ensure_child(trPr, "w:tblHeader");
    else trPr.remove_child("w:tblHeader");
    sort_trPr(trPr);
}

bool TableRow::is_header() const noexcept {
    if (!m_node) return false;
    return check_openxml_toggle(m_node.child("w:trPr").child("w:tblHeader"));
}

void TableRow::set_cant_split(bool cant_split) {
    if (!m_node) return;
    pugi::xml_node trPr = ensure_trPr(m_node);
    if (cant_split) ensure_child(trPr, "w:cantSplit");
    else trPr.remove_child("w:cantSplit");
    sort_trPr(trPr);
}

bool TableRow::cant_split() const noexcept {
    if (!m_node) return false;
    return check_openxml_toggle(m_node.child("w:trPr").child("w:cantSplit"));
}

void TableRow::set_height(double height_pt, RowHeightRule rule) {
    if (!m_node) return;
    pugi::xml_node trPr = ensure_trPr(m_node);
    if (rule == RowHeightRule::Auto || height_pt <= 0.0) {
        trPr.remove_child("w:trHeight");
    } else {
        pugi::xml_node trH = ensure_child(trPr, "w:trHeight");
        ensure_attr(trH, "w:val").set_value(pt_to_twip(height_pt));
        ensure_attr(trH, "w:hRule") = (rule == RowHeightRule::Exact) ? "exact" : "atLeast";
    }
    sort_trPr(trPr);
}

double TableRow::height() const noexcept {
    if (!m_node) return 0.0;
    pugi::xml_node trH = m_node.child("w:trPr").child("w:trHeight");
    return trH ? twip_to_pt(trH.attribute("w:val").as_llong(0)) : 0.0;
}

RowHeightRule TableRow::height_rule() const noexcept {
    if (!m_node) return RowHeightRule::Auto;
    pugi::xml_node trH = m_node.child("w:trPr").child("w:trHeight");
    if (!trH) return RowHeightRule::Auto;
    std::string_view r = trH.attribute("w:hRule").as_string();
    if (r == "exact") return RowHeightRule::Exact;
    if (r == "atLeast") return RowHeightRule::AtLeast;
    return RowHeightRule::Auto;
}

// ============================================================================
// Table Implementation (Tables Pro)
// ============================================================================

std::vector<TableRow> Table::rows() const {
    std::vector<TableRow> res;
    if (!m_node) return res;
    for (pugi::xml_node tr : m_node.children("w:tr")) res.emplace_back(tr);
    return res;
}

TableRow Table::add_row() {
    if (!m_node) return TableRow();
    return TableRow(m_node.append_child("w:tr"));
}

size_t Table::row_count() const noexcept {
    if (!m_node) return 0;
    return static_cast<size_t>(std::distance(m_node.children("w:tr").begin(), m_node.children("w:tr").end()));
}

size_t Table::column_count() const noexcept {
    if (!m_node) return 0;
    if (pugi::xml_node grid = m_node.child("w:tblGrid")) {
        auto children = grid.children("w:gridCol");
        size_t cnt = static_cast<size_t>(std::distance(children.begin(), children.end()));
        if (cnt > 0) return cnt;
    }
    if (pugi::xml_node tr = m_node.child("w:tr")) {
        size_t total_cols = 0;
        for (pugi::xml_node tc : tr.children("w:tc")) {
            total_cols += static_cast<size_t>(TableCell(tc).grid_span());
        }
        return total_cols;
    }
    return 0;
}

TableCell Table::cell(size_t r, size_t c) const {
    if (!m_node) return TableCell();
    size_t cur_r = 0;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        if (cur_r == r) {
            size_t logical_col = 0;
            for (pugi::xml_node tc : tr.children("w:tc")) {
                size_t span = static_cast<size_t>(TableCell(tc).grid_span());
                if (c >= logical_col && c < logical_col + span) {
                    return TableCell(tc);
                }
                logical_col += span;
            }
            break;
        }
        ++cur_r;
    }
    return TableCell();
}

void Table::set_column_widths(const std::vector<double>& widths_pt) {
    if (!m_node || widths_pt.empty()) return;
    pugi::xml_node grid = ensure_tblGrid(m_node);
    while (pugi::xml_node gc = grid.first_child()) grid.remove_child(gc);

    std::vector<long long> twips;
    twips.reserve(widths_pt.size());
    long long total_twips = 0;
    for (double w : widths_pt) {
        long long tw = pt_to_twip(std::max(1.0, w));
        twips.push_back(tw);
        total_twips += tw;
        ensure_attr(grid.append_child("w:gridCol"), "w:w").set_value(tw);
    }

    pugi::xml_node tblPr = ensure_tblPr(m_node);
    pugi::xml_node tblW = ensure_child(tblPr, "w:tblW");
    ensure_attr(tblW, "w:w").set_value(total_twips);
    ensure_attr(tblW, "w:type") = "dxa";
    sort_tblPr(tblPr);

    for (pugi::xml_node tr : m_node.children("w:tr")) {
        size_t col_idx = 0;
        for (pugi::xml_node tc : tr.children("w:tc")) {
            TableCell cell_wrap(tc);
            size_t span = static_cast<size_t>(cell_wrap.grid_span());
            long long cell_twips = 0;
            for (size_t k = 0; k < span && (col_idx + k) < twips.size(); ++k) {
                cell_twips += twips[col_idx + k];
            }
            if (cell_twips > 0) {
                pugi::xml_node tcPr = ensure_tcPr(tc);
                pugi::xml_node tcW = ensure_child(tcPr, "w:tcW");
                ensure_attr(tcW, "w:w").set_value(cell_twips);
                ensure_attr(tcW, "w:type") = "dxa";
                sort_tcPr(tcPr);
            }
            col_idx += span;
        }
    }
}

std::vector<double> Table::column_widths() const {
    std::vector<double> res;
    if (!m_node) return res;
    pugi::xml_node grid = m_node.child("w:tblGrid");
    if (!grid) return res;
    for (pugi::xml_node gc : grid.children("w:gridCol")) {
        res.push_back(twip_to_pt(gc.attribute("w:w").as_llong(0)));
    }
    return res;
}

void Table::set_width(double width_pt, TableWidthType type) {
    if (!m_node) return;
    pugi::xml_node tblPr = ensure_tblPr(m_node);
    pugi::xml_node tblW = ensure_child(tblPr, "w:tblW");
    switch (type) {
        case TableWidthType::Auto:
            ensure_attr(tblW, "w:w") = "0";
            ensure_attr(tblW, "w:type") = "auto";
            break;
        case TableWidthType::Exact:
            ensure_attr(tblW, "w:w").set_value(pt_to_twip(width_pt));
            ensure_attr(tblW, "w:type") = "dxa";
            break;
        case TableWidthType::Percent:
            ensure_attr(tblW, "w:w").set_value(pct_to_fiftieths(width_pt));
            ensure_attr(tblW, "w:type") = "pct";
            break;
    }
    sort_tblPr(tblPr);
}

double Table::width() const noexcept {
    if (!m_node) return 0.0;
    pugi::xml_node tblW = m_node.child("w:tblPr").child("w:tblW");
    if (!tblW) return 0.0;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "pct") return fiftieths_to_pct(tblW.attribute("w:w").as_llong(0));
    if (t == "dxa") return twip_to_pt(tblW.attribute("w:w").as_llong(0));
    return 0.0;
}

TableWidthType Table::width_type() const noexcept {
    if (!m_node) return TableWidthType::Auto;
    pugi::xml_node tblW = m_node.child("w:tblPr").child("w:tblW");
    if (!tblW) return TableWidthType::Auto;
    std::string_view t = tblW.attribute("w:type").as_string();
    if (t == "dxa") return TableWidthType::Exact;
    if (t == "pct") return TableWidthType::Percent;
    return TableWidthType::Auto;
}

void Table::set_alignment(Alignment align) {
    if (!m_node) return;
    pugi::xml_node tblPr = ensure_tblPr(m_node);
    const char* val = "left";
    switch (align) {
        case Alignment::Left:
        case Alignment::Justify: val = "left"; break;
        case Alignment::Center:  val = "center"; break;
        case Alignment::Right:   val = "right"; break;
    }
    ensure_attr(ensure_child(tblPr, "w:jc"), "w:val") = val;
    sort_tblPr(tblPr);
}

Alignment Table::alignment() const noexcept {
    if (!m_node) return Alignment::Left;
    pugi::xml_node jc = m_node.child("w:tblPr").child("w:jc");
    if (!jc) return Alignment::Left;
    std::string_view val = jc.attribute("w:val").as_string();
    if (val == "center") return Alignment::Center;
    if (val == "right") return Alignment::Right;
    return Alignment::Left;
}

void Table::set_indent(double indent_pt) {
    if (!m_node) return;
    pugi::xml_node tblPr = ensure_tblPr(m_node);
    pugi::xml_node ind = ensure_child(tblPr, "w:tblInd");
    ensure_attr(ind, "w:w").set_value(pt_to_twip(indent_pt));
    ensure_attr(ind, "w:type") = "dxa";
    sort_tblPr(tblPr);
}

double Table::indent() const noexcept {
    if (!m_node) return 0.0;
    pugi::xml_node ind = m_node.child("w:tblPr").child("w:tblInd");
    return ind ? twip_to_pt(ind.attribute("w:w").as_llong(0)) : 0.0;
}

void Table::set_default_cell_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    if (!m_node) return;
    pugi::xml_node tblPr = ensure_tblPr(m_node);
    pugi::xml_node mar = ensure_child(tblPr, "w:tblCellMar");

    auto set_side = [&](const char* tag, double pt) {
        pugi::xml_node side = ensure_child(mar, tag);
        ensure_attr(side, "w:w").set_value(pt_to_twip(pt));
        ensure_attr(side, "w:type") = "dxa";
    };
    set_side("w:top", top_pt);
    set_side("w:left", left_pt);
    set_side("w:bottom", bottom_pt);
    set_side("w:right", right_pt);

    sort_cell_margins_node(mar);
    sort_tblPr(tblPr);
}

void Table::set_default_cell_margins(const CellMargins& m) {
    set_default_cell_margins(m.top_pt, m.bottom_pt, m.left_pt, m.right_pt);
}

CellMargins Table::default_cell_margins() const noexcept {
    CellMargins res;
    if (!m_node) return res;
    pugi::xml_node mar = m_node.child("w:tblPr").child("w:tblCellMar");
    if (!mar) return res;
    if (pugi::xml_node n = mar.child("w:top"))    res.top_pt    = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:bottom")) res.bottom_pt = twip_to_pt(n.attribute("w:w").as_llong(0));
    if (pugi::xml_node n = mar.child("w:left"))   res.left_pt   = twip_to_pt(n.attribute("w:w").as_llong(108));
    if (pugi::xml_node n = mar.child("w:right"))  res.right_pt  = twip_to_pt(n.attribute("w:w").as_llong(108));
    return res;
}

void Table::set_borders(const Border& border) {
    set_border(BorderPosition::Top, border);
    set_border(BorderPosition::Bottom, border);
    set_border(BorderPosition::Left, border);
    set_border(BorderPosition::Right, border);
    set_border(BorderPosition::Between, border);
}

void Table::set_border(BorderPosition pos, const Border& border) {
    if (!m_node) return;
    pugi::xml_node tblPr = ensure_tblPr(m_node);
    pugi::xml_node tblBorders = ensure_child(tblPr, "w:tblBorders");

    auto apply_tag = [&](const char* tag) {
        pugi::xml_node b = ensure_child(tblBorders, tag);
        ensure_attr(b, "w:val") = border_style_to_string(border.style);
        ensure_attr(b, "w:sz").set_value(static_cast<long long>(std::round(border.size_pt * 8.0)));
        ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(border.space_pt)));
        auto clean = clean_hex(border.color_hex);
        ensure_attr(b, "w:color").set_value(clean.data(), clean.size());
    };

    switch (pos) {
        case BorderPosition::Top:     apply_tag("w:top"); break;
        case BorderPosition::Bottom:  apply_tag("w:bottom"); break;
        case BorderPosition::Left:    apply_tag("w:left"); break;
        case BorderPosition::Right:   apply_tag("w:right"); break;
        case BorderPosition::Between:
            apply_tag("w:insideH");
            apply_tag("w:insideV");
            break;
    }
    sort_borders_node(tblBorders);
    sort_tblPr(tblPr);
}

void Table::clear_borders() {
    if (!m_node) return;
    pugi::xml_node tblPr = m_node.child("w:tblPr");
    if (tblPr) tblPr.remove_child("w:tblBorders");
}

void Table::merge_cells_horizontal(size_t row, size_t start_col, size_t span) {
    if (!m_node || span <= 1) return;
    size_t cur_r = 0;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        if (cur_r == row) {
            size_t logical_col = 0;
            pugi::xml_node target_tc;
            size_t accumulated_span = 0;
            double accumulated_width_pt = 0.0;
            std::vector<pugi::xml_node> to_remove;

            for (pugi::xml_node tc : tr.children("w:tc")) {
                TableCell cell_wrap(tc);
                size_t cell_span = static_cast<size_t>(cell_wrap.grid_span());

                if (!target_tc && start_col >= logical_col && start_col < logical_col + cell_span) {
                    target_tc = tc;
                    accumulated_span = cell_span;
                    if (cell_wrap.width_type() == TableWidthType::Exact) {
                        accumulated_width_pt += cell_wrap.width();
                    }
                } else if (target_tc && accumulated_span < span) {
                    accumulated_span += cell_span;
                    if (cell_wrap.width_type() == TableWidthType::Exact) {
                        accumulated_width_pt += cell_wrap.width();
                    }
                    to_remove.push_back(tc);
                }
                logical_col += cell_span;
            }

            if (target_tc && accumulated_span > 1) {
                TableCell target_cell(target_tc);
                target_cell.set_grid_span(static_cast<int>(accumulated_span));
                if (accumulated_width_pt > 0.0) {
                    target_cell.set_width(accumulated_width_pt, TableWidthType::Exact);
                }
                for (pugi::xml_node rem : to_remove) {
                    tr.remove_child(rem);
                }
            }
            break;
        }
        ++cur_r;
    }
}

void Table::merge_cells_vertical(size_t col, size_t start_row, size_t count) {
    if (!m_node || count <= 1) return;
    for (size_t r = start_row; r < start_row + count; ++r) {
        TableCell tc = cell(r, col);
        if (!tc) break;
        tc.set_vertical_merge(r == start_row ? VerticalMergeType::Restart : VerticalMergeType::Continue);
    }
}

void Table::merge_range(size_t top_row, size_t left_col, size_t bottom_row, size_t right_col) {
    if (!m_node || bottom_row < top_row || right_col < left_col) return;
    const size_t h_span = right_col - left_col + 1;
    const size_t v_count = bottom_row - top_row + 1;

    for (size_t r = top_row; r <= bottom_row; ++r) {
        if (v_count > 1) {
            TableCell tc = cell(r, left_col);
            if (tc) {
                tc.set_vertical_merge(r == top_row ? VerticalMergeType::Restart : VerticalMergeType::Continue);
            }
        }
        if (h_span > 1) {
            merge_cells_horizontal(r, left_col, h_span);
        }
    }
}

// ============================================================================
// HeaderFooter Implementation
// ============================================================================

std::string HeaderFooter::text() const {
    std::string res;
    for (auto p : paragraphs()) res += p.text() + "\n";
    return res;
}

void HeaderFooter::clear() {
    while (pugi::xml_node c = m_node.first_child()) m_node.remove_child(c);
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_node.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_node.children("w:tbl")) res.emplace_back(tbl);
    return res;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    pugi::xml_node tbl = m_node.append_child("w:tbl");
    init_table_structure(tbl, rows, cols);
    return Table(tbl);
}

Paragraph HeaderFooter::add_page_number(Alignment align, std::string_view prefix, std::string_view infix, std::string_view suffix, const TextStyle& style) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_page_number_fields(prefix, infix, suffix, style);
    return p;
}

// ============================================================================
// Document Implementation
// ============================================================================

void Document::ensure_namespaces() {
    pugi::xml_node root = m_doc.child("w:document");
    if (!root) return;
    auto add_ns = [&](const char* name, const char* val) { if (!root.attribute(name)) root.append_attribute(name) = val; };
    add_ns("xmlns:w", "http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    add_ns("xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    add_ns("xmlns:m", "http://schemas.openxmlformats.org/officeDocument/2006/math");
    add_ns("xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    add_ns("xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    add_ns("xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    add_ns("xmlns:wps", "http://schemas.microsoft.com/office/word/2010/wordprocessingShape");
    add_ns("xmlns:v", "urn:schemas-microsoft-com:vml");
    add_ns("xmlns:o", "urn:schemas-microsoft-com:office:office");
    add_ns("xmlns:c", "http://schemas.openxmlformats.org/drawingml/2006/chart");
}

void Document::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    m_last_error_info.code = code;
    m_last_error_info.message = msg;
    m_last_error_info.target_path = target;
    m_last_error_info.system_code = sys_code;
}

bool Document::open(const std::filesystem::path& file_path) {
    m_source_path = file_path;
    m_header_footers.clear();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_different_odd_even = false;

    if (!std::filesystem::exists(file_path)) {
        set_error(ErrorCode::FileNotFound, "Файл не найден по указанному пути", file_path.string(), ENOENT);
        return false;
    }

    ZipReaderGuard reader;
    if (!reader.open_file(file_path)) {
        set_error(ErrorCode::InvalidZipArchive, "Не удалось открыть DOCX архив (файл поврежден или заблокирован)", file_path.string(), errno);
        return false;
    }

    int index = mz_zip_reader_locate_file(reader.ptr(), "word/document.xml", nullptr, 0);
    if (index == -1) {
        set_error(ErrorCode::MissingDocumentXml, "В архиве отсутствует обязательный файл word/document.xml", file_path.string());
        return false;
    }

    size_t size = 0;
    MzHeapBuffer buffer(mz_zip_reader_extract_to_heap(reader.ptr(), index, &size, 0));
    if (!buffer) {
        set_error(ErrorCode::ZipExtractionFailed, "Не удалось распаковать word/document.xml", file_path.string());
        return false;
    }

    pugi::xml_parse_result res = m_doc.load_buffer(buffer.get(), size);
    if (!res) {
        set_error(ErrorCode::XmlParseError, res.description(), file_path.string());
        return false;
    }

    m_body = m_doc.child("w:document").child("w:body");
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "Тег w:document/w:body отсутствует", file_path.string());
        return false;
    }
    ensure_namespaces();

    // Читаем [Content_Types].xml и сохраняем его DOM-дерево для предотвращения потери расширений/типов при save()
    int ct_idx = mz_zip_reader_locate_file(reader.ptr(), "[Content_Types].xml", nullptr, 0);
    if (ct_idx >= 0) {
        size_t ct_sz = 0;
        MzHeapBuffer ct_buf(mz_zip_reader_extract_to_heap(reader.ptr(), ct_idx, &ct_sz, 0));
        if (ct_buf && m_content_types_doc.load_buffer(ct_buf.get(), ct_sz)) {
            m_has_content_types_doc = true;
        }
    }

    // Читаем word/settings.xml и сохраняем его DOM-дерево
    int set_idx = mz_zip_reader_locate_file(reader.ptr(), "word/settings.xml", nullptr, 0);
    if (set_idx >= 0) {
        size_t set_sz = 0;
        MzHeapBuffer set_buf(mz_zip_reader_extract_to_heap(reader.ptr(), set_idx, &set_sz, 0));
        if (set_buf && m_settings_doc.load_buffer(set_buf.get(), set_sz)) {
            m_has_settings_doc = true;
            pugi::xml_node settings_root = m_settings_doc.child("w:settings");
            if (settings_root && check_openxml_toggle(settings_root.child("w:evenAndOddHeaders"))) {
                m_different_odd_even = true;
            }
        }
    }

    // Читаем и сохраняем DOM-дерево word/_rels/document.xml.rels
    int rels_idx = mz_zip_reader_locate_file(reader.ptr(), "word/_rels/document.xml.rels", nullptr, 0);
    if (rels_idx >= 0) {
        size_t rels_sz = 0;
        MzHeapBuffer rels_buf(mz_zip_reader_extract_to_heap(reader.ptr(), rels_idx, &rels_sz, 0));
        if (rels_buf && m_rels_doc.load_buffer(rels_buf.get(), rels_sz)) {
            m_has_rels_doc = true;
            for (pugi::xml_node rel : m_rels_doc.child("Relationships").children("Relationship")) {
                std::string id = rel.attribute("Id").as_string();
                std::string type = rel.attribute("Type").as_string();
                std::string target = rel.attribute("Target").as_string();
                std::string mode = rel.attribute("TargetMode").as_string();

                m_known_rels[id] = target;
                ++m_next_docpr_id;

                if (mode == "External" && type.ends_with("/hyperlink")) {
                    m_hyperlinks.push_back({id, target});
                } else if (type.ends_with("/image")) {
                    // Ленивая регистрация медиа без загрузки бинарного содержимого в RAM
                    EmbeddedMedia m;
                    m.rel_id = id;
                    m.target_in_word = target;
                    m.archive_path = target.starts_with("word/") ? target : ("word/" + target);
                    m.filename = std::filesystem::path(target).filename().string();
                    m.extension = std::filesystem::path(target).extension().string();
                    if (!m.extension.empty() && m.extension.front() == '.') m.extension.erase(0, 1);
                    m.is_lazy_in_source = true;
                    m_media.push_back(std::move(m));
                } else if (type.ends_with("/header") || type.ends_with("/footer")) {
                    HeaderFooterEntry hf;
                    hf.is_header = type.ends_with("/header");
                    hf.rel_id = id;
                    hf.filename = target;
                    hf.archive_path = target.starts_with("word/") ? target : ("word/" + target);

                    pugi::xml_node sect = m_body.child("w:sectPr");
                    if (sect) {
                        const char* ref_tag = hf.is_header ? "w:headerReference" : "w:footerReference";
                        for (pugi::xml_node ref : sect.children(ref_tag)) {
                            if (ref.attribute("r:id").as_string() == id) {
                                std::string_view t = ref.attribute("w:type").as_string();
                                if (t == "first") hf.type = HeaderFooterType::FirstPage;
                                else if (t == "even") hf.type = HeaderFooterType::EvenPages;
                                else hf.type = HeaderFooterType::Default;
                                break;
                            }
                        }
                    }

                    int hf_idx = mz_zip_reader_locate_file(reader.ptr(), hf.archive_path.c_str(), nullptr, 0);
                    if (hf_idx >= 0) {
                        size_t hf_sz = 0;
                        MzHeapBuffer hf_buf(mz_zip_reader_extract_to_heap(reader.ptr(), hf_idx, &hf_sz, 0));
                        if (hf_buf) {
                            hf.xml_doc = std::make_shared<pugi::xml_document>();
                            if (hf.xml_doc->load_buffer(hf_buf.get(), hf_sz)) {
                                m_header_footers.push_back(std::move(hf));
                            }
                        }
                    }
                } else if (type.ends_with("/chart")) {
                    EmbeddedChart ch;
                    ch.rel_id = id;
                    ch.target_in_word = target;
                    ch.archive_path = target.starts_with("word/") ? target : ("word/" + target);
                    int ch_idx = mz_zip_reader_locate_file(reader.ptr(), ch.archive_path.c_str(), nullptr, 0);
                    if (ch_idx >= 0) {
                        size_t ch_sz = 0;
                        MzHeapBuffer ch_buf(mz_zip_reader_extract_to_heap(reader.ptr(), ch_idx, &ch_sz, 0));
                        if (ch_buf) {
                            ch.xml_content.assign(static_cast<const char*>(ch_buf.get()), ch_sz);
                            m_charts.push_back(std::move(ch));
                        }
                    }
                }
            }
        }
    }

    set_error(ErrorCode::Success, "");
    return true;
}

void Document::create_empty() {
    m_source_path.clear();
    m_doc.reset();
    m_header_footers.clear();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_known_rels.clear();
    m_rels_doc.reset();
    m_has_rels_doc = false;
    m_content_types_doc.reset();
    m_has_content_types_doc = false;
    m_settings_doc.reset();
    m_has_settings_doc = false;
    m_different_odd_even = false;

    pugi::xml_node decl = m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc = m_doc.append_child("w:document");
    m_body = doc.append_child("w:body");

    pugi::xml_node sect = m_body.append_child("w:sectPr");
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
    ensure_namespaces();
    set_error(ErrorCode::Success, "");
}

void Document::clear() {
    if (!m_body) return;
    pugi::xml_node sect = m_body.child("w:sectPr");
    for (pugi::xml_node c = m_body.first_child(); c; ) {
        pugi::xml_node next = c.next_sibling();
        if (c != sect) m_body.remove_child(c);
        c = next;
    }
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
    if (!m_body) return;
    pugi::xml_node body_sect = ensure_child(m_body, "w:sectPr");

    Paragraph p = add_paragraph();
    pugi::xml_node pPr = ensure_pPr(p.raw_node());
    pugi::xml_node prev_sect = pPr.append_copy(body_sect);
    sort_sect_pr(prev_sect);
    sort_pPr(pPr);

    ensure_attr(ensure_child(body_sect, "w:type"), "w:val") = section_break_to_string(type);
    sort_sect_pr(body_sect);
}

void Document::add_section_break(PageOrientation new_orientation, SectionBreakType type) {
    add_section_break(type);
    set_page_orientation(new_orientation);
}

void Document::add_section_break(PageSizePreset new_preset, PageOrientation new_orientation, SectionBreakType type) {
    add_section_break(type);
    set_page_size(new_preset, new_orientation);
}

void Document::add_cover_page(const CoverPageData& data) {
    set_different_first_page(true);
    Header h = header(HeaderFooterType::FirstPage);
    h.clear();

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
            if (!data.author.empty()) p_info.add_run("Автор: " + data.author + "\n", {.bold = true});
            if (!data.organization.empty()) p_info.add_run("Организация: " + data.organization + "\n");
            if (!data.date.empty()) p_info.add_run("Дата: " + data.date);
            break;
        }
        case CoverPageStyle::Corporate: {
            auto p_org = add_paragraph(data.organization, {.bold = true, .font_size_pt = 12.0, .color_hex = "1F4E79"});
            p_org.set_alignment(Alignment::Right);
            p_org.set_spacing(20.0, 120.0);
            auto p_title = add_paragraph(data.title, {.bold = true, .font_size_pt = 28.0, .color_hex = "000000"});
            p_title.set_alignment(Alignment::Center);
            p_title.set_spacing(0.0, 12.0);
            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 40.0);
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
        default: {
            auto p1 = add_paragraph(data.title, {.bold = true, .font_size_pt = 26.0, .color_hex = "2E75B5"});
            p1.set_spacing(140.0, 16.0);
            p1.set_alignment(Alignment::Center);
            if (!data.subtitle.empty()) {
                auto p2 = add_paragraph(data.subtitle, {.font_size_pt = 14.0, .color_hex = "595959"});
                p2.set_spacing(0.0, 40.0);
                p2.set_alignment(Alignment::Center);
            }
            if (!data.author.empty() || !data.date.empty()) {
                auto p3 = add_paragraph();
                p3.set_spacing(100.0, 0.0);
                p3.set_alignment(Alignment::Center);
                if (!data.author.empty()) p3.add_run(data.author + "\n", {.bold = true});
                if (!data.date.empty()) p3.add_run(data.date);
            }
            break;
        }
    }
    add_page_break();
}

void Document::set_page_color(std::string_view hex_color) {
    pugi::xml_node root = m_doc.child("w:document");
    if (!root) return;
    pugi::xml_node bg = root.child("w:background");
    if (!bg) bg = root.insert_child_before("w:background", root.child("w:body"));
    auto clean = clean_hex(hex_color);
    ensure_attr(bg, "w:color").set_value(clean.data(), clean.size());
}

std::string Document::page_color() const {
    pugi::xml_node bg = m_doc.child("w:document").child("w:background");
    return bg ? bg.attribute("w:color").as_string() : "";
}

void Document::clear_page_color() {
    pugi::xml_node root = m_doc.child("w:document");
    if (root) root.remove_child("w:background");
}

void Document::set_page_borders(const Border& border, PageBorderOffset offset) {
    set_page_border(BorderPosition::Top, border, offset);
    set_page_border(BorderPosition::Bottom, border, offset);
    set_page_border(BorderPosition::Left, border, offset);
    set_page_border(BorderPosition::Right, border, offset);
}

void Document::set_page_border(BorderPosition pos, const Border& border, PageBorderOffset offset) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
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
    ensure_attr(b, "w:val") = border_style_to_string(border.style);
    ensure_attr(b, "w:sz").set_value(static_cast<long long>(std::round(border.size_pt * 8.0)));
    ensure_attr(b, "w:space").set_value(static_cast<long long>(std::round(border.space_pt)));
    auto clean = clean_hex(border.color_hex);
    ensure_attr(b, "w:color").set_value(clean.data(), clean.size());
    sort_pg_borders(pbdr);
    sort_sect_pr(sect);
}

void Document::clear_page_borders() {
    if (!m_body) return;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) { sect.remove_child("w:pgBorders"); sort_sect_pr(sect); }
}

void Document::set_page_orientation(PageOrientation orientation) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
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

PageOrientation Document::page_orientation() const {
    if (!m_body) return PageOrientation::Portrait;
    pugi::xml_node sz = m_body.child("w:sectPr").child("w:pgSz");
    if (!sz) return PageOrientation::Portrait;
    return (sz.attribute("w:orient").as_string("portrait") == std::string_view("landscape")) ? PageOrientation::Landscape : PageOrientation::Portrait;
}

void Document::set_page_size(PageSizePreset preset, PageOrientation orientation) {
    double w = 595.3, h = 841.9;
    switch (preset) {
        case PageSizePreset::A4:        w = 595.3;  h = 841.9;  break;
        case PageSizePreset::A3:        w = 841.9;  h = 1190.55; break;
        case PageSizePreset::A5:        w = 419.5;  h = 595.3;  break;
        case PageSizePreset::Letter:    w = 612.0;  h = 792.0;  break;
        case PageSizePreset::Legal:     w = 612.0;  h = 1008.0; break;
        case PageSizePreset::Executive: w = 522.0;  h = 756.0;  break;
        case PageSizePreset::Custom:    return;
    }
    set_page_size(w, h, orientation);
}

void Document::set_page_size(double width_pt, double height_pt, PageOrientation orientation) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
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

PageSize Document::page_size() const {
    PageSize res;
    if (!m_body) return res;
    pugi::xml_node sz = m_body.child("w:sectPr").child("w:pgSz");
    if (!sz) return res;
    res.width_pt = twip_to_pt(sz.attribute("w:w").as_llong(11906));
    res.height_pt = twip_to_pt(sz.attribute("w:h").as_llong(16838));
    res.orientation = (sz.attribute("w:orient").as_string("portrait") == std::string_view("landscape")) ? PageOrientation::Landscape : PageOrientation::Portrait;
    return res;
}

void Document::set_page_margins(PageMarginPreset preset) {
    PageMargins m;
    switch (preset) {
        case PageMarginPreset::Normal:
            m = { .top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 72.0, .right_pt = 72.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0 }; break;
        case PageMarginPreset::Narrow:
            m = { .top_pt = 36.0, .bottom_pt = 36.0, .left_pt = 36.0, .right_pt = 36.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0 }; break;
        case PageMarginPreset::Moderate:
            m = { .top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 54.0, .right_pt = 54.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0 }; break;
        case PageMarginPreset::Wide:
            m = { .top_pt = 72.0, .bottom_pt = 72.0, .left_pt = 144.0, .right_pt = 144.0, .header_pt = 36.0, .footer_pt = 36.0, .gutter_pt = 0.0 }; break;
        case PageMarginPreset::Custom: return;
    }
    set_page_margins(m);
}

void Document::set_page_margins(const PageMargins& margins) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node mar = ensure_child(sect, "w:pgMar");
    ensure_attr(mar, "w:top").set_value(pt_to_twip(margins.top_pt));
    ensure_attr(mar, "w:bottom").set_value(pt_to_twip(margins.bottom_pt));
    ensure_attr(mar, "w:left").set_value(pt_to_twip(margins.left_pt));
    ensure_attr(mar, "w:right").set_value(pt_to_twip(margins.right_pt));
    ensure_attr(mar, "w:header").set_value(pt_to_twip(margins.header_pt));
    ensure_attr(mar, "w:footer").set_value(pt_to_twip(margins.footer_pt));
    ensure_attr(mar, "w:gutter").set_value(pt_to_twip(margins.gutter_pt));
    sort_sect_pr(sect);
}

void Document::set_page_margins(double top_pt, double bottom_pt, double left_pt, double right_pt) {
    PageMargins m = page_margins();
    m.top_pt = top_pt; m.bottom_pt = bottom_pt; m.left_pt = left_pt; m.right_pt = right_pt;
    set_page_margins(m);
}

PageMargins Document::page_margins() const {
    PageMargins res;
    if (!m_body) return res;
    pugi::xml_node mar = m_body.child("w:sectPr").child("w:pgMar");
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

void Document::set_columns(int count, double spacing_pt, bool separator_line) {
    ColumnsConfig cfg; cfg.count = std::max(1, count); cfg.spacing_pt = spacing_pt; cfg.separator_line = separator_line;
    set_columns(cfg);
}

void Document::set_columns(const ColumnsConfig& config) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node cols = ensure_child(sect, "w:cols");
    ensure_attr(cols, "w:num").set_value(std::max(1, config.count));
    ensure_attr(cols, "w:space").set_value(pt_to_twip(config.spacing_pt));
    if (config.separator_line) ensure_attr(cols, "w:sep") = "1"; else cols.remove_attribute("w:sep");
    if (config.equal_width) ensure_attr(cols, "w:equalWidth") = "1";
    sort_sect_pr(sect);
}

ColumnsConfig Document::columns() const {
    ColumnsConfig res;
    if (!m_body) return res;
    pugi::xml_node cols = m_body.child("w:sectPr").child("w:cols");
    if (!cols) return res;
    res.count = cols.attribute("w:num").as_int(1);
    res.spacing_pt = twip_to_pt(cols.attribute("w:space").as_llong(720));
    res.separator_line = (cols.attribute("w:sep").as_int(0) == 1);
    res.equal_width = (cols.attribute("w:equalWidth").as_int(1) == 1);
    return res;
}

void Document::clear_watermark() {
    for (auto& entry : m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            for (const pugi::xpath_node& xp : entry.xml_doc->select_nodes(".//w:pict")) {
                pugi::xml_node pict = xp.node();
                pugi::xml_node r = pict.parent();
                pugi::xml_node p = r ? r.parent() : pugi::xml_node();
                pict.parent().remove_child(pict);
                if (r && !r.first_child() && p) {
                    p.remove_child(r);
                    if (!p.first_child() || (p.first_child() == p.child("w:pPr") && !p.first_child().next_sibling())) {
                        p.parent().remove_child(p);
                    }
                }
            }
        }
    }
}

bool Document::has_watermark() const {
    for (const auto& entry : m_header_footers) {
        if (entry.is_header && entry.xml_doc) {
            for (const pugi::xpath_node& xp : entry.xml_doc->select_nodes(".//v:shape")) {
                std::string_view id = xp.node().attribute("id").as_string();
                if (id.starts_with("PowerPlusWatermark")) return true;
            }
        }
    }
    return false;
}

void Document::set_watermark(std::string_view text, std::string_view color_hex, WatermarkLayout layout) {
    WatermarkOptions opt; opt.text = text; opt.color_hex = color_hex; opt.layout = layout;
    set_watermark(opt);
}

void Document::set_watermark(const WatermarkOptions& opt) {
    clear_watermark();

    auto inject_into_header = [&](Header h) {
        Paragraph p = h.add_paragraph();
        p.set_spacing(0.0, 0.0);

        pugi::xml_node r = p.add_run().raw_node();
        ensure_child(r, "w:rPr").append_child("w:noProof");
        pugi::xml_node pict = r.append_child("w:pict");

        if (!h.raw_node().select_node(".//v:shapetype[@id='_x0000_t136']")) {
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
        std::string shape_id = "PowerPlusWatermarkObject" + std::to_string(next_docpr_id());
        ensure_attr(shape, "id") = shape_id.c_str();
        ensure_attr(shape, "o:spid") = "_x0000_s2049";
        ensure_attr(shape, "type") = "#_x0000_t136";
        ensure_attr(shape, "o:allowincell") = "f";
        ensure_attr(shape, "stroked") = "f";

        std::ostringstream style_ss;
        style_ss << "position:absolute;margin-left:0;margin-top:0;"
                 << "width:" << opt.width_pt << "pt;height:" << opt.height_pt << "pt;"
                 << "z-index:-251657216;"
                 << "mso-position-horizontal:center;mso-position-horizontal-relative:margin;"
                 << "mso-position-vertical:center;mso-position-vertical-relative:margin;";
        if (opt.layout == WatermarkLayout::Diagonal) {
            style_ss << "rotation:315;";
        }
        ensure_attr(shape, "style") = style_ss.str().c_str();

        std::string color = std::string(clean_hex(opt.color_hex));
        if (!color.empty()) color = "#" + color;
        else color = "#C0C0C0";
        ensure_attr(shape, "fillcolor") = color.c_str();

        pugi::xml_node fill = shape.append_child("v:fill");
        int pct = std::clamp(static_cast<int>(std::round(opt.opacity * 100.0)), 5, 100);
        std::string opacity_str = std::to_string(pct) + "%";
        ensure_attr(fill, "opacity") = opacity_str.c_str();

        pugi::xml_node textpath = shape.append_child("v:textpath");
        double fsize = (opt.font_size_pt > 0.0) ? opt.font_size_pt : 1.0;
        std::ostringstream tp_style;
        tp_style << "font-family:\"" << opt.font_family << "\";font-size:" << fsize << "pt";
        ensure_attr(textpath, "style") = tp_style.str().c_str();
        ensure_attr(textpath, "string") = opt.text.c_str();

        pugi::xml_node wrap = shape.append_child("w10:wrap");
        ensure_attr(wrap, "anchorx") = "margin";
        ensure_attr(wrap, "anchory") = "margin";
    };

    inject_into_header(header(HeaderFooterType::Default));
    if (different_first_page() || has_header(HeaderFooterType::FirstPage)) {
        inject_into_header(header(HeaderFooterType::FirstPage));
    }
    if (different_odd_even_pages() || has_header(HeaderFooterType::EvenPages)) {
        inject_into_header(header(HeaderFooterType::EvenPages));
    }
}

Header Document::header(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (entry.is_header && entry.type == type) return Header(entry.xml_doc->child("w:hdr"), this);
    }
    const std::size_t uid = next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = true;
    entry.type = type;
    entry.rel_id = "rIdHdr" + std::to_string(uid);
    entry.filename = "header" + std::to_string(uid) + ".xml";
    entry.archive_path = "word/" + entry.filename;
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node hdr = entry.xml_doc->append_child("w:hdr");
    hdr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    hdr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    hdr.append_attribute("xmlns:v") = "urn:schemas-microsoft-com:vml";
    hdr.append_attribute("xmlns:o") = "urn:schemas-microsoft-com:office:office";
    hdr.append_attribute("xmlns:w10") = "urn:schemas-microsoft-com:office:word";

    m_header_footers.push_back(entry);

    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node ref = sect.append_child("w:headerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);
    return Header(hdr, this);
}

Footer Document::footer(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (!entry.is_header && entry.type == type) return Footer(entry.xml_doc->child("w:ftr"), this);
    }
    const std::size_t uid = next_docpr_id();
    HeaderFooterEntry entry;
    entry.is_header = false;
    entry.type = type;
    entry.rel_id = "rIdFtr" + std::to_string(uid);
    entry.filename = "footer" + std::to_string(uid) + ".xml";
    entry.archive_path = "word/" + entry.filename;
    entry.xml_doc = std::make_shared<pugi::xml_document>();

    pugi::xml_node decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node ftr = entry.xml_doc->append_child("w:ftr");
    ftr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    ftr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

    m_header_footers.push_back(entry);

    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" : ((type == HeaderFooterType::EvenPages) ? "even" : "default");
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    pugi::xml_node ref = sect.append_child("w:footerReference");
    ensure_attr(ref, "r:id") = entry.rel_id.c_str();
    ensure_attr(ref, "w:type") = type_str;
    sort_sect_pr(sect);
    return Footer(ftr, this);
}

bool Document::has_header(HeaderFooterType type) const noexcept {
    return std::any_of(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) { return e.is_header && e.type == type; });
}

bool Document::has_footer(HeaderFooterType type) const noexcept {
    return std::any_of(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) { return !e.is_header && e.type == type; });
}

bool Document::remove_header(HeaderFooterType type) {
    auto it = std::find_if(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) { return e.is_header && e.type == type; });
    if (it == m_header_footers.end()) return false;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) {
        for (pugi::xml_node ref = sect.child("w:headerReference"); ref; ref = ref.next_sibling("w:headerReference")) {
            if (ref.attribute("r:id").as_string() == it->rel_id) { sect.remove_child(ref); break; }
        }
    }
    if (m_has_rels_doc) {
        pugi::xml_node rels = m_rels_doc.child("Relationships");
        for (pugi::xml_node r = rels.child("Relationship"); r; r = r.next_sibling("Relationship")) {
            if (r.attribute("Id").as_string() == it->rel_id) { rels.remove_child(r); break; }
        }
    }
    m_header_footers.erase(it);
    return true;
}

bool Document::remove_footer(HeaderFooterType type) {
    auto it = std::find_if(m_header_footers.begin(), m_header_footers.end(), [type](const auto& e) { return !e.is_header && e.type == type; });
    if (it == m_header_footers.end()) return false;
    pugi::xml_node sect = m_body.child("w:sectPr");
    if (sect) {
        for (pugi::xml_node ref = sect.child("w:footerReference"); ref; ref = ref.next_sibling("w:footerReference")) {
            if (ref.attribute("r:id").as_string() == it->rel_id) { sect.remove_child(ref); break; }
        }
    }
    if (m_has_rels_doc) {
        pugi::xml_node rels = m_rels_doc.child("Relationships");
        for (pugi::xml_node r = rels.child("Relationship"); r; r = r.next_sibling("Relationship")) {
            if (r.attribute("Id").as_string() == it->rel_id) { rels.remove_child(r); break; }
        }
    }
    m_header_footers.erase(it);
    return true;
}

void Document::set_different_first_page(bool different) {
    if (!m_body) return;
    pugi::xml_node sect = ensure_child(m_body, "w:sectPr");
    if (different) ensure_child(sect, "w:titlePg"); else sect.remove_child("w:titlePg");
    sort_sect_pr(sect);
}

bool Document::different_first_page() const noexcept {
    return m_body && static_cast<bool>(m_body.child("w:sectPr").child("w:titlePg"));
}

void Document::set_different_odd_even_pages(bool different) {
    m_different_odd_even = different;
    if (m_body) {
        pugi::xml_node sect = m_body.child("w:sectPr");
        if (sect) sect.remove_child("w:evenAndOddHeaders");
    }
}

bool Document::different_odd_even_pages() const noexcept {
    return m_different_odd_even;
}

std::string Document::get_text() const {
    std::string text;
    if (!m_body) return text;
    for (pugi::xml_node child : m_body.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            text += Paragraph(child).text();
            text += '\n';
        } else if (name == "w:tbl") {
            for (const auto& row : Table(child).rows()) {
                for (const auto& cell : row.cells()) {
                    text += cell.text();
                }
            }
        }
    }
    return text;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> res;
    for (pugi::xml_node p : m_body.children("w:p")) res.emplace_back(p);
    return res;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node sect = m_body.child("w:sectPr");
    pugi::xml_node p = sect ? m_body.insert_child_before("w:p", sect) : m_body.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_body.insert_child_after("w:p", target.raw_node());
    Paragraph para(p);
    if (!text.empty()) para.add_run(text, style);
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) { return m_body.remove_child(target.raw_node()); }

TextRun Document::add_hyperlink(Paragraph target_paragraph, std::string_view text, std::string_view url, const TextStyle& style) {
    const std::size_t uid = next_docpr_id();
    EmbeddedHyperlink hl;
    hl.rel_id = "rIdHl" + std::to_string(uid);
    hl.url = std::string(url);
    m_known_rels[hl.rel_id] = hl.url;
    m_hyperlinks.push_back(hl);

    pugi::xml_node hl_node = target_paragraph.raw_node().append_child("w:hyperlink");
    ensure_attr(hl_node, "r:id") = hl.rel_id.c_str();
    ensure_attr(hl_node, "w:history") = "1";

    TextRun run(hl_node.append_child("w:r"));
    run.set_text(text);

    TextStyle link_style = style;
    if (link_style.color_hex.empty()) link_style.color_hex = "0563C1";
    link_style.underline = true;
    run.set_style(link_style);
    return run;
}

Paragraph Document::add_hyperlink(std::string_view text, std::string_view url, const TextStyle& style, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_hyperlink(p, text, url, style);
    return p;
}

std::vector<HyperlinkInfo> Document::hyperlinks() const {
    std::vector<HyperlinkInfo> all;
    for (const auto& p : paragraphs()) {
        auto hls = p.hyperlinks();
        for (auto& info : hls) {
            for (const auto& emb : m_hyperlinks) {
                if (emb.rel_id == info.relationship_id) {
                    info.url = emb.url;
                    break;
                }
            }
            if (info.url.empty()) {
                if (auto it = m_known_rels.find(info.relationship_id); it != m_known_rels.end()) {
                    info.url = it->second;
                }
            }
            all.push_back(std::move(info));
        }
    }
    return all;
}

std::vector<Table> Document::tables() const {
    std::vector<Table> res;
    for (pugi::xml_node tbl : m_body.children("w:tbl")) res.emplace_back(tbl);
    return res;
}

Table Document::add_table(size_t rows, size_t cols) {
    pugi::xml_node sect = m_body.child("w:sectPr");
    pugi::xml_node t = sect ? m_body.insert_child_before("w:tbl", sect) : m_body.append_child("w:tbl");
    init_table_structure(t, rows, cols);
    return Table(t);
}

bool Document::remove_table(const Table& target) { return m_body.remove_child(target.raw_node()); }

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px) {
    std::ifstream f(image_path, std::ios::binary | std::ios::ate);
    if (!f) { set_error(ErrorCode::MediaReadFailed, "Не удалось открыть изображение", image_path.string(), errno); return false; }
    std::streamsize sz = f.tellg();
    if (sz <= 0) { set_error(ErrorCode::MediaReadFailed, "Файл изображения пуст", image_path.string()); return false; }
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(data.data()), sz)) {
        set_error(ErrorCode::MediaReadFailed, "Ошибка чтения файла изображения", image_path.string(), errno);
        return false;
    }
    return add_image_from_memory(target_paragraph, data.data(), data.size(), image_path.extension().string(), width_px, height_px);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_image(p, image_path, width_px, height_px);
    return p;
}

bool Document::add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes, std::string_view extension, double width_px, double height_px) {
    if (!data || size_bytes == 0) return false;
    const std::size_t uid = next_docpr_id();
    EmbeddedMedia m;
    m.rel_id = "rIdImg" + std::to_string(uid);
    std::string ext(extension);
    if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    m.extension = ext;
    m.filename = "image" + std::to_string(uid) + "." + ext;
    m.target_in_word = "media/" + m.filename;
    m.archive_path = "word/" + m.target_in_word;
    m.is_lazy_in_source = false;

    if (ext == "png") m.content_type = "image/png";
    else if (ext == "bmp") m.content_type = "image/bmp";
    else if (ext == "gif") m.content_type = "image/gif";
    else m.content_type = "image/jpeg";

    const auto* pbytes = static_cast<const std::uint8_t*>(data);
    m.data.assign(pbytes, pbytes + size_bytes);
    m_known_rels[m.rel_id] = m.target_in_word;
    m_media.push_back(m);

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(height_px));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(uid));
    ensure_attr(docPr, "name") = m.filename.c_str();

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node pic = graphicData.append_child("pic:pic");
    ensure_attr(pic, "xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node nvPicPr = pic.append_child("pic:nvPicPr");
    pugi::xml_node cNvPr = nvPicPr.append_child("pic:cNvPr");
    ensure_attr(cNvPr, "id") = "0";
    ensure_attr(cNvPr, "name") = m.filename.c_str();
    nvPicPr.append_child("pic:cNvPicPr");

    pugi::xml_node blipFill = pic.append_child("pic:blipFill");
    pugi::xml_node blip = blipFill.append_child("a:blip");
    ensure_attr(blip, "r:embed") = m.rel_id.c_str();
    blipFill.append_child("a:stretch").append_child("a:fillRect");

    pugi::xml_node spPr = pic.append_child("pic:spPr");
    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    ensure_attr(xfrm.append_child("a:off"), "x") = "0";
    ensure_attr(xfrm.child("a:off"), "y") = "0";
    pugi::xml_node ext_node = xfrm.append_child("a:ext");
    ensure_attr(ext_node, "cx").set_value(px_to_emu(width_px));
    ensure_attr(ext_node, "cy").set_value(px_to_emu(height_px));
    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    prstGeom.append_attribute("prst") = "rect";
    prstGeom.append_child("a:avLst");

    return true;
}

std::vector<std::uint8_t> Document::extract_image_data(std::string_view rel_id_or_archive_path) const {
    for (const auto& m : m_media) {
        if (m.rel_id == rel_id_or_archive_path || m.archive_path == rel_id_or_archive_path || m.target_in_word == rel_id_or_archive_path) {
            if (!m.is_lazy_in_source && !m.data.empty()) {
                return m.data;
            }
            break;
        }
    }
    if (!m_source_path.empty()) {
        std::string path(rel_id_or_archive_path);
        if (auto it = m_known_rels.find(path); it != m_known_rels.end()) {
            path = it->second;
        }
        if (!path.starts_with("word/")) path = "word/" + path;
        ZipReaderGuard reader;
        if (reader.open_file(m_source_path)) {
            int idx = mz_zip_reader_locate_file(reader.ptr(), path.c_str(), nullptr, 0);
            if (idx >= 0) {
                size_t sz = 0;
                MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.ptr(), idx, &sz, 0));
                if (buf) {
                    const auto* p = static_cast<const std::uint8_t*>(buf.get());
                    return std::vector<std::uint8_t>(p, p + sz);
                }
            }
        }
    }
    return {};
}

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    const std::size_t uid = next_docpr_id();
    EmbeddedChart c;
    c.rel_id = "rIdChart" + std::to_string(uid);
    std::string fname = "chart" + std::to_string(uid) + ".xml";
    c.target_in_word = "charts/" + fname;
    c.archive_path = "word/" + c.target_in_word;

    std::ostringstream ss;
    ss << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
       << "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
       << "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
       << "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">\n"
       << "  <c:chart>\n";

    if (!chart.title.empty()) {
        ss << "    <c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>"
           << escape_xml(chart.title) << "</a:t></a:r></a:p></c:rich></c:tx></c:title>\n";
    }

    ss << "    <c:plotArea>\n"
       << "      <c:layout/>\n";

    if (chart.type == ChartType::Bar) {
        ss << "      <c:barChart>\n"
           << "        <c:barDir val=\"col\"/><c:grouping val=\"clustered\"/>\n";
    } else if (chart.type == ChartType::Line) {
        ss << "      <c:lineChart>\n"
           << "        <c:grouping val=\"standard\"/>\n";
    } else {
        ss << "      <c:pieChart>\n"
           << "        <c:firstSliceAng val=\"0\"/>\n";
    }

    for (size_t s_idx = 0; s_idx < chart.series.size(); ++s_idx) {
        const auto& s = chart.series[s_idx];
        ss << "        <c:ser>\n"
           << "          <c:idx val=\"" << s_idx << "\"/><c:order val=\"" << s_idx << "\"/>\n"
           << "          <c:tx><c:v>" << escape_xml(s.name) << "</c:v></c:tx>\n"
           << "          <c:cat><c:strLit><c:ptCount val=\"" << chart.categories.size() << "\"/>\n";
        for (size_t i = 0; i < chart.categories.size(); ++i) {
            ss << "            <c:pt idx=\"" << i << "\"><c:v>" << escape_xml(chart.categories[i]) << "</c:v></c:pt>\n";
        }
        ss << "          </c:strLit></c:cat>\n"
           << "          <c:val><c:numLit><c:ptCount val=\"" << s.values.size() << "\"/>\n";
        for (size_t i = 0; i < s.values.size(); ++i) {
            ss << "            <c:pt idx=\"" << i << "\"><c:v>" << s.values[i] << "</c:v></c:pt>\n";
        }
        ss << "          </c:numLit></c:val>\n"
           << "        </c:ser>\n";
    }

    if (chart.type == ChartType::Bar) ss << "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:barChart>\n";
    else if (chart.type == ChartType::Line) ss << "        <c:axId val=\"1\"/><c:axId val=\"2\"/>\n      </c:lineChart>\n";
    else ss << "      </c:pieChart>\n";

    if (chart.type != ChartType::Pie) {
        ss << "      <c:catAx><c:axId val=\"1\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"b\"/><c:crossAx val=\"2\"/><c:crosses val=\"autoZero\"/></c:catAx>\n"
           << "      <c:valAx><c:axId val=\"2\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"l\"/><c:crossAx val=\"1\"/><c:crosses val=\"autoZero\"/></c:valAx>\n";
    }

    ss << "    </c:plotArea>\n"
       << "    <c:legend><c:legendPos val=\"r\"/><c:layout/></c:legend>\n"
       << "    <c:plotVisOnly val=\"1\"/>\n"
       << "    <c:dispBlanksAs val=\"gap\"/>\n"
       << "  </c:chart>\n"
       << "</c:chartSpace>\n";

    c.xml_content = ss.str();
    m_known_rels[c.rel_id] = c.target_in_word;
    m_charts.push_back(c);

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node inline_node = drawing.append_child("wp:inline");
    ensure_attr(inline_node, "distT") = "0";
    ensure_attr(inline_node, "distB") = "0";
    ensure_attr(inline_node, "distL") = "0";
    ensure_attr(inline_node, "distR") = "0";

    pugi::xml_node extent = inline_node.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(px_to_emu(chart.width_px));
    ensure_attr(extent, "cy").set_value(px_to_emu(chart.height_px));

    pugi::xml_node docPr = inline_node.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<long long>(uid));
    ensure_attr(docPr, "name") = "Chart";

    pugi::xml_node cNv = inline_node.append_child("wp:cNvGraphicFramePr");
    cNv.append_child("a:graphicFrameLocks").append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = inline_node.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/chart";

    pugi::xml_node chartNode = graphicData.append_child("c:chart");
    ensure_attr(chartNode, "xmlns:c") = "http://schemas.openxmlformats.org/drawingml/2006/chart";
    ensure_attr(chartNode, "xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ensure_attr(chartNode, "r:id") = c.rel_id.c_str();

    return true;
}

Paragraph Document::add_chart(const ChartData& chart, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_chart(p, chart);
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> all;
    for (const auto& p : paragraphs()) {
        auto cs = p.charts();
        all.insert(all.end(), cs.begin(), cs.end());
    }
    return all;
}

ChartData Document::extract_chart_data(std::string_view rel_id_or_archive_path) const {
    ChartData cd;
    for (const auto& c : m_charts) {
        if (c.rel_id == rel_id_or_archive_path || c.archive_path == rel_id_or_archive_path || c.target_in_word == rel_id_or_archive_path) {
            pugi::xml_document doc;
            if (doc.load_string(c.xml_content.c_str())) {
                cd.title = doc.select_node(".//c:title//a:t").node().child_value();
                if (doc.select_node(".//c:lineChart")) cd.type = ChartType::Line;
                else if (doc.select_node(".//c:pieChart")) cd.type = ChartType::Pie;
                else cd.type = ChartType::Bar;
                bool cats_loaded = false;
                for (const auto& ser : doc.select_nodes(".//c:ser")) {
                    if (!cats_loaded) {
                        for (const auto& pt : ser.node().select_nodes(".//c:cat//c:v")) {
                            cd.categories.push_back(pt.node().child_value());
                        }
                        cats_loaded = true;
                    }
                    ChartSeries cs;
                    cs.name = ser.node().select_node(".//c:tx//c:v").node().child_value();
                    for (const auto& val : ser.node().select_nodes(".//c:val//c:v")) {
                        cs.values.push_back(val.node().text().as_double());
                    }
                    cd.series.push_back(std::move(cs));
                }
            }
            break;
        }
    }
    return cd;
}

TextBox Document::add_text_box(const TextBoxOptions& options, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_text_box(options);
}

Equation Document::add_equation(Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    return p.add_equation();
}

Paragraph Document::add_symbol(Symbol sym, const TextStyle& style, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_symbol(sym, style);
    return p;
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
}

bool Document::save(const std::filesystem::path& file_path) const {
    std::filesystem::path target = file_path.empty() ? m_source_path : file_path;
    if (target.empty()) {
        set_error(ErrorCode::FileNotFound, "Целевой путь для сохранения не указан");
        return false;
    }

    std::filesystem::path tmp_path = target;
    tmp_path += ".tmp";

    ZipWriterGuard writer;
    if (!writer.open_file(tmp_path)) {
        set_error(ErrorCode::FileAccessDenied, "Не удалось открыть временный файл для записи", tmp_path.string(), errno);
        return false;
    }

    const bool has_source_archive = !m_source_path.empty() && std::filesystem::exists(m_source_path);
    ZipReaderGuard source_reader;
    const bool source_opened = has_source_archive && source_reader.open_file(m_source_path);

    auto source_has_file = [&](const char* archive_entry) noexcept -> bool {
        if (!source_opened) return false;
        return mz_zip_reader_locate_file(source_reader.ptr(), archive_entry, nullptr, 0) >= 0;
    };

    std::unordered_set<std::string> written_files;
    written_files.reserve(48);

    const bool has_lists = uses_list_numbering(m_doc);

    std::string doc_xml = serialize_xml_doc(m_doc, 16384);
    if (!mz_zip_writer_add_mem(writer.ptr(), "word/document.xml", doc_xml.data(), doc_xml.size(), kZipCompression)) {
        set_error(ErrorCode::ZipCompressionFailed, "Не удалось сжать word/document.xml", target.string());
        return false;
    }
    written_files.insert("word/document.xml");

    for (const auto& entry : m_header_footers) {
        if (!entry.xml_doc) continue;
        std::string xml = serialize_xml_doc(*entry.xml_doc, 2048);
        if (!mz_zip_writer_add_mem(writer.ptr(), entry.archive_path.c_str(), xml.data(), xml.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать колонтитул: " + entry.archive_path, target.string());
            return false;
        }
        written_files.insert(entry.archive_path);
    }

    for (const auto& m : m_media) {
        // Ленивые медиа из исходного архива будут скопированы потоково напрямую из source_reader без распаковки в RAM
        if (m.is_lazy_in_source && source_has_file(m.archive_path.c_str())) {
            continue;
        }
        if (!mz_zip_writer_add_mem(writer.ptr(), m.archive_path.c_str(), m.data.data(), m.data.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать изображение: " + m.archive_path, target.string());
            return false;
        }
        written_files.insert(m.archive_path);
    }

    for (const auto& c : m_charts) {
        if (!mz_zip_writer_add_mem(writer.ptr(), c.archive_path.c_str(), c.xml_content.data(), c.xml_content.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Не удалось записать график: " + c.archive_path, target.string());
            return false;
        }
        written_files.insert(c.archive_path);
    }

    if (!source_has_file("docProps/core.xml")) {
        const char* core_props =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:dcterms=\"http://purl.org/dc/terms/\" "
            "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">\n"
            "  <dc:title>DocxLite Document</dc:title>\n"
            "  <dc:creator>DocxLite</dc:creator>\n"
            "  <cp:lastModifiedBy>DocxLite</cp:lastModifiedBy>\n"
            "  <dcterms:created xsi:type=\"dcterms:W3CDTF\">2026-11-04T00:00:00Z</dcterms:created>\n"
            "  <dcterms:modified xsi:type=\"dcterms:W3CDTF\">2026-11-04T00:00:00Z</dcterms:modified>\n"
            "</cp:coreProperties>";
        mz_zip_writer_add_mem(writer.ptr(), "docProps/core.xml", core_props, std::strlen(core_props), kZipCompression);
        written_files.insert("docProps/core.xml");
    }

    if (!source_has_file("docProps/app.xml")) {
        const char* app_props =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\" "
            "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">\n"
            "  <Application>DocxLite</Application>\n"
            "  <DocSecurity>0</DocSecurity>\n"
            "  <ScaleCrop>false</ScaleCrop>\n"
            "  <Company>DocxLite</Company>\n"
            "  <AppVersion>1.0</AppVersion>\n"
            "</Properties>";
        mz_zip_writer_add_mem(writer.ptr(), "docProps/app.xml", app_props, std::strlen(app_props), kZipCompression);
        written_files.insert("docProps/app.xml");
    }

    if (!source_has_file("_rels/.rels")) {
        pugi::xml_document root_rels_doc;
        pugi::xml_node rrels_decl = root_rels_doc.prepend_child(pugi::node_declaration);
        rrels_decl.append_attribute("version") = "1.0";
        rrels_decl.append_attribute("encoding") = "UTF-8";
        rrels_decl.append_attribute("standalone") = "yes";

        pugi::xml_node rrels = root_rels_doc.append_child("Relationships");
        rrels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";

        auto add_root_rel = [&](const char* id, const char* type, const char* tgt) {
            pugi::xml_node r = rrels.append_child("Relationship");
            r.append_attribute("Id") = id;
            r.append_attribute("Type") = type;
            r.append_attribute("Target") = tgt;
        };
        add_root_rel("rId1", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument", "word/document.xml");
        add_root_rel("rId2", "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties", "docProps/core.xml");
        add_root_rel("rId3", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties", "docProps/app.xml");

        std::string rrels_str = serialize_xml_doc(root_rels_doc, 1024);
        mz_zip_writer_add_mem(writer.ptr(), "_rels/.rels", rrels_str.data(), rrels_str.size(), kZipCompression);
        written_files.insert("_rels/.rels");
    }

    // Сохранение или обновление word/settings.xml без потери существующих настроек документа
    if (m_has_settings_doc) {
        pugi::xml_document settings_copy;
        settings_copy.reset(m_settings_doc);
        pugi::xml_node sroot = ensure_child(settings_copy, "w:settings");
        ensure_child(sroot, "w:displayBackgroundShape");
        if (m_different_odd_even) {
            ensure_child(sroot, "w:evenAndOddHeaders");
        } else {
            sroot.remove_child("w:evenAndOddHeaders");
        }
        std::string settings_str = serialize_xml_doc(settings_copy, 2048);
        mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings_str.data(), settings_str.size(), kZipCompression);
        written_files.insert("word/settings.xml");
    } else {
        std::string settings =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:displayBackgroundShape/>\n";
        if (m_different_odd_even) {
            settings += "  <w:evenAndOddHeaders/>\n";
        }
        settings += "</w:settings>";
        mz_zip_writer_add_mem(writer.ptr(), "word/settings.xml", settings.data(), settings.size(), kZipCompression);
        written_files.insert("word/settings.xml");
    }

    // Если в исходном документе уже есть word/styles.xml, сохраняем его нетронутым; иначе создаем базовые стили Heading1..Heading6
    if (!source_has_file("word/styles.xml")) {
        const char* default_styles =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading1\">\n"
            "    <w:name w:val=\"heading 1\"/>\n"
            "    <w:pPr><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"40\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading2\">\n"
            "    <w:name w:val=\"heading 2\"/>\n"
            "    <w:pPr><w:spacing w:before=\"160\" w:after=\"80\"/><w:outlineLvl w:val=\"1\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"32\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading3\">\n"
            "    <w:name w:val=\"heading 3\"/>\n"
            "    <w:pPr><w:spacing w:before=\"120\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:color w:val=\"1F3763\"/><w:sz w:val=\"28\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading4\">\n"
            "    <w:name w:val=\"heading 4\"/>\n"
            "    <w:pPr><w:spacing w:before=\"100\" w:after=\"40\"/><w:outlineLvl w:val=\"3\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:b/><w:i/><w:color w:val=\"2F5496\"/><w:sz w:val=\"24\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading5\">\n"
            "    <w:name w:val=\"heading 5\"/>\n"
            "    <w:pPr><w:spacing w:before=\"80\" w:after=\"40\"/><w:outlineLvl w:val=\"4\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:color w:val=\"2F5496\"/><w:sz w:val=\"22\"/></w:rPr>\n"
            "  </w:style>\n"
            "  <w:style w:type=\"paragraph\" w:styleId=\"Heading6\">\n"
            "    <w:name w:val=\"heading 6\"/>\n"
            "    <w:pPr><w:spacing w:before=\"60\" w:after=\"40\"/><w:outlineLvl w:val=\"5\"/></w:pPr>\n"
            "    <w:rPr><w:rFonts w:ascii=\"Calibri Light\" w:hAnsi=\"Calibri Light\"/><w:i/><w:color w:val=\"1F3763\"/><w:sz w:val=\"20\"/></w:rPr>\n"
            "  </w:style>\n"
            "</w:styles>";
        mz_zip_writer_add_mem(writer.ptr(), "word/styles.xml", default_styles, std::strlen(default_styles), kZipCompression);
        written_files.insert("word/styles.xml");
    }

    if (has_lists && !source_has_file("word/numbering.xml")) {
        std::ostringstream num_ss;
        num_ss << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
               << "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
               << "  <w:abstractNum w:abstractNumId=\"0\">\n"
               << "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            num_ss << "    <w:lvl w:ilvl=\"" << lvl << "\">\n"
                   << "      <w:start w:val=\"1\"/>\n"
                   << "      <w:numFmt w:val=\"bullet\"/>\n"
                   << "      <w:lvlText w:val=\"•\"/>\n"
                   << "      <w:lvlJc w:val=\"left\"/>\n"
                   << "      <w:pPr><w:ind w:left=\"" << (720 * (lvl + 1)) << "\" w:hanging=\"360\"/></w:pPr>\n"
                   << "    </w:lvl>\n";
        }
        num_ss << "  </w:abstractNum>\n"
               << "  <w:abstractNum w:abstractNumId=\"1\">\n"
               << "    <w:multiLevelType w:val=\"hybridMultilevel\"/>\n";
        for (int lvl = 0; lvl <= 8; ++lvl) {
            num_ss << "    <w:lvl w:ilvl=\"" << lvl << "\">\n"
                   << "      <w:start w:val=\"1\"/>\n"
                   << "      <w:numFmt w:val=\"decimal\"/>\n"
                   << "      <w:lvlText w:val=\"%" << (lvl + 1) << ".\"/>\n"
                   << "      <w:lvlJc w:val=\"left\"/>\n"
                   << "      <w:pPr><w:ind w:left=\"" << (720 * (lvl + 1)) << "\" w:hanging=\"360\"/></w:pPr>\n"
                   << "    </w:lvl>\n";
        }
        num_ss << "  </w:abstractNum>\n"
               << "  <w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>\n"
               << "  <w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>\n"
               << "</w:numbering>";
        std::string num_str = num_ss.str();
        mz_zip_writer_add_mem(writer.ptr(), "word/numbering.xml", num_str.data(), num_str.size(), kZipCompression);
        written_files.insert("word/numbering.xml");
    }

    // Сохранение и обновление word/_rels/document.xml.rels с сохранением всех существующих связей (темы, шрифты, сноски и т.д.)
    pugi::xml_document drels_doc;
    if (m_has_rels_doc) {
        drels_doc.reset(m_rels_doc);
    } else {
        pugi::xml_node drels_decl = drels_doc.prepend_child(pugi::node_declaration);
        drels_decl.append_attribute("version") = "1.0";
        drels_decl.append_attribute("encoding") = "UTF-8";
        drels_decl.append_attribute("standalone") = "yes";
        pugi::xml_node drels_root = drels_doc.append_child("Relationships");
        drels_root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }
    pugi::xml_node drels = ensure_child(drels_doc, "Relationships");
    if (!drels.attribute("xmlns")) {
        drels.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    }

    auto upsert_doc_rel = [&](const char* id, const char* type, const char* tgt, const char* mode = nullptr) {
        for (pugi::xml_node r : drels.children("Relationship")) {
            if (std::strcmp(r.attribute("Id").as_string(), id) == 0) {
                ensure_attr(r, "Type") = type;
                ensure_attr(r, "Target") = tgt;
                if (mode) ensure_attr(r, "TargetMode") = mode;
                return;
            }
        }
        pugi::xml_node r = drels.append_child("Relationship");
        r.append_attribute("Id") = id;
        r.append_attribute("Type") = type;
        r.append_attribute("Target") = tgt;
        if (mode) r.append_attribute("TargetMode") = mode;
    };

    auto has_rel_by_type_suffix = [&](std::string_view suffix) noexcept -> bool {
        for (pugi::xml_node r : drels.children("Relationship")) {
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
    if (has_lists && !has_rel_by_type_suffix("/numbering")) {
        upsert_doc_rel("rIdNumbering", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering", "numbering.xml");
    }

    for (const auto& entry : m_header_footers) {
        const char* type = entry.is_header
            ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"
            : "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer";
        upsert_doc_rel(entry.rel_id.c_str(), type, entry.filename.c_str());
    }

    for (const auto& m : m_media) {
        upsert_doc_rel(m.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", m.target_in_word.c_str());
    }

    for (const auto& c : m_charts) {
        upsert_doc_rel(c.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart", c.target_in_word.c_str());
    }

    for (const auto& hl : m_hyperlinks) {
        upsert_doc_rel(hl.rel_id.c_str(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink", hl.url.c_str(), "External");
    }

    std::string drels_str = serialize_xml_doc(drels_doc, 2048);
    mz_zip_writer_add_mem(writer.ptr(), "word/_rels/document.xml.rels", drels_str.data(), drels_str.size(), kZipCompression);
    written_files.insert("word/_rels/document.xml.rels");

    // Сохранение и обновление [Content_Types].xml без потери существующих Override / Default
    pugi::xml_document ct_doc;
    if (m_has_content_types_doc) {
        ct_doc.reset(m_content_types_doc);
    } else {
        pugi::xml_node ct_decl = ct_doc.prepend_child(pugi::node_declaration);
        ct_decl.append_attribute("version") = "1.0";
        ct_decl.append_attribute("encoding") = "UTF-8";
        ct_decl.append_attribute("standalone") = "yes";
        pugi::xml_node types_root = ct_doc.append_child("Types");
        types_root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }
    pugi::xml_node types = ensure_child(ct_doc, "Types");
    if (!types.attribute("xmlns")) {
        types.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    }

    auto upsert_def = [&](const char* ext, const char* ct) {
        for (pugi::xml_node d : types.children("Default")) {
            if (std::strcmp(d.attribute("Extension").as_string(), ext) == 0) {
                ensure_attr(d, "ContentType") = ct;
                return;
            }
        }
        pugi::xml_node d = types.prepend_child("Default");
        d.append_attribute("Extension") = ext;
        d.append_attribute("ContentType") = ct;
    };
    upsert_def("rels", "application/vnd.openxmlformats-package.relationships+xml");
    upsert_def("xml", "application/xml");
    upsert_def("png", "image/png");
    upsert_def("jpeg", "image/jpeg");
    upsert_def("jpg", "image/jpeg");
    upsert_def("bmp", "image/bmp");
    upsert_def("gif", "image/gif");

    auto upsert_over = [&](const char* part, const char* ct) {
        for (pugi::xml_node o : types.children("Override")) {
            if (std::strcmp(o.attribute("PartName").as_string(), part) == 0) {
                ensure_attr(o, "ContentType") = ct;
                return;
            }
        }
        pugi::xml_node o = types.append_child("Override");
        o.append_attribute("PartName") = part;
        o.append_attribute("ContentType") = ct;
    };
    upsert_over("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    upsert_over("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
    upsert_over("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
    if (has_lists || source_has_file("word/numbering.xml")) {
        upsert_over("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
    }
    upsert_over("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
    upsert_over("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");

    for (const auto& entry : m_header_footers) {
        std::string part = "/" + entry.archive_path;
        const char* ct = entry.is_header
            ? "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"
            : "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml";
        upsert_over(part.c_str(), ct);
    }

    for (const auto& c : m_charts) {
        std::string part = "/" + c.archive_path;
        upsert_over(part.c_str(), "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
    }

    std::string ct_str = serialize_xml_doc(ct_doc, 2048);
    mz_zip_writer_add_mem(writer.ptr(), "[Content_Types].xml", ct_str.data(), ct_str.size(), kZipCompression);
    written_files.insert("[Content_Types].xml");

    // Прямое потоковое копирование неизмененных частей и ленивых медиа из исходного архива без распаковки в память
    if (source_opened) {
        mz_uint num_files = mz_zip_reader_get_num_files(source_reader.ptr());
        for (mz_uint i = 0; i < num_files; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(source_reader.ptr(), i, &stat)) {
                if (!written_files.contains(stat.m_filename)) {
                    mz_zip_writer_add_from_zip_reader(writer.ptr(), source_reader.ptr(), i);
                }
            }
        }
        source_reader.close();
    }

    if (!writer.finalize()) {
        set_error(ErrorCode::ZipFinalizationFailed, "Не удалось финализировать ZIP-архив", tmp_path.string());
        return false;
    }
    writer.close();

    std::error_code ec;
    std::filesystem::rename(tmp_path, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        if (!ec) {
            std::filesystem::rename(tmp_path, target, ec);
        }
        if (ec) {
            set_error(
                ErrorCode::TempFileRenameFailed,
                "Не удалось заменить целевой файл (возможно, он заблокирован Microsoft Word). Временная копия сохранена: " + tmp_path.string(),
                target.string(),
                ec.value()
            );
            return false;
        }
    }

    set_error(ErrorCode::Success, "");
    return true;
}

} // namespace docxlite