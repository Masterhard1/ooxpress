#pragma once

#include <cstddef>
#include <cstdint>

// ============================================================================
// Dynamic (Shared / DLL) and static linking support (OOXPRESS_API)
// ============================================================================
#if defined(OOXPRESS_STATIC_DEFINE)
#  define OOXPRESS_API
#  define OOXPRESS_NO_EXPORT
#else
#  if defined(OOXPRESS_SHARED_DEFINE)
// OOXPRESS_SHARED_DEFINE is set by the CMake package for consumers of the shared build (see
// CMakeLists.txt) and marks the shared configuration explicitly. The API selection below stays
// driven by OOXPRESS_EXPORTS (building the DLL exports, consumers import via dllimport) on
// Windows and by symbol visibility on GCC/Clang — the macro itself requires no special handling
#  endif
#  if defined(_WIN32) || defined(__CYGWIN__)
#    if defined(OOXPRESS_EXPORTS)
#      define OOXPRESS_API __declspec(dllexport)
#    else
#      define OOXPRESS_API __declspec(dllimport)
#    endif
#    define OOXPRESS_NO_EXPORT
#  elif defined(__GNUC__) || defined(__clang__)
#    define OOXPRESS_API __attribute__((visibility("default")))
#    define OOXPRESS_NO_EXPORT __attribute__((visibility("hidden")))
#  else
#    define OOXPRESS_API
#    define OOXPRESS_NO_EXPORT
#  endif
#endif

// Macros suppressing MSVC warning C4251 for private STL fields (e.g. std::unique_ptr<Impl>)
#if defined(_MSC_VER)
#  define OOXPRESS_SUPPRESS_C4251_PUSH __pragma(warning(push)) __pragma(warning(disable : 4251))
#  define OOXPRESS_SUPPRESS_C4251_POP  __pragma(warning(pop))
#else
#  define OOXPRESS_SUPPRESS_C4251_PUSH
#  define OOXPRESS_SUPPRESS_C4251_POP
#endif

// Safe bridge for internal white-box tests:
// Included in the GLOBAL SCOPE (before namespace) so as not to break <variant>, <format>, and std::
#if defined(OOXPRESS_INTERNAL_TEST) && !defined(HEADER_PUGIXML_HPP)
#  include "pugixml.hpp"
#endif

namespace ooxpress {
class Document;
} // namespace ooxpress

namespace ooxpress::detail {

// Opaque control block of the Document owner anchor with atomic reference counting.
// Freed automatically when Document and all wrappers referencing it are destroyed,
// preventing memory leaks without exporting STL types across the ABI/DLL boundary.
struct AnchorBlock;

OOXPRESS_API void anchor_retain(AnchorBlock* block) noexcept;
OOXPRESS_API void anchor_release(AnchorBlock* block) noexcept;
OOXPRESS_API Document* anchor_get_owner(const AnchorBlock* block) noexcept;
OOXPRESS_API std::uint64_t anchor_dom_epoch(const AnchorBlock* block) noexcept;
OOXPRESS_API void anchor_bump_dom_epoch(AnchorBlock* block) noexcept;
// true if the node was retired (tombstone) AFTER epoch since_epoch — a wrapper holding this
// epoch and pointing to that node is invalid
OOXPRESS_API bool anchor_node_retired_since(const AnchorBlock* block, const void* node_ptr, std::uint64_t since_epoch) noexcept;

// Lightweight RAII reference to the Document control block (sized exactly sizeof(void*)).
// Survives std::move(Document) and is automatically reset when the document is reopened
// (open / open_from_memory / create_empty) and on ~Document().
class OOXPRESS_API DocumentAnchor {
    AnchorBlock* m_block = nullptr;

public:
    constexpr DocumentAnchor() noexcept = default;
    constexpr DocumentAnchor(std::nullptr_t) noexcept : m_block(nullptr) {}

    explicit DocumentAnchor(AnchorBlock* block) noexcept : m_block(block) {
        if (m_block) anchor_retain(m_block);
    }

    DocumentAnchor(const DocumentAnchor& other) noexcept : m_block(other.m_block) {
        if (m_block) anchor_retain(m_block);
    }

    constexpr DocumentAnchor(DocumentAnchor&& other) noexcept : m_block(other.m_block) {
        other.m_block = nullptr;
    }

    DocumentAnchor& operator=(const DocumentAnchor& other) noexcept {
        if (this != &other) {
            if (other.m_block) anchor_retain(other.m_block);
            if (m_block) anchor_release(m_block);
            m_block = other.m_block;
        }
        return *this;
    }

    DocumentAnchor& operator=(DocumentAnchor&& other) noexcept {
        if (this != &other) {
            if (m_block) anchor_release(m_block);
            m_block = other.m_block;
            other.m_block = nullptr;
        }
        return *this;
    }

    ~DocumentAnchor() noexcept {
        if (m_block) anchor_release(m_block);
    }

    [[nodiscard]] Document* owner() const noexcept {
        return m_block ? anchor_get_owner(m_block) : nullptr;
    }

    // Returns true if the wrapper is either not bound to a Document (standalone),
    // or its owner Document is still alive and has not been reopened.
    [[nodiscard]] bool is_alive_or_unbound() const noexcept {
        return !m_block || anchor_get_owner(m_block) != nullptr;
    }

    // Current document DOM epoch: incremented on every structural subtree removal
    // (remove_table/remove_paragraph/remove_row/clear/set_text that removes nested tables).
    // Wrappers compare it with the value captured at creation — a mismatch means the node
    // the handle points to could have been freed (Use-After-Free protection)
    [[nodiscard]] std::uint64_t dom_epoch() const noexcept {
        return m_block ? anchor_dom_epoch(m_block) : 0;
    }

    // DOM epoch increment: called by the owner after structural subtree removals
    void bump_dom_epoch() noexcept {
        if (m_block) anchor_bump_dom_epoch(m_block);
    }

    [[nodiscard]] constexpr bool has_anchor() const noexcept { return m_block != nullptr; }
    constexpr explicit operator bool() const noexcept { return m_block != nullptr; }
    [[nodiscard]] constexpr AnchorBlock* raw_block() const noexcept { return m_block; }

    friend constexpr bool operator==(const DocumentAnchor& a, const DocumentAnchor& b) noexcept {
        return a.m_block == b.m_block;
    }
    friend constexpr bool operator!=(const DocumentAnchor& a, const DocumentAnchor& b) noexcept {
        return a.m_block != b.m_block;
    }
};

// Compatibility alias for the internal and public API
using DocumentAnchorPtr = DocumentAnchor;

// Layout-compatible opaque XML node handle.
// Fully isolates public headers and ABI from the internal pugixml structure.
// Deliberately not marked OOXPRESS_API since it is fully header-only and contains
// conditional inline methods for white-box tests (OOXPRESS_INTERNAL_TEST).
struct XmlNodeHandle {
    void* internal_ptr = nullptr;

    constexpr XmlNodeHandle() noexcept = default;
    constexpr explicit XmlNodeHandle(void* ptr) noexcept : internal_ptr(ptr) {}

    [[nodiscard]] constexpr bool is_valid() const noexcept { return internal_ptr != nullptr; }
    constexpr explicit operator bool() const noexcept { return is_valid(); }

    friend constexpr bool operator==(XmlNodeHandle a, XmlNodeHandle b) noexcept {
        return a.internal_ptr == b.internal_ptr;
    }
    friend constexpr bool operator!=(XmlNodeHandle a, XmlNodeHandle b) noexcept {
        return a.internal_ptr != b.internal_ptr;
    }

#if defined(OOXPRESS_INTERNAL_TEST) && defined(HEADER_PUGIXML_HPP)
    operator pugi::xml_node() const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)};
    }
    [[nodiscard]] pugi::xml_node child(const char* name) const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.child(name);
    }
    [[nodiscard]] pugi::xml_object_range<pugi::xml_named_node_iterator> children(const char* name) const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.children(name);
    }
    [[nodiscard]] pugi::xml_object_range<pugi::xml_node_iterator> children() const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.children();
    }
    [[nodiscard]] pugi::xml_attribute attribute(const char* name) const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.attribute(name);
    }
    [[nodiscard]] pugi::xml_text text() const noexcept {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.text();
    }
    pugi::xml_attribute append_attribute(const char* name) {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.append_attribute(name);
    }
    pugi::xml_node append_child(const char* name) {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.append_child(name);
    }
    pugi::xpath_node_set select_nodes(const char* query) const {
        return pugi::xml_node{static_cast<pugi::xml_node_struct*>(internal_ptr)}.select_nodes(query);
    }
#endif
};

} // namespace ooxpress::detail