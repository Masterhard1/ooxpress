#pragma once

#include "docxlite/types.hpp"
#include "miniz.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace docxlite::detail {

inline constexpr mz_uint kZipCompression = 6;

struct MzFreeDeleter {
    void operator()(void* p) const noexcept {
        if (p) mz_free(p);
    }
};

using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

// Валидация путей пакетов OPC против атак Path Traversal (../, абсолютные пути, нулевые байты, Windows drive letters)
[[nodiscard]] inline bool is_safe_opc_path(std::string_view path) noexcept {
    if (path.empty()) return false;
    if (path.find('\0') != std::string_view::npos) return false;
    if (path.find('\\') != std::string_view::npos) return false;
    if (path.find(':') != std::string_view::npos) return false;

    // Разрешаем одиночный ведущий '/' только для PartName в [Content_Types].xml, но запрещаем "//"
    if (path.starts_with("//")) return false;
    if (path.front() == '/') path.remove_prefix(1);
    if (path.empty()) return false;

    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        std::string_view segment = (slash == std::string_view::npos)
            ? path.substr(start)
            : path.substr(start, slash - start);

        if (segment == ".." || segment == ".") {
            return false;
        }
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

class ZipReaderGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;
    std::size_t m_total_extracted_bytes = 0;

public:
    ZipReaderGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipReaderGuard() { close(); }

    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;

    bool open_file(const std::filesystem::path& path) noexcept {
        close();
#ifdef _WIN32
        m_file = _wfopen(path.wstring().c_str(), L"rb");
#else
        m_file = std::fopen(path.string().c_str(), "rb");
#endif
        if (!m_file) return false;
        m_initialized = (mz_zip_reader_init_cfile(&m_zip, m_file, 0, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    bool open_memory(std::span<const std::byte> buffer) noexcept {
        close();
        if (buffer.empty()) return false;
        m_initialized = (mz_zip_reader_init_mem(&m_zip, buffer.data(), buffer.size(), 0) != 0);
        return m_initialized;
    }

    // Безопасное извлечение файла в кучу с защитой от ZIP-бомб и превышения квот памяти
    [[nodiscard]] MzHeapBuffer extract_part_safe(int file_index,
                                                 const SecurityLimits& limits,
                                                 std::size_t& out_size,
                                                 ErrorCode& out_err,
                                                 std::string& out_msg) noexcept {
        out_size = 0;
        out_err = ErrorCode::Success;
        if (!m_initialized || file_index < 0) {
            out_err = ErrorCode::ZipExtractionFailed;
            out_msg = "Некорректный индекс файла в ZIP-архиве";
            return nullptr;
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&m_zip, static_cast<mz_uint>(file_index), &stat)) {
            out_err = ErrorCode::ZipExtractionFailed;
            out_msg = "Не удалось прочитать метаданные записи ZIP-архива";
            return nullptr;
        }

        if (!is_safe_opc_path(stat.m_filename)) {
            out_err = ErrorCode::SecurityViolation;
            out_msg = "Обнаружен небезопасный путь внутри ZIP-архива (Path Traversal)";
            return nullptr;
        }

        if (stat.m_uncomp_size > limits.max_single_part_bytes) {
            out_err = ErrorCode::DecompressionLimitExceeded;
            out_msg = "Размер распакованной части превышает допустимый лимит безопасности (max_single_part_bytes)";
            return nullptr;
        }

        if (m_total_extracted_bytes + static_cast<std::size_t>(stat.m_uncomp_size) > limits.max_total_xml_bytes) {
            out_err = ErrorCode::DecompressionLimitExceeded;
            out_msg = "Суммарный объем распакованных XML-данных превысил квоту RAM (max_total_xml_bytes)";
            return nullptr;
        }

        // Проверка аномальной степени сжатия для нетривиальных частей (> 4 КБ после распаковки)
        if (stat.m_uncomp_size > 4096) {
            const std::uint64_t comp = (stat.m_comp_size == 0) ? 1 : stat.m_comp_size;
            const double ratio = static_cast<double>(stat.m_uncomp_size) / static_cast<double>(comp);
            if (ratio > limits.max_compression_ratio) {
                out_err = ErrorCode::DecompressionLimitExceeded;
                out_msg = "Обнаружена подозрительная степень сжатия (защита от ZIP-бомбы)";
                return nullptr;
            }
        }

        size_t extracted_sz = 0;
        MzHeapBuffer buf(mz_zip_reader_extract_to_heap(&m_zip, static_cast<mz_uint>(file_index), &extracted_sz, 0));
        if (!buf) {
            out_err = ErrorCode::ZipExtractionFailed;
            out_msg = "Ошибка декомпрессии данных miniz";
            return nullptr;
        }

        m_total_extracted_bytes += extracted_sz;
        out_size = extracted_sz;
        return buf;
    }

    void close() noexcept {
        if (m_initialized) {
            mz_zip_reader_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        m_total_extracted_bytes = 0;
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

class ZipWriterGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;
    bool m_finalized = false;
    bool m_is_heap = false;

public:
    ZipWriterGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipWriterGuard() { close(); }

    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;

    bool open_file(const std::filesystem::path& path) noexcept {
        close();
#ifdef _WIN32
        m_file = _wfopen(path.wstring().c_str(), L"wb");
#else
        m_file = std::fopen(path.string().c_str(), "wb");
#endif
        if (!m_file) return false;
        m_is_heap = false;
        m_initialized = (mz_zip_writer_init_cfile(&m_zip, m_file, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    bool open_memory(std::size_t initial_allocation_size = 32768) noexcept {
        close();
        m_is_heap = true;
        m_initialized = (mz_zip_writer_init_heap(&m_zip, 0, initial_allocation_size) != 0);
        return m_initialized;
    }

    bool finalize() noexcept {
        if (m_initialized && !m_finalized && !m_is_heap) {
            m_finalized = (mz_zip_writer_finalize_archive(&m_zip) != 0);
            return m_finalized;
        }
        return m_finalized;
    }

    bool finalize_to_memory(std::vector<std::byte>& out_buffer) noexcept {
        if (!m_initialized || !m_is_heap || m_finalized) return false;
        void* buf = nullptr;
        size_t sz = 0;
        if (!mz_zip_writer_finalize_heap_archive(&m_zip, &buf, &sz)) {
            return false;
        }
        m_finalized = true;
        MzHeapBuffer guard(buf);
        if (buf && sz > 0) {
            const auto* ptr = static_cast<const std::byte*>(buf);
            out_buffer.assign(ptr, ptr + sz);
        } else {
            out_buffer.clear();
        }
        return true;
    }

    void close() noexcept {
        if (m_initialized) {
            mz_zip_writer_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        m_finalized = false;
        m_is_heap = false;
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

} // namespace docxlite::detail