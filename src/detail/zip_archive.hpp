#pragma once

#include "ooxpress/types.hpp"

#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
// the shim renames all miniz symbols to ooxpress_*
#include "ooxpress_miniz_prefix.h"
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ooxpress::detail {

inline constexpr mz_uint kZipCompression = 6;
inline constexpr mz_uint kZipFastCompression = 1;

// Choice of the optimal compression level for media resources:
// PNG, JPEG, GIF, and WebP are already compressed, so we use fast DEFLATE (level 1, method=8),
// rather than STORE (method=0), because the combination of STORED + Data Descriptor (flag 0x0008) in miniz
// is rejected by strict ZIP parsers of Microsoft Word and LibreOffice.
[[nodiscard]] inline mz_uint choose_media_compression(std::string_view ext) noexcept {
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "gif" || ext == "webp") {
        return kZipFastCompression;
    }
    return kZipCompression;
}

// Deleter for stream buffers allocated with std::malloc / std::realloc
struct StdFreeDeleter {
    void operator()(void* p) const noexcept {
        if (p) std::free(p);
    }
};

using ExtractedPartBuffer = std::unique_ptr<void, StdFreeDeleter>;

// Validation of file names INSIDE the ZIP archive against Path Traversal (the ZIP directory itself must not contain "..", ".", "\" or ":")
[[nodiscard]] inline bool is_safe_opc_path(std::string_view path) noexcept {
    if (path.empty()) return false;
    if (path.find('\0') != std::string_view::npos) return false;
    if (path.find('\\') != std::string_view::npos) return false;
    if (path.find(':') != std::string_view::npos) return false;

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
    std::uint64_t m_archive_total_bytes = 0;

    // Streaming decompression context to guard against forged stat.m_uncomp_size and stat.m_comp_size in ZIP headers
    struct SafeExtractStreamCtx {
        unsigned char* buffer = nullptr;
        std::size_t capacity = 0;
        std::size_t size = 0;
        std::size_t max_allowed_part = 0;
        std::size_t max_allowed_remaining_total = 0;
        std::uint64_t compressed_size = 1;
        // The default comes from SecurityLimits::max_compression_ratio; see the comment there:
        // hard memory bounds are max_single_part_bytes / max_total_xml_bytes, ratio is a heuristic
        double max_ratio = 1050.0;
        bool limit_exceeded = false;
        bool alloc_failed = false;
    };

    static size_t safe_extract_write_callback(void* pOpaque,
                                              mz_uint64 /*file_ofs*/,
                                              const void* pBuf,
                                              size_t n) noexcept {
        auto* ctx = static_cast<SafeExtractStreamCtx*>(pOpaque);
        if (!ctx || n == 0) return n;

        if (n > ctx->max_allowed_part - ctx->size ||
            n > ctx->max_allowed_remaining_total - ctx->size) {
            ctx->limit_exceeded = true;
            return 0;
        }

        const std::size_t new_size = ctx->size + n;
        if (new_size > 4096) {
            const double ratio = static_cast<double>(new_size) / static_cast<double>(ctx->compressed_size);
            if (ratio > ctx->max_ratio) {
                ctx->limit_exceeded = true;
                return 0;
            }
        }

        if (new_size > ctx->capacity) {
            std::size_t new_cap = (ctx->capacity == 0) ? 4096 : ctx->capacity;
            while (new_cap < new_size) {
                if (new_cap > ctx->max_allowed_part / 2) {
                    new_cap = ctx->max_allowed_part;
                    break;
                }
                new_cap *= 2;
            }
            if (new_cap < new_size) new_cap = new_size;
            auto* new_buf = static_cast<unsigned char*>(std::realloc(ctx->buffer, new_cap));
            if (!new_buf) {
                ctx->alloc_failed = true;
                return 0;
            }
            ctx->buffer = new_buf;
            ctx->capacity = new_cap;
        }

        if (pBuf) {
            std::memcpy(ctx->buffer + ctx->size, pBuf, n);
        }
        ctx->size = new_size;
        return n;
    }

public:
    ZipReaderGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipReaderGuard() { close(); }

    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;

    bool open_file(const std::filesystem::path& path) noexcept {
        close();
        errno = 0; // do not leave a foreign errno to the caller on failure before fopen (file_size)
        std::error_code ec;
        const auto fsz = std::filesystem::file_size(path, ec);
        if (ec || fsz == 0) return false;
        m_archive_total_bytes = static_cast<std::uint64_t>(fsz);
#ifdef _WIN32
        m_file = _wfopen(path.c_str(), L"rb");
#else
        m_file = std::fopen(path.c_str(), "rb");
#endif
        if (!m_file) return false;
        m_initialized = (mz_zip_reader_init_cfile(&m_zip, m_file, 0, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
            m_archive_total_bytes = 0;
        }
        return m_initialized;
    }

    bool open_memory(std::span<const std::byte> buffer) noexcept {
        close();
        if (buffer.empty()) return false;
        m_archive_total_bytes = buffer.size();
        m_initialized = (mz_zip_reader_init_mem(&m_zip, buffer.data(), buffer.size(), 0) != 0);
        if (!m_initialized) {
            m_archive_total_bytes = 0;
        }
        return m_initialized;
    }

    [[nodiscard]] ExtractedPartBuffer extract_part_safe(int file_index,
                                                        const SecurityLimits& limits,
                                                        std::size_t& out_size,
                                                        ErrorCode& out_err,
                                                        std::string& out_msg) {
        out_size = 0;
        out_err = ErrorCode::Success;
        if (!m_initialized || file_index < 0) {
            out_err = ErrorCode::ZipExtractionFailed;
            out_msg = "invalid file index in zip archive";
            return nullptr;
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&m_zip, static_cast<mz_uint>(file_index), &stat)) {
            out_err = ErrorCode::ZipExtractionFailed;
            out_msg = "failed to read zip archive entry metadata";
            return nullptr;
        }

        if (!is_safe_opc_path(stat.m_filename)) {
            out_err = ErrorCode::SecurityViolation;
            out_msg = "unsafe path detected inside zip archive (path traversal)";
            return nullptr;
        }

        if (m_archive_total_bytes > 0 && stat.m_comp_size > m_archive_total_bytes) {
            out_err = ErrorCode::InvalidZipArchive;
            out_msg = "corrupted zip entry header: compressed size exceeds archive size";
            return nullptr;
        }

        if (stat.m_uncomp_size > limits.max_single_part_bytes) {
            out_err = ErrorCode::DecompressionLimitExceeded;
            out_msg = "decompressed part size exceeds safety limit (max_single_part_bytes)";
            return nullptr;
        }

        if (m_total_extracted_bytes > limits.max_total_xml_bytes ||
            stat.m_uncomp_size > limits.max_total_xml_bytes - m_total_extracted_bytes) {
            out_err = ErrorCode::DecompressionLimitExceeded;
            out_msg = "total decompressed xml data exceeded ram quota (max_total_xml_bytes)";
            return nullptr;
        }

        std::uint64_t comp = (stat.m_comp_size == 0) ? 1 : stat.m_comp_size;
        if (m_archive_total_bytes > 0 && comp > m_archive_total_bytes) {
            comp = m_archive_total_bytes;
        }

        if (stat.m_uncomp_size > 4096) {
            const double ratio = static_cast<double>(stat.m_uncomp_size) / static_cast<double>(comp);
            if (ratio > limits.max_compression_ratio) {
                out_err = ErrorCode::DecompressionLimitExceeded;
                out_msg = "suspicious compression ratio detected (zip bomb protection)";
                return nullptr;
            }
        }

        SafeExtractStreamCtx ctx{};
        ctx.max_allowed_part = limits.max_single_part_bytes;
        ctx.max_allowed_remaining_total = limits.max_total_xml_bytes - m_total_extracted_bytes;
        ctx.compressed_size = comp;
        ctx.max_ratio = limits.max_compression_ratio;

        if (stat.m_uncomp_size > 0 && stat.m_uncomp_size <= 16ULL * 1024ULL * 1024ULL) {
            const auto initial_cap = static_cast<std::size_t>(stat.m_uncomp_size);
            ctx.buffer = static_cast<unsigned char*>(std::malloc(initial_cap));
            if (ctx.buffer) ctx.capacity = initial_cap;
        }

        const mz_bool ok = mz_zip_reader_extract_to_callback(
            &m_zip,
            static_cast<mz_uint>(file_index),
            &ZipReaderGuard::safe_extract_write_callback,
            &ctx,
            0
        );

        if (!ok || ctx.limit_exceeded || ctx.alloc_failed) {
            std::free(ctx.buffer);
            if (ctx.limit_exceeded) {
                out_err = ErrorCode::DecompressionLimitExceeded;
                out_msg = "safety limit exceeded during streaming decompression (zip bomb spoofing protection)";
            } else {
                out_err = ErrorCode::ZipExtractionFailed;
                out_msg = "miniz decompression error";
            }
            return nullptr;
        }

        if (!ctx.buffer) {
            ctx.buffer = static_cast<unsigned char*>(std::malloc(1));
            if (!ctx.buffer) {
                out_err = ErrorCode::ZipExtractionFailed;
                out_msg = "failed to allocate memory buffer";
                return nullptr;
            }
        }

        m_total_extracted_bytes += ctx.size;
        out_size = ctx.size;
        return ExtractedPartBuffer(ctx.buffer);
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
        m_archive_total_bytes = 0;
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }

    // Case-insensitive lookup of an archive entry (OPC part names are compared
    // case-insensitively in ASCII, ECMA-376 Part 2). Exact-case matches use the fast miniz
    // lookup; a miss falls back to a linear scan comparing entry names with ASCII case folding.
    // Returns the entry index or -1.
    [[nodiscard]] int locate_file(std::string_view archive_path) noexcept {
        if (!m_initialized || archive_path.empty()) return -1;
        const std::string exact(archive_path);
        const int idx = mz_zip_reader_locate_file(&m_zip, exact.c_str(), nullptr, 0);
        if (idx >= 0) return idx;
        const mz_uint count = mz_zip_reader_get_num_files(&m_zip);
        for (mz_uint i = 0; i < count; ++i) {
            mz_zip_archive_file_stat stat{};
            if (!mz_zip_reader_file_stat(&m_zip, i, &stat)) continue;
            if (path_ascii_iequals(stat.m_filename, archive_path)) return static_cast<int>(i);
        }
        return -1;
    }

private:
    [[nodiscard]] static bool path_ascii_iequals(const char* entry_name, std::string_view wanted) noexcept {
        std::size_t i = 0;
        for (; entry_name[i] != '\0'; ++i) {
            if (i >= wanted.size()) return false;
            const auto fold = [](unsigned char c) noexcept {
                return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
            };
            if (fold(static_cast<unsigned char>(entry_name[i])) !=
                fold(static_cast<unsigned char>(wanted[i]))) {
                return false;
            }
        }
        return i == wanted.size();
    }
};

class ZipWriterGuard {
    mz_zip_archive m_zip{};
    FILE* m_file = nullptr;
    bool m_initialized = false;
    bool m_finalized = false;

    // Streaming write callback directly into the user's std::vector<ByteT> (no double buffer in memory)
    template <typename ByteT>
        requires (sizeof(ByteT) == 1)
    static size_t vector_write_callback(void* pOpaque,
                                        mz_uint64 file_ofs,
                                        const void* pBuf,
                                        size_t n) noexcept {
        auto* vec = static_cast<std::vector<ByteT>*>(pOpaque);
        if (!vec) return 0;
        if (n == 0) return 0;

        // Implicit widening (32-bit size_t -> 64-bit mz_uint64): a static_cast here is a
        // useless-cast warning on 64-bit targets where both types are the same
        const mz_uint64 max_size = (std::numeric_limits<std::size_t>::max)();
        if (file_ofs > max_size - n) {
            return 0;
        }
        const std::size_t ofs = static_cast<std::size_t>(file_ofs);
        const std::size_t end_pos = ofs + n;
        try {
            if (end_pos > vec->size()) {
                vec->resize(end_pos);
            }
        } catch (...) {
            return 0;
        }
        if (pBuf) {
            std::memcpy(vec->data() + ofs, pBuf, n);
        }
        return n;
    }

public:
    ZipWriterGuard() noexcept { std::memset(&m_zip, 0, sizeof(m_zip)); }
    ~ZipWriterGuard() { close(); }

    ZipWriterGuard(const ZipWriterGuard&) = delete;
    ZipWriterGuard& operator=(const ZipWriterGuard&) = delete;

    bool open_file(const std::filesystem::path& path) noexcept {
        close();
#ifdef _WIN32
        m_file = _wfopen(path.c_str(), L"wb");
#else
        m_file = std::fopen(path.c_str(), "wb");
#endif
        if (!m_file) return false;
        m_initialized = (mz_zip_writer_init_cfile(&m_zip, m_file, 0) != 0);
        if (!m_initialized) {
            std::fclose(m_file);
            m_file = nullptr;
        }
        return m_initialized;
    }

    template <typename ByteT>
        requires (sizeof(ByteT) == 1)
    bool open_vector(std::vector<ByteT>& out_buffer, std::size_t initial_reserve = 32768) noexcept {
        close();
        try {
            out_buffer.clear();
            if (initial_reserve > 0) {
                out_buffer.reserve(initial_reserve);
            }
        } catch (...) {
            return false;
        }
        std::memset(&m_zip, 0, sizeof(m_zip));
        m_zip.m_pWrite = &ZipWriterGuard::vector_write_callback<ByteT>;
        m_zip.m_pIO_opaque = &out_buffer;
        m_initialized = (mz_zip_writer_init(&m_zip, 0) != 0);
        return m_initialized;
    }

    bool finalize() noexcept {
        if (m_initialized && !m_finalized) {
            m_finalized = (mz_zip_writer_finalize_archive(&m_zip) != 0);
            return m_finalized;
        }
        return m_finalized;
    }

    // Closes the archive. Returns true only if the archive was finalized (central directory
    // written), and for file mode — also successfully flushed to disk and closed without errors
    // (ENOSPC, etc.). Closing without finalize() yields a truncated archive and reports an error
    bool close() noexcept {
        bool ok = true;
        if (m_initialized) {
            if (!m_finalized) ok = false;
            mz_zip_writer_end(&m_zip);
            m_initialized = false;
        }
        if (m_file) {
            FILE* f = m_file;
            m_file = nullptr;
            if (std::fflush(f) != 0) ok = false;
            if (std::ferror(f) != 0) ok = false;
            if (std::fclose(f) != 0) ok = false;
        }
        m_finalized = false;
        return ok;
    }

    [[nodiscard]] bool is_open() const noexcept { return m_initialized; }
    [[nodiscard]] mz_zip_archive* ptr() noexcept { return &m_zip; }
};

} // namespace ooxpress::detail