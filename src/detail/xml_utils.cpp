#include "xml_utils.hpp"
#include "shared_mutex.hpp"
#include "ooxpress/document.hpp"
#include "ooxpress/paragraph.hpp"
#include "ooxpress/table.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ooxpress::detail {

// ============================================================================
// Ref-Counted AnchorBlock (Use-After-Free protection without global leaks)
// ============================================================================
struct AnchorBlock {
    std::atomic<Document*> owner{nullptr};
    std::atomic<std::size_t> ref_count{1};
    // DOM epoch: incremented on every structural subtree removal (remove_table,
    // remove_paragraph, remove_row, clear, set_text/remove_run with subtree removal, etc.).
    // Wrappers capture the value at creation time
    std::atomic<std::uint64_t> dom_epoch{0};
    // Tombstone registry of retired nodes: pointer -> removal epoch. A wrapper's is_valid()
    // checks whether ITS node was retired after the epoch was captured (Use-After-Free protection
    // on freed pugixml nodes). Pointers in the registry may be reused by the pugixml allocator:
    // a re-insertion with a new epoch overwrites the tombstone, and an entry with an epoch SMALLER
    // than the captured one does not invalidate a wrapper created after the reuse
    mutable SharedMutex retired_mutex;
    std::unordered_map<const void*, std::uint64_t> retired_nodes;
    // When the registry overflows it is cleared and this floor is raised to the removal epoch.
    // Wrappers created before the clear (captured epoch < floor) are treated as retired: a false
    // invalidation is safe, unlike losing a tombstone and reading a freed node
    std::uint64_t retired_floor_epoch = 0;

    explicit AnchorBlock(Document* initial_owner) noexcept : owner(initial_owner) {}
};

void anchor_retain(AnchorBlock* block) noexcept {
    if (block) {
        block->ref_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void anchor_release(AnchorBlock* block) noexcept {
    if (block && block->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete block;
    }
}

Document* anchor_get_owner(const AnchorBlock* block) noexcept {
    return block ? block->owner.load(std::memory_order_acquire) : nullptr;
}

DocumentAnchor create_document_anchor(Document* initial_owner) noexcept {
    try {
        auto* block = new AnchorBlock(initial_owner);
        DocumentAnchor anchor(block);
        anchor_release(block); // Balance the initial ref_count = 1
        return anchor;
    } catch (...) {
        return DocumentAnchor{};
    }
}

void anchor_set_owner(AnchorBlock* block, Document* new_owner) noexcept {
    if (block) {
        block->owner.store(new_owner, std::memory_order_release);
    }
}

std::uint64_t anchor_dom_epoch(const AnchorBlock* block) noexcept {
    return block ? block->dom_epoch.load(std::memory_order_acquire) : 0;
}

void anchor_bump_dom_epoch(AnchorBlock* block) noexcept {
    if (block) {
        block->dom_epoch.fetch_add(1, std::memory_order_acq_rel);
    }
}

// Upper bound of the tombstone registry: under long-lived churn (hundreds of thousands of create/remove)
// the registry is cleared to bound memory growth. A floor epoch is recorded together with the clear:
// every wrapper created before the clear is then considered retired (conservative invalidation),
// so no live wrapper can silently point to a freed node after the map is emptied
constexpr std::size_t kMaxRetiredNodes = 262144;

bool anchor_node_retired_since(const AnchorBlock* block, const void* node_ptr, std::uint64_t since_epoch) noexcept {
    if (!block || !node_ptr) return false;
    // Fast path: no subtree removal happened since the wrapper was created. A removal always
    // increments dom_epoch, so a node of such a wrapper cannot have been retired
    if (block->dom_epoch.load(std::memory_order_acquire) <= since_epoch) return false;
    std::shared_lock<SharedMutex> lock(block->retired_mutex);
    if (since_epoch < block->retired_floor_epoch) return true;
    const auto it = block->retired_nodes.find(node_ptr);
    return it != block->retired_nodes.end() && it->second > since_epoch;
}

void anchor_retire_subtree(AnchorBlock* block, pugi::xml_node subtree) noexcept {
    if (!block || !subtree) return;
    const std::uint64_t removal_epoch = block->dom_epoch.fetch_add(1, std::memory_order_acq_rel) + 1;

    // Iterative traversal with an explicit heap stack: NO depth limit (unlike for_each_descendant),
    // otherwise nodes deeper than kMaxDomDepth would not get a tombstone and wrappers on them would
    // stay "valid" after their DOM subtree is freed (Use-After-Free)
    try {
        std::vector<std::pair<const void*, std::uint64_t>> retired;
        retired.reserve(16);
        if (const void* root_ptr = subtree.internal_object()) {
            retired.emplace_back(root_ptr, removal_epoch);
        }
        std::vector<pugi::xml_node> stack;
        stack.reserve(16);
        for (pugi::xml_node c = subtree.first_child(); c; c = c.next_sibling()) {
            stack.push_back(c);
        }
        while (!stack.empty()) {
            pugi::xml_node cur = stack.back();
            stack.pop_back();
            if (const void* ptr = cur.internal_object()) {
                retired.emplace_back(ptr, removal_epoch);
            }
            for (pugi::xml_node c = cur.first_child(); c; c = c.next_sibling()) {
                stack.push_back(c);
            }
        }

        std::unique_lock<SharedMutex> lock(block->retired_mutex);
        if (block->retired_nodes.size() + retired.size() > kMaxRetiredNodes) {
            block->retired_nodes.clear();
            if (removal_epoch > block->retired_floor_epoch) {
                block->retired_floor_epoch = removal_epoch;
            }
        }
        for (const auto& [ptr, epoch] : retired) {
            block->retired_nodes[ptr] = epoch;
        }
    } catch (...) {
        // Allocation failure: the epoch was already incremented, nothing else can be done in noexcept
    }
}

namespace {
std::atomic<std::size_t> g_drawing_id{100};
std::atomic<int> g_bookmark_id{1};

struct TagRankEntry {
    std::string_view name;
    int rank;
};

template <std::size_t N>
consteval bool is_sorted_rank_table(const std::array<TagRankEntry, N>& table) noexcept {
    for (std::size_t i = 1; i < N; ++i) {
        if (table[i - 1].name >= table[i].name) return false;
    }
    return true;
}

template <std::size_t N>
[[nodiscard]] int lookup_tag_rank(const std::array<TagRankEntry, N>& table,
                                  std::string_view name,
                                  int fallback_rank = 999) noexcept {
    std::size_t lo = 0;
    std::size_t hi = N;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const std::string_view cur = table[mid].name;
        if (cur == name) return table[mid].rank;
        if (cur < name) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return fallback_rank;
}

// Alphabetically sorted rank tables for ECMA-376 XSD sequences
constexpr auto kRPrRanks = std::to_array<TagRankEntry>({
    {"w:b", 30},
    {"w:bCs", 35},
    {"w:bdr", 170},
    {"w:caps", 50},
    {"w:color", 110},
    {"w:cs", 200},
    {"w:del", 2},
    {"w:dstrike", 65},
    {"w:eastAsianLayout", 215},
    {"w:effect", 165},
    {"w:em", 205},
    {"w:emboss", 80},
    {"w:fitText", 185},
    {"w:highlight", 150},
    {"w:i", 40},
    {"w:iCs", 45},
    {"w:imprint", 85},
    {"w:ins", 3},
    {"w:kern", 125},
    {"w:lang", 210},
    {"w:moveFrom", 4},
    {"w:moveTo", 5},
    {"w:noProof", 90},
    {"w:oMath", 225},
    {"w:outline", 70},
    {"w:position", 130},
    {"w:rFonts", 20},
    {"w:rPrChange", 230},
    {"w:rStyle", 10},
    {"w:rtl", 195},
    {"w:shadow", 75},
    {"w:shd", 180},
    {"w:smallCaps", 55},
    {"w:snapToGrid", 95},
    {"w:spacing", 115},
    {"w:specVanish", 220},
    {"w:strike", 60},
    {"w:sz", 140},
    {"w:szCs", 145},
    {"w:u", 160},
    {"w:vanish", 100},
    {"w:vertAlign", 190},
    {"w:w", 120},
    {"w:webHidden", 105}
});
static_assert(is_sorted_rank_table(kRPrRanks), "kRPrRanks must be sorted by tag name");

constexpr auto kPPrRanks = std::to_array<TagRankEntry>({
    {"w:adjustRightInd", 200},
    {"w:autoSpaceDE", 170},
    {"w:autoSpaceDN", 180},
    {"w:bidi", 190},
    {"w:cnfStyle", 330},
    {"w:contextualSpacing", 240},
    {"w:divId", 320},
    {"w:framePr", 50},
    {"w:ind", 230},
    {"w:jc", 270},
    {"w:keepLines", 30},
    {"w:keepNext", 20},
    {"w:kinsoku", 130},
    {"w:mirrorIndents", 250},
    {"w:numPr", 70},
    {"w:outlineLvl", 310},
    {"w:overflowPunct", 150},
    {"w:pBdr", 90},
    {"w:pPrChange", 360},
    {"w:pStyle", 10},
    {"w:pageBreakBefore", 40},
    {"w:rPr", 340},
    {"w:sectPr", 350},
    {"w:shd", 100},
    {"w:snapToGrid", 210},
    {"w:spacing", 220},
    {"w:suppressAutoHyphens", 120},
    {"w:suppressLineNumbers", 80},
    {"w:suppressOverlap", 260},
    {"w:tabs", 110},
    {"w:textAlignment", 290},
    {"w:textDirection", 280},
    {"w:textboxTightWrap", 300},
    {"w:topLinePunct", 160},
    {"w:widowControl", 60},
    {"w:wordWrap", 140}
});
static_assert(is_sorted_rank_table(kPPrRanks), "kPPrRanks must be sorted by tag name");

constexpr auto kTcPrRanks = std::to_array<TagRankEntry>({
    {"w:cellDel", 160},
    {"w:cellIns", 150},
    {"w:cellMerge", 170},
    {"w:cnfStyle", 10},
    {"w:gridSpan", 30},
    {"w:hMerge", 40},
    {"w:headers", 140},
    {"w:hideMark", 130},
    {"w:noWrap", 80},
    {"w:shd", 70},
    {"w:tcBorders", 60},
    {"w:tcFitText", 110},
    {"w:tcMar", 90},
    {"w:tcPrChange", 180},
    {"w:tcW", 20},
    {"w:textDirection", 100},
    {"w:vAlign", 120},
    {"w:vMerge", 50}
});
static_assert(is_sorted_rank_table(kTcPrRanks), "kTcPrRanks must be sorted by tag name");

constexpr auto kTrPrRanks = std::to_array<TagRankEntry>({
    {"w:cantSplit", 70},
    {"w:cnfStyle", 10},
    {"w:del", 150},
    {"w:divId", 20},
    {"w:gridAfter", 40},
    {"w:gridBefore", 30},
    {"w:hidden", 130},
    {"w:ins", 140},
    {"w:jc", 120},
    {"w:tblCellSpacing", 100},
    {"w:tblHeader", 90},
    {"w:tblInd", 110},
    {"w:trHeight", 80},
    {"w:trPrChange", 160},
    {"w:wAfter", 60},
    {"w:wBefore", 50}
});
static_assert(is_sorted_rank_table(kTrPrRanks), "kTrPrRanks must be sorted by tag name");

constexpr auto kTblPrRanks = std::to_array<TagRankEntry>({
    {"w:bidiVisual", 40},
    {"w:jc", 80},
    {"w:shd", 120},
    {"w:tblBorders", 110},
    {"w:tblCaption", 160},
    {"w:tblCellMar", 140},
    {"w:tblCellSpacing", 90},
    {"w:tblDescription", 170},
    {"w:tblInd", 100},
    {"w:tblLayout", 130},
    {"w:tblLook", 150},
    {"w:tblOverlap", 30},
    {"w:tblPrChange", 180},
    {"w:tblStyle", 10},
    {"w:tblStyleColBandSize", 60},
    {"w:tblStyleRowBandSize", 50},
    {"w:tblW", 70},
    {"w:tblpPr", 20}
});
static_assert(is_sorted_rank_table(kTblPrRanks), "kTblPrRanks must be sorted by tag name");

constexpr auto kSectPrRanks = std::to_array<TagRankEntry>({
    {"w:bidi", 180},
    {"w:cols", 120},
    {"w:docGrid", 200},
    {"w:endnotePr", 40},
    {"w:footerReference", 20},
    {"w:footnotePr", 30},
    {"w:formProt", 130},
    {"w:headerReference", 10},
    {"w:lnNumType", 100},
    {"w:noEndnote", 150},
    {"w:paperSrc", 80},
    {"w:pgBorders", 90},
    {"w:pgMar", 70},
    {"w:pgNumType", 110},
    {"w:pgSz", 60},
    {"w:printerSettings", 210},
    {"w:rtlGutter", 190},
    {"w:sectPrChange", 220},
    {"w:textDirection", 170},
    {"w:titlePg", 160},
    {"w:type", 50},
    {"w:vAlign", 140}
});
static_assert(is_sorted_rank_table(kSectPrRanks), "kSectPrRanks must be sorted by tag name");

constexpr auto kSettingsRanksTable = std::to_array<TagRankEntry>({
    {"m:mathPr", 490},
    {"sl:schemaLibrary", 590},
    {"w:activeWritingStyle", 135},
    {"w:alignBordersAndEdges", 105},
    {"w:alwaysMergeEmptyNamespace", 410},
    {"w:alwaysShowPlaceholderText", 380},
    {"w:attachedSchema", 500},
    {"w:attachedTemplate", 150},
    {"w:autoFormatOverride", 205},
    {"w:autoHyphenation", 225},
    {"w:bookFoldPrinting", 280},
    {"w:bookFoldPrintingSheets", 285},
    {"w:bookFoldRevPrinting", 275},
    {"w:bordersDoNotSurroundFooter", 115},
    {"w:bordersDoNotSurroundHeader", 110},
    {"w:captions", 560},
    {"w:characterSpacingControl", 335},
    {"w:clickAndTypeStyle", 255},
    {"w:clrSchemeMapping", 520},
    {"w:compat", 460},
    {"w:consecutiveHyphenLimit", 230},
    {"w:decimalSymbol", 620},
    {"w:defaultTabStop", 220},
    {"w:defaultTableStyle", 260},
    {"w:displayBackgroundShape", 60},
    {"w:displayHorizontalDrawingGridEvery", 300},
    {"w:displayVerticalDrawingGridEvery", 305},
    {"w:doNotAutoCompressPictures", 540},
    {"w:doNotDemarcateInvalidXml", 385},
    {"w:doNotDisplayPageBoundaries", 50},
    {"w:doNotEmbedSmartTags", 610},
    {"w:doNotHyphenateCaps", 240},
    {"w:doNotIncludeSubdocsInStats", 530},
    {"w:doNotShadeFormData", 325},
    {"w:doNotTrackFormatting", 195},
    {"w:doNotTrackMoves", 190},
    {"w:doNotUseMarginsForDrawingGridOrigin", 310},
    {"w:doNotValidateAgainstSchema", 365},
    {"w:docVars", 470},
    {"w:documentProtection", 200},
    {"w:documentType", 170},
    {"w:drawingGridHorizontalOrigin", 315},
    {"w:drawingGridHorizontalSpacing", 290},
    {"w:drawingGridVerticalOrigin", 320},
    {"w:drawingGridVerticalSpacing", 295},
    {"w:embedSystemFonts", 85},
    {"w:embedTrueTypeFonts", 80},
    {"w:endnotePr", 450},
    {"w:evenAndOddHeaders", 270},
    {"w:footnotePr", 440},
    {"w:forceUpgrade", 550},
    {"w:formsDesign", 145},
    {"w:gutterAtTop", 120},
    {"w:hdrShapeDefaults", 430},
    {"w:hideGrammaticalErrors", 130},
    {"w:hideSpellingErrors", 125},
    {"w:hyphenationZone", 235},
    {"w:ignoreMixedContent", 375},
    {"w:linkStyles", 155},
    {"w:listSeparator", 630},
    {"w:mailMerge", 175},
    {"w:mirrorMargins", 100},
    {"w:noLineBreaksAfter", 350},
    {"w:noLineBreaksBefore", 355},
    {"w:noPunctuationKerning", 330},
    {"w:printFormsData", 75},
    {"w:printFractionalCharacterWidth", 70},
    {"w:printPostScriptOverText", 65},
    {"w:printTwoOnOne", 340},
    {"w:proofState", 140},
    {"w:readModeInkLockDown", 570},
    {"w:removeDateAndTime", 45},
    {"w:removePersonalInformation", 40},
    {"w:revisionView", 180},
    {"w:rsids", 480},
    {"w:saveFormsData", 95},
    {"w:saveInvalidXml", 370},
    {"w:savePreviewPicture", 360},
    {"w:saveSubsetFonts", 90},
    {"w:saveThroughXslt", 400},
    {"w:saveXmlDataOnly", 390},
    {"w:shapeDefaults", 600},
    {"w:showEnvelope", 245},
    {"w:showXMLTags", 405},
    {"w:smartTagType", 580},
    {"w:strictFirstAndLastChars", 345},
    {"w:styleLockQFSet", 215},
    {"w:styleLockTheme", 210},
    {"w:stylePaneFormatFilter", 160},
    {"w:stylePaneSortMethod", 165},
    {"w:summaryLength", 250},
    {"w:themeFontLang", 510},
    {"w:trackRevisions", 185},
    {"w:updateFields", 420},
    {"w:useXSLTWhenSaving", 395},
    {"w:view", 20},
    {"w:writeProtection", 10},
    {"w:zoom", 30}
});
static_assert(is_sorted_rank_table(kSettingsRanksTable), "kSettingsRanksTable must be sorted by tag name");

constexpr auto kAppPropsRanks = std::to_array<TagRankEntry>({
    {"AppVersion", 260},
    {"Application", 250},
    {"Characters", 60},
    {"CharactersWithSpaces", 190},
    {"Company", 30},
    {"DigSig", 240},
    {"DocSecurity", 270},
    {"HLinks", 220},
    {"HeadingPairs", 160},
    {"HiddenSlides", 130},
    {"HyperlinkBase", 210},
    {"HyperlinksChanged", 230},
    {"Lines", 80},
    {"LinksUpToDate", 180},
    {"MMClips", 140},
    {"Manager", 20},
    {"Notes", 110},
    {"Pages", 40},
    {"Paragraphs", 90},
    {"PresentationFormat", 70},
    {"ScaleCrop", 150},
    {"SharedDoc", 200},
    {"Slides", 100},
    {"Template", 10},
    {"TitlesOfParts", 170},
    {"TotalTime", 120},
    {"Words", 50}
});
static_assert(is_sorted_rank_table(kAppPropsRanks), "kAppPropsRanks must be sorted by local name");

} // namespace

std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool resolve_safe_opc_target(std::string_view target,
                             std::string_view base_dir,
                             std::string& out_resolved) {
    out_resolved.clear();
    if (target.empty()) return false;
    if (target.find('\0') != std::string_view::npos) return false;
    if (target.find('\\') != std::string_view::npos) return false;
    if (target.find(':') != std::string_view::npos) return false;
    if (target.starts_with("//")) return false;

    std::vector<std::string_view> stack;
    stack.reserve(8);

    // If target starts with '/', it is given from the OPC container root; otherwise — relative to base_dir
    if (target.front() == '/') {
        target.remove_prefix(1);
    } else if (!base_dir.empty()) {
        std::size_t bstart = 0;
        while (bstart < base_dir.size()) {
            const std::size_t slash = base_dir.find('/', bstart);
            std::string_view seg = (slash == std::string_view::npos)
                ? base_dir.substr(bstart)
                : base_dir.substr(bstart, slash - bstart);
            if (!seg.empty() && seg != ".") {
                if (seg == "..") return false;
                stack.push_back(seg);
            }
            if (slash == std::string_view::npos) break;
            bstart = slash + 1;
        }
    }

    std::size_t start = 0;
    while (start <= target.size()) {
        const std::size_t slash = target.find('/', start);
        std::string_view seg = (slash == std::string_view::npos)
            ? target.substr(start)
            : target.substr(start, slash - start);

        if (seg == "..") {
            if (stack.empty()) {
                // Attempt to escape above the ZIP archive root (Path Traversal)
                return false;
            }
            stack.pop_back();
        } else if (!seg.empty() && seg != ".") {
            stack.push_back(seg);
        }

        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }

    if (stack.empty()) return false;

    std::size_t total_len = stack.size() - 1;
    for (std::string_view s : stack) total_len += s.size();
    out_resolved.reserve(total_len);
    for (std::size_t i = 0; i < stack.size(); ++i) {
        if (i > 0) out_resolved.push_back('/');
        out_resolved.append(stack[i]);
    }
    return true;
}

std::string normalize_opc_target(std::string_view target, std::string_view default_dir) {
    std::string resolved;
    if (!resolve_safe_opc_target(target, default_dir, resolved)) {
        return {};
    }
    return resolved;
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
    // Require a full parse: a partial one ("12abc" -> 12) would silently substitute garbage values
    if (ec == std::errc{} && ptr == sv.data() + sv.size() && std::isfinite(result)) {
        return result;
    }
    return default_val;
}

pugi::xml_node find_descendant(pugi::xml_node root, const char* tag_name) noexcept {
    if (!root || !tag_name) return pugi::xml_node{};
    pugi::xml_node found;
    for_each_descendant(root, [&](pugi::xml_node cur) noexcept -> bool {
        if (std::strcmp(cur.name(), tag_name) == 0) {
            found = cur;
            return false;
        }
        return true;
    });
    return found;
}

bool subtree_contains_table(pugi::xml_node root) noexcept {
    if (!root) return false;
    if (std::strcmp(root.name(), "w:tbl") == 0) return true;
    bool found = false;
    for_each_descendant(root, [&](pugi::xml_node cur) noexcept -> bool {
        if (std::strcmp(cur.name(), "w:tbl") == 0) {
            found = true;
            return false;
        }
        return true;
    });
    return found;
}

std::size_t generate_unique_drawing_id() noexcept {
    constexpr std::size_t kMaxDrawingId = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
    std::size_t cur = g_drawing_id.load(std::memory_order_relaxed);
    for (;;) {
        const std::size_t next = (cur < kMaxDrawingId) ? (cur + 1) : 100;
        if (g_drawing_id.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return next;
        }
    }
}

void ensure_min_drawing_id(std::size_t min_id) noexcept {
    constexpr std::size_t kMaxAccepted =
        static_cast<std::size_t>(std::numeric_limits<int>::max() - 1);
    if (min_id == 0 || min_id > kMaxAccepted) return;
    std::size_t cur = g_drawing_id.load(std::memory_order_relaxed);
    while (cur < min_id && !g_drawing_id.compare_exchange_weak(cur, min_id, std::memory_order_relaxed)) {
    }
}

int generate_unique_bookmark_id() noexcept {
    constexpr int kMaxInt = std::numeric_limits<int>::max();
    int cur = g_bookmark_id.load(std::memory_order_relaxed);
    for (;;) {
        const int next = (cur < kMaxInt) ? (cur + 1) : 1;
        if (g_bookmark_id.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
            return next;
        }
    }
}

void ensure_min_bookmark_id(int min_id) noexcept {
    if (min_id <= 0 || min_id >= std::numeric_limits<int>::max()) return;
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

namespace {
[[nodiscard]] constexpr bool is_utf8_cont(unsigned char b) noexcept {
    return b >= 0x80 && b <= 0xBF;
}

// Returns the length of an RFC 3629-valid UTF-8 sequence (1..4) at position pos,
// -3 for the XML 1.0 non-characters U+FFFE (EF BF BE) / U+FFFF (EF BF BF),
// or 0 if the sequence at position pos is invalid
[[nodiscard]] int utf8_xml_seq_len(std::string_view s, std::size_t pos) noexcept {
    const std::size_t n = s.size();
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 <= 0x7F) return 1;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (pos + 1 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 1]))) return 2;
        return 0;
    }
    if (b0 == 0xE0) {
        if (pos + 2 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            if (b1 >= 0xA0 && b1 <= 0xBF && is_utf8_cont(b2)) return 3;
        }
        return 0;
    }
    if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
        if (pos + 2 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            if (is_utf8_cont(b1) && is_utf8_cont(b2)) {
                if (b0 == 0xEF && b1 == 0xBF && (b2 == 0xBE || b2 == 0xBF)) {
                    return -3; // U+FFFE / U+FFFF are forbidden in XML 1.0 Char
                }
                return 3;
            }
        }
        return 0;
    }
    if (b0 == 0xED) {
        // Only U+D000..U+D7FF (b1 in 0x80..0x9F); U+D800..U+DFFF are forbidden UTF-16 surrogates
        if (pos + 2 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            if (b1 >= 0x80 && b1 <= 0x9F && is_utf8_cont(b2)) return 3;
        }
        return 0;
    }
    if (b0 == 0xF0) {
        if (pos + 3 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            const auto b3 = static_cast<unsigned char>(s[pos + 3]);
            if (b1 >= 0x90 && b1 <= 0xBF && is_utf8_cont(b2) && is_utf8_cont(b3)) return 4;
        }
        return 0;
    }
    if (b0 >= 0xF1 && b0 <= 0xF3) {
        if (pos + 3 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            const auto b3 = static_cast<unsigned char>(s[pos + 3]);
            if (is_utf8_cont(b1) && is_utf8_cont(b2) && is_utf8_cont(b3)) return 4;
        }
        return 0;
    }
    if (b0 == 0xF4) {
        if (pos + 3 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            const auto b3 = static_cast<unsigned char>(s[pos + 3]);
            if (b1 >= 0x80 && b1 <= 0x8F && is_utf8_cont(b2) && is_utf8_cont(b3)) return 4;
        }
        return 0;
    }
    return 0;
}

// Length of the maximal invalid subpart (Unicode maximal subpart) starting at pos
[[nodiscard]] std::size_t invalid_utf8_subpart_len(std::string_view s, std::size_t pos) noexcept {
    const std::size_t n = s.size();
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 == 0xE0) {
        if (pos + 1 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            if (b1 >= 0xA0 && b1 <= 0xBF) return 2;
        }
        return 1;
    }
    if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
        if (pos + 1 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 1]))) return 2;
        return 1;
    }
    if (b0 == 0xED) {
        if (pos + 1 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            if (b1 >= 0x80 && b1 <= 0x9F) return 2;
        }
        return 1;
    }
    if (b0 == 0xF0) {
        if (pos + 1 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            if (b1 >= 0x90 && b1 <= 0xBF) {
                if (pos + 2 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 2]))) return 3;
                return 2;
            }
        }
        return 1;
    }
    if (b0 >= 0xF1 && b0 <= 0xF3) {
        if (pos + 1 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 1]))) {
            if (pos + 2 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 2]))) return 3;
            return 2;
        }
        return 1;
    }
    if (b0 == 0xF4) {
        if (pos + 1 < n) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            if (b1 >= 0x80 && b1 <= 0x8F) {
                if (pos + 2 < n && is_utf8_cont(static_cast<unsigned char>(s[pos + 2]))) return 3;
                return 2;
            }
        }
        return 1;
    }
    return 1;
}

// Length of a valid UTF-8 sequence after preliminary sanitization
[[nodiscard]] std::size_t utf8_sequence_length(char c) noexcept {
    const auto uc = static_cast<unsigned char>(c);
    if (uc < 0x80) return 1;
    if ((uc & 0xE0) == 0xC0) return 2;
    if ((uc & 0xF0) == 0xE0) return 3;
    if ((uc & 0xF8) == 0xF0) return 4;
    return 1;
}
} // namespace

bool is_valid_utf8_xml(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size(); ) {
        const int len = utf8_xml_seq_len(s, i);
        if (len <= 0) return false;
        i += static_cast<std::size_t>(len);
    }
    return true;
}

std::string sanitize_utf8_xml(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    constexpr std::string_view kReplacement = "\xEF\xBF\xBD"; // U+FFFD
    for (std::size_t i = 0; i < s.size(); ) {
        const int len = utf8_xml_seq_len(s, i);
        if (len > 0) {
            out.append(s.substr(i, static_cast<std::size_t>(len)));
            i += static_cast<std::size_t>(len);
        } else if (len == -3) {
            out.append(kReplacement);
            i += 3;
        } else {
            out.append(kReplacement);
            i += invalid_utf8_subpart_len(s, i);
        }
    }
    return out;
}

std::string sanitize_xml_utf8(std::string_view s) {
    std::string utf8_storage;
    if (!is_valid_utf8_xml(s)) {
        utf8_storage = sanitize_utf8_xml(s);
        s = utf8_storage;
    }
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (!is_invalid_xml_char(c)) out.push_back(c);
    }
    return out;
}

void set_attr_utf8(pugi::xml_node node, const char* attr_name, std::string_view value) {
    bool has_bad_c0 = false;
    for (char c : value) {
        if (is_invalid_xml_char(c)) {
            has_bad_c0 = true;
            break;
        }
    }
    if (!has_bad_c0 && is_valid_utf8_xml(value)) {
        ensure_attr(node, attr_name).set_value(value.data(), value.size());
    } else {
        const std::string clean = sanitize_xml_utf8(value);
        ensure_attr(node, attr_name).set_value(clean.c_str());
    }
}

std::string sanitize_bookmark_name(std::string_view name) {
    std::string utf8_storage;
    if (!is_valid_utf8_xml(name)) {
        utf8_storage = sanitize_utf8_xml(name);
        name = utf8_storage;
    }
    // Word bookmarks do not allow C0 control characters (\x01–\x1F)
    bool has_c0 = false;
    for (char c : name) {
        if (is_invalid_xml_char(c)) {
            has_c0 = true;
            break;
        }
    }
    if (has_c0) {
        std::string filtered;
        filtered.reserve(name.size());
        for (char c : name) {
            if (!is_invalid_xml_char(c)) filtered.push_back(c);
        }
        utf8_storage = std::move(filtered);
        name = utf8_storage;
    }
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) {
        name.remove_prefix(1);
    }
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) {
        name.remove_suffix(1);
    }
    if (name.empty()) return {};

    // The 40-byte limit is enforced, but truncation is done at a UTF-8 code point boundary,
    // to avoid producing invalid XML with a split multi-byte sequence.
    std::string res;
    res.reserve(std::min<std::size_t>(name.size(), 40));
    for (std::size_t i = 0; i < name.size(); ) {
        const std::size_t seq = utf8_sequence_length(name[i]);
        if (res.size() + seq > 40) break;
        const auto uc = static_cast<unsigned char>(name[i]);
        if (seq == 1 && (std::isspace(uc) || name[i] == '"' || name[i] == '\'' ||
                         name[i] == '<' || name[i] == '>' || name[i] == '&')) {
            res.push_back('_');
        } else {
            res.append(name.substr(i, seq));
        }
        i += seq;
    }
    if (!res.empty() && std::isdigit(static_cast<unsigned char>(res.front()))) {
        if (res.size() >= 40) {
            // Remove the last code point entirely so that '_' fits within the limit.
            std::size_t last = res.size() - 1;
            while (last > 0 && (static_cast<unsigned char>(res[last]) & 0xC0) == 0x80) {
                --last;
            }
            res.resize(last);
        }
        res.insert(res.begin(), '_');
    }
    return res;
}

std::string sanitize_media_extension(std::string_view ext) {
    while (!ext.empty() && (ext.front() == '.' || std::isspace(static_cast<unsigned char>(ext.front())))) {
        ext.remove_prefix(1);
    }
    std::string res;
    res.reserve(8);
    for (char c : ext) {
        if (res.size() >= 8) break;
        const auto uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc)) {
            res.push_back(static_cast<char>(std::tolower(uc)));
        }
    }
    return res.empty() ? std::string("png") : res;
}

std::string sanitize_css_font_family(std::string_view font) {
    std::string utf8_storage;
    if (!is_valid_utf8_xml(font)) {
        utf8_storage = sanitize_utf8_xml(font);
        font = utf8_storage;
    }
    std::string res;
    res.reserve(font.size());
    for (char c : font) {
        const auto uc = static_cast<unsigned char>(c);
        if (c == '"' || c == '\'' || c == ';' || c == '<' || c == '>' || c == '&' || uc < 0x20) {
            continue;
        }
        res.push_back(c);
    }
    return res.empty() ? std::string("Calibri") : res;
}

bool is_valid_highlight_color(std::string_view val) noexcept {
    constexpr auto kAllowedHighlights = std::to_array<std::string_view>({
        "black", "blue", "cyan", "darkBlue", "darkCyan", "darkGray", "darkGreen",
        "darkMagenta", "darkRed", "darkYellow", "green", "lightGray", "magenta",
        "red", "white", "yellow"
    });
    for (std::string_view allowed : kAllowedHighlights) {
        if (val == allowed) return true;
    }
    return false;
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

std::string_view trim_ascii_whitespace(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool is_valid_language_tag(std::string_view tag) noexcept {
    if (tag.empty() || tag.size() > 64) return false;
    const auto first = static_cast<unsigned char>(tag.front());
    if (!std::isalpha(first)) return false;
    if (tag.back() == '-') return false;
    bool prev_hyphen = false;
    for (const char c : tag) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc == '-') {
            if (prev_hyphen) return false;
            prev_hyphen = true;
            continue;
        }
        prev_hyphen = false;
        if (!std::isalnum(uc)) return false;
    }
    return true;
}

std::string ascii_lower_key(std::string_view s) {
    std::string key;
    key.reserve(s.size());
    for (char c : s) {
        key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return key;
}

bool report_embedded_nul(std::string_view text, const DocumentAnchor& anchor) {
    if (text.find('\0') == std::string_view::npos) return false;
    if (Document* doc = anchor.owner()) {
        doc->report_error(ErrorCode::InvalidArgument, "text contains embedded NUL character (\\0)");
    }
    return true;
}

bool validate_table_dimensions(std::size_t rows,
                               std::size_t cols,
                               const DocumentAnchor& anchor,
                               const SecurityLimits* limits,
                               std::string_view container_label) {
    auto fail = [&](std::string msg) -> bool {
        if (Document* doc = anchor.owner()) {
            doc->report_error(ErrorCode::InvalidArgument, msg);
        }
        return false;
    };

    if (rows == 0 || cols == 0) {
        if (container_label.empty()) {
            return fail("table must have at least 1 row and 1 column");
        }
        return fail(std::format("{} must have at least 1 row and 1 column", container_label));
    }
    if (cols > kMaxTableColumns) {
        return fail(std::format("table column count ({}) exceeds maximum allowed ({})", cols, kMaxTableColumns));
    }
    if (rows > kMaxTableRows) {
        return fail(std::format("table row count ({}) exceeds maximum allowed ({})", rows, kMaxTableRows));
    }
    if (rows > kMaxTableCells / cols) {
        return fail(std::format("table size ({}x{}) exceeds allowed limit of {} cells", rows, cols, kMaxTableCells));
    }
    const SecurityLimits effective_limits = limits ? *limits : SecurityLimits{};
    // Minimal size of a compact single-row XML: <w:tr> + cols * <w:tc><w:tcPr><w:tcW .../></w:tcPr><w:p/></w:tc> + </w:tr>
    const std::size_t min_row_xml_bytes = 11 + 66 * cols;
    if (rows > effective_limits.max_single_part_bytes / min_row_xml_bytes) {
        return fail(std::format("table size ({}x{}) exceeds safety limit max_single_part_bytes ({} bytes)",
                                rows, cols, effective_limits.max_single_part_bytes));
    }
    return true;
}

std::string_view local_name(std::string_view qname) noexcept {
    const std::size_t colon = qname.find(':');
    return (colon == std::string_view::npos) ? qname : qname.substr(colon + 1);
}

std::string escape_xml(std::string_view s) {
    std::string utf8_storage;
    if (!is_valid_utf8_xml(s)) {
        utf8_storage = sanitize_utf8_xml(s);
        s = utf8_storage;
    }
    std::string res;
    res.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '&':  res.append("&amp;"); break;
            case '<':  res.append("&lt;"); break;
            case '>':  res.append("&gt;"); break;
            case '"':  res.append("&quot;"); break;
            case '\'': res.append("&apos;"); break;
            default:
                if (!is_invalid_xml_char(c)) res.push_back(c);
                break;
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

pugi::xml_node set_toggle_child(pugi::xml_node parent, const char* name, bool enable) {
    if (!parent) return {};
    if (!enable) {
        parent.remove_child(name);
        return {};
    }
    pugi::xml_node node = parent.child(name);
    if (!node) node = parent.append_child(name);
    // An explicit w:val="0"/"false"/"off" in an existing node (e.g. from a Word file) meant
    // the flag was off and, without removal, would override enabling it.
    node.remove_attribute("w:val");
    return node;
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
    // Default total width ≈ the A4 text area (450 pt). The lower column threshold is
    // 180 twips (9 pt): the previous threshold of 720 rising to 1440 gave tables wider than
    // the page at cols ≥ 26
    long long default_col_w = (cols > 0) ? pt_to_twip(450.0 / static_cast<double>(cols)) : 2400;
    if (default_col_w < 180) default_col_w = 180;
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
        return lookup_tag_rank(kRPrRanks, name);
    });
}

void sort_pPr(pugi::xml_node pPr) {
    sort_children_by_rank(pPr, [](const char* name) noexcept -> int {
        return lookup_tag_rank(kPPrRanks, name);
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
        return lookup_tag_rank(kTcPrRanks, name);
    });
}

void sort_trPr(pugi::xml_node trPr) {
    sort_children_by_rank(trPr, [](const char* name) noexcept -> int {
        return lookup_tag_rank(kTrPrRanks, name);
    });
}

void sort_tblPr(pugi::xml_node tblPr) {
    sort_children_by_rank(tblPr, [](const char* name) noexcept -> int {
        return lookup_tag_rank(kTblPrRanks, name);
    });
}

void sort_sect_pr(pugi::xml_node sect) {
    sort_children_by_rank(sect, [](const char* name) noexcept -> int {
        return lookup_tag_rank(kSectPrRanks, name);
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
        return lookup_tag_rank(kSettingsRanksTable, name, 900);
    });
}

void sort_app_props(pugi::xml_node props) {
    sort_children_by_rank(props, [](const char* name) noexcept -> int {
        return lookup_tag_rank(kAppPropsRanks, local_name(name));
    });
}

std::string serialize_xml_doc(const pugi::xml_document& doc,
                              std::size_t reserve_bytes,
                              bool pretty_print) {
    StringXmlWriter writer;
    writer.xml.reserve(reserve_bytes);
    // format_skip_control_chars — a single package-wide guard against references invalid for XML 1.0
    // such as &#11;/&#31;. DOM nodes store arbitrary bytes (attributes, docProps, headers/footers,
    // template engine values); without the flag pugixml serializes C0 controls so that Word
    // refuses to open the file. \t, \n, \r are allowed and unaffected
    const unsigned int flags = pugi::format_skip_control_chars |
                               (pretty_print ? pugi::format_default : pugi::format_raw);
    if (pretty_print) {
        doc.save(writer, "  ", flags);
    } else {
        doc.save(writer, "", flags);
    }
    // Package-wide serialization safeguard: pugixml does not validate UTF-8 when parsing
    // input files, so broken multi-byte sequences (surrogates, truncated bytes,
    // U+FFFE/U+FFFF) could enter the output XML from untouched attributes or loaded nodes
    if (!is_valid_utf8_xml(writer.xml)) {
        return sanitize_utf8_xml(writer.xml);
    }
    return std::move(writer.xml);
}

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
                                  const DocumentAnchor& anchor,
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
    // Single DOM traversal: three field names are checked in every visited node
    // (instead of three full traversals via find_descendant)
    bool found = false;
    for_each_descendant(root, [&](pugi::xml_node cur) noexcept -> bool {
        const std::string_view name = cur.name();
        if (name == "w:fldSimple" || name == "w:fldChar" || name == "w:instrText") {
            found = true;
            return false;
        }
        return true;
    });
    return found;
}

} // namespace ooxpress::detail