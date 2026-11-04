#include "DocxLite.hpp"
#include "miniz.h"
#include <memory>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <algorithm>
#include <system_error>

namespace docxlite {

namespace {

// В miniz MZ_DEFAULT_COMPRESSION равен -1. При приведении к беззнаковому типу mz_uint
// это выставляло все биты флагов (включая MZ_ZIP_FLAG_COMPRESSED_DATA), что вызывало ошибку.
// Уровень 6 (MZ_DEFAULT_LEVEL) гарантирует чистое сжатие Deflate без ложных флагов.
#ifdef MZ_DEFAULT_LEVEL
constexpr mz_uint kZipCompression = MZ_DEFAULT_LEVEL;
#else
constexpr mz_uint kZipCompression = 6;
#endif

std::string_view symbol_to_utf8(Symbol sym) noexcept {
    switch (sym) {
        case Symbol::Degree:           return "°";
        case Symbol::PlusMinus:        return "±";
        case Symbol::Micro:            return "µ";
        case Symbol::Multiplication:   return "×";
        case Symbol::Division:         return "÷";
        case Symbol::Infinity:         return "∞";
        case Symbol::SquareRoot:       return "√";
        case Symbol::AlmostEqual:      return "≈";
        case Symbol::NotEqual:         return "≠";
        case Symbol::LessOrEqual:      return "≤";
        case Symbol::GreaterOrEqual:   return "≥";
        case Symbol::ArrowRight:       return "→";
        case Symbol::ArrowLeft:        return "←";
        case Symbol::ArrowUpDown:      return "↕";
        case Symbol::Checkmark:        return "✓";
        case Symbol::BallotBoxCheck:   return "☑";
        case Symbol::BallotBoxCross:   return "☒";
        case Symbol::Copyright:        return "©";
        case Symbol::Registered:       return "®";
        case Symbol::Trademark:        return "™";
        case Symbol::Euro:             return "€";
        case Symbol::Pound:            return "£";
        case Symbol::Yen:              return "¥";
        case Symbol::Ruble:            return "₽";
        case Symbol::EmDash:           return "—";
        case Symbol::EnDash:           return "–";
        case Symbol::NonBreakingSpace: return "\xC2\xA0";
        case Symbol::Pilcrow:          return "¶";
        case Symbol::Section:          return "§";
        case Symbol::Bullet:           return "•";
        case Symbol::GreekAlpha:       return "α";
        case Symbol::GreekBeta:        return "β";
        case Symbol::GreekPi:          return "π";
        case Symbol::GreekDelta:       return "Δ";
        case Symbol::GreekSigma:       return "Σ";
        case Symbol::GreekOmega:       return "Ω";
    }
    return "";
}

const char* theme_color_to_string(ThemeColor color) noexcept {
    switch (color) {
        case ThemeColor::Dark1: return "dark1";
        case ThemeColor::Light1: return "light1";
        case ThemeColor::Dark2: return "dark2";
        case ThemeColor::Light2: return "light2";
        case ThemeColor::Accent1: return "accent1";
        case ThemeColor::Accent2: return "accent2";
        case ThemeColor::Accent3: return "accent3";
        case ThemeColor::Accent4: return "accent4";
        case ThemeColor::Accent5: return "accent5";
        case ThemeColor::Accent6: return "accent6";
        case ThemeColor::Hyperlink: return "hyperlink";
        case ThemeColor::FollowedHyperlink: return "followedHyperlink";
        default: return "";
    }
}

ThemeColor string_to_theme_color(std::string_view s) noexcept {
    if (s == "dark1") return ThemeColor::Dark1;
    if (s == "light1") return ThemeColor::Light1;
    if (s == "dark2") return ThemeColor::Dark2;
    if (s == "light2") return ThemeColor::Light2;
    if (s == "accent1") return ThemeColor::Accent1;
    if (s == "accent2") return ThemeColor::Accent2;
    if (s == "accent3") return ThemeColor::Accent3;
    if (s == "accent4") return ThemeColor::Accent4;
    if (s == "accent5") return ThemeColor::Accent5;
    if (s == "accent6") return ThemeColor::Accent6;
    if (s == "hyperlink") return ThemeColor::Hyperlink;
    if (s == "followedHyperlink") return ThemeColor::FollowedHyperlink;
    return ThemeColor::None;
}

const char* border_style_to_string(BorderStyle style) noexcept {
    switch (style) {
        case BorderStyle::Single: return "single";
        case BorderStyle::Double: return "double";
        case BorderStyle::Dotted: return "dotted";
        case BorderStyle::Dashed: return "dashed";
        case BorderStyle::Thick: return "single";
        case BorderStyle::Wave: return "wave";
        default: return "none";
    }
}

const char* border_pos_to_tag(BorderPosition pos) noexcept {
    switch (pos) {
        case BorderPosition::Top: return "w:top";
        case BorderPosition::Bottom: return "w:bottom";
        case BorderPosition::Left: return "w:left";
        case BorderPosition::Right: return "w:right";
        case BorderPosition::Between: return "w:between";
    }
    return "w:bottom";
}

// Кастомный делетер для умного указателя std::unique_ptr, освобождающий память miniz
struct MzFreeDeleter {
    void operator()(void* ptr) const noexcept {
        if (ptr) {
            mz_free(ptr);
        }
    }
};

using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

// Конвертация std::filesystem::path в UTF-8 std::string для C-API miniz
std::string path_to_utf8(const std::filesystem::path& p) {
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

// RAII-обертка для безопасного чтения ZIP-архива
class ZipReaderGuard {
    mz_zip_archive m_archive{};
    bool m_initialized = false;

public:
    explicit ZipReaderGuard(const std::filesystem::path& path) noexcept {
        std::memset(&m_archive, 0, sizeof(m_archive));
        std::string utf8_path = path_to_utf8(path);
        m_initialized = mz_zip_reader_init_file(&m_archive, utf8_path.c_str(), 0) != 0;
        if (!m_initialized) {
            std::string native_str = path.string();
            m_initialized = mz_zip_reader_init_file(&m_archive, native_str.c_str(), 0) != 0;
        }
    }

    ~ZipReaderGuard() noexcept {
        if (m_initialized) {
            mz_zip_reader_end(&m_archive);
        }
    }

    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;

    [[nodiscard]] bool is_valid() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* get() noexcept { return &m_archive; }
};

// RAII-обертка для безопасной записи ZIP-архива
class ZipWriterGuard {
    mz_zip_archive m_archive{};
    bool m_initialized = false;

public:
    explicit ZipWriterGuard(const std::filesystem::path& path) noexcept {
        std::memset(&m_archive, 0, sizeof(m_archive));
        std::string utf8_path = path_to_utf8(path);
        m_initialized = mz_zip_writer_init_file(&m_archive, utf8_path.c_str(), 0) != 0;
        if (!m_initialized) {
            std::string native_str = path.string();
            m_initialized = mz_zip_writer_init_file(&m_archive, native_str.c_str(), 0) != 0;
        }
    }

    ~ZipWriterGuard() noexcept {
        if (m_initialized) {
            mz_zip_writer_end(&m_archive);
        }
    }

    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;

    [[nodiscard]] bool is_valid() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* get() noexcept { return &m_archive; }

    bool finalize() noexcept {
        if (!m_initialized) return false;
        bool ok = mz_zip_writer_finalize_archive(&m_archive) != 0;
        mz_zip_writer_end(&m_archive);
        m_initialized = false;
        return ok;
    }
};

// Writer для сохранения XML-дерева pugixml напрямую в std::vector<char> без лишних аллокаций
struct XmlMemoryWriter : pugi::xml_writer {
    std::vector<char> buffer;

    void write(const void* data, size_t size) override {
        const auto* bytes = static_cast<const char*>(data);
        buffer.insert(buffer.end(), bytes, bytes + size);
    }
};

bool check_openxml_toggle(pugi::xml_node rPr, const char* tag_name) noexcept {
    pugi::xml_node prop = rPr.child(tag_name);
    if (!prop) return false;

    pugi::xml_attribute val = prop.attribute("w:val");
    if (!val) return true;

    std::string_view v = val.value();
    return v != "0" && v != "false" && v != "none";
}

void set_openxml_toggle(pugi::xml_node rPr, const char* tag_name, bool enable) {
    pugi::xml_node prop = rPr.child(tag_name);
    if (enable) {
        if (!prop) {
            prop = rPr.append_child(tag_name);
        } else {
            prop.remove_attribute("w:val");
        }
    } else {
        if (prop) {
            rPr.remove_child(prop);
        }
    }
}

pugi::xml_node ensure_rPr(pugi::xml_node run_node) {
    pugi::xml_node rPr = run_node.child("w:rPr");
    if (!rPr) {
        rPr = run_node.prepend_child("w:rPr");
    }
    return rPr;
}

pugi::xml_node ensure_pPr(pugi::xml_node para_node) {
    pugi::xml_node pPr = para_node.child("w:pPr");
    if (!pPr) {
        pPr = para_node.prepend_child("w:pPr");
    }
    return pPr;
}

pugi::xml_attribute ensure_attr(pugi::xml_node node, const char* attr_name) {
    pugi::xml_attribute attr = node.attribute(attr_name);
    if (!attr) {
        attr = node.append_attribute(attr_name);
    }
    return attr;
}

pugi::xml_node ensure_child(pugi::xml_node parent, const char* child_name) {
    pugi::xml_node child = parent.child(child_name);
    if (!child) {
        child = parent.append_child(child_name);
    }
    return child;
}

constexpr long long px_to_emu(double px) noexcept {
    return static_cast<long long>(px * 9525.0);
}

constexpr double emu_to_px(long long emu) noexcept {
    return static_cast<double>(emu) / 9525.0;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string mime_from_ext(std::string_view ext) {
    std::string e = to_lower_ascii(ext);
    if (!e.empty() && e.front() == '.') e.erase(0, 1);
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "gif") return "image/gif";
    if (e == "bmp") return "image/bmp";
    if (e == "svg") return "image/svg+xml";
    return "image/png";
}

std::string format_double(double val) {
    if (std::floor(val) == val) {
        return std::to_string(static_cast<long long>(val));
    }
    std::string s = std::to_string(val);
    s.erase(s.find_last_not_of('0') + 1, std::string::npos);
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string build_chart_xml(const ChartData& chart) {
    std::string xml;
    xml.reserve(4096);

    xml += R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)";
    xml += R"(<c:chartSpace xmlns:c="http://schemas.openxmlformats.org/drawingml/2006/chart" )";
    xml += R"(xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" )";
    xml += R"(xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">)";
    xml += "<c:chart>";

    if (!chart.title.empty()) {
        xml += "<c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>";
        xml += chart.title;
        xml += "</a:t></a:r></a:p></c:rich></c:tx><c:layout/></c:title>";
        xml += R"(<c:autoTitleDeleted val="0"/>)";
    } else {
        xml += R"(<c:autoTitleDeleted val="1"/>)";
    }

    xml += "<c:plotArea><c:layout/>";

    const char* chart_tag = "c:barChart";
    if (chart.type == ChartType::Line) chart_tag = "c:lineChart";
    else if (chart.type == ChartType::Pie) chart_tag = "c:pieChart";

    xml += "<";
    xml += chart_tag;
    xml += ">";

    if (chart.type == ChartType::Bar) {
        xml += R"(<c:barDir val="col"/><c:grouping val="clustered"/><c:varyColors val="0"/>)";
    } else if (chart.type == ChartType::Pie) {
        xml += R"(<c:varyColors val="1"/>)";
    } else if (chart.type == ChartType::Line) {
        xml += R"(<c:grouping val="standard"/><c:varyColors val="0"/>)";
    }

    for (size_t s_idx = 0; s_idx < chart.series.size(); ++s_idx) {
        const auto& s = chart.series[s_idx];
        xml += "<c:ser>";
        xml += "<c:idx val=\"" + std::to_string(s_idx) + "\"/>";
        xml += "<c:order val=\"" + std::to_string(s_idx) + "\"/>";
        xml += "<c:tx><c:v>" + s.name + "</c:v></c:tx>";

        if (!chart.categories.empty()) {
            xml += "<c:cat><c:strLit>";
            xml += "<c:ptCount val=\"" + std::to_string(chart.categories.size()) + "\"/>";
            for (size_t c_idx = 0; c_idx < chart.categories.size(); ++c_idx) {
                xml += "<c:pt idx=\"" + std::to_string(c_idx) + "\"><c:v>" + chart.categories[c_idx] + "</c:v></c:pt>";
            }
            xml += "</c:strLit></c:cat>";
        }

        xml += "<c:val><c:numLit>";
        xml += R"(<c:formatCode>General</c:formatCode>)";
        xml += "<c:ptCount val=\"" + std::to_string(s.values.size()) + "\"/>";
        for (size_t v_idx = 0; v_idx < s.values.size(); ++v_idx) {
            xml += "<c:pt idx=\"" + std::to_string(v_idx) + "\"><c:v>" + format_double(s.values[v_idx]) + "</c:v></c:pt>";
        }
        xml += "</c:numLit></c:val>";

        xml += "</c:ser>";
    }

    if (chart.type != ChartType::Pie) {
        xml += R"(<c:axId val="1001"/><c:axId val="1002"/>)";
    }

    xml += "</";
    xml += chart_tag;
    xml += ">";

    if (chart.type != ChartType::Pie) {
        xml += R"(<c:catAx><c:axId val="1001"/><c:scaling><c:orientation val="minMax"/></c:scaling>)";
        xml += R"(<c:delete val="0"/><c:axPos val="b"/><c:tickLblPos val="nextTo"/>)";
        xml += R"(<c:crossAx val="1002"/><c:crosses val="autoZero"/><c:auto val="1"/>)";
        xml += R"(<c:lblAlgn val="ctr"/><c:lblOffset val="100"/></c:catAx>)";

        xml += R"(<c:valAx><c:axId val="1002"/><c:scaling><c:orientation val="minMax"/></c:scaling>)";
        xml += R"(<c:delete val="0"/><c:axPos val="l"/><c:majorGridlines/>)";
        xml += R"(<c:numFmt formatCode="General" sourceLinked="1"/><c:tickLblPos val="nextTo"/>)";
        xml += R"(<c:crossAx val="1001"/><c:crosses val="autoZero"/><c:crossBetween val="between"/></c:valAx>)";
    }

    xml += "</c:plotArea>";
    xml += R"(<c:legend><c:legendPos val="r"/><c:layout/></c:legend>)";
    xml += R"(<c:plotVisOnly val="1"/></c:chart></c:chartSpace>)";

    return xml;
}

constexpr std::string_view kDefaultStylesXml =
    R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
    R"(<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">)"
    R"(<w:docDefaults><w:rPrDefault><w:rPr>)"
    R"(<w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:cs="Calibri"/>)"
    R"(<w:sz w:val="22"/><w:szCs w:val="22"/>)"
    R"(</w:rPr></w:rPrDefault></w:docDefaults>)"
    R"(<w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/><w:qFormat/></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading1"><w:name w:val="heading 1"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:spacing w:before="240" w:after="120"/><w:outlineLvl w:val="0"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:color w:val="1F4E79"/><w:sz w:val="36"/><w:szCs w:val="36"/></w:rPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading2"><w:name w:val="heading 2"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:spacing w:before="200" w:after="80"/><w:outlineLvl w:val="1"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:color w:val="2E75B5"/><w:sz w:val="28"/><w:szCs w:val="28"/></w:rPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading3"><w:name w:val="heading 3"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:spacing w:before="160" w:after="60"/><w:outlineLvl w:val="2"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:color w:val="1F4E79"/><w:sz w:val="24"/><w:szCs w:val="24"/></w:rPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading4"><w:name w:val="heading 4"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:outlineLvl w:val="3"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:i/><w:sz w:val="22"/><w:szCs w:val="22"/></w:rPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading5"><w:name w:val="heading 5"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:outlineLvl w:val="4"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:sz w:val="20"/><w:szCs w:val="20"/></w:rPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading6"><w:name w:val="heading 6"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:qFormat/>)"
    R"(<w:pPr><w:keepNext/><w:keepLines/><w:outlineLvl w:val="5"/></w:pPr>)"
    R"(<w:rPr><w:b/><w:i/><w:sz w:val="20"/><w:szCs w:val="20"/></w:rPr></w:style>)"
    R"(</w:styles>)";

constexpr std::string_view kDefaultNumberingXml =
    R"xml(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)xml"
    R"xml(<w:numbering xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">)xml"
    R"xml(<w:abstractNum w:abstractNumId="0">)xml"
    R"xml(<w:multiLevelType w:val="hybridMultilevel"/>)xml"
    R"xml(<w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="bullet"/><w:lvlText w:val="&#x2022;"/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="720" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(<w:lvl w:ilvl="1"><w:start w:val="1"/><w:numFmt w:val="bullet"/><w:lvlText w:val="o"/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="1440" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(<w:lvl w:ilvl="2"><w:start w:val="1"/><w:numFmt w:val="bullet"/><w:lvlText w:val="&#x25AA;"/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="2160" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(</w:abstractNum>)xml"
    R"xml(<w:abstractNum w:abstractNumId="1">)xml"
    R"xml(<w:multiLevelType w:val="hybridMultilevel"/>)xml"
    R"xml(<w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="decimal"/><w:lvlText w:val="%1."/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="720" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(<w:lvl w:ilvl="1"><w:start w:val="1"/><w:numFmt w:val="lowerLetter"/><w:lvlText w:val="%2)"/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="1440" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(<w:lvl w:ilvl="2"><w:start w:val="1"/><w:numFmt w:val="lowerRoman"/><w:lvlText w:val="%3."/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="2160" w:hanging="360"/></w:pPr></w:lvl>)xml"
    R"xml(</w:abstractNum>)xml"
    R"xml(<w:num w:numId="1"><w:abstractNumId w:val="0"/></w:num>)xml"
    R"xml(<w:num w:numId="2"><w:abstractNumId w:val="1"/></w:num>)xml"
    R"xml(</w:numbering>)xml";

} // namespace

// ============================================================================
// Реализация TextRun
// ============================================================================

std::string_view TextRun::text() const noexcept {
    pugi::xml_node t = m_node.child("w:t");
    return t ? std::string_view(t.child_value()) : std::string_view{};
}

void TextRun::set_text(std::string_view new_text) {
    pugi::xml_node t = m_node.child("w:t");
    if (!t) {
        t = m_node.append_child("w:t");
    }
    if (!new_text.empty() && (new_text.front() == ' ' || new_text.back() == ' ')) {
        pugi::xml_attribute space_attr = t.attribute("xml:space");
        if (!space_attr) {
            space_attr = t.append_attribute("xml:space");
        }
        space_attr.set_value("preserve");
    }
    t.text().set(std::string(new_text).c_str());
}

bool TextRun::is_symbol() const noexcept {
    return static_cast<bool>(m_node.child("w:sym"));
}

std::string TextRun::symbol_font() const noexcept {
    pugi::xml_node s = m_node.child("w:sym");
    return s ? std::string(s.attribute("w:font").value()) : std::string{};
}

std::string TextRun::symbol_char() const noexcept {
    pugi::xml_node s = m_node.child("w:sym");
    return s ? std::string(s.attribute("w:char").value()) : std::string{};
}

void TextRun::set_symbol(std::string_view font_name, std::string_view char_hex) {
    m_node.remove_child("w:t");
    pugi::xml_node s = m_node.child("w:sym");
    if (!s) s = m_node.append_child("w:sym");
    ensure_attr(s, "w:font").set_value(std::string(font_name).c_str());
    ensure_attr(s, "w:char").set_value(std::string(char_hex).c_str());
}

bool TextRun::is_bold() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:b");
}

void TextRun::set_bold(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:b", enable);
}

bool TextRun::is_italic() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:i");
}

void TextRun::set_italic(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:i", enable);
}

bool TextRun::is_underline() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:u");
}

void TextRun::set_underline(bool enable) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    pugi::xml_node u = rPr.child("w:u");
    if (enable) {
        if (!u) {
            u = rPr.append_child("w:u");
        }
        pugi::xml_attribute val = u.attribute("w:val");
        if (!val) {
            val = u.append_attribute("w:val");
        }
        val.set_value("single");
    } else if (u) {
        rPr.remove_child(u);
    }
}

bool TextRun::is_strikethrough() const noexcept {
    return check_openxml_toggle(m_node.child("w:rPr"), "w:strike");
}

void TextRun::set_strikethrough(bool enable) {
    set_openxml_toggle(ensure_rPr(m_node), "w:strike", enable);
}

VerticalAlign TextRun::vertical_align() const noexcept {
    pugi::xml_node va = m_node.child("w:rPr").child("w:vertAlign");
    if (!va) return VerticalAlign::Baseline;
    std::string_view val = va.attribute("w:val").value();
    if (val == "superscript") return VerticalAlign::Superscript;
    if (val == "subscript") return VerticalAlign::Subscript;
    return VerticalAlign::Baseline;
}

void TextRun::set_vertical_align(VerticalAlign align) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (align == VerticalAlign::Baseline) {
        rPr.remove_child("w:vertAlign");
        return;
    }
    const char* val = (align == VerticalAlign::Superscript) ? "superscript" : "subscript";
    ensure_attr(ensure_child(rPr, "w:vertAlign"), "w:val").set_value(val);
}

double TextRun::font_size() const noexcept {
    pugi::xml_node sz = m_node.child("w:rPr").child("w:sz");
    if (!sz) return 0.0;
    double half_points = sz.attribute("w:val").as_double(0.0);
    return half_points / 2.0;
}

void TextRun::set_font_size(double size_pt) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (size_pt <= 0.0) {
        rPr.remove_child("w:sz");
        rPr.remove_child("w:szCs");
        return;
    }
    int half_points = static_cast<int>(std::lround(size_pt * 2.0));
    std::string val_str = std::to_string(half_points);
    ensure_attr(ensure_child(rPr, "w:sz"), "w:val").set_value(val_str.c_str());
    ensure_attr(ensure_child(rPr, "w:szCs"), "w:val").set_value(val_str.c_str());
}

std::string_view TextRun::color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return c ? std::string_view(c.attribute("w:val").value()) : std::string_view{};
}

void TextRun::set_color(std::string_view hex_rgb) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (hex_rgb.empty()) {
        rPr.remove_child("w:color");
        return;
    }
    if (hex_rgb.front() == '#') {
        hex_rgb.remove_prefix(1);
    }
    std::string val_str(hex_rgb);
    ensure_attr(ensure_child(rPr, "w:color"), "w:val").set_value(val_str.c_str());
}

std::string_view TextRun::font_family() const noexcept {
    pugi::xml_node fonts = m_node.child("w:rPr").child("w:rFonts");
    return fonts ? std::string_view(fonts.attribute("w:ascii").value()) : std::string_view{};
}

void TextRun::set_font_family(std::string_view font_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (font_name.empty()) {
        rPr.remove_child("w:rFonts");
        return;
    }
    std::string name_str(font_name);
    pugi::xml_node fonts = ensure_child(rPr, "w:rFonts");
    ensure_attr(fonts, "w:ascii").set_value(name_str.c_str());
    ensure_attr(fonts, "w:hAnsi").set_value(name_str.c_str());
    ensure_attr(fonts, "w:cs").set_value(name_str.c_str());
}

std::string_view TextRun::highlight() const noexcept {
    pugi::xml_node hl = m_node.child("w:rPr").child("w:highlight");
    return hl ? std::string_view(hl.attribute("w:val").value()) : std::string_view{};
}

void TextRun::set_highlight(std::string_view highlight_name) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (highlight_name.empty()) {
        rPr.remove_child("w:highlight");
        return;
    }
    std::string hl_str(highlight_name);
    ensure_attr(ensure_child(rPr, "w:highlight"), "w:val").set_value(hl_str.c_str());
}

ThemeColor TextRun::theme_color() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    if (!c) return ThemeColor::None;
    return string_to_theme_color(c.attribute("w:themeColor").value());
}

void TextRun::set_theme_color(ThemeColor color, std::string_view shade, std::string_view tint) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (color == ThemeColor::None) {
        if (pugi::xml_node c = rPr.child("w:color")) {
            c.remove_attribute("w:themeColor");
            c.remove_attribute("w:themeShade");
            c.remove_attribute("w:themeTint");
        }
        return;
    }
    pugi::xml_node c = ensure_child(rPr, "w:color");
    if (!c.attribute("w:val")) c.append_attribute("w:val") = "auto";
    ensure_attr(c, "w:themeColor").set_value(theme_color_to_string(color));
    if (!shade.empty()) ensure_attr(c, "w:themeShade").set_value(std::string(shade).c_str());
    if (!tint.empty()) ensure_attr(c, "w:themeTint").set_value(std::string(tint).c_str());
}

std::string_view TextRun::background() const noexcept {
    pugi::xml_node shd = m_node.child("w:rPr").child("w:shd");
    return shd ? std::string_view(shd.attribute("w:fill").value()) : std::string_view{};
}

void TextRun::set_background(std::string_view hex_rgb) {
    pugi::xml_node rPr = ensure_rPr(m_node);
    if (hex_rgb.empty()) {
        rPr.remove_child("w:shd");
        return;
    }
    if (hex_rgb.front() == '#') hex_rgb.remove_prefix(1);
    pugi::xml_node shd = ensure_child(rPr, "w:shd");
    ensure_attr(shd, "w:val").set_value("clear");
    ensure_attr(shd, "w:color").set_value("auto");
    ensure_attr(shd, "w:fill").set_value(std::string(hex_rgb).c_str());
}

void TextRun::add_break() {
    m_node.append_child("w:br");
}

void TextRun::add_tab() {
    m_node.append_child("w:tab");
}

bool TextRun::has_image() const noexcept {
    return static_cast<bool>(m_node.child("w:drawing"));
}

ImageInfo TextRun::image_info() const noexcept {
    ImageInfo info;
    pugi::xml_node drawing = m_node.child("w:drawing");
    if (!drawing) return info;

    pugi::xml_node container = drawing.child("wp:inline");
    if (!container) container = drawing.child("wp:anchor");
    if (!container) return info;

    pugi::xml_node extent = container.child("wp:extent");
    if (extent) {
        info.width_px = emu_to_px(extent.attribute("cx").as_llong(0));
        info.height_px = emu_to_px(extent.attribute("cy").as_llong(0));
    }

    pugi::xml_node blip = container.select_node(".//a:blip").node();
    if (blip) {
        info.relationship_id = blip.attribute("r:embed").value();
    }
    return info;
}

bool TextRun::has_shape() const noexcept {
    return static_cast<bool>(m_node.child("w:pict"));
}

bool TextRun::has_chart() const noexcept {
    pugi::xml_node drawing = m_node.child("w:drawing");
    if (!drawing) return false;
    return static_cast<bool>(drawing.select_node(".//c:chart").node());
}

ChartInfo TextRun::chart_info() const noexcept {
    ChartInfo info;
    pugi::xml_node drawing = m_node.child("w:drawing");
    if (!drawing) return info;

    pugi::xml_node container = drawing.child("wp:inline");
    if (!container) container = drawing.child("wp:anchor");
    if (!container) return info;

    pugi::xml_node extent = container.child("wp:extent");
    if (extent) {
        info.width_px = emu_to_px(extent.attribute("cx").as_llong(0));
        info.height_px = emu_to_px(extent.attribute("cy").as_llong(0));
    }

    pugi::xml_node chart_elem = container.select_node(".//c:chart").node();
    if (chart_elem) {
        info.relationship_id = chart_elem.attribute("r:id").value();
    }
    return info;
}

ShapeInfo TextRun::shape_info() const noexcept {
    ShapeInfo info;
    pugi::xml_node pict = m_node.child("w:pict");
    if (!pict) return info;

    pugi::xml_node shape_node = pict.first_child();
    if (!shape_node) return info;

    std::string_view tag = shape_node.name();
    if (tag == "v:roundrect") info.type = ShapeType::RoundedRectangle;
    else if (tag == "v:oval") info.type = ShapeType::Ellipse;
    else if (tag == "v:line") info.type = ShapeType::Line;
    else info.type = ShapeType::Rectangle;

    if (pugi::xml_attribute fill = shape_node.attribute("fillcolor")) {
        std::string_view f = fill.value();
        if (!f.empty() && f.front() == '#') f.remove_prefix(1);
        info.fill_color_hex = std::string(f);
    }
    if (pugi::xml_attribute stroke = shape_node.attribute("strokecolor")) {
        std::string_view s = stroke.value();
        if (!s.empty() && s.front() == '#') s.remove_prefix(1);
        info.stroke_color_hex = std::string(s);
    }

    pugi::xml_node txbx = shape_node.child("v:textbox").child("w:txbxContent");
    if (txbx) {
        for (pugi::xml_node p : txbx.children("w:p")) {
            if (!info.text.empty()) info.text += '\n';
            info.text += Paragraph(p).text();
        }
    }
    return info;
}

TextStyle TextRun::style() const noexcept {
    pugi::xml_node c = m_node.child("w:rPr").child("w:color");
    return TextStyle{
        .bold = is_bold(),
        .italic = is_italic(),
        .underline = is_underline(),
        .strikethrough = is_strikethrough(),
        .vert_align = vertical_align(),
        .font_size_pt = font_size(),
        .color_hex = std::string(color()),
        .theme_color = theme_color(),
        .theme_shade = c ? std::string(c.attribute("w:themeShade").value()) : std::string{},
        .theme_tint = c ? std::string(c.attribute("w:themeTint").value()) : std::string{},
        .font_family = std::string(font_family()),
        .highlight_color = std::string(highlight()),
        .background_hex = std::string(background())
    };
}

void TextRun::set_style(const TextStyle& style) {
    set_bold(style.bold);
    set_italic(style.italic);
    set_underline(style.underline);
    set_strikethrough(style.strikethrough);
    set_vertical_align(style.vert_align);
    if (style.font_size_pt > 0.0) set_font_size(style.font_size_pt);
    if (!style.color_hex.empty()) set_color(style.color_hex);
    if (style.theme_color != ThemeColor::None) {
        set_theme_color(style.theme_color, style.theme_shade, style.theme_tint);
    }
    if (!style.font_family.empty()) set_font_family(style.font_family);
    if (!style.highlight_color.empty()) set_highlight(style.highlight_color);
    if (!style.background_hex.empty()) set_background(style.background_hex);
}

// ============================================================================
// Реализация TextBox
// ============================================================================

std::string TextBox::text() const {
    if (!m_content_node) return {};
    std::string result;
    bool first = true;
    for (pugi::xml_node p : m_content_node.children("w:p")) {
        if (!first) result += '\n';
        result += Paragraph(p).text();
        first = false;
    }
    return result;
}

std::vector<Paragraph> TextBox::paragraphs() const {
    std::vector<Paragraph> result;
    if (!m_content_node) return result;
    for (pugi::xml_node p : m_content_node.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph TextBox::add_paragraph(std::string_view text, const TextStyle& style) {
    if (!m_content_node) return Paragraph(pugi::xml_node{});
    pugi::xml_node p = m_content_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

std::vector<Table> TextBox::tables() const {
    std::vector<Table> result;
    if (!m_content_node) return result;
    for (pugi::xml_node tbl : m_content_node.children("w:tbl")) {
        result.emplace_back(tbl);
    }
    return result;
}

Table TextBox::add_table(size_t rows, size_t cols) {
    if (!m_content_node) return Table(pugi::xml_node{});
    pugi::xml_node tbl_node = m_content_node.append_child("w:tbl");
    pugi::xml_node tblPr = tbl_node.append_child("w:tblPr");
    pugi::xml_node tblBorders = tblPr.append_child("w:tblBorders");
    for (const char* border_name : {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"}) {
        pugi::xml_node b = tblBorders.append_child(border_name);
        b.append_attribute("w:val") = "single";
        b.append_attribute("w:sz") = "4";
        b.append_attribute("w:space") = "0";
        b.append_attribute("w:color") = "auto";
    }

    Table tbl(tbl_node);
    for (size_t r = 0; r < rows; ++r) {
        TableRow row = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) {
            row.add_cell();
        }
    }
    return tbl;
}

// ============================================================================
// Реализация Equation (Office Math ML)
// ============================================================================

Equation& Equation::add_text(std::string_view text) {
    if (!m_node) return *this;
    pugi::xml_node r = m_node.append_child("m:r");
    pugi::xml_node t = r.append_child("m:t");
    t.text().set(std::string(text).c_str());
    return *this;
}

Equation& Equation::add_fraction(std::string_view numerator, std::string_view denominator) {
    if (!m_node) return *this;
    pugi::xml_node f = m_node.append_child("m:f");
    f.append_child("m:fPr");

    pugi::xml_node num = f.append_child("m:num");
    num.append_child("m:r").append_child("m:t").text().set(std::string(numerator).c_str());

    pugi::xml_node den = f.append_child("m:den");
    den.append_child("m:r").append_child("m:t").text().set(std::string(denominator).c_str());
    return *this;
}

Equation& Equation::add_radical(std::string_view base, std::string_view degree) {
    if (!m_node) return *this;
    pugi::xml_node rad = m_node.append_child("m:rad");
    pugi::xml_node radPr = rad.append_child("m:radPr");

    pugi::xml_node deg = rad.append_child("m:deg");
    if (degree.empty()) {
        radPr.append_child("m:degHide").append_attribute("m:val") = "1";
    } else {
        deg.append_child("m:r").append_child("m:t").text().set(std::string(degree).c_str());
    }

    pugi::xml_node e = rad.append_child("m:e");
    e.append_child("m:r").append_child("m:t").text().set(std::string(base).c_str());
    return *this;
}

Equation& Equation::add_superscript(std::string_view base, std::string_view exponent) {
    if (!m_node) return *this;
    pugi::xml_node sSup = m_node.append_child("m:sSup");
    sSup.append_child("m:sSupPr");
    sSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(base).c_str());
    sSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(std::string(exponent).c_str());
    return *this;
}

Equation& Equation::add_subscript(std::string_view base, std::string_view subscript) {
    if (!m_node) return *this;
    pugi::xml_node sSub = m_node.append_child("m:sSub");
    sSub.append_child("m:sSubPr");
    sSub.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(base).c_str());
    sSub.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(std::string(subscript).c_str());
    return *this;
}

Equation& Equation::add_sub_superscript(std::string_view base, std::string_view subscript, std::string_view exponent) {
    if (!m_node) return *this;
    pugi::xml_node sSubSup = m_node.append_child("m:sSubSup");
    sSubSup.append_child("m:sSubSupPr");
    sSubSup.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(base).c_str());
    sSubSup.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(std::string(subscript).c_str());
    sSubSup.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(std::string(exponent).c_str());
    return *this;
}

Equation& Equation::add_parentheses(std::string_view expression) {
    if (!m_node) return *this;
    pugi::xml_node d = m_node.append_child("m:d");
    pugi::xml_node dPr = d.append_child("m:dPr");
    dPr.append_child("m:begChr").append_attribute("m:val") = "(";
    dPr.append_child("m:endChr").append_attribute("m:val") = ")";
    d.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(expression).c_str());
    return *this;
}

Equation& Equation::add_integral(std::string_view lower_limit, std::string_view upper_limit, std::string_view integrand) {
    if (!m_node) return *this;
    pugi::xml_node nary = m_node.append_child("m:nary");
    pugi::xml_node naryPr = nary.append_child("m:naryPr");
    naryPr.append_child("m:chr").append_attribute("m:val") = "∫";
    naryPr.append_child("m:limLoc").append_attribute("m:val") = "subSup";

    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(std::string(lower_limit).c_str());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(std::string(upper_limit).c_str());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(integrand).c_str());
    return *this;
}

Equation& Equation::add_summation(std::string_view lower_limit, std::string_view upper_limit, std::string_view term) {
    if (!m_node) return *this;
    pugi::xml_node nary = m_node.append_child("m:nary");
    pugi::xml_node naryPr = nary.append_child("m:naryPr");
    naryPr.append_child("m:chr").append_attribute("m:val") = "∑";
    naryPr.append_child("m:limLoc").append_attribute("m:val") = "undOvr";

    nary.append_child("m:sub").append_child("m:r").append_child("m:t").text().set(std::string(lower_limit).c_str());
    nary.append_child("m:sup").append_child("m:r").append_child("m:t").text().set(std::string(upper_limit).c_str());
    nary.append_child("m:e").append_child("m:r").append_child("m:t").text().set(std::string(term).c_str());
    return *this;
}

Equation& Equation::add_matrix(size_t rows, size_t cols, const std::vector<std::string>& cells) {
    if (!m_node || rows == 0 || cols == 0) return *this;
    pugi::xml_node m = m_node.append_child("m:m");
    m.append_child("m:mPr");

    size_t idx = 0;
    for (size_t r = 0; r < rows; ++r) {
        pugi::xml_node mr = m.append_child("m:mr");
        for (size_t c = 0; c < cols; ++c) {
            pugi::xml_node e = mr.append_child("m:e");
            std::string val = (idx < cells.size()) ? cells[idx] : "";
            e.append_child("m:r").append_child("m:t").text().set(val.c_str());
            ++idx;
        }
    }
    return *this;
}

std::string Equation::to_text() const {
    if (!m_node) return {};
    std::string result;
    for (auto xpath_t : m_node.select_nodes(".//m:t")) {
        result += xpath_t.node().child_value();
    }
    return result;
}

std::string Equation::raw_xml() const {
    if (!m_node) return {};
    XmlMemoryWriter writer;
    m_node.print(writer, "", pugi::format_raw, pugi::encoding_utf8);
    return std::string(writer.buffer.data(), writer.buffer.size());
}

// ============================================================================
// Реализация Paragraph
// ============================================================================

std::string Paragraph::text() const {
    std::string result;
    auto append_run = [&](pugi::xml_node r) {
        for (pugi::xml_node child : r.children()) {
            std::string_view name = child.name();
            if (name == "w:t") {
                result += child.child_value();
            } else if (name == "w:tab") {
                result += '\t';
            } else if (name == "w:br" || name == "w:cr") {
                result += '\n';
            } else if (name == "w:sym") {
                result += "[sym]";
            }
        }
    };

    for (pugi::xml_node child : m_node.children()) {
        std::string_view name = child.name();
        if (name == "w:r") {
            append_run(child);
        } else if (name == "w:hyperlink" || name == "w:fldSimple") {
            for (pugi::xml_node r : child.children("w:r")) {
                append_run(r);
            }
        } else if (name == "m:oMath") {
            result += Equation(child).to_text();
        } else if (name == "m:oMathPara") {
            for (pugi::xml_node eq : child.children("m:oMath")) {
                result += Equation(eq).to_text();
            }
        }
    }
    return result;
}

std::vector<TextRun> Paragraph::runs() const {
    std::vector<TextRun> result;
    for (pugi::xml_node child : m_node.children()) {
        std::string_view name = child.name();
        if (name == "w:r") {
            result.emplace_back(child);
        } else if (name == "w:hyperlink" || name == "w:fldSimple") {
            for (pugi::xml_node r : child.children("w:r")) {
                result.emplace_back(r);
            }
        }
    }
    return result;
}

TextRun Paragraph::add_run(std::string_view text, const TextStyle& style) {
    pugi::xml_node r = m_node.append_child("w:r");
    TextRun run(r);
    run.set_style(style);
    if (!text.empty()) {
        run.set_text(text);
    }
    return run;
}

bool Paragraph::remove_run(const TextRun& run) {
    return m_node.remove_child(run.raw_node());
}

void Paragraph::set_text(std::string_view text, const TextStyle& style) {
    while (pugi::xml_node r = m_node.child("w:r")) {
        m_node.remove_child(r);
    }
    add_run(text, style);
}

Alignment Paragraph::alignment() const noexcept {
    pugi::xml_node jc = m_node.child("w:pPr").child("w:jc");
    if (!jc) return Alignment::Left;

    std::string_view val = jc.attribute("w:val").value();
    if (val == "center") return Alignment::Center;
    if (val == "right" || val == "end") return Alignment::Right;
    if (val == "both" || val == "distribute") return Alignment::Justify;
    return Alignment::Left;
}

void Paragraph::set_alignment(Alignment align) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node jc = ensure_child(pPr, "w:jc");
    const char* val = "left";
    switch (align) {
        case Alignment::Center:  val = "center"; break;
        case Alignment::Right:   val = "right"; break;
        case Alignment::Justify: val = "both"; break;
        case Alignment::Left:    val = "left"; break;
    }
    ensure_attr(jc, "w:val").set_value(val);
}

int Paragraph::heading_level() const noexcept {
    pugi::xml_node pStyle = m_node.child("w:pPr").child("w:pStyle");
    if (!pStyle) return 0;
    std::string_view val = pStyle.attribute("w:val").value();
    if (val.starts_with("Heading") && val.size() == 8) {
        char c = val.back();
        if (c >= '1' && c <= '6') return c - '0';
    }
    return 0;
}

void Paragraph::set_heading_level(int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (level <= 0 || level > 6) {
        pPr.remove_child("w:pStyle");
        return;
    }
    std::string style_id = "Heading" + std::to_string(level);
    ensure_attr(ensure_child(pPr, "w:pStyle"), "w:val").set_value(style_id.c_str());

    static constexpr double heading_sizes[] = {0.0, 20.0, 16.0, 14.0, 12.0, 11.0, 10.0};
    for (auto& r : runs()) {
        r.set_bold(true);
        if (r.font_size() == 0.0) {
            r.set_font_size(heading_sizes[level]);
        }
    }
}

ListType Paragraph::list_type() const noexcept {
    pugi::xml_node numId = m_node.child("w:pPr").child("w:numPr").child("w:numId");
    if (!numId) return ListType::None;
    int id = numId.attribute("w:val").as_int(0);
    if (id == 1) return ListType::Bulleted;
    if (id >= 2) return ListType::Numbered;
    return ListType::None;
}

int Paragraph::list_level() const noexcept {
    pugi::xml_node ilvl = m_node.child("w:pPr").child("w:numPr").child("w:ilvl");
    return ilvl ? ilvl.attribute("w:val").as_int(0) : 0;
}

void Paragraph::set_list(ListType type, int level) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (type == ListType::None) {
        pPr.remove_child("w:numPr");
        return;
    }
    level = std::clamp(level, 0, 8);
    pugi::xml_node numPr = ensure_child(pPr, "w:numPr");
    ensure_attr(ensure_child(numPr, "w:ilvl"), "w:val").set_value(std::to_string(level).c_str());
    int num_id = (type == ListType::Bulleted) ? 1 : 2;
    ensure_attr(ensure_child(numPr, "w:numId"), "w:val").set_value(std::to_string(num_id).c_str());
}

TextRun Paragraph::add_shape(const ShapeInfo& shape) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node pict = r.append_child("w:pict");

    const char* tag_name = "v:rect";
    switch (shape.type) {
        case ShapeType::RoundedRectangle: tag_name = "v:roundrect"; break;
        case ShapeType::Ellipse:          tag_name = "v:oval"; break;
        case ShapeType::Line:             tag_name = "v:line"; break;
        case ShapeType::Rectangle:        tag_name = "v:rect"; break;
    }

    pugi::xml_node vshape = pict.append_child(tag_name);
    std::string style_str = "width:" + std::to_string(static_cast<int>(std::lround(shape.width_pt))) +
                            "pt;height:" + std::to_string(static_cast<int>(std::lround(shape.height_pt))) +
                            "pt;mso-position-horizontal:center";
    vshape.append_attribute("style") = style_str.c_str();

    if (shape.type == ShapeType::Line) {
        std::string to_str = std::to_string(static_cast<int>(std::lround(shape.width_pt))) + "pt,0pt";
        vshape.append_attribute("from") = "0pt,0pt";
        vshape.append_attribute("to") = to_str.c_str();
    } else if (!shape.fill_color_hex.empty()) {
        std::string fill = shape.fill_color_hex.front() == '#' ? shape.fill_color_hex : ("#" + shape.fill_color_hex);
        vshape.append_attribute("fillcolor") = fill.c_str();
    } else {
        vshape.append_attribute("filled") = "f";
    }

    if (!shape.stroke_color_hex.empty()) {
        std::string stroke = shape.stroke_color_hex.front() == '#' ? shape.stroke_color_hex : ("#" + shape.stroke_color_hex);
        vshape.append_attribute("strokecolor") = stroke.c_str();
    }
    if (shape.stroke_weight_pt > 0.0) {
        std::string w = std::to_string(shape.stroke_weight_pt) + "pt";
        vshape.append_attribute("strokeweight") = w.c_str();
    }

    if (!shape.text.empty() && shape.type != ShapeType::Line) {
        pugi::xml_node textbox = vshape.append_child("v:textbox");
        pugi::xml_node content = textbox.append_child("w:txbxContent");
        Paragraph inner_p(content.append_child("w:p"));
        inner_p.set_alignment(Alignment::Center);
        inner_p.add_run(shape.text, {.bold = true});
    }

    return TextRun(r);
}

TextBox Paragraph::add_text_box(const TextBoxOptions& options) {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node pict = r.append_child("w:pict");

    const char* tag_name = options.rounded_corners ? "v:roundrect" : "v:rect";
    pugi::xml_node shape = pict.append_child(tag_name);

    std::string style_str = "width:" + std::to_string(static_cast<int>(std::lround(options.width_pt))) +
                            "pt;height:" + std::to_string(static_cast<int>(std::lround(options.height_pt))) +
                            "pt;mso-position-horizontal:center";
    shape.append_attribute("style") = style_str.c_str();

    std::string fill = options.fill_color_hex;
    if (!fill.empty() && fill.front() != '#') fill = "#" + fill;
    shape.append_attribute("fillcolor") = fill.c_str();

    std::string stroke = options.border_color_hex;
    if (!stroke.empty() && stroke.front() != '#') stroke = "#" + stroke;
    shape.append_attribute("strokecolor") = stroke.c_str();

    std::string w = std::to_string(options.border_size_pt) + "pt";
    shape.append_attribute("strokeweight") = w.c_str();

    pugi::xml_node textbox = shape.append_child("v:textbox");
    if (options.internal_margin_pt > 0.0) {
        std::string m = std::to_string(options.internal_margin_pt) + "pt";
        textbox.append_attribute("inset") = (m + "," + m + "," + m + "," + m).c_str();
    }
    pugi::xml_node content = textbox.append_child("w:txbxContent");
    return TextBox(shape, content);
}

std::vector<TextBox> Paragraph::text_boxes() const {
    std::vector<TextBox> list;
    for (auto shape_xpath : m_node.select_nodes(".//w:pict//v:textbox/..")) {
        pugi::xml_node shape = shape_xpath.node();
        pugi::xml_node content = shape.child("v:textbox").child("w:txbxContent");
        if (content) {
            list.emplace_back(shape, content);
        }
    }
    return list;
}

Equation Paragraph::add_equation() {
    pugi::xml_node oMath = m_node.append_child("m:oMath");
    return Equation(oMath);
}

std::vector<Equation> Paragraph::equations() const {
    std::vector<Equation> list;
    for (pugi::xml_node eq : m_node.children("m:oMath")) {
        list.emplace_back(eq);
    }
    for (pugi::xml_node para : m_node.children("m:oMathPara")) {
        for (pugi::xml_node eq : para.children("m:oMath")) {
            list.emplace_back(eq);
        }
    }
    return list;
}

TextRun Paragraph::add_symbol(Symbol sym, const TextStyle& style) {
    return add_run(symbol_to_utf8(sym), style);
}

TextRun Paragraph::add_symbol(std::string_view font_name, std::string_view char_hex, const TextStyle& style) {
    pugi::xml_node r = m_node.append_child("w:r");
    TextRun run(r);
    run.set_style(style);
    run.set_symbol(font_name, char_hex);
    return run;
}

std::vector<ImageInfo> Paragraph::images() const {
    std::vector<ImageInfo> result;
    for (const auto& r : runs()) {
        if (r.has_image()) {
            result.push_back(r.image_info());
        }
    }
    return result;
}

std::vector<ShapeInfo> Paragraph::shapes() const {
    std::vector<ShapeInfo> result;
    for (const auto& r : runs()) {
        if (r.has_shape()) {
            result.push_back(r.shape_info());
        }
    }
    return result;
}

std::vector<ChartInfo> Paragraph::charts() const {
    std::vector<ChartInfo> result;
    for (const auto& r : runs()) {
        if (r.has_chart()) {
            result.push_back(r.chart_info());
        }
    }
    return result;
}

void Paragraph::set_spacing(double before_pt, double after_pt, double line_multiplier) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node spacing = ensure_child(pPr, "w:spacing");

    int before_twips = static_cast<int>(std::lround(before_pt * 20.0));
    int after_twips = static_cast<int>(std::lround(after_pt * 20.0));
    int line_val = static_cast<int>(std::lround(line_multiplier * 240.0));

    ensure_attr(spacing, "w:before").set_value(std::to_string(before_twips).c_str());
    ensure_attr(spacing, "w:after").set_value(std::to_string(after_twips).c_str());
    ensure_attr(spacing, "w:line").set_value(std::to_string(line_val).c_str());
    ensure_attr(spacing, "w:lineRule").set_value("auto");
}

void Paragraph::set_line_spacing(double value, LineSpacingRule rule) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node spacing = ensure_child(pPr, "w:spacing");

    if (rule == LineSpacingRule::Multiple) {
        int line_val = static_cast<int>(std::lround(value * 240.0));
        ensure_attr(spacing, "w:line").set_value(std::to_string(line_val).c_str());
        ensure_attr(spacing, "w:lineRule").set_value("auto");
    } else {
        int twips = static_cast<int>(std::lround(value * 20.0));
        ensure_attr(spacing, "w:line").set_value(std::to_string(twips).c_str());
        const char* r_str = (rule == LineSpacingRule::Exact) ? "exact" : "atLeast";
        ensure_attr(spacing, "w:lineRule").set_value(r_str);
    }
}

void Paragraph::set_shading(std::string_view hex_color, ThemeColor theme_color) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    if (hex_color.empty() && theme_color == ThemeColor::None) {
        pPr.remove_child("w:shd");
        return;
    }
    pugi::xml_node shd = ensure_child(pPr, "w:shd");
    ensure_attr(shd, "w:val").set_value("clear");
    ensure_attr(shd, "w:color").set_value("auto");
    if (!hex_color.empty()) {
        if (hex_color.front() == '#') hex_color.remove_prefix(1);
        ensure_attr(shd, "w:fill").set_value(std::string(hex_color).c_str());
    }
    if (theme_color != ThemeColor::None) {
        ensure_attr(shd, "w:themeFill").set_value(theme_color_to_string(theme_color));
    }
}

void Paragraph::set_border(BorderPosition pos, const Border& border) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node pBdr = ensure_child(pPr, "w:pBdr");
    const char* tag = border_pos_to_tag(pos);
    pugi::xml_node b = ensure_child(pBdr, tag);

    if (border.style == BorderStyle::None) {
        ensure_attr(b, "w:val").set_value("none");
        b.remove_attribute("w:sz");
        b.remove_attribute("w:space");
        b.remove_attribute("w:color");
        return;
    }

    int sz_val = std::max(1, static_cast<int>(std::lround(border.size_pt * 8.0)));
    if (border.style == BorderStyle::Thick && sz_val < 16) {
        sz_val = 16;
    }
    int space_val = static_cast<int>(std::lround(border.space_pt));

    ensure_attr(b, "w:val").set_value(border_style_to_string(border.style));
    ensure_attr(b, "w:sz").set_value(std::to_string(sz_val).c_str());
    ensure_attr(b, "w:space").set_value(std::to_string(space_val).c_str());

    std::string color = border.color_hex;
    if (!color.empty() && color.front() == '#') color.erase(0, 1);
    ensure_attr(b, "w:color").set_value(color.empty() ? "auto" : color.c_str());
}

void Paragraph::clear_borders() {
    if (pugi::xml_node pPr = m_node.child("w:pPr")) {
        pPr.remove_child("w:pBdr");
    }
}

void Paragraph::add_page_break() {
    pugi::xml_node r = m_node.append_child("w:r");
    pugi::xml_node br = r.append_child("w:br");
    br.append_attribute("w:type") = "page";
}

std::vector<HyperlinkInfo> Paragraph::hyperlinks() const {
    std::vector<HyperlinkInfo> list;
    for (pugi::xml_node hl : m_node.children("w:hyperlink")) {
        HyperlinkInfo info;
        info.relationship_id = hl.attribute("r:id").value();
        for (pugi::xml_node r : hl.children("w:r")) {
            pugi::xml_node t = r.child("w:t");
            if (t) info.text += t.child_value();
        }
        list.push_back(std::move(info));
    }
    return list;
}

TextRun Paragraph::add_page_number(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    fld.append_attribute("w:instr") = "PAGE";
    pugi::xml_node r = fld.append_child("w:r");
    TextRun run(r);
    run.set_style(style);
    pugi::xml_node t = r.append_child("w:t");
    t.text().set("1");
    return run;
}

TextRun Paragraph::add_total_pages(const TextStyle& style) {
    pugi::xml_node fld = m_node.append_child("w:fldSimple");
    fld.append_attribute("w:instr") = "NUMPAGES";
    pugi::xml_node r = fld.append_child("w:r");
    TextRun run(r);
    run.set_style(style);
    pugi::xml_node t = r.append_child("w:t");
    t.text().set("1");
    return run;
}

void Paragraph::add_page_number_fields(std::string_view prefix,
                                       std::string_view infix,
                                       std::string_view suffix,
                                       const TextStyle& style) {
    if (!prefix.empty()) {
        add_run(prefix, style);
    }
    add_page_number(style);
    if (!infix.empty()) {
        add_run(infix, style);
        add_total_pages(style);
    }
    if (!suffix.empty()) {
        add_run(suffix, style);
    }
}

void Paragraph::set_indent(double left_pt, double right_pt, double first_line_pt) {
    pugi::xml_node pPr = ensure_pPr(m_node);
    pugi::xml_node ind = ensure_child(pPr, "w:ind");

    int left_twips = static_cast<int>(std::lround(left_pt * 20.0));
    int right_twips = static_cast<int>(std::lround(right_pt * 20.0));
    int first_twips = static_cast<int>(std::lround(first_line_pt * 20.0));

    ensure_attr(ind, "w:left").set_value(std::to_string(left_twips).c_str());
    ensure_attr(ind, "w:right").set_value(std::to_string(right_twips).c_str());
    ensure_attr(ind, "w:firstLine").set_value(std::to_string(first_twips).c_str());
}

// ============================================================================
// Реализация TableCell, TableRow, Table
// ============================================================================

std::string TableCell::text() const {
    std::string result;
    bool first = true;
    for (pugi::xml_node p : m_node.children("w:p")) {
        if (!first) result += '\n';
        result += Paragraph(p).text();
        first = false;
    }
    return result;
}

void TableCell::set_text(std::string_view text, const TextStyle& style) {
    while (pugi::xml_node p = m_node.child("w:p")) {
        m_node.remove_child(p);
    }
    add_paragraph(text, style);
}

std::vector<Paragraph> TableCell::paragraphs() const {
    std::vector<Paragraph> result;
    for (pugi::xml_node p : m_node.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph TableCell::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

std::vector<TableCell> TableRow::cells() const {
    std::vector<TableCell> result;
    for (pugi::xml_node tc : m_node.children("w:tc")) {
        result.emplace_back(tc);
    }
    return result;
}

TableCell TableRow::add_cell(std::string_view text, const TextStyle& style) {
    pugi::xml_node tc = m_node.append_child("w:tc");
    pugi::xml_node tcPr = tc.append_child("w:tcPr");
    pugi::xml_node tcW = tcPr.append_child("w:tcW");
    tcW.append_attribute("w:w") = "2400";
    tcW.append_attribute("w:type") = "dxa";

    TableCell cell(tc);
    cell.add_paragraph(text, style);
    return cell;
}

std::vector<TableRow> Table::rows() const {
    std::vector<TableRow> result;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        result.emplace_back(tr);
    }
    return result;
}

TableRow Table::add_row() {
    return TableRow(m_node.append_child("w:tr"));
}

size_t Table::row_count() const noexcept {
    size_t count = 0;
    for (auto _ : m_node.children("w:tr")) {
        (void)_;
        ++count;
    }
    return count;
}

TableCell Table::cell(size_t row_idx, size_t col_idx) const {
    size_t r = 0;
    for (pugi::xml_node tr : m_node.children("w:tr")) {
        if (r == row_idx) {
            size_t c = 0;
            for (pugi::xml_node tc : tr.children("w:tc")) {
                if (c == col_idx) {
                    return TableCell(tc);
                }
                ++c;
            }
            break;
        }
        ++r;
    }
    return TableCell(pugi::xml_node{});
}

// ============================================================================
// Реализация HeaderFooter
// ============================================================================

std::string HeaderFooter::text() const {
    std::string result;
    for (pugi::xml_node child : m_node.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            result += Paragraph(child).text();
            result += '\n';
        } else if (name == "w:tbl") {
            Table tbl(child);
            for (const auto& row : tbl.rows()) {
                bool first_cell = true;
                for (const auto& cell : row.cells()) {
                    if (!first_cell) result += '\t';
                    result += cell.text();
                    first_cell = false;
                }
                result += '\n';
            }
        }
    }
    return result;
}

void HeaderFooter::clear() {
    while (pugi::xml_node child = m_node.first_child()) {
        m_node.remove_child(child);
    }
}

std::vector<Paragraph> HeaderFooter::paragraphs() const {
    std::vector<Paragraph> result;
    for (pugi::xml_node p : m_node.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph HeaderFooter::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_node.append_child("w:p");
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

std::vector<Table> HeaderFooter::tables() const {
    std::vector<Table> result;
    for (pugi::xml_node tbl : m_node.children("w:tbl")) {
        result.emplace_back(tbl);
    }
    return result;
}

Table HeaderFooter::add_table(size_t rows, size_t cols) {
    pugi::xml_node tbl_node = m_node.append_child("w:tbl");
    pugi::xml_node tblPr = tbl_node.append_child("w:tblPr");
    pugi::xml_node tblBorders = tblPr.append_child("w:tblBorders");
    for (const char* border_name : {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"}) {
        pugi::xml_node b = tblBorders.append_child(border_name);
        b.append_attribute("w:val") = "none";
        b.append_attribute("w:sz") = "0";
        b.append_attribute("w:space") = "0";
        b.append_attribute("w:color") = "auto";
    }

    Table tbl(tbl_node);
    for (size_t r = 0; r < rows; ++r) {
        TableRow row = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) {
            row.add_cell();
        }
    }
    return tbl;
}

Paragraph HeaderFooter::add_page_number(Alignment align,
                                        std::string_view prefix,
                                        std::string_view infix,
                                        std::string_view suffix,
                                        const TextStyle& style) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_page_number_fields(prefix, infix, suffix, style);
    return p;
}

// ============================================================================
// Реализация Document
// ============================================================================

void Document::set_error(ErrorCode code, std::string_view msg, std::string_view target, int sys_code) const {
    m_last_error_info.code = code;
    m_last_error_info.message = std::string(msg);
    m_last_error_info.target_path = std::string(target);
    m_last_error_info.system_code = sys_code;
}

void Document::ensure_namespaces() {
    pugi::xml_node doc_node = m_doc.child("w:document");
    if (!doc_node) return;
    ensure_attr(doc_node, "xmlns:w").set_value("http://schemas.openxmlformats.org/wordprocessingml/2006/main");
    ensure_attr(doc_node, "xmlns:r").set_value("http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    ensure_attr(doc_node, "xmlns:wp").set_value("http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    ensure_attr(doc_node, "xmlns:a").set_value("http://schemas.openxmlformats.org/drawingml/2006/main");
    ensure_attr(doc_node, "xmlns:pic").set_value("http://schemas.openxmlformats.org/drawingml/2006/picture");
    ensure_attr(doc_node, "xmlns:c").set_value("http://schemas.openxmlformats.org/drawingml/2006/chart");
    ensure_attr(doc_node, "xmlns:v").set_value("urn:schemas-microsoft-com:vml");
    ensure_attr(doc_node, "xmlns:m").set_value("http://schemas.openxmlformats.org/officeDocument/2006/math");
}

void Document::create_empty() {
    m_doc.reset();
    m_source_path.clear();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_header_footers.clear();
    m_known_rels.clear();
    m_next_docpr_id = 100;
    m_last_error_info = {};

    auto decl = m_doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node doc_node = m_doc.append_child("w:document");
    m_body = doc_node.append_child("w:body");
    ensure_namespaces();
}

void Document::clear() {
    if (!m_body) return;
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    for (pugi::xml_node child = m_body.first_child(); child; ) {
        pugi::xml_node next = child.next_sibling();
        if (std::strcmp(child.name(), "w:sectPr") != 0) {
            m_body.remove_child(child);
        }
        child = next;
    }
}

void Document::add_page_break() {
    Paragraph p = add_paragraph();
    p.add_page_break();
}

void Document::add_empty_page() {
    add_page_break();
    add_page_break();
}

void Document::add_cover_page(const CoverPageData& data) {
    set_different_first_page(true);
    switch (data.style) {
        case CoverPageStyle::Modern: {
            add_shape({
                .type = ShapeType::Rectangle,
                .width_pt = 460.0,
                .height_pt = 8.0,
                .fill_color_hex = "1F4E79",
                .stroke_color_hex = "1F4E79"
            });

            auto p_title = add_paragraph();
            p_title.set_spacing(90.0, 12.0, 1.15);
            p_title.add_run(data.title.empty() ? "Заголовок документа" : data.title, {
                .bold = true,
                .font_size_pt = 32.0,
                .color_hex = "1F4E79",
                .font_family = "Arial"
            });

            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {
                    .italic = true,
                    .font_size_pt = 15.0,
                    .color_hex = "595959",
                    .font_family = "Arial"
                });
                p_sub.set_spacing(0.0, 50.0, 1.15);
            }

            auto p_meta = add_paragraph();
            p_meta.set_spacing(100.0, 6.0, 1.25);
            p_meta.set_border(BorderPosition::Left, {
                .style = BorderStyle::Single,
                .size_pt = 3.0,
                .color_hex = "1F4E79",
                .space_pt = 12.0
            });
            p_meta.set_indent(16.0);

            if (!data.author.empty()) {
                p_meta.add_run("Автор: ", {.bold = true, .font_size_pt = 11.0, .color_hex = "1F4E79"});
                p_meta.add_run(data.author + "\n", {.font_size_pt = 11.0});
            }
            if (!data.organization.empty()) {
                p_meta.add_run("Организация: ", {.bold = true, .font_size_pt = 11.0, .color_hex = "1F4E79"});
                p_meta.add_run(data.organization + "\n", {.font_size_pt = 11.0});
            }
            if (!data.date.empty()) {
                p_meta.add_run("Дата: ", {.bold = true, .font_size_pt = 11.0, .color_hex = "1F4E79"});
                p_meta.add_run(data.date, {.font_size_pt = 11.0});
            }

            if (!data.abstract_text.empty()) {
                auto p_abs = add_paragraph();
                p_abs.set_spacing(24.0, 12.0, 1.15);
                p_abs.set_shading("F2F4F7");
                p_abs.set_indent(12.0, 12.0);
                p_abs.add_run("Аннотация: ", {.bold = true, .font_size_pt = 10.0, .color_hex = "1F4E79"});
                p_abs.add_run(data.abstract_text, {.italic = true, .font_size_pt = 10.0, .color_hex = "333333"});
            }

            add_page_break();
            break;
        }
        case CoverPageStyle::Minimalist: {
            auto p_title = add_paragraph();
            p_title.set_spacing(180.0, 12.0, 1.2);
            p_title.add_run(data.title.empty() ? "Заголовок документа" : data.title, {
                .font_size_pt = 28.0,
                .color_hex = "262626",
                .font_family = "Arial"
            });

            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {
                    .font_size_pt = 13.0,
                    .color_hex = "7F7F7F",
                    .font_family = "Arial"
                });
                p_sub.set_spacing(0.0, 140.0, 1.2);
            }

            auto p_meta = add_paragraph();
            p_meta.set_spacing(120.0, 4.0, 1.3);
            if (!data.author.empty()) p_meta.add_run(data.author + "\n", {.font_size_pt = 10.0, .color_hex = "595959"});
            if (!data.organization.empty()) p_meta.add_run(data.organization + "\n", {.font_size_pt = 10.0, .color_hex = "595959"});
            if (!data.date.empty()) p_meta.add_run(data.date, {.font_size_pt = 10.0, .color_hex = "7F7F7F"});

            add_page_break();
            break;
        }
        case CoverPageStyle::Corporate: {
            if (!data.organization.empty()) {
                auto p_org = add_paragraph(data.organization, {
                    .bold = true,
                    .font_size_pt = 12.0,
                    .color_hex = "1F4E79"
                });
                p_org.set_alignment(Alignment::Center);
                p_org.set_spacing(30.0, 20.0, 1.15);
            }

            add_shape({
                .type = ShapeType::Line,
                .width_pt = 440.0,
                .height_pt = 2.0,
                .stroke_color_hex = "1F4E79",
                .stroke_weight_pt = 2.0
            });

            auto p_title = add_paragraph();
            p_title.set_alignment(Alignment::Center);
            p_title.set_spacing(90.0, 16.0, 1.2);
            p_title.add_run(data.title.empty() ? "ОТЧЕТ О ПРОЕКТЕ" : data.title, {
                .bold = true,
                .font_size_pt = 26.0,
                .color_hex = "0D233A",
                .font_family = "Arial"
            });

            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {
                    .italic = true,
                    .font_size_pt = 14.0,
                    .color_hex = "595959"
                });
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 50.0, 1.15);
            }

            auto tbl = add_table(3, 2);
            tbl.cell(0, 0).set_text("Автор:", {.bold = true, .font_size_pt = 10.0});
            tbl.cell(0, 1).set_text(data.author.empty() ? "-" : data.author, {.font_size_pt = 10.0});
            tbl.cell(1, 0).set_text("Организация:", {.bold = true, .font_size_pt = 10.0});
            tbl.cell(1, 1).set_text(data.organization.empty() ? "-" : data.organization, {.font_size_pt = 10.0});
            tbl.cell(2, 0).set_text("Дата:", {.bold = true, .font_size_pt = 10.0});
            tbl.cell(2, 1).set_text(data.date.empty() ? "-" : data.date, {.font_size_pt = 10.0});

            add_page_break();
            break;
        }
        case CoverPageStyle::Elegant: {
            auto p_top_line = add_paragraph();
            p_top_line.set_spacing(50.0, 10.0);
            p_top_line.set_border(BorderPosition::Bottom, {
                .style = BorderStyle::Double,
                .size_pt = 1.5,
                .color_hex = "333333"
            });

            auto p_title = add_paragraph();
            p_title.set_alignment(Alignment::Center);
            p_title.set_spacing(110.0, 16.0, 1.25);
            p_title.add_run(data.title.empty() ? "НАУЧНЫЙ ТРУД" : data.title, {
                .bold = true,
                .font_size_pt = 26.0,
                .color_hex = "1A1A1A",
                .font_family = "Times New Roman"
            });

            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {
                    .italic = true,
                    .font_size_pt = 15.0,
                    .color_hex = "4D4D4D",
                    .font_family = "Times New Roman"
                });
                p_sub.set_alignment(Alignment::Center);
                p_sub.set_spacing(0.0, 120.0, 1.2);
            }

            auto p_meta = add_paragraph();
            p_meta.set_alignment(Alignment::Center);
            p_meta.set_spacing(90.0, 4.0, 1.3);
            if (!data.author.empty()) p_meta.add_run(data.author + "\n", {.font_size_pt = 12.0, .font_family = "Times New Roman"});
            if (!data.organization.empty()) p_meta.add_run(data.organization + "\n", {.italic = true, .font_size_pt = 11.0, .font_family = "Times New Roman"});
            if (!data.date.empty()) p_meta.add_run(data.date, {.font_size_pt = 11.0, .font_family = "Times New Roman"});

            auto p_bot_line = add_paragraph();
            p_bot_line.set_spacing(40.0, 10.0);
            p_bot_line.set_border(BorderPosition::Top, {
                .style = BorderStyle::Double,
                .size_pt = 1.5,
                .color_hex = "333333"
            });

            add_page_break();
            break;
        }
        case CoverPageStyle::Technical: {
            auto p_hdr = add_paragraph("ТЕХНИЧЕСКАЯ СПЕЦИФИКАЦИЯ", {
                .bold = true,
                .font_size_pt = 9.0,
                .color_hex = "595959"
            });
            p_hdr.set_spacing(30.0, 10.0);

            auto p_title = add_paragraph();
            p_title.set_spacing(50.0, 10.0, 1.15);
            p_title.add_run(data.title.empty() ? "Техническое задание" : data.title, {
                .bold = true,
                .font_size_pt = 24.0,
                .color_hex = "2E75B5",
                .font_family = "Arial"
            });

            if (!data.subtitle.empty()) {
                auto p_sub = add_paragraph(data.subtitle, {
                    .font_size_pt = 13.0,
                    .color_hex = "595959",
                    .font_family = "Arial"
                });
                p_sub.set_spacing(0.0, 30.0);
            }

            auto p_box = add_paragraph();
            p_box.set_spacing(20.0, 20.0, 1.25);
            p_box.set_shading("F2F2F2");
            p_box.set_border(BorderPosition::Left, {
                .style = BorderStyle::Thick,
                .size_pt = 3.0,
                .color_hex = "2E75B5",
                .space_pt = 10.0
            });
            p_box.set_indent(12.0, 12.0);

            p_box.add_run("РЕКВИЗИТЫ ДОКУМЕНТА\n", {.bold = true, .font_size_pt = 10.0, .color_hex = "2E75B5"});
            if (!data.author.empty()) p_box.add_run("Разработчик: " + data.author + "\n", {.font_size_pt = 9.5});
            if (!data.organization.empty()) p_box.add_run("Организация: " + data.organization + "\n", {.font_size_pt = 9.5});
            if (!data.date.empty()) p_box.add_run("Дата релиза: " + data.date + "\n", {.font_size_pt = 9.5});
            if (!data.abstract_text.empty()) {
                p_box.add_run("\nАннотация проекта:\n", {.bold = true, .font_size_pt = 9.5, .color_hex = "333333"});
                p_box.add_run(data.abstract_text, {.italic = true, .font_size_pt = 9.5, .color_hex = "444444"});
            }

            add_page_break();
            break;
        }
    }
}

bool Document::open(const std::filesystem::path& file_path) {
    m_last_error_info = {};
    std::error_code ec;
    if (!std::filesystem::exists(file_path, ec)) {
        set_error(ErrorCode::FileNotFound, "Файл не найден: " + file_path.string(), file_path.string());
        return false;
    }

    ZipReaderGuard reader(file_path);
    if (!reader.is_valid()) {
        set_error(ErrorCode::InvalidZipArchive, "Не удалось открыть архив DOCX (поврежден или неверный формат)", file_path.string());
        return false;
    }

    int index = mz_zip_reader_locate_file(reader.get(), "word/document.xml", nullptr, 0);
    if (index < 0) {
        set_error(ErrorCode::MissingDocumentXml, "В архиве отсутствует файл word/document.xml", file_path.string());
        return false;
    }

    size_t uncompressed_size = 0;
    MzHeapBuffer buffer(mz_zip_reader_extract_to_heap(reader.get(), index, &uncompressed_size, 0));
    if (!buffer) {
        set_error(ErrorCode::ZipExtractionFailed, "Ошибка распаковки word/document.xml в оперативную память", file_path.string());
        return false;
    }

    pugi::xml_parse_result result = m_doc.load_buffer(buffer.get(), uncompressed_size);
    if (!result) {
        set_error(ErrorCode::XmlParseError, "Ошибка разбора XML word/document.xml: " + std::string(result.description()), file_path.string());
        return false;
    }

    m_body = m_doc.child("w:document").child("w:body");
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "Не найден обязательный узел w:document/w:body", file_path.string());
        return false;
    }

    ensure_namespaces();
    m_media.clear();
    m_charts.clear();
    m_hyperlinks.clear();
    m_header_footers.clear();
    m_known_rels.clear();

    int r_idx = mz_zip_reader_locate_file(reader.get(), "word/_rels/document.xml.rels", nullptr, 0);
    if (r_idx >= 0) {
        size_t sz = 0;
        MzHeapBuffer r_buf(mz_zip_reader_extract_to_heap(reader.get(), r_idx, &sz, 0));
        if (r_buf) {
            pugi::xml_document rdoc;
            if (rdoc.load_buffer(r_buf.get(), sz)) {
                for (pugi::xml_node rel : rdoc.child("Relationships").children("Relationship")) {
                    m_known_rels[rel.attribute("Id").value()] = rel.attribute("Target").value();
                }
            }
        }
    }

    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (sectPr) {
        auto load_hf = [&](pugi::xml_node ref, bool is_hdr) {
            std::string_view rId = ref.attribute("r:id").value();
            std::string_view type_attr = ref.attribute("w:type").value();
            HeaderFooterType hf_type = HeaderFooterType::Default;
            if (type_attr == "first") hf_type = HeaderFooterType::FirstPage;
            else if (type_attr == "even") hf_type = HeaderFooterType::EvenPages;

            auto it = m_known_rels.find(std::string(rId));
            if (it != m_known_rels.end()) {
                std::string rel_target = it->second;
                std::string archive_file = rel_target.starts_with("word/") ? rel_target : ("word/" + rel_target);
                int idx = mz_zip_reader_locate_file(reader.get(), archive_file.c_str(), nullptr, 0);
                if (idx >= 0) {
                    size_t sz = 0;
                    MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.get(), idx, &sz, 0));
                    if (buf) {
                        HeaderFooterEntry entry;
                        entry.is_header = is_hdr;
                        entry.type = hf_type;
                        entry.rel_id = std::string(rId);
                        entry.archive_path = archive_file;
                        entry.filename = archive_file.substr(archive_file.find_last_of('/') + 1);
                        entry.xml_doc = std::make_shared<pugi::xml_document>();
                        if (entry.xml_doc->load_buffer(buf.get(), sz)) {
                            m_header_footers.push_back(std::move(entry));
                        }
                    }
                }
            }
        };

        for (pugi::xml_node ref : sectPr.children("w:headerReference")) {
            load_hf(ref, true);
        }
        for (pugi::xml_node ref : sectPr.children("w:footerReference")) {
            load_hf(ref, false);
        }
    }

    m_source_path = file_path;
    return true;
}

Header Document::header(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (entry.is_header && entry.type == type) {
            return Header(entry.xml_doc->child("w:hdr"), this);
        }
    }

    HeaderFooterEntry entry;
    entry.is_header = true;
    entry.type = type;
    size_t count = 1;
    for (const auto& e : m_header_footers) if (e.is_header) ++count;
    entry.filename = "header" + std::to_string(count) + ".xml";
    entry.archive_path = "word/" + entry.filename;
    entry.rel_id = "rIdHdr" + std::to_string(count);

    entry.xml_doc = std::make_shared<pugi::xml_document>();
    auto decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node hdr = entry.xml_doc->append_child("w:hdr");
    hdr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    hdr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    hdr.append_attribute("xmlns:wp") = "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing";
    hdr.append_attribute("xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    hdr.append_attribute("xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";
    hdr.append_attribute("xmlns:v") = "urn:schemas-microsoft-com:vml";

    m_header_footers.push_back(entry);

    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (!sectPr) sectPr = m_body.append_child("w:sectPr");

    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" :
                           (type == HeaderFooterType::EvenPages) ? "even" : "default";
    for (pugi::xml_node ref : sectPr.children("w:headerReference")) {
        if (std::strcmp(ref.attribute("w:type").value(), type_str) == 0) {
            sectPr.remove_child(ref);
            break;
        }
    }
    pugi::xml_node new_ref = sectPr.append_child("w:headerReference");
    new_ref.append_attribute("w:type") = type_str;
    new_ref.append_attribute("r:id") = entry.rel_id.c_str();

    return Header(hdr, this);
}

Footer Document::footer(HeaderFooterType type) {
    for (auto& entry : m_header_footers) {
        if (!entry.is_header && entry.type == type) {
            return Footer(entry.xml_doc->child("w:ftr"), this);
        }
    }

    HeaderFooterEntry entry;
    entry.is_header = false;
    entry.type = type;
    size_t count = 1;
    for (const auto& e : m_header_footers) if (!e.is_header) ++count;
    entry.filename = "footer" + std::to_string(count) + ".xml";
    entry.archive_path = "word/" + entry.filename;
    entry.rel_id = "rIdFtr" + std::to_string(count);

    entry.xml_doc = std::make_shared<pugi::xml_document>();
    auto decl = entry.xml_doc->prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";

    pugi::xml_node ftr = entry.xml_doc->append_child("w:ftr");
    ftr.append_attribute("xmlns:w") = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    ftr.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    ftr.append_attribute("xmlns:wp") = "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing";
    ftr.append_attribute("xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    ftr.append_attribute("xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";
    ftr.append_attribute("xmlns:v") = "urn:schemas-microsoft-com:vml";

    m_header_footers.push_back(entry);

    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (!sectPr) sectPr = m_body.append_child("w:sectPr");

    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" :
                           (type == HeaderFooterType::EvenPages) ? "even" : "default";
    for (pugi::xml_node ref : sectPr.children("w:footerReference")) {
        if (std::strcmp(ref.attribute("w:type").value(), type_str) == 0) {
            sectPr.remove_child(ref);
            break;
        }
    }
    pugi::xml_node new_ref = sectPr.append_child("w:footerReference");
    new_ref.append_attribute("w:type") = type_str;
    new_ref.append_attribute("r:id") = entry.rel_id.c_str();

    return Footer(ftr, this);
}

bool Document::has_header(HeaderFooterType type) const noexcept {
    for (const auto& e : m_header_footers) {
        if (e.is_header && e.type == type) return true;
    }
    return false;
}

bool Document::has_footer(HeaderFooterType type) const noexcept {
    for (const auto& e : m_header_footers) {
        if (!e.is_header && e.type == type) return true;
    }
    return false;
}

bool Document::remove_header(HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" :
                           (type == HeaderFooterType::EvenPages) ? "even" : "default";
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (sectPr) {
        for (pugi::xml_node ref : sectPr.children("w:headerReference")) {
            if (std::strcmp(ref.attribute("w:type").value(), type_str) == 0) {
                sectPr.remove_child(ref);
                break;
            }
        }
    }
    auto it = std::remove_if(m_header_footers.begin(), m_header_footers.end(),
        [type](const HeaderFooterEntry& e) { return e.is_header && e.type == type; });
    if (it != m_header_footers.end()) {
        m_header_footers.erase(it, m_header_footers.end());
        return true;
    }
    return false;
}

bool Document::remove_footer(HeaderFooterType type) {
    const char* type_str = (type == HeaderFooterType::FirstPage) ? "first" :
                           (type == HeaderFooterType::EvenPages) ? "even" : "default";
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (sectPr) {
        for (pugi::xml_node ref : sectPr.children("w:footerReference")) {
            if (std::strcmp(ref.attribute("w:type").value(), type_str) == 0) {
                sectPr.remove_child(ref);
                break;
            }
        }
    }
    auto it = std::remove_if(m_header_footers.begin(), m_header_footers.end(),
        [type](const HeaderFooterEntry& e) { return !e.is_header && e.type == type; });
    if (it != m_header_footers.end()) {
        m_header_footers.erase(it, m_header_footers.end());
        return true;
    }
    return false;
}

void Document::set_different_first_page(bool different) {
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (!sectPr) sectPr = m_body.append_child("w:sectPr");
    pugi::xml_node titlePg = sectPr.child("w:titlePg");
    if (different) {
        if (!titlePg) sectPr.append_child("w:titlePg");
    } else {
        if (titlePg) sectPr.remove_child(titlePg);
    }
}

bool Document::different_first_page() const noexcept {
    if (!m_body) return false;
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    return sectPr ? static_cast<bool>(sectPr.child("w:titlePg")) : false;
}

void Document::set_different_odd_even_pages(bool different) {
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    if (!sectPr) sectPr = m_body.append_child("w:sectPr");
    pugi::xml_node eo = sectPr.child("w:evenAndOddHeaders");
    if (different) {
        if (!eo) sectPr.append_child("w:evenAndOddHeaders");
    } else {
        if (eo) sectPr.remove_child(eo);
    }
}

bool Document::different_odd_even_pages() const noexcept {
    if (!m_body) return false;
    pugi::xml_node sectPr = m_body.child("w:sectPr");
    return sectPr ? static_cast<bool>(sectPr.child("w:evenAndOddHeaders")) : false;
}

bool Document::save(const std::filesystem::path& file_path) const {
    m_last_error_info = {};
    if (!m_body) {
        set_error(ErrorCode::InvalidDocumentStructure, "Документ не инициализирован (отсутствует w:body)");
        return false;
    }

    std::filesystem::path target_path = file_path.empty() ? m_source_path : file_path;
    if (target_path.empty()) {
        set_error(ErrorCode::FileNotFound, "Не указан путь для сохранения файла");
        return false;
    }

    XmlMemoryWriter xml_writer;
    xml_writer.buffer.reserve(16384);
    m_doc.save(xml_writer, "", pugi::format_raw, pugi::encoding_utf8);

    std::filesystem::path temp_path = target_path;
    temp_path += ".tmp";

    std::error_code ec;
    std::filesystem::remove(temp_path, ec);

    {
        ZipWriterGuard writer(temp_path);
        if (!writer.is_valid()) {
            set_error(ErrorCode::FileAccessDenied, "Не удалось создать временный файл: '" + temp_path.string() +
                      "'. Проверьте права доступа к директории.", temp_path.string());
            return false;
        }

        pugi::xml_document content_types_doc;
        pugi::xml_document doc_rels_doc;
        bool has_styles_in_source = false;
        bool has_numbering_in_source = false;

        if (!m_source_path.empty()) {
            ZipReaderGuard reader(m_source_path);
            if (!reader.is_valid()) {
                set_error(ErrorCode::InvalidZipArchive, "Не удалось прочитать исходный архив: " + m_source_path.string(), m_source_path.string());
                return false;
            }

            const mz_uint num_files = mz_zip_reader_get_num_files(reader.get());
            for (mz_uint i = 0; i < num_files; ++i) {
                mz_zip_archive_file_stat stat{};
                if (!mz_zip_reader_file_stat(reader.get(), i, &stat)) {
                    set_error(ErrorCode::InvalidZipArchive, "Ошибка чтения метаданных архива");
                    return false;
                }

                std::string_view fname = stat.m_filename;
                if (fname == "word/document.xml") continue;

                if (fname == "[Content_Types].xml") {
                    size_t sz = 0;
                    MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.get(), i, &sz, 0));
                    if (buf) content_types_doc.load_buffer(buf.get(), sz);
                    continue;
                }
                if (fname == "word/_rels/document.xml.rels") {
                    size_t sz = 0;
                    MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.get(), i, &sz, 0));
                    if (buf) doc_rels_doc.load_buffer(buf.get(), sz);
                    continue;
                }
                if (fname == "word/styles.xml") has_styles_in_source = true;
                if (fname == "word/numbering.xml") has_numbering_in_source = true;

                bool replaced_by_new = false;
                for (const auto& media : m_media) {
                    if (fname == media.archive_path) { replaced_by_new = true; break; }
                }
                for (const auto& chart : m_charts) {
                    if (fname == chart.archive_path) { replaced_by_new = true; break; }
                }
                for (const auto& hf : m_header_footers) {
                    if (fname == hf.archive_path) { replaced_by_new = true; break; }
                }
                if (replaced_by_new) continue;

                if (!mz_zip_writer_add_from_zip_reader(writer.get(), reader.get(), i)) {
                    set_error(ErrorCode::ZipCompressionFailed, "Ошибка прямого переноса сжатого потока: " + std::string(fname));
                    return false;
                }
            }
        } else {
            static constexpr std::string_view root_rels_xml =
                R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
                R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)"
                R"(<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>)"
                R"(</Relationships>)";

            if (!mz_zip_writer_add_mem(writer.get(), "_rels/.rels",
                                       root_rels_xml.data(), root_rels_xml.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи _rels/.rels");
                return false;
            }
        }

        if (!content_types_doc.child("Types")) {
            content_types_doc.load_string(
                R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
                R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">)"
                R"(<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>)"
                R"(<Default Extension="xml" ContentType="application/xml"/>)"
                R"(<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>)"
                R"(</Types>)");
        }
        pugi::xml_node types_node = content_types_doc.child("Types");

        if (!doc_rels_doc.child("Relationships")) {
            doc_rels_doc.load_string(
                R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
                R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"></Relationships>)");
        }
        pugi::xml_node rels_node = doc_rels_doc.child("Relationships");

        auto ensure_override = [&](const char* part_name, const char* content_type) {
            for (pugi::xml_node ov : types_node.children("Override")) {
                if (std::strcmp(ov.attribute("PartName").value(), part_name) == 0) return;
            }
            pugi::xml_node ov = types_node.append_child("Override");
            ov.append_attribute("PartName") = part_name;
            ov.append_attribute("ContentType") = content_type;
        };

        auto ensure_default_ext = [&](const char* ext, const char* content_type) {
            for (pugi::xml_node def : types_node.children("Default")) {
                if (std::strcmp(def.attribute("Extension").value(), ext) == 0) return;
            }
            pugi::xml_node def = types_node.append_child("Default");
            def.append_attribute("Extension") = ext;
            def.append_attribute("ContentType") = content_type;
        };

        auto ensure_relationship = [&](const char* id, const char* type_uri, const char* target, const char* target_mode = nullptr) {
            for (pugi::xml_node rel : rels_node.children("Relationship")) {
                if (std::strcmp(rel.attribute("Target").value(), target) == 0 ||
                    std::strcmp(rel.attribute("Id").value(), id) == 0) {
                    return;
                }
            }
            pugi::xml_node rel = rels_node.append_child("Relationship");
            rel.append_attribute("Id") = id;
            rel.append_attribute("Type") = type_uri;
            rel.append_attribute("Target") = target;
            if (target_mode) {
                rel.append_attribute("TargetMode") = target_mode;
            }
        };

        if (!has_styles_in_source) {
            if (!mz_zip_writer_add_mem(writer.get(), "word/styles.xml",
                                       kDefaultStylesXml.data(), kDefaultStylesXml.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи word/styles.xml");
                return false;
            }
        }
        ensure_override("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
        ensure_relationship("rIdStyles", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles", "styles.xml");

        if (!has_numbering_in_source) {
            if (!mz_zip_writer_add_mem(writer.get(), "word/numbering.xml",
                                       kDefaultNumberingXml.data(), kDefaultNumberingXml.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи word/numbering.xml");
                return false;
            }
        }
        ensure_override("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
        ensure_relationship("rIdNumbering", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering", "numbering.xml");

        for (const auto& media : m_media) {
            if (!mz_zip_writer_add_mem(writer.get(), media.archive_path.c_str(),
                                       media.data.data(), media.data.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи медиафайла: " + media.archive_path);
                return false;
            }
            ensure_default_ext(media.extension.c_str(), media.content_type.c_str());
            ensure_relationship(media.rel_id.c_str(),
                                "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image",
                                media.target_in_word.c_str());
        }

        for (const auto& chart : m_charts) {
            if (!mz_zip_writer_add_mem(writer.get(), chart.archive_path.c_str(),
                                       chart.xml_content.data(), chart.xml_content.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи диаграммы: " + chart.archive_path);
                return false;
            }
            ensure_override(("/" + chart.archive_path).c_str(),
                            "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
            ensure_relationship(chart.rel_id.c_str(),
                                "http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart",
                                chart.target_in_word.c_str());
        }

        for (const auto& link : m_hyperlinks) {
            ensure_relationship(link.rel_id.c_str(),
                                "http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink",
                                link.url.c_str(),
                                "External");
        }

        for (const auto& hf : m_header_footers) {
            if (!hf.xml_doc) continue;
            XmlMemoryWriter hf_writer;
            hf.xml_doc->save(hf_writer, "", pugi::format_raw, pugi::encoding_utf8);
            if (!mz_zip_writer_add_mem(writer.get(), hf.archive_path.c_str(),
                                       hf_writer.buffer.data(), hf_writer.buffer.size(), kZipCompression)) {
                set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи колонтитула: " + hf.archive_path);
                return false;
            }
            const char* ctype = hf.is_header
                ? "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"
                : "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml";
            ensure_override(("/" + hf.archive_path).c_str(), ctype);

            const char* rel_type = hf.is_header
                ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"
                : "http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer";
            ensure_relationship(hf.rel_id.c_str(), rel_type, hf.filename.c_str());
        }

        XmlMemoryWriter ct_writer;
        content_types_doc.save(ct_writer, "", pugi::format_raw, pugi::encoding_utf8);
        if (!mz_zip_writer_add_mem(writer.get(), "[Content_Types].xml",
                                   ct_writer.buffer.data(), ct_writer.buffer.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи [Content_Types].xml");
            return false;
        }

        XmlMemoryWriter rels_writer;
        doc_rels_doc.save(rels_writer, "", pugi::format_raw, pugi::encoding_utf8);
        if (!mz_zip_writer_add_mem(writer.get(), "word/_rels/document.xml.rels",
                                   rels_writer.buffer.data(), rels_writer.buffer.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи word/_rels/document.xml.rels");
            return false;
        }

        if (!mz_zip_writer_add_mem(writer.get(), "word/document.xml",
                                   xml_writer.buffer.data(), xml_writer.buffer.size(), kZipCompression)) {
            set_error(ErrorCode::ZipCompressionFailed, "Ошибка записи word/document.xml");
            return false;
        }

        if (!writer.finalize()) {
            set_error(ErrorCode::ZipFinalizationFailed, "Ошибка финализации центрального каталога ZIP");
            return false;
        }
    }

    if (std::filesystem::exists(target_path, ec)) {
        std::filesystem::remove(target_path, ec);
        if (ec) {
            set_error(ErrorCode::FileAccessDenied,
                      "Не удалось перезаписать '" + target_path.string() +
                      "': файл заблокирован другой программой (Microsoft Word или редактор).",
                      target_path.string(), ec.value());
            std::filesystem::remove(temp_path, ec);
            return false;
        }
    }

    std::filesystem::rename(temp_path, target_path, ec);
    if (ec) {
        set_error(ErrorCode::TempFileRenameFailed,
                  "Не удалось переименовать временный файл в '" + target_path.string() + "': " + ec.message(),
                  target_path.string(), ec.value());
        std::filesystem::remove(temp_path, ec);
        return false;
    }

    return true;
}

std::string Document::get_text() const {
    std::string text;
    for (pugi::xml_node child : m_body.children()) {
        std::string_view name = child.name();
        if (name == "w:p") {
            text += Paragraph(child).text();
            text += '\n';
        } else if (name == "w:tbl") {
            Table tbl(child);
            for (const auto& row : tbl.rows()) {
                bool first_cell = true;
                for (const auto& cell : row.cells()) {
                    if (!first_cell) text += '\t';
                    text += cell.text();
                    first_cell = false;
                }
                text += '\n';
            }
        }
    }
    return text;
}

std::vector<Paragraph> Document::paragraphs() const {
    std::vector<Paragraph> result;
    for (pugi::xml_node p : m_body.children("w:p")) {
        result.emplace_back(p);
    }
    return result;
}

Paragraph Document::add_paragraph(std::string_view text, const TextStyle& style) {
    pugi::xml_node sect_pr = m_body.child("w:sectPr");
    pugi::xml_node p = sect_pr ? m_body.insert_child_before("w:p", sect_pr)
                               : m_body.append_child("w:p");

    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    pugi::xml_node p = m_body.insert_child_after("w:p", target.raw_node());
    if (!p) {
        return add_paragraph(text, style);
    }
    Paragraph para(p);
    if (!text.empty()) {
        para.add_run(text, style);
    }
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) {
    return m_body.remove_child(target.raw_node());
}

TextRun Document::add_hyperlink(Paragraph target_paragraph, std::string_view text, std::string_view url, const TextStyle& style) {
    if (!target_paragraph.raw_node()) return TextRun(pugi::xml_node{});

    const std::size_t idx = m_hyperlinks.size() + 1;
    EmbeddedHyperlink link;
    link.rel_id = "rIdLink" + std::to_string(idx);
    link.url = std::string(url);
    const_cast<Document*>(this)->m_hyperlinks.push_back(link);
    const_cast<Document*>(this)->m_known_rels[link.rel_id] = link.url;

    pugi::xml_node hl = target_paragraph.raw_node().append_child("w:hyperlink");
    hl.append_attribute("r:id") = link.rel_id.c_str();
    hl.append_attribute("w:history") = "1";

    pugi::xml_node r = hl.append_child("w:r");
    TextRun run(r);

    TextStyle s = style;
    if (s.color_hex.empty() && s.theme_color == ThemeColor::None) {
        s.color_hex = "0563C1";
    }
    s.underline = true;
    run.set_style(s);
    run.set_text(text);

    return run;
}

Paragraph Document::add_hyperlink(std::string_view text, std::string_view url, const TextStyle& style, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_hyperlink(p, text, url, style);
    return p;
}

std::vector<HyperlinkInfo> Document::hyperlinks() const {
    std::vector<HyperlinkInfo> result;
    for (const auto& p : paragraphs()) {
        auto list = p.hyperlinks();
        for (auto& item : list) {
            if (auto it = m_known_rels.find(item.relationship_id); it != m_known_rels.end()) {
                item.url = it->second;
            }
            result.push_back(std::move(item));
        }
    }
    return result;
}

std::vector<Table> Document::tables() const {
    std::vector<Table> result;
    for (pugi::xml_node tbl : m_body.children("w:tbl")) {
        result.emplace_back(tbl);
    }
    return result;
}

Table Document::add_table(size_t rows, size_t cols) {
    pugi::xml_node sect_pr = m_body.child("w:sectPr");
    pugi::xml_node tbl_node = sect_pr ? m_body.insert_child_before("w:tbl", sect_pr)
                                      : m_body.append_child("w:tbl");

    pugi::xml_node tblPr = tbl_node.append_child("w:tblPr");
    pugi::xml_node tblBorders = tblPr.append_child("w:tblBorders");
    for (const char* border_name : {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"}) {
        pugi::xml_node b = tblBorders.append_child(border_name);
        b.append_attribute("w:val") = "single";
        b.append_attribute("w:sz") = "4";
        b.append_attribute("w:space") = "0";
        b.append_attribute("w:color") = "auto";
    }

    Table tbl(tbl_node);
    for (size_t r = 0; r < rows; ++r) {
        TableRow row = tbl.add_row();
        for (size_t c = 0; c < cols; ++c) {
            row.add_cell();
        }
    }
    return tbl;
}

bool Document::remove_table(const Table& target) {
    return m_body.remove_child(target.raw_node());
}

bool Document::add_image_from_memory(Paragraph target_paragraph, const void* data, size_t size_bytes,
                                     std::string_view extension, double width_px, double height_px) {
    if (!target_paragraph.raw_node() || !data || size_bytes == 0) {
        return false;
    }

    std::string ext = to_lower_ascii(extension);
    if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
    if (ext.empty()) ext = "png";

    const std::size_t idx = m_media.size() + 1;
    EmbeddedMedia media;
    media.rel_id = "rIdImg" + std::to_string(idx);
    media.extension = ext;
    media.content_type = mime_from_ext(ext);
    media.target_in_word = "media/image" + std::to_string(idx) + "." + ext;
    media.archive_path = "word/" + media.target_in_word;

    const auto* bytes = static_cast<const std::uint8_t*>(data);
    media.data.assign(bytes, bytes + size_bytes);
    m_media.push_back(media);

    const long long cx = px_to_emu(width_px);
    const long long cy = px_to_emu(height_px);
    const std::size_t docpr_id = ++m_next_docpr_id;

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node wp_inline = drawing.append_child("wp:inline");
    wp_inline.append_attribute("distT") = "0";
    wp_inline.append_attribute("distB") = "0";
    wp_inline.append_attribute("distL") = "0";
    wp_inline.append_attribute("distR") = "0";

    pugi::xml_node extent = wp_inline.append_child("wp:extent");
    extent.append_attribute("cx") = std::to_string(cx).c_str();
    extent.append_attribute("cy") = std::to_string(cy).c_str();

    pugi::xml_node docPr = wp_inline.append_child("wp:docPr");
    docPr.append_attribute("id") = std::to_string(docpr_id).c_str();
    docPr.append_attribute("name") = ("Picture " + std::to_string(idx)).c_str();

    pugi::xml_node cNvGraphicFramePr = wp_inline.append_child("wp:cNvGraphicFramePr");
    pugi::xml_node graphicFrameLocks = cNvGraphicFramePr.append_child("a:graphicFrameLocks");
    graphicFrameLocks.append_attribute("xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    graphicFrameLocks.append_attribute("noChangeAspect") = "1";

    pugi::xml_node graphic = wp_inline.append_child("a:graphic");
    graphic.append_attribute("xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    graphicData.append_attribute("uri") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node pic = graphicData.append_child("pic:pic");
    pic.append_attribute("xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node nvPicPr = pic.append_child("pic:nvPicPr");
    pugi::xml_node cNvPr = nvPicPr.append_child("pic:cNvPr");
    cNvPr.append_attribute("id") = "0";
    cNvPr.append_attribute("name") = media.target_in_word.c_str();
    nvPicPr.append_child("pic:cNvPicPr");

    pugi::xml_node blipFill = pic.append_child("pic:blipFill");
    pugi::xml_node blip = blipFill.append_child("a:blip");
    blip.append_attribute("r:embed") = media.rel_id.c_str();
    pugi::xml_node stretch = blipFill.append_child("a:stretch");
    stretch.append_child("a:fillRect");

    pugi::xml_node spPr = pic.append_child("pic:spPr");
    pugi::xml_node xfrm = spPr.append_child("a:xfrm");
    pugi::xml_node off = xfrm.append_child("a:off");
    off.append_attribute("x") = "0";
    off.append_attribute("y") = "0";
    pugi::xml_node ext_node = xfrm.append_child("a:ext");
    ext_node.append_attribute("cx") = std::to_string(cx).c_str();
    ext_node.append_attribute("cy") = std::to_string(cy).c_str();

    pugi::xml_node prstGeom = spPr.append_child("a:prstGeom");
    prstGeom.append_attribute("prst") = "rect";
    prstGeom.append_child("a:avLst");

    return true;
}

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path,
                         double width_px, double height_px) {
    std::ifstream file(image_path, std::ios::binary | std::ios::ate);
    if (!file) return false;

    const std::streamsize size = file.tellg();
    if (size <= 0) return false;
    file.seekg(0, std::ios::beg);

    std::vector<std::uint8_t> buffer(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) return false;

    std::string ext = image_path.extension().string();
    return add_image_from_memory(target_paragraph, buffer.data(), buffer.size(), ext, width_px, height_px);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_image(p, image_path, width_px, height_px);
    return p;
}

std::vector<std::uint8_t> Document::extract_image_data(std::string_view rel_id_or_archive_path) const {
    for (const auto& media : m_media) {
        if (media.rel_id == rel_id_or_archive_path || media.archive_path == rel_id_or_archive_path) {
            return media.data;
        }
    }

    if (m_source_path.empty()) return {};

    ZipReaderGuard reader(m_source_path);
    if (!reader.is_valid()) return {};

    std::string archive_target(rel_id_or_archive_path);
    if (rel_id_or_archive_path.starts_with("rId")) {
        int rels_idx = mz_zip_reader_locate_file(reader.get(), "word/_rels/document.xml.rels", nullptr, 0);
        if (rels_idx >= 0) {
            size_t sz = 0;
            MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.get(), rels_idx, &sz, 0));
            if (buf) {
                pugi::xml_document rels_doc;
                if (rels_doc.load_buffer(buf.get(), sz)) {
                    for (pugi::xml_node rel : rels_doc.child("Relationships").children("Relationship")) {
                        if (rel_id_or_archive_path == rel.attribute("Id").value()) {
                            std::string t = rel.attribute("Target").value();
                            archive_target = t.starts_with("word/") ? t : ("word/" + t);
                            break;
                        }
                    }
                }
            }
        }
    }

    int file_idx = mz_zip_reader_locate_file(reader.get(), archive_target.c_str(), nullptr, 0);
    if (file_idx < 0) return {};

    size_t sz = 0;
    MzHeapBuffer img_buf(mz_zip_reader_extract_to_heap(reader.get(), file_idx, &sz, 0));
    if (!img_buf || sz == 0) return {};

    const auto* ptr = static_cast<const std::uint8_t*>(img_buf.get());
    return std::vector<std::uint8_t>(ptr, ptr + sz);
}

Paragraph Document::add_shape(const ShapeInfo& shape, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    p.add_shape(shape);
    return p;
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

bool Document::add_chart(Paragraph target_paragraph, const ChartData& chart) {
    if (!target_paragraph.raw_node()) return false;

    const std::size_t idx = m_charts.size() + 1;
    EmbeddedChart ec;
    ec.rel_id = "rIdChart" + std::to_string(idx);
    ec.target_in_word = "charts/chart" + std::to_string(idx) + ".xml";
    ec.archive_path = "word/" + ec.target_in_word;
    ec.xml_content = build_chart_xml(chart);
    m_charts.push_back(ec);

    const long long cx = px_to_emu(chart.width_px);
    const long long cy = px_to_emu(chart.height_px);
    const std::size_t docpr_id = ++m_next_docpr_id;

    pugi::xml_node r = target_paragraph.raw_node().append_child("w:r");
    pugi::xml_node drawing = r.append_child("w:drawing");
    pugi::xml_node wp_inline = drawing.append_child("wp:inline");
    wp_inline.append_attribute("distT") = "0";
    wp_inline.append_attribute("distB") = "0";
    wp_inline.append_attribute("distL") = "0";
    wp_inline.append_attribute("distR") = "0";

    pugi::xml_node extent = wp_inline.append_child("wp:extent");
    extent.append_attribute("cx") = std::to_string(cx).c_str();
    extent.append_attribute("cy") = std::to_string(cy).c_str();

    pugi::xml_node docPr = wp_inline.append_child("wp:docPr");
    docPr.append_attribute("id") = std::to_string(docpr_id).c_str();
    docPr.append_attribute("name") = ("Chart " + std::to_string(idx)).c_str();

    wp_inline.append_child("wp:cNvGraphicFramePr");

    pugi::xml_node graphic = wp_inline.append_child("a:graphic");
    graphic.append_attribute("xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";

    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    graphicData.append_attribute("uri") = "http://schemas.openxmlformats.org/drawingml/2006/chart";

    pugi::xml_node chart_node = graphicData.append_child("c:chart");
    chart_node.append_attribute("xmlns:c") = "http://schemas.openxmlformats.org/drawingml/2006/chart";
    chart_node.append_attribute("xmlns:r") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    chart_node.append_attribute("r:id") = ec.rel_id.c_str();

    return true;
}

Paragraph Document::add_chart(const ChartData& chart, Alignment align) {
    Paragraph p = add_paragraph();
    p.set_alignment(align);
    add_chart(p, chart);
    return p;
}

std::vector<ChartInfo> Document::charts() const {
    std::vector<ChartInfo> result;
    for (const auto& p : paragraphs()) {
        auto p_charts = p.charts();
        result.insert(result.end(), p_charts.begin(), p_charts.end());
    }
    return result;
}

ChartData Document::extract_chart_data(std::string_view rel_id_or_archive_path) const {
    ChartData data;

    for (const auto& c : m_charts) {
        if (c.rel_id == rel_id_or_archive_path || c.archive_path == rel_id_or_archive_path) {
            pugi::xml_document cdoc;
            if (cdoc.load_string(c.xml_content.c_str())) {
                pugi::xml_node title_t = cdoc.select_node(".//c:chart/c:title//a:t").node();
                if (title_t) data.title = title_t.child_value();

                if (cdoc.select_node(".//c:barChart")) data.type = ChartType::Bar;
                else if (cdoc.select_node(".//c:lineChart")) data.type = ChartType::Line;
                else if (cdoc.select_node(".//c:pieChart")) data.type = ChartType::Pie;

                for (auto xpath_pt : cdoc.select_nodes(".//c:cat//c:pt")) {
                    data.categories.emplace_back(xpath_pt.node().child("c:v").child_value());
                }

                for (auto xpath_ser : cdoc.select_nodes(".//c:ser")) {
                    pugi::xml_node ser_node = xpath_ser.node();
                    ChartSeries s;
                    pugi::xml_node tx = ser_node.select_node(".//c:tx//c:v").node();
                    if (tx) s.name = tx.child_value();

                    for (auto xpath_v : ser_node.select_nodes(".//c:val//c:pt")) {
                        s.values.push_back(xpath_v.node().child("c:v").text().as_double(0.0));
                    }
                    data.series.push_back(s);
                }
            }
            return data;
        }
    }

    if (m_source_path.empty()) return data;

    ZipReaderGuard reader(m_source_path);
    if (!reader.is_valid()) return data;

    std::string target_path(rel_id_or_archive_path);
    if (rel_id_or_archive_path.starts_with("rId")) {
        int r_idx = mz_zip_reader_locate_file(reader.get(), "word/_rels/document.xml.rels", nullptr, 0);
        if (r_idx >= 0) {
            size_t sz = 0;
            MzHeapBuffer buf(mz_zip_reader_extract_to_heap(reader.get(), r_idx, &sz, 0));
            if (buf) {
                pugi::xml_document rdoc;
                if (rdoc.load_buffer(buf.get(), sz)) {
                    for (pugi::xml_node rel : rdoc.child("Relationships").children("Relationship")) {
                        if (rel_id_or_archive_path == rel.attribute("Id").value()) {
                            std::string t = rel.attribute("Target").value();
                            target_path = t.starts_with("word/") ? t : ("word/" + t);
                            break;
                        }
                    }
                }
            }
        }
    }

    int f_idx = mz_zip_reader_locate_file(reader.get(), target_path.c_str(), nullptr, 0);
    if (f_idx < 0) return data;

    size_t sz = 0;
    MzHeapBuffer cbuf(mz_zip_reader_extract_to_heap(reader.get(), f_idx, &sz, 0));
    if (!cbuf) return data;

    pugi::xml_document doc;
    if (!doc.load_buffer(cbuf.get(), sz)) return data;

    pugi::xml_node t_node = doc.select_node(".//c:chart/c:title//a:t").node();
    if (!t_node) t_node = doc.select_node(".//c:chart/c:title//c:v").node();
    if (t_node) data.title = t_node.child_value();

    if (doc.select_node(".//c:barChart")) data.type = ChartType::Bar;
    else if (doc.select_node(".//c:lineChart")) data.type = ChartType::Line;
    else if (doc.select_node(".//c:pieChart")) data.type = ChartType::Pie;

    for (auto xpath_node : doc.select_nodes(".//c:cat//c:pt")) {
        data.categories.emplace_back(xpath_node.node().child("c:v").child_value());
    }

    for (auto xpath_ser : doc.select_nodes(".//c:ser")) {
        pugi::xml_node ser_node = xpath_ser.node();
        ChartSeries s;
        pugi::xml_node tx = ser_node.select_node(".//c:tx//c:v").node();
        if (tx) s.name = tx.child_value();

        for (auto v_node : ser_node.select_nodes(".//c:val//c:pt")) {
            s.values.push_back(v_node.node().child("c:v").text().as_double(0.0));
        }
        data.series.push_back(s);
    }

    return data;
}

} // namespace docxlite