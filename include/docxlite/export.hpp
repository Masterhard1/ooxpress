#pragma once

// ============================================================================
// Поддержка динамической (Shared / DLL) и статической линковки (DOCXLITE_API)
// ============================================================================
#if defined(DOCXLITE_STATIC_DEFINE)
#  define DOCXLITE_API
#  define DOCXLITE_NO_EXPORT
#else
#  if defined(_WIN32) || defined(__CYGWIN__)
#    if defined(DOCXLITE_EXPORTS)
#      define DOCXLITE_API __declspec(dllexport)
#    else
#      define DOCXLITE_API __declspec(dllimport)
#    endif
#    define DOCXLITE_NO_EXPORT
#  elif defined(__GNUC__) || defined(__clang__)
#    define DOCXLITE_API __attribute__((visibility("default")))
#    define DOCXLITE_NO_EXPORT __attribute__((visibility("hidden")))
#  else
#    define DOCXLITE_API
#    define DOCXLITE_NO_EXPORT
#  endif
#endif

// Макросы подавления предупреждения MSVC C4251 для приватных STL-полей (например, std::unique_ptr<Impl>)
#if defined(_MSC_VER)
#  define DOCXLITE_SUPPRESS_C4251_PUSH __pragma(warning(push)) __pragma(warning(disable : 4251))
#  define DOCXLITE_SUPPRESS_C4251_POP  __pragma(warning(pop))
#else
#  define DOCXLITE_SUPPRESS_C4251_PUSH
#  define DOCXLITE_SUPPRESS_C4251_POP
#endif

// Безопасный мост для внутренних white-box тестов:
// Включается В ГЛОБАЛЬНОЙ ОБЛАСТИ (до namespace), чтобы не ломать <variant>, <format> и std::
#if defined(DOCXLITE_INTERNAL_TEST) && !defined(HEADER_PUGIXML_HPP)
#  include "pugixml.hpp"
#endif

namespace docxlite {
class Document;
} // namespace docxlite

namespace docxlite::detail {

// Тип косвенной привязки к владельцу Document (хранится в куче внутри Document::Impl),
// предотвращающий появление висячих указателей (Use-After-Free) при std::move(Document)
// и автоматически инвалидирующийся при переоткрытии документа (open / create_empty)
using DocumentAnchorPtr = Document* const*;

// Layout-совместимый непрозрачный дескриптор XML-узла.
// Полностью изолирует публичные заголовки и ABI от внутренней структуры pugixml.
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

#if defined(DOCXLITE_INTERNAL_TEST) && defined(HEADER_PUGIXML_HPP)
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

} // namespace docxlite::detail