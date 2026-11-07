#pragma once

#include "miniz.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>

namespace docxlite::detail {

inline constexpr mz_uint kZipCompression = 6;

struct MzFreeDeleter {
    void operator()(void* p) const noexcept {
        if (p) mz_free(p);
    }
};

using MzHeapBuffer = std::unique_ptr<void, MzFreeDeleter>;

class ZipReaderGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;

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

    void close() noexcept {
        if (m_initialized) {
            mz_zip_reader_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            std::fclose(m_file);
            m_file = nullptr;
        }
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

class ZipWriterGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;
    bool m_finalized = false;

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
        m_initialized = (mz_zip_writer_init_cfile(&m_zip, m_file, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    bool finalize() noexcept {
        if (m_initialized && !m_finalized) {
            m_finalized = (mz_zip_writer_finalize_archive(&m_zip) != 0);
            return m_finalized;
        }
        return m_finalized;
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
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

} // namespace docxlite::detail