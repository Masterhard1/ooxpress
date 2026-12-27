#pragma once

#include <cstddef>
#include <cstdint>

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

// Непрозрачный контрольный блок якоря владельца Document с атомарным подсчетом ссылок.
// Освобождается автоматически при уничтожении Document и всех ссылающихся на него оберток,
// не допуская утечек памяти и не экспортируя STL-типы через границу ABI/DLL.
struct AnchorBlock;

DOCXLITE_API void anchor_retain(AnchorBlock* block) noexcept;
DOCXLITE_API void anchor_release(AnchorBlock* block) noexcept;
DOCXLITE_API Document* anchor_get_owner(const AnchorBlock* block) noexcept;
DOCXLITE_API std::uint64_t anchor_dom_epoch(const AnchorBlock* block) noexcept;
DOCXLITE_API void anchor_bump_dom_epoch(AnchorBlock* block) noexcept;
// true, если узел был удалён (tombstone) ПОСЛЕ эпохи since_epoch — обёртка с захваченной
// эпохой, указывающая на этот узел, невалидна
DOCXLITE_API bool anchor_node_retired_since(const AnchorBlock* block, const void* node_ptr, std::uint64_t since_epoch) noexcept;

// Легковесная RAII-ссылка на контрольный блок Document (размером ровно sizeof(void*)).
// Переживает std::move(Document) и автоматически обнуляется при переоткрытии документа
// (open / open_from_memory / create_empty) и при разрушении ~Document().
class DOCXLITE_API DocumentAnchor {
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

    // Возвращает true, если обертка либо не привязана к Document (standalone),
    // либо ее владелец Document все еще жив и не был переоткрыт.
    [[nodiscard]] bool is_alive_or_unbound() const noexcept {
        return !m_block || anchor_get_owner(m_block) != nullptr;
    }

    // Текущая эпоха DOM документа: увеличивается при каждом структурном удалении поддеревьев
    // (remove_table/remove_paragraph/remove_row/clear/setText с удалением вложенных таблиц).
    // Обёртки сравнивают её с захваченной при создании — несовпадение означает, что узел,
    // на который указывает дескриптор, мог быть освобождён (защита от Use-After-Free)
    [[nodiscard]] std::uint64_t dom_epoch() const noexcept {
        return m_block ? anchor_dom_epoch(m_block) : 0;
    }

    // Инкремент эпохи DOM: вызывается владельцем после структурных удалений поддеревьев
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

// Псевдоним для обратной совместимости с внутренним и публичным API
using DocumentAnchorPtr = DocumentAnchor;

// Layout-совместимый непрозрачный дескриптор XML-узла.
// Полностью изолирует публичные заголовки и ABI от внутренней структуры pugixml.
// Намеренно не помечается DOCXLITE_API, так как полностью header-only и содержит
// условные inline-методы для white-box тестов (DOCXLITE_INTERNAL_TEST).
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