// Content: hyperlinks, bookmarks, and images (insertion and extraction).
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

TextRun Document::add_hyperlink(Paragraph target_paragraph,
                                std::string_view text,
                                std::string_view url,
                                const TextStyle& style,
                                std::string_view tooltip) {
    if (!m_impl || !target_paragraph) return TextRun{};
    // The relationship is registered in this document's rels: a foreign anchor paragraph would insert
    // a reference to a relationship that does not exist here into another DOM
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return TextRun{};
    }
    // Check BEFORE DOM mutations, ID allocation, and relationship registration: otherwise the method
    // leaves an orphaned relationship and partially modifies the DOM when the text is rejected
    if (report_embedded_nul(text, m_impl->m_active_anchor) ||
        report_embedded_nul(url, m_impl->m_active_anchor)) {
        return TextRun{};
    }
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
    // The link is inserted into the target paragraph's DOM: a foreign paragraph would silently
    // mutate another document without any error (M-7), same check as add_hyperlink()
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return TextRun{};
    }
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
    // The bookmark is inserted into the anchor paragraph's DOM: a foreign paragraph would silently mutate another document
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return -1;
    }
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

    auto collect_from_root = [&](pugi::xml_node root, std::string_view owner_part) {
        if (!root) return;
        for (pugi::xml_node p_node : collect_descendant_paragraphs(root)) {
            bool in_toc_sdt = false;
            for (pugi::xml_node anc = p_node.parent(); anc && anc != root; anc = anc.parent()) {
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
                    const std::string scoped_key = make_scoped_rel_key(owner_part, info.relationship_id);
                    if (auto it = m_impl->m_known_rels.find(scoped_key); it != m_impl->m_known_rels.end()) {
                        info.url = it->second;
                    } else {
                        bool found = false;
                        for (const auto& emb : m_impl->m_hyperlinks) {
                            if (emb.owner_part == owner_part && emb.rel_id == info.relationship_id) {
                                info.url = emb.url;
                                found = true;
                                break;
                            }
                        }
                        if (!found && owner_part == kMainDocPart) {
                            if (auto it2 = m_impl->m_known_rels.find(info.relationship_id); it2 != m_impl->m_known_rels.end()) {
                                info.url = it2->second;
                            }
                        }
                    }
                }
                all.push_back(std::move(info));
            }
        }
    };

    collect_from_root(m_impl->m_body, kMainDocPart);
    StringSet seen_parts;
    for (const auto& entry : m_impl->m_header_footers) {
        if (!entry.xml_doc) continue;
        if (!seen_parts.insert(entry.archive_path).second) continue;
        pugi::xml_node root;
        for (pugi::xml_node n = entry.xml_doc->first_child(); n; n = n.next_sibling()) {
            if (n.type() == pugi::node_element) {
                root = n;
                break;
            }
        }
        collect_from_root(root, entry.archive_path);
    }
    if (m_impl->m_has_footnotes_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_footnotes_doc, "footnotes"), "word/footnotes.xml");
    }
    if (m_impl->m_has_endnotes_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_endnotes_doc, "endnotes"), "word/endnotes.xml");
    }
    if (m_impl->m_has_comments_doc) {
        collect_from_root(find_child_by_local_name(m_impl->m_comments_doc, "comments"), "word/comments.xml");
    }
    return all;
}

namespace {

[[nodiscard]] std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

[[nodiscard]] std::uint16_t read_be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

[[nodiscard]] bool is_png_signature(const std::uint8_t* data, std::size_t size) noexcept {
    static constexpr std::uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    return size >= 8 && std::memcmp(data, kSig, 8) == 0;
}

[[nodiscard]] bool is_jpeg_signature(const std::uint8_t* data, std::size_t size) noexcept {
    return size >= 2 && data[0] == 0xFF && data[1] == 0xD8;
}

[[nodiscard]] const char* image_extension_from_bytes(const std::uint8_t* data, std::size_t size) noexcept {
    if (is_png_signature(data, size)) return "png";
    if (is_jpeg_signature(data, size)) return "jpeg";
    return "";
}

[[nodiscard]] const char* horizontal_anchor_attr(ImageHorizontalAnchor anchor) noexcept {
    switch (anchor) {
        case ImageHorizontalAnchor::Page: return "page";
        case ImageHorizontalAnchor::Margin: return "margin";
        case ImageHorizontalAnchor::Column: return "column";
    }
    return "column";
}

[[nodiscard]] const char* vertical_anchor_attr(ImageVerticalAnchor anchor) noexcept {
    switch (anchor) {
        case ImageVerticalAnchor::Page: return "page";
        case ImageVerticalAnchor::Margin: return "margin";
        case ImageVerticalAnchor::Paragraph: return "paragraph";
    }
    return "paragraph";
}

void append_floating_position(pugi::xml_node container, ImageWrapMode wrap,
                              const FloatingImageOptions& opt, long long cx, long long cy) {
    pugi::xml_node simple_pos = container.append_child("wp:simplePos");
    ensure_attr(simple_pos, "x") = "0";
    ensure_attr(simple_pos, "y") = "0";

    auto append_offset = [](pugi::xml_node pos_node, double offset_pt) {
        const long long emu = safe_scale_round(offset_pt, 12700.0, -27'273'042'316'900LL, 27'273'042'316'900LL);
        pugi::xml_node off = pos_node.append_child("wp:posOffset");
        off.text().set(std::to_string(emu).c_str());
    };

    pugi::xml_node pos_h = container.append_child("wp:positionH");
    ensure_attr(pos_h, "relativeFrom") = horizontal_anchor_attr(opt.horizontal_anchor);
    append_offset(pos_h, opt.offset_x_pt);

    pugi::xml_node pos_v = container.append_child("wp:positionV");
    ensure_attr(pos_v, "relativeFrom") = vertical_anchor_attr(opt.vertical_anchor);
    append_offset(pos_v, opt.offset_y_pt);

    pugi::xml_node extent = container.append_child("wp:extent");
    ensure_attr(extent, "cx").set_value(cx);
    ensure_attr(extent, "cy").set_value(cy);

    pugi::xml_node eff = container.append_child("wp:effectExtent");
    ensure_attr(eff, "l") = "0";
    ensure_attr(eff, "t") = "0";
    ensure_attr(eff, "r") = "0";
    ensure_attr(eff, "b") = "0";

    switch (wrap) {
        case ImageWrapMode::Square: {
            pugi::xml_node wrap_node = container.append_child("wp:wrapSquare");
            ensure_attr(wrap_node, "wrapText") = "bothSides";
            break;
        }
        case ImageWrapMode::Tight:
        case ImageWrapMode::Through: {
            pugi::xml_node wrap_node = container.append_child(
                wrap == ImageWrapMode::Tight ? "wp:wrapTight" : "wp:wrapThrough");
            ensure_attr(wrap_node, "wrapText") = "bothSides";
            pugi::xml_node polygon = wrap_node.append_child("wp:wrapPolygon");
            ensure_attr(polygon, "edited") = "0";
            pugi::xml_node start = polygon.append_child("wp:start");
            ensure_attr(start, "x") = "0";
            ensure_attr(start, "y") = "0";
            const std::pair<int, int> points[] = {{0, 21600}, {21600, 21600}, {21600, 0}, {0, 0}};
            for (const auto& [px, py] : points) {
                pugi::xml_node line = polygon.append_child("wp:lineTo");
                ensure_attr(line, "x").set_value(px);
                ensure_attr(line, "y").set_value(py);
            }
            break;
        }
        case ImageWrapMode::TopAndBottom: {
            container.append_child("wp:wrapTopAndBottom");
            break;
        }
        case ImageWrapMode::BehindText:
        case ImageWrapMode::InFrontOfText:
        case ImageWrapMode::Inline: {
            container.append_child("wp:wrapNone");
            break;
        }
    }
}

[[nodiscard]] bool resolve_image_dimensions(const std::uint8_t* data,
                                            std::size_t size,
                                            double& width_px,
                                            double& height_px) noexcept {
    auto normalize = [](double v) noexcept -> double {
        if (!std::isfinite(v) || v <= 0.0) return 0.0;
        return v;
    };
    double w = normalize(width_px);
    double h = normalize(height_px);
    if (w > 0.0 && h > 0.0) {
        width_px = w;
        height_px = h;
        return true;
    }
    const ImageDimensions detected = detect_image_dimensions({data, size});
    if (!detected.valid()) {
        return false;
    }
    if (w <= 0.0 && h <= 0.0) {
        width_px = detected.width_px;
        height_px = detected.height_px;
    } else if (w <= 0.0) {
        width_px = h * detected.width_px / detected.height_px;
        height_px = h;
    } else {
        width_px = w;
        height_px = w * detected.height_px / detected.width_px;
    }
    return std::isfinite(width_px) && std::isfinite(height_px) && width_px > 0.0 && height_px > 0.0;
}

} // namespace

ImageDimensions detect_image_dimensions(std::span<const std::uint8_t> data) noexcept {
    ImageDimensions dims;
    const auto* bytes = data.data();
    const std::size_t size = data.size();
    if (!bytes || size < 2) return dims;

    // PNG: 8-byte signature, IHDR chunk (length, type "IHDR", width, height — big-endian)
    if (is_png_signature(bytes, size)) {
        if (size >= 24 && std::memcmp(bytes + 12, "IHDR", 4) == 0) {
            dims.width_px = static_cast<double>(read_be32(bytes + 16));
            dims.height_px = static_cast<double>(read_be32(bytes + 20));
            if (dims.width_px <= 0.0 || dims.height_px <= 0.0) return ImageDimensions{};
        }
        return dims;
    }

    // JPEG: scan segments until a Start Of Frame marker (SOF0..SOF15 except DHT/JPG/DAC)
    if (is_jpeg_signature(bytes, size)) {
        std::size_t pos = 2;
        while (pos + 3 < size) {
            if (bytes[pos] != 0xFF) {
                ++pos;
                continue;
            }
            while (pos < size && bytes[pos] == 0xFF) ++pos;
            if (pos >= size) break;
            const std::uint8_t marker = bytes[pos++];
            if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
                continue;
            }
            if (marker == 0xD9 || marker == 0xDA) break; // EOI / start of scan: no SOF before
            if (pos + 2 > size) break;
            const std::size_t seg_len = read_be16(bytes + pos);
            if (seg_len < 2) break;
            const bool is_sof = (marker >= 0xC0 && marker <= 0xC3) ||
                                (marker >= 0xC5 && marker <= 0xC7) ||
                                (marker >= 0xC9 && marker <= 0xCB) ||
                                (marker >= 0xCD && marker <= 0xCF);
            if (is_sof) {
                if (seg_len < 7 || pos + 7 > size) break;
                const std::uint16_t h = read_be16(bytes + pos + 3);
                const std::uint16_t w = read_be16(bytes + pos + 5);
                if (w == 0 || h == 0) return ImageDimensions{};
                dims.width_px = static_cast<double>(w);
                dims.height_px = static_cast<double>(h);
                return dims;
            }
            if (pos + seg_len > size) break;
            pos += seg_len;
        }
    }
    return dims;
}

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, double width_px, double height_px) {
    ImageOptions options;
    options.width_px = width_px;
    options.height_px = height_px;
    return add_image(target_paragraph, image_path, options);
}

bool Document::add_image(Paragraph target_paragraph, const std::filesystem::path& image_path, const ImageOptions& options) {
    if (!m_impl) return false;
    const std::string path_u8 = path_to_utf8(image_path);
    std::ifstream f(image_path, std::ios::binary | std::ios::ate);
    if (!f) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "failed to open image", path_u8, errno);
        return false;
    }
    std::streamsize sz = f.tellg();
    if (sz <= 0) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "image file is empty", path_u8);
        return false;
    }
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(data.data()), sz)) {
        m_impl->set_error(ErrorCode::MediaReadFailed, "failed to read image file", path_u8, errno);
        return false;
    }
    const std::string ext_u8 = path_to_utf8(image_path.extension());
    return add_image_from_memory(target_paragraph, data.data(), data.size(), ext_u8, options);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, double width_px, double height_px, Alignment align) {
    ImageOptions options;
    options.width_px = width_px;
    options.height_px = height_px;
    return add_image(image_path, options, align);
}

Paragraph Document::add_image(const std::filesystem::path& image_path, const ImageOptions& options, Alignment align) {
    if (!m_impl) return Paragraph{};
    Paragraph p = add_paragraph();
    if (!p) return Paragraph{};
    p.set_alignment(align);
    if (!add_image(p, image_path, options)) {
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
    ImageOptions options;
    options.width_px = width_px;
    options.height_px = height_px;
    return add_image_from_memory(target_paragraph, data, size_bytes, extension, options);
}

bool Document::add_image_from_memory(Paragraph target_paragraph,
                                     const void* data,
                                     size_t size_bytes,
                                     std::string_view extension,
                                     const ImageOptions& options) {
    if (!m_impl) return false;
    if (!data || size_bytes == 0 || !target_paragraph) {
        m_impl->set_error(ErrorCode::InvalidArgument, "invalid image data or target paragraph for image insertion");
        return false;
    }
    // The image and its relationship are written to this document: a foreign anchor paragraph would insert
    // a reference to an image that does not exist here into another DOM
    if (target_paragraph.document() != this) {
        m_impl->set_error(ErrorCode::InvalidArgument, "target paragraph belongs to another document");
        return false;
    }

    const auto* pbytes = static_cast<const std::uint8_t*>(data);
    double width_px = options.width_px;
    double height_px = options.height_px;
    if (!resolve_image_dimensions(pbytes, size_bytes, width_px, height_px)) {
        m_impl->set_error(ErrorCode::InvalidArgument,
                          "image width and height are required: PNG/JPEG dimensions could not be detected");
        return false;
    }

    std::string effective_extension(extension);
    if (effective_extension.empty()) {
        effective_extension = image_extension_from_bytes(pbytes, size_bytes);
    }

    const std::size_t uid = next_docpr_id();
    Impl::EmbeddedMedia m;
    m.rel_id = std::format("rIdImg{}", uid);
    m.extension = sanitize_media_extension(effective_extension);
    m.filename = std::format("image{}.{}", uid, m.extension);
    m.target_in_word = std::format("media/{}", m.filename);
    m.archive_path = std::format("word/{}", m.target_in_word);
    m.is_lazy_in_source = false;
    m.content_type = mime_type_for_extension(m.extension);
    m.data.assign(pbytes, pbytes + size_bytes);

    m_impl->m_removed_archive_files.erase(ascii_lower_key(m.archive_path));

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
    const bool floating = options.floating;
    const long long cx = px_to_emu(width_px);
    const long long cy = px_to_emu(height_px);

    pugi::xml_node frame;
    if (floating) {
        pugi::xml_node anchor = drawing.append_child("wp:anchor");
        const FloatingImageOptions& fopt = options.floating_options;
        ImageWrapMode wrap = fopt.wrap;
        if (wrap == ImageWrapMode::Inline) wrap = ImageWrapMode::Square;
        ensure_attr(anchor, "distT").set_value(pt_to_emu(fopt.distance_top_pt));
        ensure_attr(anchor, "distB").set_value(pt_to_emu(fopt.distance_bottom_pt));
        ensure_attr(anchor, "distL").set_value(pt_to_emu(fopt.distance_left_pt));
        ensure_attr(anchor, "distR").set_value(pt_to_emu(fopt.distance_right_pt));
        ensure_attr(anchor, "simplePos") = "0";
        ensure_attr(anchor, "relativeHeight").set_value(static_cast<long long>(std::max(0, fopt.z_order)));
        ensure_attr(anchor, "behindDoc") = (wrap == ImageWrapMode::BehindText) ? "1" : "0";
        ensure_attr(anchor, "locked") = "0";
        ensure_attr(anchor, "layoutInCell") = fopt.layout_in_cell ? "1" : "0";
        ensure_attr(anchor, "allowOverlap") = fopt.allow_overlap ? "1" : "0";
        append_floating_position(anchor, wrap, fopt, cx, cy);
        frame = anchor;
    } else {
        pugi::xml_node inline_node = drawing.append_child("wp:inline");
        ensure_attr(inline_node, "distT") = "0";
        ensure_attr(inline_node, "distB") = "0";
        ensure_attr(inline_node, "distL") = "0";
        ensure_attr(inline_node, "distR") = "0";

        pugi::xml_node extent = inline_node.append_child("wp:extent");
        ensure_attr(extent, "cx").set_value(cx);
        ensure_attr(extent, "cy").set_value(cy);

        pugi::xml_node eff_ext = inline_node.append_child("wp:effectExtent");
        ensure_attr(eff_ext, "l") = "0";
        ensure_attr(eff_ext, "t") = "0";
        ensure_attr(eff_ext, "r") = "0";
        ensure_attr(eff_ext, "b") = "0";
        frame = inline_node;
    }

    pugi::xml_node docPr = frame.append_child("wp:docPr");
    ensure_attr(docPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(docPr, "name") = m.filename.c_str();
    // Accessibility alt text: wp:docPr/@descr (and @title) plus pic:cNvPr/@descr below.
    // A decorative image carries an empty descr and the Microsoft adec:decorative extension,
    // which excludes it from the alt-text requirement of Document::check_accessibility()
    const std::string_view alt_text = trim_ascii_whitespace(options.alt_text);
    if (options.decorative) {
        ensure_attr(docPr, "descr") = "";
        pugi::xml_node ext_lst = docPr.append_child("a:extLst");
        pugi::xml_node ext_node = ext_lst.append_child("a:ext");
        ensure_attr(ext_node, "uri") = "{C183D7F6-B498-43B3-948B-1728B52AA6E4}";
        pugi::xml_node dec = ext_node.append_child("adec:decorative");
        ensure_attr(dec, "xmlns:adec") = "http://schemas.microsoft.com/office/drawing/2017/decorative";
        ensure_attr(dec, "val") = "1";
    } else if (!alt_text.empty()) {
        set_attr_utf8(docPr, "descr", alt_text);
        set_attr_utf8(docPr, "title", alt_text);
    }

    pugi::xml_node cNv = frame.append_child("wp:cNvGraphicFramePr");
    pugi::xml_node locks = cNv.append_child("a:graphicFrameLocks");
    ensure_attr(locks, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    ensure_attr(locks, "noChangeAspect") = "1";

    pugi::xml_node graphic = frame.append_child("a:graphic");
    ensure_attr(graphic, "xmlns:a") = "http://schemas.openxmlformats.org/drawingml/2006/main";
    pugi::xml_node graphicData = graphic.append_child("a:graphicData");
    ensure_attr(graphicData, "uri") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node pic = graphicData.append_child("pic:pic");
    ensure_attr(pic, "xmlns:pic") = "http://schemas.openxmlformats.org/drawingml/2006/picture";

    pugi::xml_node nvPicPr = pic.append_child("pic:nvPicPr");
    pugi::xml_node cNvPr = nvPicPr.append_child("pic:cNvPr");
    ensure_attr(cNvPr, "id").set_value(static_cast<unsigned long long>(uid));
    ensure_attr(cNvPr, "name") = m.filename.c_str();
    if (!options.decorative && !alt_text.empty()) {
        set_attr_utf8(cNvPr, "descr", alt_text);
    }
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
    ensure_attr(ext_node, "cx").set_value(cx);
    ensure_attr(ext_node, "cy").set_value(cy);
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

    // rel_id is unique only within its OPC part (document.xml, footnotes.xml, ...):
    // "rId1" may point to different images in document.xml.rels and footnotes.xml.rels,
    // and footnotes.xml.rels is loaded earlier. Priority — the document.xml relationships;
    // archive_path and target_in_word are globally unique and are matched directly.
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

} // namespace ooxpress
