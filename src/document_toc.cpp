// Cover page and table of contents: add_cover_page / add_table_of_contents /
// refresh_table_of_contents and Document::Impl::refresh_tables_of_contents.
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
            if (!data.author.empty()) p_info.add_run(std::format("Author: {}\n", data.author), {.bold = true});
            if (!data.organization.empty()) p_info.add_run(std::format("Organization: {}\n", data.organization));
            if (!data.date.empty()) p_info.add_run(std::format("Date: {}", data.date));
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
            tbl.cell(0, 0).set_text("Author:", {.bold = true});
            tbl.cell(0, 1).set_text(data.author);
            tbl.cell(1, 0).set_text("Release date:", {.bold = true});
            tbl.cell(1, 1).set_text(data.date);
            tbl.cell(2, 0).set_text("Status:", {.bold = true});
            tbl.cell(2, 1).set_text("Approved");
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
                if (!data.author.empty()) p_meta.add_run(std::format("Developer: {}\n", data.author), {.bold = true});
                if (!data.date.empty()) p_meta.add_run(std::format("Revision of: {}", data.date));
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

    // TOC as a Word field: without <w:updateFields w:val="true"/> in settings.xml, Word
    // will not recalculate the table of contents on open (see the Document.hpp documentation).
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
    placeholder_run.set_text("The table of contents will be generated automatically when the document is opened.");
    placeholder_run.set_italic(true);
    placeholder_run.set_color("595959");

    pugi::xml_node r_end = toc_p.append_child("w:r");
    ensure_attr(r_end.append_child("w:fldChar"), "w:fldCharType") = "end";
}

void Document::refresh_table_of_contents() {
    if (!m_impl) return;
    m_impl->refresh_tables_of_contents();
}

namespace {

// Collects the instruction of the first complex field (fldChar begin ... separate/end) inside
// sdtContent. Word/LibreOffice frequently split a TOC field instruction across several
// <w:instrText> runs (" TOC \o \"1-" + "4\" \h \z \u "); taking only the first run truncated it (M-4)
[[nodiscard]] std::string collect_first_field_instruction(pugi::xml_node sdt_content) {
    std::string joined;
    bool in_field = false;
    bool field_started = false;
    for_each_descendant(sdt_content, [&](pugi::xml_node cur) -> bool {
        const std::string_view name = cur.name();
        if (name == "w:fldChar") {
            const std::string_view ftype = cur.attribute("w:fldCharType").as_string();
            if (ftype == "begin") {
                if (!field_started) {
                    in_field = true;
                    field_started = true;
                }
            } else if ((ftype == "separate" || ftype == "end") && in_field) {
                return false; // instruction part of the field is over
            }
        } else if (name == "w:instrText" && in_field) {
            joined += cur.child_value();
        }
        return true;
    });
    return joined;
}

} // namespace

void Document::Impl::refresh_tables_of_contents(SaveSnapshot* snapshot) {
    if (!m_body) return;

    std::vector<pugi::xml_node> toc_sdts;
    for (pugi::xml_node child : m_body.children("w:sdt")) {
        pugi::xml_node gallery = child.child("w:sdtPr").child("w:docPartObj").child("w:docPartGallery");
        if (gallery && std::strcmp(gallery.attribute("w:val").as_string(), "Table of Contents") == 0) {
            toc_sdts.push_back(child);
        }
    }
    if (toc_sdts.empty()) return;
    // The DOCX body is mutated below (bookmarks on headings, rebuilt TOC content): open the
    // TOC journal so a failed save removes the inserted bookmarks, restores each rebuilt
    // sdtContent subtree and the bookmark id counter without copying the whole DOM
    if (snapshot) snapshot->begin_toc_journal();

    struct CollectedHeading {
        int level = 1;
        int page = 1;
        std::string text;
        std::string anchor;
    };
    std::vector<CollectedHeading> headings;

    int current_page = 1;
    // Deferred accounting of section breaks (ECMA-376 §17.6.22): w:type inside pPr/w:sectPr
    // describes how the section that this sectPr CLOSES STARTS. The section boundary is
    // the end of its last paragraph, so the page increase belongs to the NEXT section
    // and is determined by ITS own sectPr (the next one in the document). Headings of the current
    // section are buffered and adjusted when its own sectPr is encountered.
    std::vector<std::size_t> pending_heading_indices;
    bool first_section = true;
    auto apply_section_start_type = [&](std::string_view sect_type) {
        if (first_section) {
            // The first section has no predecessor — its w:type has no effect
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
                    // Service bookmarks (e.g. _GoBack) are not suitable for a TOC hyperlink:
                    // prefer _Toc* bookmarks, otherwise the first non-service one.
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
                        anchor = std::format("_Tocooxpress{}", bm_id);
                        pugi::xml_node pPr = child.child("w:pPr");
                        pugi::xml_node bm_start = pPr
                            ? child.insert_child_after("w:bookmarkStart", pPr)
                            : child.prepend_child("w:bookmarkStart");
                        ensure_attr(bm_start, "w:id").set_value(bm_id);
                        ensure_attr(bm_start, "w:name") = anchor.c_str();

                        pugi::xml_node bm_end = child.append_child("w:bookmarkEnd");
                        ensure_attr(bm_end, "w:id").set_value(bm_id);
                        if (snapshot) {
                            snapshot->record_inserted_bookmark(bm_start);
                            snapshot->record_inserted_bookmark(bm_end);
                        }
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
            // The trailing body-level sectPr closes the last section of the document
            apply_section_start_type(child.child("w:type").attribute("w:val").as_string("nextPage"));
        }
    }

    // Compute the real text area width for the right tab of page numbers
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
        // Values come from an untrusted file: clamp to the twips range accepted when writing
        // pgSz/pgMar (±2 000 000 twips = 100 000 pt). Without clamping hostile LLONG_MAX /
        // LLONG_MIN values cause signed overflow (UB) in the subtraction (M-6)
        constexpr long long kMaxTwips = 2'000'000;
        auto read_twips = [&](pugi::xml_attribute attr, long long def) noexcept -> long long {
            if (!attr) return def;
            return std::clamp<long long>(attr.as_llong(def), -kMaxTwips, kMaxTwips);
        };
        long long page_w = 11906;
        long long left_m = 1440;
        long long right_m = 1440;
        if (sect) {
            if (pugi::xml_node sz = sect.child("w:pgSz")) {
                page_w = read_twips(sz.attribute("w:w"), 11906);
            }
            if (pugi::xml_node mar = sect.child("w:pgMar")) {
                left_m = read_twips(mar.attribute("w:left"), 1440);
                right_m = read_twips(mar.attribute("w:right"), 1440);
            }
        }
        return std::clamp<long long>(page_w - left_m - right_m, 2880, kMaxTwips);
    };

    for (pugi::xml_node sdt : toc_sdts) {
        pugi::xml_node sdtContent = sdt.child("w:sdtContent");
        if (!sdtContent) continue;

        const long long tab_pos_twips = compute_tab_pos_twips(sdt);

        int max_level = 3;
        std::string instr_code = " TOC \\o \"1-3\" \\h \\z \\u ";
        std::string collected_instr = collect_first_field_instruction(sdtContent);
        if (collected_instr.empty() || collected_instr.find("TOC") == std::string::npos) {
            // Fallback for a malformed field without proper fldChar begin/separate: first instrText
            if (pugi::xml_node instr_node = find_descendant(sdtContent, "w:instrText")) {
                std::string_view sv = instr_node.child_value();
                if (sv.find("TOC") != std::string_view::npos) {
                    collected_instr = std::string(sv);
                }
            }
        }
        {
            const std::string_view sv = collected_instr;
            if (sv.find("TOC") != std::string_view::npos) {
                instr_code = collected_instr;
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

        // Copy only this content control's original children into the journal before rebuilding
        if (snapshot) snapshot->capture_toc_content(sdtContent);
        for (pugi::xml_node c = sdtContent.first_child(); c;) {
            pugi::xml_node next = c.next_sibling();
            if (!(first_is_title && c == first_p)) {
                anchor_retire_subtree(m_active_anchor.raw_block(), c);
                sdtContent.remove_child(c);
            }
            c = next;
        }

        if (filtered.empty()) {
            // No headings for the requested level: instead of stale entries,
            // leave the TOC field with a placeholder so that Word can recalculate it on open.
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
            placeholder_run.set_text("No headings of the requested level were found.");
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

} // namespace ooxpress
