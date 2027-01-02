// Markdown / HTML -> native DOCX content (Document::append_markdown / append_html / set_markdown).
// Both parsers produce a small intermediate block model (headings, paragraphs, lists, tables,
// code blocks, quotes, rules, inline spans with formatting and links) which is rendered via the
// public Document API so the result is a regular editable Word document with styles, lists,
// real hyperlinks, and shaded table headers.
#include "detail/document_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ooxpress {

using namespace detail;

namespace {

constexpr int kMaxMarkupDepth = 64;
// Maximum nesting depth of the parsed HTML tree (including the synthetic root). Elements
// nested deeper are flattened into the deepest allowed parent: their content is preserved,
// while the tree stays shallow enough for the recursive block walker and the recursive
// node destructor (unbounded nesting would overflow the stack on destruction).
constexpr std::size_t kMaxHtmlNesting = 60;

struct InlineStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool code = false;
    std::string link;
    std::string tooltip;
};

struct InlineSpan {
    std::string text;
    InlineStyle style;
};

enum class MarkupBlockKind {
    Paragraph,
    Heading,
    ListItem,
    Table,
    CodeBlock,
    Quote,
    Rule
};

struct MarkupBlock {
    MarkupBlockKind kind = MarkupBlockKind::Paragraph;
    int level = 0; // heading level 1..6 or list nesting level 0..8
    ListType list_type = ListType::None;
    std::vector<InlineSpan> spans;
    std::vector<std::vector<std::vector<InlineSpan>>> table_cells; // rows -> cells -> spans
    bool header_row = false;
    std::string raw_text; // code block text
};

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

[[nodiscard]] std::string decode_entities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] != '&') {
            out.push_back(text[i++]);
            continue;
        }
        // Entity references are short (name, #123 or #x1F): only the next 12 characters are
        // inspected for ';', so a '&' without a nearby ';' never triggers a scan to the end of
        // the text (quadratic on strings with many bare '&' characters)
        const std::size_t window_end = std::min(text.size(), i + 13);
        std::size_t semi = std::string_view::npos;
        for (std::size_t k = i + 1; k < window_end; ++k) {
            if (text[k] == ';') {
                semi = k;
                break;
            }
        }
        if (semi == std::string_view::npos) {
            out.push_back(text[i++]);
            continue;
        }
        const std::string_view entity = text.substr(i + 1, semi - i - 1);
        bool decoded = true;
        if (entity == "amp") out.push_back('&');
        else if (entity == "lt") out.push_back('<');
        else if (entity == "gt") out.push_back('>');
        else if (entity == "quot") out.push_back('"');
        else if (entity == "apos") out.push_back('\'');
        else if (entity == "nbsp") out += "\xC2\xA0";
        else if (!entity.empty() && entity.front() == '#') {
            std::uint32_t cp = 0;
            bool ok = false;
            if (entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X')) {
                ok = entity.size() <= 9;
                for (std::size_t k = 2; ok && k < entity.size(); ++k) {
                    const char c = entity[k];
                    cp *= 16;
                    if (c >= '0' && c <= '9') cp += static_cast<std::uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') cp += static_cast<std::uint32_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') cp += static_cast<std::uint32_t>(c - 'A' + 10);
                    else ok = false;
                }
            } else {
                ok = entity.size() <= 8;
                for (std::size_t k = 1; ok && k < entity.size(); ++k) {
                    const char c = entity[k];
                    if (c < '0' || c > '9') ok = false;
                    else cp = cp * 10 + static_cast<std::uint32_t>(c - '0');
                }
            }
            if (ok && cp <= 0x10FFFF) {
                append_utf8(out, cp);
            } else {
                decoded = false;
            }
        } else {
            decoded = false;
        }
        if (decoded) {
            i = semi + 1;
        } else {
            out.push_back(text[i++]);
        }
    }
    return out;
}

[[nodiscard]] bool same_inline_style(const InlineStyle& a, const InlineStyle& b) noexcept {
    return a.bold == b.bold && a.italic == b.italic && a.underline == b.underline &&
           a.strike == b.strike && a.code == b.code && a.link == b.link && a.tooltip == b.tooltip;
}

void append_span(std::vector<InlineSpan>& out, std::string text, const InlineStyle& style) {
    if (text.empty()) return;
    if (!out.empty() && same_inline_style(out.back().style, style)) {
        out.back().text += text;
        return;
    }
    out.push_back(InlineSpan{std::move(text), style});
}

[[nodiscard]] std::string_view trim_view(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

[[nodiscard]] bool is_ascii_punct(char c) noexcept {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

// ---- Markdown inline parser ----

// Bracket matching for link labels. The shared scan budget bounds the total work of one inline
// parse: pathological inputs (thousands of unmatched '[' or '<b>' openers) would otherwise scan
// the remaining text for every opener (quadratic).
[[nodiscard]] std::size_t find_matching_bracket(std::string_view text, std::size_t open, std::size_t& budget) {
    int depth = 0;
    for (std::size_t i = open; i < text.size(); ++i) {
        if (budget == 0) return std::string_view::npos;
        --budget;
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
            continue;
        }
        if (text[i] == '[') ++depth;
        else if (text[i] == ']') {
            --depth;
            if (depth == 0) return i;
        }
    }
    return std::string_view::npos;
}

void parse_markdown_inline(std::string_view text,
                           const InlineStyle& base,
                           std::vector<InlineSpan>& out,
                           const MarkupOptions& options,
                           std::size_t& budget,
                           int depth = 0) {
    if (depth > 24) {
        append_span(out, decode_entities(text), base);
        return;
    }
    std::string plain;
    auto flush = [&]() {
        if (!plain.empty()) {
            append_span(out, std::move(plain), base);
            plain.clear();
        }
    };
    // Finds a delimiter from `from` and charges the scanned distance to the shared budget.
    // When the budget is exhausted the search is abandoned and the caller falls back to plain
    // text (see the loop top); normal documents never come close to the limit.
    auto bounded_find = [&](std::string_view needle, std::size_t from) -> std::size_t {
        if (budget == 0 || from >= text.size() || needle.empty()) return std::string_view::npos;
        const std::size_t pos = text.find(needle, from);
        const std::size_t scanned =
            (pos == std::string_view::npos ? text.size() : pos + needle.size()) - from;
        if (scanned >= budget) {
            budget = 0;
            return std::string_view::npos;
        }
        budget -= scanned;
        return pos;
    };

    std::size_t i = 0;
    while (i < text.size()) {
        if (budget == 0) {
            // Safeguard: formatting scans are bounded by the budget proportional to the input
            // length; the remaining text is emitted literally
            flush();
            append_span(out, decode_entities(text.substr(i)), base);
            i = text.size();
            break;
        }
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size() && is_ascii_punct(text[i + 1])) {
            plain.push_back(text[i + 1]);
            i += 2;
            continue;
        }
        if (c == '`' && options.inline_formatting) {
            std::size_t run = 1;
            while (i + run < text.size() && text[i + run] == '`') ++run;
            const std::string delim(run, '`');
            const std::size_t close = bounded_find(delim, i + run);
            if (close != std::string_view::npos) {
                flush();
                std::string code(text.substr(i + run, close - i - run));
                if (code.size() >= 2 && code.front() == ' ' && code.back() == ' ' &&
                    code.find_first_not_of(' ') != std::string::npos) {
                    code = code.substr(1, code.size() - 2);
                }
                InlineStyle style = base;
                style.code = true;
                append_span(out, decode_entities(code), style);
                i = close + run;
                continue;
            }
        }
        // Images ![alt](url) and links [text](url "title")
        if ((c == '[' || (c == '!' && i + 1 < text.size() && text[i + 1] == '[')) && options.links) {
            const bool is_image = (c == '!');
            const std::size_t open = is_image ? i + 1 : i;
            const std::size_t close = find_matching_bracket(text, open, budget);
            if (close != std::string_view::npos && close + 1 < text.size() && text[close + 1] == '(') {
                const std::size_t paren_close = bounded_find(")", close + 2);
                if (paren_close != std::string_view::npos) {
                    std::string_view target = trim_view(text.substr(close + 2, paren_close - close - 2));
                    std::string url;
                    std::string title;
                    const std::size_t space = target.find_first_of(" \t");
                    if (space == std::string_view::npos) {
                        url = std::string(target);
                    } else {
                        url = std::string(target.substr(0, space));
                        std::string_view t = trim_view(target.substr(space + 1));
                        if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') ||
                                              (t.front() == '\'' && t.back() == '\''))) {
                            title = std::string(t.substr(1, t.size() - 2));
                        }
                    }
                    if (url.size() >= 2 && url.front() == '<' && url.back() == '>') {
                        url = url.substr(1, url.size() - 2);
                    }
                    flush();
                    const std::string_view label = text.substr(open + 1, close - open - 1);
                    InlineStyle style = base;
                    if (is_image) {
                        // Images are represented by their alt text (no remote fetches)
                        append_span(out, decode_entities(label), base);
                    } else {
                        style.link = decode_entities(url);
                        style.tooltip = title;
                        parse_markdown_inline(label, style, out, options, budget, depth + 1);
                    }
                    i = paren_close + 1;
                    continue;
                }
            }
        }
        if (options.inline_formatting && text.compare(i, 3, "***") == 0) {
            const std::size_t close = bounded_find("***", i + 3);
            if (close != std::string_view::npos && close > i + 3) {
                flush();
                InlineStyle style = base;
                style.bold = true;
                style.italic = true;
                parse_markdown_inline(text.substr(i + 3, close - i - 3), style, out, options, budget, depth + 1);
                i = close + 3;
                continue;
            }
        }
        if (options.inline_formatting && (text.compare(i, 2, "**") == 0 || text.compare(i, 2, "__") == 0)) {
            const std::string_view delim = text.substr(i, 2);
            const std::size_t close = bounded_find(delim, i + 2);
            if (close != std::string_view::npos && close > i + 2) {
                flush();
                InlineStyle style = base;
                style.bold = true;
                parse_markdown_inline(text.substr(i + 2, close - i - 2), style, out, options, budget, depth + 1);
                i = close + 2;
                continue;
            }
        }
        if (options.inline_formatting && text.compare(i, 2, "~~") == 0) {
            const std::size_t close = bounded_find("~~", i + 2);
            if (close != std::string_view::npos && close > i + 2) {
                flush();
                InlineStyle style = base;
                style.strike = true;
                parse_markdown_inline(text.substr(i + 2, close - i - 2), style, out, options, budget, depth + 1);
                i = close + 2;
                continue;
            }
        }
        if (options.inline_formatting && (c == '*' || c == '_')) {
            const bool underscore_in_word = c == '_' &&
                ((i > 0 && std::isalnum(static_cast<unsigned char>(text[i - 1])) != 0) ||
                 (i + 1 < text.size() && std::isalnum(static_cast<unsigned char>(text[i + 1])) != 0));
            if (!underscore_in_word) {
                std::size_t close = i + 1;
                bool found = false;
                while (close < text.size()) {
                    if (budget == 0) break;
                    --budget;
                    if (text[close] == '\\' && close + 1 < text.size()) {
                        close += 2;
                        continue;
                    }
                    if (text[close] == c) {
                        // Do not close on a double delimiter run
                        if (close + 1 < text.size() && text[close + 1] == c) {
                            close += 2;
                            continue;
                        }
                        found = true;
                        break;
                    }
                    ++close;
                }
                if (found && close > i + 1) {
                    flush();
                    InlineStyle style = base;
                    style.italic = true;
                    parse_markdown_inline(text.substr(i + 1, close - i - 1), style, out, options, budget, depth + 1);
                    i = close + 1;
                    continue;
                }
            }
        }
        if (c == '<' && options.inline_formatting) {
            // A few inline HTML tags commonly found inside Markdown
            struct TagMap {
                const char* tag;
                int kind; // 1 bold, 2 italic, 3 underline, 4 strike, 5 code, 6 break
            };
            static constexpr TagMap kTags[] = {
                {"b", 1}, {"strong", 1}, {"i", 2}, {"em", 2}, {"u", 3},
                {"s", 4}, {"del", 4}, {"strike", 4}, {"code", 5}, {"br", 6}
            };
            bool matched = false;
            for (const TagMap& tm : kTags) {
                const std::string open_tag = std::format("<{}>", tm.tag);
                const std::string close_tag = std::format("</{}>", tm.tag);
                if (tm.kind == 6) {
                    if (text.substr(i).starts_with(open_tag) || text.substr(i).starts_with("<br/>") ||
                        text.substr(i).starts_with("<br />")) {
                        flush();
                        plain.push_back('\n');
                        flush();
                        const std::size_t len = text.substr(i).starts_with(open_tag) ? open_tag.size()
                            : (text.substr(i).starts_with("<br />") ? 6 : 5);
                        i += len;
                        matched = true;
                        break;
                    }
                    continue;
                }
                if (!text.substr(i).starts_with(open_tag)) continue;
                const std::size_t close = bounded_find(close_tag, i + open_tag.size());
                if (close == std::string_view::npos) continue;
                flush();
                InlineStyle style = base;
                if (tm.kind == 1) style.bold = true;
                else if (tm.kind == 2) style.italic = true;
                else if (tm.kind == 3) style.underline = true;
                else if (tm.kind == 4) style.strike = true;
                else if (tm.kind == 5) style.code = true;
                parse_markdown_inline(text.substr(i + open_tag.size(), close - i - open_tag.size()),
                                      style, out, options, budget, depth + 1);
                i = close + close_tag.size();
                matched = true;
                break;
            }
            if (matched) continue;
        }
        if (c == '&') {
            // Entity references are short (name, #123 or #x1F): only a 12-character window is
            // inspected, so '&' characters without a nearby ';' never trigger a long scan
            const std::string_view window = text.substr(i + 1, std::min<std::size_t>(12, text.size() - i - 1));
            const std::size_t rel = window.find(';');
            if (rel != std::string_view::npos) {
                const std::size_t semi = i + 1 + rel;
                const std::string decoded = decode_entities(text.substr(i, semi - i + 1));
                plain += decoded;
                i = semi + 1;
                continue;
            }
        }
        plain.push_back(c);
        ++i;
    }
    flush();
}

// ---- Markdown block parser ----

[[nodiscard]] std::size_t count_leading_spaces(std::string_view line) noexcept {
    std::size_t spaces = 0;
    for (char c : line) {
        if (c == ' ') ++spaces;
        else if (c == '\t') spaces += 4;
        else break;
    }
    return spaces;
}

[[nodiscard]] std::string_view strip_leading_spaces(std::string_view line) noexcept {
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    return line;
}

[[nodiscard]] bool is_horizontal_rule(std::string_view line) {
    std::string compact;
    for (char c : trim_view(line)) {
        if (c == ' ' || c == '\t') continue;
        compact.push_back(c);
    }
    if (compact.size() < 3) return false;
    const char first = compact.front();
    if (first != '-' && first != '*' && first != '_') return false;
    return std::all_of(compact.begin(), compact.end(), [&](char c) { return c == first; });
}

struct ListMarker {
    bool valid = false;
    bool ordered = false;
    std::size_t indent = 0;
    std::size_t content_offset = 0;
};

[[nodiscard]] ListMarker detect_list_marker(std::string_view line) {
    ListMarker m;
    m.indent = count_leading_spaces(line);
    std::string_view s = strip_leading_spaces(line);
    if (s.size() >= 2 && (s[0] == '-' || s[0] == '+' || s[0] == '*') &&
        (s[1] == ' ' || s[1] == '\t')) {
        m.valid = true;
        m.ordered = false;
        m.content_offset = line.size() - s.size() + 2;
        return m;
    }
    std::size_t digits = 0;
    while (digits < s.size() && digits < 9 && s[digits] >= '0' && s[digits] <= '9') ++digits;
    if (digits > 0 && digits + 1 < s.size() && (s[digits] == '.' || s[digits] == ')') &&
        (s[digits + 1] == ' ' || s[digits + 1] == '\t')) {
        m.valid = true;
        m.ordered = true;
        m.content_offset = line.size() - s.size() + digits + 2;
        return m;
    }
    return m;
}

[[nodiscard]] bool is_fence_start(std::string_view line, std::size_t& out_fence_len, char& out_char) {
    const std::string_view s = strip_leading_spaces(line);
    if (s.size() < 3) return false;
    const char c = s.front();
    if (c != '`' && c != '~') return false;
    std::size_t run = 0;
    while (run < s.size() && s[run] == c) ++run;
    if (run < 3) return false;
    out_fence_len = run;
    out_char = c;
    return true;
}

[[nodiscard]] bool is_table_delimiter_row(std::string_view line) {
    std::string_view s = trim_view(line);
    if (s.empty()) return false;
    if (s.front() == '|') s.remove_prefix(1);
    if (s.empty()) return false;
    if (s.back() == '|') s.remove_suffix(1);
    bool any_cell = false;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const std::size_t bar = s.find('|', pos);
        const std::string_view cell = trim_view(bar == std::string_view::npos ? s.substr(pos) : s.substr(pos, bar - pos));
        if (cell.empty()) return false;
        std::size_t k = 0;
        if (cell.front() == ':') ++k;
        std::size_t dashes = 0;
        while (k < cell.size() && cell[k] == '-') {
            ++dashes;
            ++k;
        }
        if (dashes == 0) return false;
        if (k < cell.size() && cell[k] == ':') ++k;
        if (k != cell.size()) return false;
        any_cell = true;
        if (bar == std::string_view::npos) break;
        pos = bar + 1;
    }
    return any_cell;
}

[[nodiscard]] std::vector<std::string> split_table_row(std::string_view line) {
    std::vector<std::string> cells;
    std::string_view s = trim_view(line);
    if (!s.empty() && s.front() == '|') s.remove_prefix(1);
    if (!s.empty() && s.back() == '|' && (s.size() < 2 || s[s.size() - 2] != '\\')) s.remove_suffix(1);
    std::string current;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '|') {
            current.push_back('|');
            ++i;
        } else if (s[i] == '|') {
            cells.push_back(std::string(trim_view(current)));
            current.clear();
        } else {
            current.push_back(s[i]);
        }
    }
    cells.push_back(std::string(trim_view(current)));
    return cells;
}

[[nodiscard]] std::vector<std::string_view> split_lines(std::string_view input, std::string& storage) {
    storage.clear();
    storage.reserve(input.size());
    for (char c : input) {
        if (c == '\r') continue;
        storage.push_back(c);
    }
    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    while (pos <= storage.size()) {
        const std::size_t nl = storage.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(std::string_view(storage).substr(pos));
            break;
        }
        lines.push_back(std::string_view(storage).substr(pos, nl - pos));
        pos = nl + 1;
    }
    return lines;
}

[[nodiscard]] std::vector<MarkupBlock> parse_markdown(std::string_view input, const MarkupOptions& options) {
    std::vector<MarkupBlock> blocks;
    std::string storage;
    const std::vector<std::string_view> lines = split_lines(input, storage);
    std::size_t i = 0;

    auto inline_spans = [&](std::string_view text) {
        std::vector<InlineSpan> spans;
        // Total scan budget of one inline parse: a constant multiple of the text length keeps
        // pathological delimiter/bracket chains linear while normal formatting stays untouched
        std::size_t budget = text.size() * 32 + 256;
        parse_markdown_inline(text, InlineStyle{}, spans, options, budget);
        return spans;
    };

    while (i < lines.size()) {
        const std::string_view line = lines[i];
        const std::string_view trimmed = trim_view(line);
        if (trimmed.empty()) {
            ++i;
            continue;
        }

        // Fenced code block
        {
            std::size_t fence_len = 0;
            char fence_char = 0;
            if (is_fence_start(line, fence_len, fence_char)) {
                ++i;
                std::string code;
                while (i < lines.size()) {
                    const std::string_view candidate = strip_leading_spaces(lines[i]);
                    if (candidate.size() >= fence_len && candidate.front() == fence_char &&
                        candidate.find_first_not_of(fence_char) == std::string_view::npos &&
                        candidate.size() >= fence_len) {
                        ++i;
                        break;
                    }
                    if (!code.empty()) code.push_back('\n');
                    code += lines[i];
                    ++i;
                }
                MarkupBlock block;
                block.kind = options.code_blocks ? MarkupBlockKind::CodeBlock : MarkupBlockKind::Paragraph;
                block.raw_text = std::move(code);
                if (block.kind == MarkupBlockKind::Paragraph) {
                    block.spans.push_back(InlineSpan{block.raw_text, InlineStyle{}});
                }
                blocks.push_back(std::move(block));
                continue;
            }
        }

        // ATX heading
        if (options.headings && trimmed.front() == '#') {
            std::size_t level = 0;
            while (level < trimmed.size() && level < 7 && trimmed[level] == '#') ++level;
            if (level >= 1 && level <= 6 &&
                (level == trimmed.size() || trimmed[level] == ' ' || trimmed[level] == '\t')) {
                std::string_view text = trim_view(trimmed.substr(level));
                // Closing '#' sequence is stripped only when preceded by whitespace ("# Title ###",
                // but not "# C#" where '#' is part of the heading text)
                std::size_t end = text.size();
                while (end > 0 && text[end - 1] == '#') --end;
                if (end == 0) {
                    text = {};
                } else if (text[end - 1] == ' ' || text[end - 1] == '\t') {
                    text = trim_view(text.substr(0, end));
                }
                MarkupBlock block;
                block.kind = MarkupBlockKind::Heading;
                block.level = static_cast<int>(level);
                block.spans = inline_spans(text);
                blocks.push_back(std::move(block));
                ++i;
                continue;
            }
        }

        // Horizontal rule (checked before list markers: "- - -" / "---")
        if (is_horizontal_rule(line)) {
            MarkupBlock block;
            block.kind = options.horizontal_rules ? MarkupBlockKind::Rule : MarkupBlockKind::Paragraph;
            blocks.push_back(std::move(block));
            ++i;
            continue;
        }

        // Blockquote
        if (trimmed.front() == '>') {
            std::string quote_text;
            while (i < lines.size()) {
                const std::string_view q = trim_view(lines[i]);
                if (q.empty() || q.front() != '>') break;
                std::string_view content = q.substr(1);
                if (!content.empty() && content.front() == ' ') content.remove_prefix(1);
                if (!quote_text.empty()) quote_text.push_back(' ');
                quote_text += content;
                ++i;
            }
            MarkupBlock block;
            block.kind = options.blockquotes ? MarkupBlockKind::Quote : MarkupBlockKind::Paragraph;
            block.spans = inline_spans(quote_text);
            blocks.push_back(std::move(block));
            continue;
        }

        // GFM table
        if (options.tables && line.find('|') != std::string_view::npos &&
            i + 1 < lines.size() && is_table_delimiter_row(lines[i + 1])) {
            MarkupBlock block;
            block.kind = MarkupBlockKind::Table;
            block.header_row = true;
            const std::vector<std::string> header = split_table_row(line);
            std::vector<std::vector<InlineSpan>> header_cells;
            header_cells.reserve(header.size());
            for (const std::string& cell : header) header_cells.push_back(inline_spans(cell));
            const std::size_t cols = header_cells.size();
            block.table_cells.push_back(std::move(header_cells));
            i += 2;
            while (i < lines.size()) {
                const std::string_view row_line = trim_view(lines[i]);
                if (row_line.empty() || row_line.find('|') == std::string_view::npos) break;
                if (detect_list_marker(lines[i]).valid) break;
                std::vector<std::string> cells = split_table_row(lines[i]);
                std::vector<std::vector<InlineSpan>> row;
                row.reserve(cols);
                for (std::size_t c = 0; c < cols; ++c) {
                    row.push_back(c < cells.size() ? inline_spans(cells[c]) : std::vector<InlineSpan>{});
                }
                block.table_cells.push_back(std::move(row));
                ++i;
            }
            blocks.push_back(std::move(block));
            continue;
        }

        // List item
        {
            const ListMarker marker = detect_list_marker(line);
            if (marker.valid && options.lists) {
                std::string content(line.substr(std::min(marker.content_offset, line.size())));
                content = std::string(trim_view(content));
                ++i;
                // Continuation lines indented deeper than the marker
                while (i < lines.size()) {
                    const std::string_view next = lines[i];
                    const std::string_view next_trimmed = trim_view(next);
                    if (next_trimmed.empty()) break;
                    if (count_leading_spaces(next) <= marker.indent) break;
                    if (detect_list_marker(next).valid) break;
                    if (next_trimmed.front() == '#' || next_trimmed.front() == '>') break;
                    if (!content.empty()) content.push_back(' ');
                    content += next_trimmed;
                    ++i;
                }
                MarkupBlock block;
                block.kind = MarkupBlockKind::ListItem;
                block.level = std::clamp(static_cast<int>(marker.indent / 2), 0, 8);
                block.list_type = marker.ordered ? ListType::Numbered : ListType::Bulleted;
                block.spans = inline_spans(content);
                blocks.push_back(std::move(block));
                continue;
            }
        }

        // Paragraph: collect lines until a blank line or the start of another block
        std::string paragraph;
        bool pending_hard_break = false;
        while (i < lines.size()) {
            const std::string_view p_line = lines[i];
            const std::string_view p_trimmed = trim_view(p_line);
            if (p_trimmed.empty()) break;
            if (i > 0 && !paragraph.empty()) {
                std::size_t fence_len = 0;
                char fence_char = 0;
                bool block_start = is_fence_start(p_line, fence_len, fence_char) ||
                                   is_horizontal_rule(p_line) ||
                                   detect_list_marker(p_line).valid ||
                                   p_trimmed.front() == '>' ||
                                   (options.headings && p_trimmed.front() == '#');
                if (block_start) break;
                if (options.tables && p_line.find('|') != std::string_view::npos &&
                    i + 1 < lines.size() && is_table_delimiter_row(lines[i + 1])) {
                    break;
                }
            }
            bool hard_break = false;
            if (!p_line.empty() && p_line.back() == '\\') hard_break = true;
            else if (p_line.size() >= 2 && p_line[p_line.size() - 1] == ' ' && p_line[p_line.size() - 2] == ' ') {
                hard_break = true;
            }
            std::string_view piece = trim_view(p_line);
            if (!piece.empty() && piece.back() == '\\') piece.remove_suffix(1);
            if (!paragraph.empty()) {
                // The break belongs to the PREVIOUS line: a hard break suppresses the space join
                paragraph.push_back(pending_hard_break ? '\n' : ' ');
            }
            paragraph += piece;
            pending_hard_break = hard_break;
            ++i;
        }
        if (!paragraph.empty()) {
            MarkupBlock block;
            block.kind = MarkupBlockKind::Paragraph;
            block.spans = inline_spans(paragraph);
            blocks.push_back(std::move(block));
        }
    }
    return blocks;
}

// ---- HTML parser: small tokenizer + tree, then a block walker ----

struct HtmlNode {
    std::string tag; // empty for text nodes
    std::string text;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<std::unique_ptr<HtmlNode>> children;

    [[nodiscard]] std::string attr(std::string_view name) const {
        for (const auto& [k, v] : attrs) {
            if (k == name) return v;
        }
        return {};
    }
};

[[nodiscard]] bool is_void_html_tag(std::string_view tag) noexcept {
    return tag == "br" || tag == "img" || tag == "hr" || tag == "meta" || tag == "link" ||
           tag == "input" || tag == "wbr" || tag == "col" || tag == "source";
}

[[nodiscard]] HtmlNode parse_html(std::string_view html) {
    HtmlNode root;
    root.tag = "#root";
    std::vector<HtmlNode*> stack;
    stack.push_back(&root);

    std::size_t i = 0;
    std::string text;
    auto flush_text = [&]() {
        if (!text.empty()) {
            auto node = std::make_unique<HtmlNode>();
            node->text = decode_entities(text);
            stack.back()->children.push_back(std::move(node));
            text.clear();
        }
    };

    while (i < html.size()) {
        if (html[i] != '<') {
            text.push_back(html[i++]);
            continue;
        }
        if (html.compare(i, 4, "<!--") == 0) {
            const std::size_t end = html.find("-->", i + 4);
            i = (end == std::string_view::npos) ? html.size() : end + 3;
            continue;
        }
        if (i + 1 < html.size() && (html[i + 1] == '!' || html[i + 1] == '?')) {
            const std::size_t end = html.find('>', i + 2);
            i = (end == std::string_view::npos) ? html.size() : end + 1;
            continue;
        }
        const std::size_t close = html.find('>', i + 1);
        if (close == std::string_view::npos) {
            // No '>' anywhere in the rest of the input: the remainder is plain text, stop
            // retrying the search for every following '<' (quadratic on "<" * N)
            text.append(html.substr(i));
            i = html.size();
            break;
        }
        flush_text();
        const std::string_view inside = trim_view(html.substr(i + 1, close - i - 1));
        i = close + 1;
        if (inside.empty()) continue;
        if (inside.front() == '/') {
            std::string tag(trim_view(inside.substr(1)));
            std::transform(tag.begin(), tag.end(), tag.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (std::size_t s = stack.size(); s-- > 1;) {
                if (stack[s]->tag == tag) {
                    stack.resize(s);
                    break;
                }
            }
            continue;
        }
        bool self_closing = inside.back() == '/';
        std::string_view content = self_closing ? trim_view(inside.substr(0, inside.size() - 1)) : inside;
        std::size_t name_end = 0;
        while (name_end < content.size() &&
               !std::isspace(static_cast<unsigned char>(content[name_end]))) {
            ++name_end;
        }
        std::string tag(content.substr(0, name_end));
        std::transform(tag.begin(), tag.end(), tag.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (tag.empty()) continue;
        auto node_ptr = std::make_unique<HtmlNode>();
        HtmlNode& node = *node_ptr;
        node.tag = tag;
        // Attributes
        std::size_t p = name_end;
        while (p < content.size()) {
            while (p < content.size() && std::isspace(static_cast<unsigned char>(content[p]))) ++p;
            if (p >= content.size()) break;
            std::size_t n0 = p;
            while (p < content.size() && !std::isspace(static_cast<unsigned char>(content[p])) &&
                   content[p] != '=' && content[p] != '/') {
                ++p;
            }
            std::string aname(content.substr(n0, p - n0));
            std::transform(aname.begin(), aname.end(), aname.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            while (p < content.size() && std::isspace(static_cast<unsigned char>(content[p]))) ++p;
            std::string avalue;
            if (p < content.size() && content[p] == '=') {
                ++p;
                while (p < content.size() && std::isspace(static_cast<unsigned char>(content[p]))) ++p;
                if (p < content.size() && (content[p] == '"' || content[p] == '\'')) {
                    const char q = content[p++];
                    const std::size_t q_end = content.find(q, p);
                    if (q_end == std::string_view::npos) {
                        avalue = std::string(content.substr(p));
                        p = content.size();
                    } else {
                        avalue = decode_entities(content.substr(p, q_end - p));
                        p = q_end + 1;
                    }
                } else {
                    const std::size_t v0 = p;
                    while (p < content.size() && !std::isspace(static_cast<unsigned char>(content[p]))) ++p;
                    avalue = decode_entities(content.substr(v0, p - v0));
                }
            }
            if (!aname.empty()) node.attrs.emplace_back(std::move(aname), std::move(avalue));
        }
        if (self_closing || is_void_html_tag(tag)) {
            stack.back()->children.push_back(std::move(node_ptr));
        } else {
            HtmlNode* raw = node_ptr.get();
            stack.back()->children.push_back(std::move(node_ptr));
            // Deeper elements are flattened into the current parent (see kMaxHtmlNesting)
            if (stack.size() < kMaxHtmlNesting) {
                stack.push_back(raw);
            }
        }
    }
    flush_text();
    return root;
}

void collect_html_inline(const HtmlNode& node,
                         const InlineStyle& style,
                         std::vector<InlineSpan>& out,
                         const MarkupOptions& options,
                         int depth = 0) {
    if (depth > kMaxMarkupDepth) return;
    for (const auto& child_ptr : node.children) {
        const HtmlNode& child = *child_ptr;
        if (child.tag.empty()) {
            append_span(out, child.text, style);
            continue;
        }
        const std::string& tag = child.tag;
        InlineStyle next = style;
        bool recurse = true;
        bool handled = true;
        if (tag == "b" || tag == "strong") next.bold = true;
        else if (tag == "i" || tag == "em") next.italic = true;
        else if (tag == "u" || tag == "ins") next.underline = true;
        else if (tag == "s" || tag == "del" || tag == "strike") next.strike = true;
        else if (tag == "code" || tag == "kbd" || tag == "tt") next.code = true;
        else if (tag == "a") {
            if (options.links) {
                next.link = child.attr("href");
                next.tooltip = child.attr("title");
            }
        } else if (tag == "br") {
            append_span(out, "\n", style);
            recurse = false;
        } else if (tag == "img") {
            const std::string alt = child.attr("alt");
            if (!alt.empty()) append_span(out, alt, style);
            recurse = false;
        } else if (tag == "script" || tag == "style") {
            recurse = false;
        } else {
            handled = false;
        }
        (void)handled;
        if (recurse) collect_html_inline(child, next, out, options, depth + 1);
    }
}

[[nodiscard]] bool html_has_block_children(const HtmlNode& node) {
    static constexpr const char* kBlocks[] = {
        "p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "table", "pre", "blockquote", "hr"
    };
    for (const auto& c_ptr : node.children) {
        const HtmlNode& c = *c_ptr;
        if (c.tag.empty()) continue;
        for (const char* b : kBlocks) {
            if (c.tag == b) return true;
        }
    }
    return false;
}

void collect_html_text(const HtmlNode& node, std::string& out, int depth = 0) {
    if (depth > kMaxMarkupDepth) return;
    for (const auto& c_ptr : node.children) {
        const HtmlNode& c = *c_ptr;
        if (c.tag.empty()) out += c.text;
        else if (c.tag == "br") out.push_back('\n');
        else collect_html_text(c, out, depth + 1);
    }
}

void walk_html_blocks(const HtmlNode& parent,
                      int quote_depth,
                      ListType list_type,
                      int list_level,
                      std::vector<MarkupBlock>& out,
                      const MarkupOptions& options,
                      int depth = 0) {
    // The parsed tree depth is bounded by kMaxHtmlNesting; list items may add one extra
    // recursion level (nested table/pre inside li), so the walker allows twice that budget
    if (depth > 2 * kMaxMarkupDepth) return;

    std::vector<InlineSpan> pending;
    auto append_to_pending = [&](const std::vector<InlineSpan>& spans) {
        for (const InlineSpan& span : spans) append_span(pending, span.text, span.style);
    };
    pending.reserve(8);

    auto flush_pending = [&]() {
        if (pending.empty()) return;
        bool only_space = true;
        for (const InlineSpan& span : pending) {
            if (span.text.find_first_not_of(" \t\n") != std::string::npos) {
                only_space = false;
                break;
            }
        }
        if (only_space) {
            pending.clear();
            return;
        }
        MarkupBlock block;
        block.kind = quote_depth > 0 && options.blockquotes ? MarkupBlockKind::Quote : MarkupBlockKind::Paragraph;
        block.spans = std::move(pending);
        pending.clear();
        out.push_back(std::move(block));
    };

    for (const auto& child_ptr : parent.children) {
        const HtmlNode& child = *child_ptr;
        if (child.tag.empty()) {
            append_span(pending, child.text, InlineStyle{});
            continue;
        }
        const std::string& tag = child.tag;
        if (tag == "h1" || tag == "h2" || tag == "h3" || tag == "h4" || tag == "h5" || tag == "h6") {
            flush_pending();
            MarkupBlock block;
            block.kind = options.headings ? MarkupBlockKind::Heading : MarkupBlockKind::Paragraph;
            block.level = tag[1] - '0';
            collect_html_inline(child, InlineStyle{}, block.spans, options);
            out.push_back(std::move(block));
        } else if (tag == "p") {
            flush_pending();
            if (html_has_block_children(child)) {
                walk_html_blocks(child, quote_depth, list_type, list_level, out, options, depth + 1);
            } else {
                MarkupBlock block;
                block.kind = quote_depth > 0 && options.blockquotes ? MarkupBlockKind::Quote : MarkupBlockKind::Paragraph;
                collect_html_inline(child, InlineStyle{}, block.spans, options);
                out.push_back(std::move(block));
            }
        } else if (tag == "div" || tag == "section" || tag == "article" || tag == "main" ||
                   tag == "header" || tag == "footer" || tag == "body" || tag == "html") {
            flush_pending();
            walk_html_blocks(child, quote_depth, list_type, list_level, out, options, depth + 1);
        } else if (tag == "ul" || tag == "ol") {
            flush_pending();
            const ListType type = (tag == "ol") ? ListType::Numbered : ListType::Bulleted;
            walk_html_blocks(child, quote_depth, type, list_level + 1, out, options, depth + 1);
        } else if (tag == "li") {
            flush_pending();
            MarkupBlock block;
            block.kind = options.lists ? MarkupBlockKind::ListItem : MarkupBlockKind::Paragraph;
            block.list_type = list_type == ListType::None ? ListType::Bulleted : list_type;
            block.level = std::clamp(list_level > 0 ? list_level - 1 : 0, 0, 8);
            for (const auto& c_ptr : child.children) {
                const HtmlNode& c = *c_ptr;
                if (!c.tag.empty() && (c.tag == "ul" || c.tag == "ol" || c.tag == "table" || c.tag == "pre")) continue;
                if (c.tag.empty()) {
                    append_span(block.spans, c.text, InlineStyle{});
                } else {
                    collect_html_inline(c, InlineStyle{}, block.spans, options);
                }
            }
            out.push_back(std::move(block));
            for (const auto& c_ptr : child.children) {
                const HtmlNode& c = *c_ptr;
                if (c.tag == "ul" || c.tag == "ol") {
                    walk_html_blocks(c, quote_depth, c.tag == "ol" ? ListType::Numbered : ListType::Bulleted,
                                     list_level + 1, out, options, depth + 1);
                } else if (c.tag == "table" || c.tag == "pre") {
                    // Walk the nested block itself (not the whole li again: its text was already
                    // emitted above and must not be duplicated)
                    walk_html_blocks(c, quote_depth, list_type, list_level, out, options, depth + 1);
                }
            }
        } else if (tag == "table") {
            flush_pending();
            MarkupBlock block;
            block.kind = options.tables ? MarkupBlockKind::Table : MarkupBlockKind::Paragraph;
            bool first_row = true;
            for (const auto& section_ptr : child.children) {
                const HtmlNode& section = *section_ptr;
                auto process_row = [&](const HtmlNode& tr) {
                    if (tr.tag != "tr") return;
                    std::vector<std::vector<InlineSpan>> row;
                    bool has_th = false;
                    for (const auto& cell_ptr : tr.children) {
                        const HtmlNode& cell = *cell_ptr;
                        if (cell.tag != "td" && cell.tag != "th") continue;
                        if (cell.tag == "th") has_th = true;
                        std::vector<InlineSpan> spans;
                        collect_html_inline(cell, InlineStyle{}, spans, options);
                        row.push_back(std::move(spans));
                    }
                    if (!row.empty()) {
                        if (first_row && has_th) block.header_row = true;
                        first_row = false;
                        block.table_cells.push_back(std::move(row));
                    }
                };
                if (section.tag == "tr") process_row(section);
                else if (section.tag == "thead" || section.tag == "tbody" || section.tag == "tfoot") {
                    for (const auto& tr_ptr : section.children) process_row(*tr_ptr);
                }
            }
            out.push_back(std::move(block));
        } else if (tag == "pre") {
            flush_pending();
            MarkupBlock block;
            block.kind = options.code_blocks ? MarkupBlockKind::CodeBlock : MarkupBlockKind::Paragraph;
            collect_html_text(child, block.raw_text);
            while (!block.raw_text.empty() && (block.raw_text.front() == '\n' || block.raw_text.front() == '\r')) {
                block.raw_text.erase(block.raw_text.begin());
            }
            if (block.kind == MarkupBlockKind::Paragraph) {
                block.spans.push_back(InlineSpan{block.raw_text, InlineStyle{}});
            }
            out.push_back(std::move(block));
        } else if (tag == "blockquote") {
            flush_pending();
            walk_html_blocks(child, quote_depth + 1, list_type, list_level, out, options, depth + 1);
        } else if (tag == "hr") {
            flush_pending();
            MarkupBlock block;
            block.kind = options.horizontal_rules ? MarkupBlockKind::Rule : MarkupBlockKind::Paragraph;
            out.push_back(std::move(block));
        } else if (tag == "script" || tag == "style" || tag == "head") {
            // skipped
        } else {
            // Inline element at block level: collect as inline spans
            std::vector<InlineSpan> spans;
            collect_html_inline(child, InlineStyle{}, spans, options);
            append_to_pending(spans);
        }
    }
    flush_pending();
}

// ---- Rendering the markup model through the public Document API ----

[[nodiscard]] TextStyle text_style_for(const InlineStyle& style, const MarkupOptions& options,
                                       bool force_bold = false) {
    TextStyle ts;
    ts.bold = (options.inline_formatting && style.bold) || force_bold;
    ts.italic = options.inline_formatting && style.italic;
    ts.underline = options.inline_formatting && style.underline;
    ts.strikethrough = options.inline_formatting && style.strike;
    if (style.code && options.inline_formatting) {
        ts.font_family = options.monospace_font;
        ts.font_size_pt = options.code_font_size_pt;
        ts.background_hex = options.code_background_hex;
    }
    if (!style.link.empty() && options.links) {
        ts.underline = true;
        ts.color_hex = options.link_color_hex;
    }
    return ts;
}

void append_spans_to_paragraph(Document& doc,
                               Paragraph& para,
                               const std::vector<InlineSpan>& spans,
                               const MarkupOptions& options,
                               bool force_bold = false) {
    for (const InlineSpan& span : spans) {
        if (span.text.empty()) continue;
        TextStyle ts = text_style_for(span.style, options, force_bold);
        if (!span.style.link.empty() && options.links) {
            if (span.style.link.front() == '#') {
                (void)para.add_internal_hyperlink(span.style.link.substr(1), span.text, ts, span.style.tooltip);
            } else {
                (void)doc.add_hyperlink(para, span.text, span.style.link, ts, span.style.tooltip);
            }
        } else {
            (void)para.add_run(span.text, ts);
        }
    }
}

[[nodiscard]] std::size_t render_markup_blocks(Document& doc,
                                               const std::vector<MarkupBlock>& blocks,
                                               const MarkupOptions& options) {
    std::size_t created = 0;
    for (const MarkupBlock& block : blocks) {
        switch (block.kind) {
            case MarkupBlockKind::Heading: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                append_spans_to_paragraph(doc, p, block.spans, options);
                p.set_heading_level(std::clamp(block.level, 1, 9));
                p.set_keep_with_next(true);
                ++created;
                break;
            }
            case MarkupBlockKind::Paragraph: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                append_spans_to_paragraph(doc, p, block.spans, options);
                p.set_spacing(0.0, 6.0, 1.15);
                ++created;
                break;
            }
            case MarkupBlockKind::ListItem: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                append_spans_to_paragraph(doc, p, block.spans, options);
                if (options.lists) {
                    p.set_list(block.list_type == ListType::Numbered ? ListType::Numbered : ListType::Bulleted,
                               std::clamp(block.level, 0, 8));
                }
                p.set_spacing(0.0, 2.0, 1.15);
                ++created;
                break;
            }
            case MarkupBlockKind::CodeBlock: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                TextStyle ts;
                ts.font_family = options.monospace_font;
                ts.font_size_pt = options.code_font_size_pt;
                ts.color_hex = "1F1F1F";
                (void)p.add_run(block.raw_text, ts);
                p.set_shading(options.code_background_hex);
                p.set_border(BorderPosition::Left, Border{.style = BorderStyle::Single, .size_pt = 2.5,
                                                          .color_hex = "A6A6A6", .space_pt = 4.0});
                p.set_indent(6.0, 0.0, 0.0);
                p.set_spacing(4.0, 8.0, 1.0);
                ++created;
                break;
            }
            case MarkupBlockKind::Quote: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                std::vector<InlineSpan> spans = block.spans;
                for (InlineSpan& span : spans) span.style.italic = true;
                append_spans_to_paragraph(doc, p, spans, options);
                for (TextRun run : p.runs()) run.set_color(options.quote_color_hex);
                p.set_border(BorderPosition::Left, Border{.style = BorderStyle::Single, .size_pt = 3.0,
                                                          .color_hex = "BFBFBF", .space_pt = 6.0});
                p.set_indent(12.0, 0.0, 0.0);
                p.set_spacing(2.0, 8.0, 1.15);
                ++created;
                break;
            }
            case MarkupBlockKind::Rule: {
                Paragraph p = doc.add_paragraph();
                if (!p) break;
                p.set_border(BorderPosition::Bottom, Border{.style = BorderStyle::Single, .size_pt = 0.75,
                                                            .color_hex = "808080", .space_pt = 1.0});
                p.set_spacing(2.0, 6.0, 1.0);
                ++created;
                break;
            }
            case MarkupBlockKind::Table: {
                if (!options.tables || block.table_cells.empty()) {
                    for (const auto& row : block.table_cells) {
                        Paragraph p = doc.add_paragraph();
                        if (!p) continue;
                        for (const auto& cell : row) {
                            if (!p.runs().empty()) (void)p.add_run(" | ");
                            append_spans_to_paragraph(doc, p, cell, options);
                        }
                        ++created;
                    }
                    break;
                }
                std::size_t cols = 0;
                for (const auto& row : block.table_cells) cols = std::max(cols, row.size());
                if (cols == 0) break;
                const std::size_t rows = block.table_cells.size();
                Table table = doc.add_table(rows, cols);
                if (!table) break;
                table.set_borders(Border{.style = BorderStyle::Single, .size_pt = 0.5,
                                         .color_hex = "A6A6A6", .space_pt = 0.0});
                if (block.header_row && rows > 0) table.set_header_row(1);
                const std::vector<double> widths(cols, 450.0 / static_cast<double>(cols));
                table.set_column_widths(widths);
                for (std::size_t r = 0; r < rows; ++r) {
                    const bool is_header = block.header_row && r == 0;
                    for (std::size_t c = 0; c < cols; ++c) {
                        TableCell cell = table.cell(r, c);
                        if (!cell) continue;
                        if (is_header) cell.set_background_color(options.table_header_background_hex);
                        auto paras = cell.paragraphs();
                        Paragraph p = paras.empty() ? cell.add_paragraph() : paras.front();
                        if (r < block.table_cells.size() && c < block.table_cells[r].size()) {
                            append_spans_to_paragraph(doc, p, block.table_cells[r][c], options, is_header);
                        }
                        p.set_spacing(0.0, 2.0, 1.0);
                    }
                }
                ++created;
                break;
            }
        }
    }
    return created;
}

} // namespace

std::size_t Document::append_markdown(std::string_view markdown, const MarkupOptions& options) {
    if (!m_impl) return 0;
    const std::vector<MarkupBlock> blocks = parse_markdown(markdown, options);
    const std::size_t created = render_markup_blocks(*this, blocks, options);
    m_impl->invalidate_dom_caches();
    return created;
}

std::size_t Document::append_html(std::string_view html, const MarkupOptions& options) {
    if (!m_impl) return 0;
    const HtmlNode root = parse_html(html);
    std::vector<MarkupBlock> blocks;
    walk_html_blocks(root, 0, ListType::None, 0, blocks, options);
    const std::size_t created = render_markup_blocks(*this, blocks, options);
    m_impl->invalidate_dom_caches();
    return created;
}

void Document::set_markdown(std::string_view markdown, const MarkupOptions& options) {
    if (!m_impl) return;
    clear();
    (void)append_markdown(markdown, options);
}

} // namespace ooxpress
