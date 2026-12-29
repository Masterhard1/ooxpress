#pragma once

#include "ooxpress/export.hpp"
#include "ooxpress/types.hpp"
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

namespace ooxpress::detail {

// Vendored pugixml lives in ooxpress_pugi (see vendor/pugixml/pugixml.hpp); inside
// ooxpress::detail the name pugi is an alias to the isolated namespace
namespace pugi = ooxpress_pugi::pugi;

// Maximum XML tree traversal depth to protect against Stack Overflow DoS
inline constexpr std::size_t kMaxDomDepth = 256;

// Bridge between the opaque public API handle (XmlNodeHandle) and pugi::xml_node
[[nodiscard]] inline XmlNodeHandle to_handle(pugi::xml_node node) noexcept {
    return XmlNodeHandle{node.internal_object()};
}

[[nodiscard]] inline pugi::xml_node to_node(XmlNodeHandle handle) noexcept {
    return pugi::xml_node{static_cast<pugi::xml_node_struct*>(handle.internal_ptr)};
}

// Factory and owner update for the ref-counted DocumentAnchor (no global memory leaks)
[[nodiscard]] DocumentAnchor create_document_anchor(Document* initial_owner) noexcept;
void anchor_set_owner(AnchorBlock* block, Document* new_owner) noexcept;

// Current document DOM epoch (see dom_epoch in AnchorBlock) and its increment on structural removals
[[nodiscard]] std::uint64_t anchor_dom_epoch(const AnchorBlock* block) noexcept;
void anchor_bump_dom_epoch(AnchorBlock* block) noexcept;

// Registers all nodes of a subtree as retired (tombstone with the current DOM epoch): wrappers
// created before this removal and pointing to the subtree nodes become invalid
void anchor_retire_subtree(AnchorBlock* block, pugi::xml_node subtree) noexcept;

// Transparent hasher and comparator (C++20) for Heterogeneous Lookup
// in std::unordered_set and std::unordered_map without allocating temporary std::string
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

// Safe cross-platform conversion of std::filesystem::path to a UTF-8 std::string
[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& p);

// Safe resolution and normalization of a relative OPC Target path against a base directory
// (e.g. "../customXml/item1.xml" from "word" -> "customXml/item1.xml").
// Returns false on an attempt to escape the archive root or when forbidden characters are present.
[[nodiscard]] bool resolve_safe_opc_target(std::string_view target,
                                           std::string_view base_dir,
                                           std::string& out_resolved);

// Convenience wrapper for OPC path normalization (returns an empty string if the path is unsafe)
[[nodiscard]] std::string normalize_opc_target(std::string_view target, std::string_view default_dir = "word");

// Locale-independent parsing of floating-point numbers (ignores LC_NUMERIC)
[[nodiscard]] double parse_double_invariant(std::string_view sv, double default_val = 0.0) noexcept;

// C++20 concept for arithmetic types (integral and floating-point)
template <typename T>
concept Arithmetic = std::integral<T> || std::floating_point<T>;

// C++20 concept for XML tag ranking functions over XSD sequences
template <typename Fn>
concept TagRanker = std::regular_invocable<Fn, const char*> &&
                    std::convertible_to<std::invoke_result_t<Fn, const char*>, int>;

// Safe scaling and rounding of floating-point values protected from UB on NaN / Infinity / overflow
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
    return std::llround(clamped);
}

// Conversion of ECMA-376 units of measure
template <Arithmetic T>
inline long long pt_to_twip(T pt) noexcept {
    return safe_scale_round(static_cast<double>(pt), 20.0);
}

inline double twip_to_pt(long long twip) noexcept {
    return static_cast<double>(twip) / 20.0;
}

// Page geometry range when writing w:pgSz / w:pgMar (points). A page side is at least
// 1 pt, margins and header/footer offsets may be zero; the upper bound is shared. The schema allows
// signed twips, but Word treats a file with negative or out-of-range values as corrupted
inline constexpr double kMinPageSizePt = 1.0;
inline constexpr double kMinPageMarginPt = 0.0;
inline constexpr double kMaxPageGeometryPt = 100000.0;

// Clamping of a length in points before writing w:pgSz / w:pgMar. NaN yields the lower range bound
// (std::clamp would leave NaN, and 0 would end up in the attribute)
[[nodiscard]] inline double clamp_page_measure_pt(double pt, double min_pt) noexcept {
    return std::isnan(pt) ? min_pt : std::clamp(pt, min_pt, kMaxPageGeometryPt);
}

// Clamping of a spacing value in points before writing attributes typed as unsigned
// ST_TwipsMeasure (w:spacing/@before/@after, w:cols/@space, w:ind/@firstLine/@hanging):
// the XSD forbids negative values, so negative and NaN inputs become 0 (M-3)
[[nodiscard]] inline double clamp_unsigned_spacing_pt(double pt) noexcept {
    return std::isnan(pt) ? 0.0 : std::max(pt, 0.0);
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

// Iterative allocation-free traversal of all DOM descendants protected from stack overflow (kMaxDomDepth).
// The visitor fn(pugi::xml_node) may return void or bool (false = stop traversal).
// Note: fn must not remove the currently visited node or its ancestors during traversal.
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

// Generic sorting of DOM tree child nodes with one-time precomputation of ranks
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

// Fast iterative allocation-free search for the first nested node by tag name (protected from deep recursion)
[[nodiscard]] pugi::xml_node find_descendant(pugi::xml_node root, const char* tag_name) noexcept;

// Whether the subtree contains a <w:tbl> table (including tables inside a TextBox). Determines
// whether the table structure cache must be invalidated and the DOM epoch incremented on subtree removal
[[nodiscard]] bool subtree_contains_table(pugi::xml_node root) noexcept;

// Thread-safe unique ID generators for DrawingML objects and bookmarks
[[nodiscard]] std::size_t generate_unique_drawing_id() noexcept;
void ensure_min_drawing_id(std::size_t min_id) noexcept;

[[nodiscard]] int generate_unique_bookmark_id() noexcept;
void ensure_min_bookmark_id(int min_id) noexcept;

// String, time, and validation utilities
[[nodiscard]] std::string_view clean_hex(std::string_view hex) noexcept;
[[nodiscard]] std::string sanitize_hex_color(std::string_view hex, std::string_view fallback = "auto");
[[nodiscard]] std::string sanitize_bookmark_name(std::string_view name);
[[nodiscard]] std::string sanitize_media_extension(std::string_view ext);
[[nodiscard]] std::string sanitize_css_font_family(std::string_view font);
[[nodiscard]] bool is_valid_highlight_color(std::string_view val) noexcept;
[[nodiscard]] std::string_view trim_ascii_whitespace(std::string_view s) noexcept;
// Validates a BCP 47 tag with the character set accepted for w:lang/@w:val: 1..64 characters
// from [A-Za-z0-9-], starting with an ASCII letter, no leading/trailing or doubled hyphen
[[nodiscard]] bool is_valid_language_tag(std::string_view tag) noexcept;
[[nodiscard]] std::string current_iso8601_utc();
[[nodiscard]] bool ascii_iequals(std::string_view a, std::string_view b) noexcept;
// Lowercase ASCII key for case-insensitive OPC paths (ECMA-376 Part 2):
// container part names are compared case-insensitively (m_removed_archive_files, written_files)
[[nodiscard]] std::string ascii_lower_key(std::string_view s);
[[nodiscard]] std::string_view local_name(std::string_view qname) noexcept;

// Character not allowed in XML 1.0 (production Char): C0 controls except \t, \n, \r.
// Such characters are forbidden both as raw bytes and as &#N; references — Word and LibreOffice
// refuse to open the file
[[nodiscard]] constexpr bool is_invalid_xml_char(char c) noexcept {
    const auto uc = static_cast<unsigned char>(c);
    return uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r';
}

// Validates UTF-8 per RFC 3629 and code point validity in XML 1.0 (Char):
// rejects overlong sequences, UTF-16 surrogates (U+D800..U+DFFF),
// values > U+10FFFF, truncated/dangling bytes, and the XML 1.0 non-characters U+FFFE/U+FFFF
[[nodiscard]] bool is_valid_utf8_xml(std::string_view s) noexcept;

// dangling continuation bytes) and the non-characters U+FFFE/U+FFFF with U+FFFD ("\xEF\xBF\xBD")
[[nodiscard]] std::string sanitize_utf8_xml(std::string_view s);

// Also removes C0 control characters not allowed in XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F)
[[nodiscard]] std::string sanitize_xml_utf8(std::string_view s);

// Writes an XML string attribute guaranteed to be valid UTF-8 and free of C0 characters
// (without extra allocations on valid input)
void set_attr_utf8(pugi::xml_node node, const char* attr_name, std::string_view value);

// Upper table dimension bounds when generating via add_table():
// 63 columns — the hard limit of the Microsoft Word specification;
// 100 000 rows / 1 000 000 cells — OOM protection against arbitrary arguments (SIZE_MAX, etc.)
inline constexpr std::size_t kMaxTableColumns = 63;
inline constexpr std::size_t kMaxTableRows = 100'000;
inline constexpr std::size_t kMaxTableCells = 1'000'000;

// Validates the dimensions of a table being created (1 <= cols <= 63, 1 <= rows <= 100 000,
// rows * cols <= 1 000 000 and the minimal XML skeleton fits within max_single_part_bytes).
// On violation records ErrorCode::InvalidArgument in the document owner and returns false
[[nodiscard]] bool validate_table_dimensions(std::size_t rows,
                                             std::size_t cols,
                                             const DocumentAnchor& anchor,
                                             const SecurityLimits* limits = nullptr,
                                             std::string_view container_label = {});

// Checks text for an embedded NUL. DOM nodes store C strings, and writing such text would be silently
// truncated at the first '\0', so the calling method must reject the call without changing anything.
// If NUL is present, records ErrorCode::InvalidArgument in the document owner (if the anchor
// is bound) and returns true; called BEFORE any DOM mutations
bool report_embedded_nul(std::string_view text, const DocumentAnchor& anchor);

// Escapes &, <, >, ", ' for insertion into element text or an attribute value.
// Control characters not allowed in XML 1.0 (\x01–\x08, \x0B, \x0C, \x0E–\x1F) are removed —
// the same way major DOCX generators behave; \t, \n, \r are allowed and kept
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

// pugixml DOM node utilities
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
// Enabling/disabling an OpenXML toggle flag (w:b, w:i, w:titlePg, etc.).
// enable=true: returns the existing node, CLEARING an explicit w:val="0"/"false" (from a Word file),
// or creates a new node; enable=false: removes the node entirely.
pugi::xml_node set_toggle_child(pugi::xml_node parent, const char* name, bool enable);
void write_border_node(pugi::xml_node b, const Border& border, bool include_space = true);
void init_table_structure(pugi::xml_node tbl, std::size_t rows, std::size_t cols);

// Child node sorting strictly following ECMA-376 XSD sequences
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

// XML serialization and document helper functions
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

} // namespace ooxpress::detail