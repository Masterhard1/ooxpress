// Document and Section: DOM core, lifecycle, ID counters, errors, properties,
// sections/breaks/page settings, header/footer passthrough, paragraphs, and tables.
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

// Page orientation per <w:pgSz>: the explicit w:orient attribute; if absent — by the aspect
// ratio (third-party generators do not always write w:orient, specifying a landscape page as w > h)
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

} // namespace

Section::Section(detail::XmlNodeHandle handle, Document* doc) noexcept
    : m_sect_handle(handle),
      m_doc_anchor(doc ? doc->self_anchor() : detail::DocumentAnchor{}),
      m_dom_epoch(m_doc_anchor.dom_epoch()) {}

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
    // Negative, NaN, and out-of-range values are clamped to the page geometry range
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
    // Negative, NaN, and out-of-range values are clamped: margins — to [0 .. kMaxPageGeometryPt] pt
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
    // Word really supports at most 45 columns (CT_Columns limits w:col to maxOccurs="45"), and
    // w:space is an unsigned ST_TwipsMeasure: clamp count to [1, 45] and spacing to >= 0 so any
    // finite input produces a schema-valid section (M-3)
    ensure_attr(cols, "w:num").set_value(std::clamp(config.count, 1, 45));
    ensure_attr(cols, "w:space").set_value(pt_to_twip(clamp_unsigned_spacing_pt(config.spacing_pt)));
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
    // w:sep / w:equalWidth are ST_OnOff attributes: they allow "1"/"0", "true"/"false", "on"/"off"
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

Document::Document() : m_impl(std::make_unique<Impl>()) {
    m_impl->m_self = this;
    create_empty(); // create_empty() itself calls reset_state() -> rotate_anchor() exactly once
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

// Bridge between Table (table.cpp) and Document::Impl: the full PIMPL definition is in detail/document_impl.hpp
detail::TableStructureCache* detail::table_structure_cache(Document* doc) noexcept {
    // A moved-from Document (m_impl == nullptr) and documents without an Impl have no cache
    return (doc && doc->m_impl) ? &doc->m_impl->m_table_cache : nullptr;
}

void detail::invalidate_table_structure_cache(Document* doc) noexcept {
    if (doc && doc->m_impl) doc->m_impl->m_table_cache.clear();
}

void detail::invalidate_comment_cache(Document* doc) noexcept {
    if (doc && doc->m_impl) doc->m_impl->invalidate_comment_cache();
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
    if (!m_impl) return "document moved-from";
    std::lock_guard<std::mutex> lock(m_impl->m_error_mutex);
    return m_impl->m_last_error_info.message;
}

ErrorCode Document::last_error_code() const noexcept {
    if (!m_impl) return ErrorCode::InvalidArgument;
    // Non-blocking read: the code is duplicated in an atomic field (see m_last_error_code),
    // set_error() publishes it with release, here we read with acquire. There is no data race;
    // under a concurrent write, only a stale code from the diagnostic getter is possible
    return m_impl->m_last_error_code.load(std::memory_order_acquire);
}

ErrorInfo Document::last_error_info() const {
    if (!m_impl) {
        return ErrorInfo{.code = ErrorCode::InvalidArgument, .message = "document moved-from"};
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
        Impl::NumberingInfo info;
        if (m_impl->lookup_numbering_info(num_id, info)) return info.numbered;
    }
    // Without numbering.xml, the default numbering.xml of ooxpress uses numId 1 = bullet, 2 = decimal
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
        if (c != sect) {
            // Tombstone for every removed subtree: wrappers on its nodes are invalid
            anchor_retire_subtree(m_impl->m_active_anchor.raw_block(), c);
            m_impl->m_body.remove_child(c);
        }
        c = next;
    }
    // All tables of the document body have been removed (sectPr is preserved — the sectPr cache is not touched)
    m_impl->m_table_cache.clear();
    // Comment anchors pointed into the removed paragraphs: drop their cached node handles
    m_impl->invalidate_comment_cache();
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
    // One page break puts the following content right after it on the next page; an actually
    // EMPTY page between the previous and the next content needs a break BEFORE and AFTER the
    // empty paragraph: page 1 | break | empty paragraph (page 2) | break | next content (page 3)
    add_page_break();
    add_paragraph();
    add_page_break();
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

    // Isolate the new section's headers/footers from the previous one: remove the copied
    // w:headerReference/w:footerReference from body_sect. Per ECMA-376 the new section visually
    // inherits them ("Link to Previous"), and on an explicit header()/footer() call gets its own XML.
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
    // evenAndOddHeaders lives in word/settings.xml (see write_to_zip_writer) — it has no place in w:sectPr,
    // so no section editing is needed here: the flag is applied on save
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
    // Text with an embedded NUL is an invalid argument: the call is rejected entirely (invalid
    // Paragraph + ErrorCode::InvalidArgument), no paragraph is created — same as add_table(0, 0)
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
    // An invalid target is a programming error at the call site: fail loudly with InvalidArgument
    // instead of silently appending the paragraph to the end of the body (L-1)
    if (!m_impl->m_body || !target) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "insert_paragraph_before: target paragraph is invalid");
        return Paragraph{};
    }
    // target must be a direct child of body of the current document: for a paragraph from a table,
    // header/footer, or TextBox insertion is impossible (pugixml would silently return an empty node).
    if (to_node(target.raw_handle()).parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "target paragraph is not a direct child of the current document body");
        return Paragraph{};
    }
    pugi::xml_node p = m_impl->m_body.insert_child_before("w:p", to_node(target.raw_handle()));
    Paragraph para(to_handle(p), self_anchor());
    if (!text.empty()) para.add_run(text, style);
    return para;
}

Paragraph Document::insert_paragraph_after(const Paragraph& target, std::string_view text, const TextStyle& style) {
    if (!m_impl) return Paragraph{};
    // See insert_paragraph_before: an invalid target fails with InvalidArgument instead of
    // silently appending the paragraph to the end of the body (L-1)
    if (!m_impl->m_body || !target) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "insert_paragraph_after: target paragraph is invalid");
        return Paragraph{};
    }
    // See insert_paragraph_before: target must be a direct child of body.
    if (to_node(target.raw_handle()).parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "target paragraph is not a direct child of the current document body");
        return Paragraph{};
    }
    pugi::xml_node p = m_impl->m_body.insert_child_after("w:p", to_node(target.raw_handle()));
    Paragraph para(to_handle(p), self_anchor());
    if (!text.empty()) para.add_run(text, style);
    return para;
}

bool Document::remove_paragraph(const Paragraph& target) {
    if (!m_impl || !m_impl->m_body || !target) return false;
    pugi::xml_node victim = to_node(target.raw_handle());
    // Only a direct child of THIS document's body can be removed: do not tombstone or reset caches
    // when remove_child would fail (e.g. a paragraph inside a table cell or of another document) — M-10
    if (victim.parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "paragraph is not a direct child of the current document body");
        return false;
    }
    // Tombstone of the removed subtree: wrappers on its nodes (paragraph, runs, TextBox tables)
    // become invalid (is_valid() == false)
    anchor_retire_subtree(m_impl->m_active_anchor.raw_block(), victim);
    const bool ok = m_impl->m_body.remove_child(victim);
    // The handle could point to any direct child of body (including sectPr or a table) — reset the caches
    if (ok) m_impl->invalidate_dom_caches();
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
    pugi::xml_node victim = to_node(target.raw_handle());
    // See remove_paragraph (M-10): reject a foreign/nested table before any tombstone or cache reset
    if (victim.parent() != m_impl->m_body) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "table is not a direct child of the current document body");
        return false;
    }
    // See remove_paragraph: the tombstone of the removed subtree invalidates wrappers on its nodes
    anchor_retire_subtree(m_impl->m_active_anchor.raw_block(), victim);
    const bool ok = m_impl->m_body.remove_child(victim);
    // See remove_paragraph: the handle could point to any direct child of body
    if (ok) m_impl->invalidate_dom_caches();
    return ok;
}

} // namespace ooxpress
