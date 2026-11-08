#pragma once

#if defined(_MSC_VER)
#  pragma message("WARNING: 'DocxLite.hpp' is deprecated. Please use '#include <docxlite/docxlite.hpp>' instead.")
#elif defined(__GNUC__) || defined(__clang__)
#  warning "'DocxLite.hpp' is deprecated. Please use '#include <docxlite/docxlite.hpp>' instead."
#endif

#include "docxlite/docxlite.hpp"

namespace docxlite::legacy {
    [[deprecated("Include <docxlite/docxlite.hpp> instead of legacy src/DocxLite.hpp")]]
    inline constexpr bool kLegacyHeaderIncluded = true;
} // namespace docxlite::legacy