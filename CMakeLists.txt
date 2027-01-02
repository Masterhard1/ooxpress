cmake_minimum_required(VERSION 3.20)



project(ooxpress

        VERSION 0.1.5

        DESCRIPTION "High-performance, self-contained, Zero-External C++20 library for ECMA-376 (.docx) documents"

        LANGUAGES C CXX

)



# Prerelease suffix kept separately: project(VERSION) only accepts a numeric version.
# Used by ooxpress.pc (Version) and kept in sync with vcpkg.json / conanfile.py / README
set(OOXPRESS_VERSION_STRING "${PROJECT_VERSION}-alpha")

include(GNUInstallDirs)

include(CMakePackageConfigHelpers)



# ============================================================================

# C++20 Standard & Global Compiler Flags

# ============================================================================

set(CMAKE_CXX_STANDARD 20)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# std::format is required; give a clear message on compilers older than GCC 13 / Clang 14 / MSVC 19.29
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
#include <format>
int main() { const auto s = std::format(\"{}\", 42); return s.empty() ? 1 : 0; }
" OOXPRESS_HAS_STD_FORMAT)
if(NOT OOXPRESS_HAS_STD_FORMAT)
    message(FATAL_ERROR "ooxpress requires C++20 <format> support (GCC 13+, Clang 14+ with libstdc++ 13+ or libc++ 14+, MSVC 19.29+)")
endif()

# clang-cl with /W4 enables -Wmissing-designated-field-initializers: partial initialization
# by designated-initializers when the remaining fields have default member initializers is valid
# C++20. The warning is suppressed for the same reason as -Wno-missing-field-initializers
# in the GCC/Clang branch below
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(OOXPRESS_CLANGCL_SUPPRESS_OPTIONS /clang:-Wno-missing-designated-field-initializers)
else()
    set(OOXPRESS_CLANGCL_SUPPRESS_OPTIONS)
endif()



# PROJECT_IS_TOP_LEVEL is computed by project() starting from CMake 3.21;
# on CMake 3.20 derive it from the source directories (add_subdirectory() consumers
# must not get tests/examples/benchmarks)
if(NOT DEFINED PROJECT_IS_TOP_LEVEL)
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        set(PROJECT_IS_TOP_LEVEL ON)
    else()
        set(PROJECT_IS_TOP_LEVEL OFF)
    endif()
endif()

# Tests, examples, and benchmarks are built only in the root project; consumers via
# add_subdirectory() get a clean library without auxiliary targets
option(BUILD_SHARED_LIBS "Build ooxpress as a shared library (DLL / .so / .dylib)" OFF)

option(OOXPRESS_BUILD_TESTS "Build modular test suites and fuzz targets" ${PROJECT_IS_TOP_LEVEL})

option(OOXPRESS_BUILD_EXAMPLES "Build usage examples" ${PROJECT_IS_TOP_LEVEL})

option(OOXPRESS_BUILD_BENCHMARKS "Build performance benchmarks (benchmark_ooxpress)" ${PROJECT_IS_TOP_LEVEL})

option(OOXPRESS_STRICT_WARNINGS "Treat compiler warnings as errors (-Werror / /WX)" OFF)

option(OOXPRESS_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

option(OOXPRESS_ENABLE_LIBFUZZER "Build fuzz targets with LLVM libFuzzer (-fsanitize=fuzzer)" OFF)

# Source release archives exclude tests/ and benchmarks/ (see .gitattributes):
# keep the root build working when those directories are not present
if(PROJECT_IS_TOP_LEVEL)
    if(OOXPRESS_BUILD_TESTS AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        message(STATUS "ooxpress: tests/ not found - disabling OOXPRESS_BUILD_TESTS")
        set(OOXPRESS_BUILD_TESTS OFF)
    endif()
    if(OOXPRESS_BUILD_EXAMPLES AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples")
        message(STATUS "ooxpress: examples/ not found - disabling OOXPRESS_BUILD_EXAMPLES")
        set(OOXPRESS_BUILD_EXAMPLES OFF)
    endif()
    if(OOXPRESS_BUILD_BENCHMARKS AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks")
        message(STATUS "ooxpress: benchmarks/ not found - disabling OOXPRESS_BUILD_BENCHMARKS")
        set(OOXPRESS_BUILD_BENCHMARKS OFF)
    endif()
endif()



# The library uses std::shared_mutex / std::mutex: on Linux toolchains with old glibc
# static linking requires thread flags — Threads::Threads is linked PRIVATE,
# so find_package is needed always, not only when building tests
find_package(Threads REQUIRED)

if(OOXPRESS_BUILD_TESTS)

    enable_testing()

endif()



# ============================================================================

# Embedded Vendored Dependencies (pugixml & miniz) - PRIVATE OBJECT LIBRARY

# ============================================================================

set(VENDOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor)



add_library(ooxpress_vendor OBJECT

        ${VENDOR_DIR}/pugixml/pugixml.cpp

        ${VENDOR_DIR}/pugixml/pugixml.hpp

        ${VENDOR_DIR}/pugixml/pugiconfig.hpp

        ${VENDOR_DIR}/miniz/miniz.c

        ${VENDOR_DIR}/miniz/miniz.h

)



set_target_properties(ooxpress_vendor PROPERTIES

        POSITION_INDEPENDENT_CODE ON

        C_VISIBILITY_PRESET hidden

        CXX_VISIBILITY_PRESET hidden

        VISIBILITY_INLINES_HIDDEN ON

)



target_include_directories(ooxpress_vendor

        PUBLIC

        ${VENDOR_DIR}

        ${VENDOR_DIR}/pugixml

        ${VENDOR_DIR}/miniz

)



if(MSVC)

    target_compile_definitions(ooxpress_vendor PRIVATE _CRT_SECURE_NO_WARNINGS)

    target_compile_options(ooxpress_vendor PRIVATE /W3 /utf-8)

else()

    # Vendored code is not built with strict project warnings: miniz.h exposes static helpers
    # unused in this translation unit and has range checks that trigger -Wunused-function / -Wtype-limits
    target_compile_options(ooxpress_vendor PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-type-limits)

endif()



# ============================================================================

# Core Library: ooxpress (Supports both STATIC and SHARED via BUILD_SHARED_LIBS)

# ============================================================================

set(OOXPRESS_PUBLIC_HEADERS

        include/ooxpress/export.hpp

        include/ooxpress/ooxpress.hpp

        include/ooxpress/types.hpp

        include/ooxpress/text_run.hpp

        include/ooxpress/objects.hpp

        include/ooxpress/paragraph.hpp

        include/ooxpress/table.hpp

        include/ooxpress/header_footer.hpp

        include/ooxpress/document.hpp

)



set(OOXPRESS_SOURCES

        src/text_run.cpp

        src/objects.cpp

        src/paragraph.cpp

        src/table.cpp

        src/header_footer.cpp

        src/document.cpp

        src/document_load.cpp

        src/document_resources.cpp

        src/document_toc.cpp

        src/document_styling.cpp

        src/document_notes.cpp

        src/document_template.cpp

        src/document_content.cpp

        src/document_charts.cpp

        src/document_accessibility.cpp

        src/document_revisions.cpp

        src/document_assembly.cpp

        src/document_markup.cpp

        src/document_export.cpp

        src/document_compare.cpp

        src/document_save.cpp

        src/detail/document_impl.hpp

        src/detail/xml_utils.cpp

        src/detail/xml_utils.hpp
        src/detail/table_cache.cpp
        src/detail/table_cache.hpp

        src/detail/zip_archive.hpp

        $<TARGET_OBJECTS:ooxpress_vendor>

)



add_library(ooxpress

        ${OOXPRESS_PUBLIC_HEADERS}

        ${OOXPRESS_SOURCES}

)

add_library(ooxpress::ooxpress ALIAS ooxpress)

# Consumers of the exported CMake target (find_package / add_subdirectory) must compile as C++20:
# without this CMake leaves their default standard (e.g. C++14 on MSVC) and public headers fail
target_compile_features(ooxpress PUBLIC cxx_std_20)



set_target_properties(ooxpress PROPERTIES

        POSITION_INDEPENDENT_CODE ON

        CXX_VISIBILITY_PRESET hidden

        VISIBILITY_INLINES_HIDDEN ON

        VERSION ${PROJECT_VERSION}

        SOVERSION ${PROJECT_VERSION_MAJOR}

)



if(BUILD_SHARED_LIBS)

    target_compile_definitions(ooxpress

            PRIVATE OOXPRESS_EXPORTS

            INTERFACE OOXPRESS_SHARED_DEFINE

    )

    set(OOXPRESS_PC_CFLAGS "-DOOXPRESS_SHARED_DEFINE")

else()

    target_compile_definitions(ooxpress

            PUBLIC OOXPRESS_STATIC_DEFINE

    )

    set(OOXPRESS_PC_CFLAGS "-DOOXPRESS_STATIC_DEFINE")

endif()



# Header isolation: external consumers get ONLY include/

target_include_directories(ooxpress

        PUBLIC

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>

        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>

        PRIVATE

        ${CMAKE_CURRENT_SOURCE_DIR}/src

        ${VENDOR_DIR}

        ${VENDOR_DIR}/pugixml

        ${VENDOR_DIR}/miniz

)

target_link_libraries(ooxpress PRIVATE Threads::Threads)



if(MSVC)

    target_compile_definitions(ooxpress PRIVATE

            _CRT_SECURE_NO_WARNINGS

            _SILENCE_CXX20_OLD_SHARED_PTR_ATOMIC_SUPPORT_DEPRECATION_WARNING

    )

    target_compile_options(ooxpress PRIVATE

            /W4

            /utf-8

            /permissive-

            /Zc:__cplusplus

            ${OOXPRESS_CLANGCL_SUPPRESS_OPTIONS}

            $<$<BOOL:${OOXPRESS_STRICT_WARNINGS}>:/WX>

            $<$<CONFIG:Release>:/O2 /Ob2 /Oi /Ot>

    )

else()

    target_compile_options(ooxpress PRIVATE

            -Wall

            -Wextra

            -Wpedantic

            -Wconversion

            -Wsign-conversion

            -Wshadow

            -Wnon-virtual-dtor

            -Wno-missing-field-initializers

            $<$<BOOL:${OOXPRESS_STRICT_WARNINGS}>:-Werror>

            $<$<CONFIG:Release>:-O3>

    )

endif()



if(OOXPRESS_ENABLE_SANITIZERS AND NOT MSVC)

    target_compile_options(ooxpress PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -g)

    target_link_options(ooxpress PUBLIC -fsanitize=address,undefined)

    # Instrument the vendored objects too: otherwise pugixml/miniz memory errors are not checked
    target_compile_options(ooxpress_vendor PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g)

elseif(OOXPRESS_ENABLE_SANITIZERS AND MSVC)

    # L-11: the option is silently ignored by plain MSVC (ASan requires clang-cl or the MSVC
    # /fsanitize=address toolchain configured separately) — do not let the caller believe the
    # sanitizers are active
    message(WARNING
        "ooxpress: OOXPRESS_ENABLE_SANITIZERS=ON has no effect with the MSVC toolchain in this "
        "build configuration. Use clang-cl (run CMake with toolset -T ClangCL and "
        "OOXPRESS_ENABLE_SANITIZERS=ON) or add /fsanitize=address manually.")

endif()



# ============================================================================

# Installation & Package Configuration (CMake Config + pkg-config for vcpkg/Conan)

# ============================================================================

install(TARGETS ooxpress

        EXPORT ooxpressTargets

        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}

        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}

        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}

        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

)



install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/ooxpress

        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

)

install(FILES

        ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
        ${CMAKE_CURRENT_SOURCE_DIR}/README.md
        ${CMAKE_CURRENT_SOURCE_DIR}/README.ru.md
        ${CMAKE_CURRENT_SOURCE_DIR}/README.en.md
        ${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md

        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/ooxpress

)

# Logos referenced by README.md (docs/logo-*.svg) and the architecture reference
# (docs/ARCHITECTURE*.md) must be installed next to the documentation
install(FILES

        ${CMAKE_CURRENT_SOURCE_DIR}/docs/logo-light.svg
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/logo-dark.svg
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/ARCHITECTURE.md
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/ARCHITECTURE.ru.md

        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/ooxpress/docs

)

# License texts of the vendored third-party libraries (kept next to their sources in vendor/).
# Separate subdirectories keep the equal file names (LICENSE) from overwriting each other
install(FILES

        ${VENDOR_DIR}/pugixml/LICENSE

        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/ooxpress/licenses/pugixml

)
install(FILES

        ${VENDOR_DIR}/miniz/LICENSE

        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/ooxpress/licenses/miniz

)



write_basic_package_version_file(

        "${CMAKE_CURRENT_BINARY_DIR}/ooxpressConfigVersion.cmake"

        VERSION ${PROJECT_VERSION}

        COMPATIBILITY SameMajorVersion

)



configure_package_config_file(

        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ooxpressConfig.cmake.in"

        "${CMAKE_CURRENT_BINARY_DIR}/ooxpressConfig.cmake"

        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ooxpress"

)



install(EXPORT ooxpressTargets

        FILE ooxpressTargets.cmake

        NAMESPACE ooxpress::

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ooxpress"

)



install(FILES

        "${CMAKE_CURRENT_BINARY_DIR}/ooxpressConfig.cmake"

        "${CMAKE_CURRENT_BINARY_DIR}/ooxpressConfigVersion.cmake"

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ooxpress"

)



# Relocatable pkg-config paths: prefix is resolved from the installed .pc location
if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
    set(OOXPRESS_PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
    set(OOXPRESS_PC_LIBDIR "${CMAKE_INSTALL_LIBDIR}")
else()
    set(_OOXPRESS_PC_FAKE_ROOT "/__ooxpress_prefix__")
    file(RELATIVE_PATH OOXPRESS_PC_REL_PREFIX
            "${_OOXPRESS_PC_FAKE_ROOT}/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "${_OOXPRESS_PC_FAKE_ROOT}")
    set(OOXPRESS_PC_PREFIX "\${pcfiledir}/${OOXPRESS_PC_REL_PREFIX}")
    set(OOXPRESS_PC_LIBDIR "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
endif()
if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
    set(OOXPRESS_PC_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}")
else()
    set(OOXPRESS_PC_INCLUDEDIR "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
endif()

# Static consumers need the thread library flags (Threads::Threads is linked PRIVATE)
if(UNIX)
    set(OOXPRESS_PC_LIBS_PRIVATE "-pthread")
else()
    set(OOXPRESS_PC_LIBS_PRIVATE "")
endif()

configure_file(

        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ooxpress.pc.in"

        "${CMAKE_CURRENT_BINARY_DIR}/ooxpress.pc"

        @ONLY

)



install(FILES "${CMAKE_CURRENT_BINARY_DIR}/ooxpress.pc"

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"

)



# ============================================================================

# Modular Test Suites (tests/) & Fuzz Targets (tests/fuzz/)

# ============================================================================

if(OOXPRESS_BUILD_TESTS)

# 1. Black-box tests strictly through the public API (verify ABI purity, performance, and multithreading)

    set(OOXPRESS_PUBLIC_TEST_TARGETS

            test_abi_isolation

            test_performance

            test_concurrency

            test_windows_header

    )



    foreach(test_name IN LISTS OOXPRESS_PUBLIC_TEST_TARGETS)

        add_executable(${test_name} tests/${test_name}.cpp)

        target_link_libraries(${test_name} PRIVATE ooxpress Threads::Threads)

        target_include_directories(${test_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )

        if(MSVC)

            target_compile_options(${test_name} PRIVATE /W4 /utf-8 ${OOXPRESS_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers -Wno-unused-function)

        endif()

        add_test(NAME ${test_name} COMMAND ${test_name})

    endforeach()



# 2. Core white-box tests (use OOXPRESS_INTERNAL_TEST to inspect the DOM).

# ooxpress_vendor object files are linked to tests only with BUILD_SHARED_LIBS=ON,

# since in a static build they are already embedded in libooxpress.a / ooxpress.lib.

    set(OOXPRESS_WHITEBOX_TEST_TARGETS

            test_text_run

            test_paragraph

            test_table_pro

            test_omml

            test_template_engine

            test_layout_template_features

            test_roundtrip

            test_advanced_features

            test_ecma376_validation

            test_opc_isolation

            test_regressions_1

            test_regressions_2

            test_regressions_3

            test_regressions_4

            test_regressions_5

            test_regressions_6

            test_regressions_7

            test_regressions_8

            test_v014_features

            test_tracked_changes

            test_toolkit_v2

            test_regressions_9

            test_regressions_10

    )



    foreach(test_name IN LISTS OOXPRESS_WHITEBOX_TEST_TARGETS)

        add_executable(${test_name} tests/${test_name}.cpp)

        target_link_libraries(${test_name} PRIVATE

                ooxpress

                $<$<BOOL:${BUILD_SHARED_LIBS}>:$<TARGET_OBJECTS:ooxpress_vendor>>

        )

        target_include_directories(${test_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

                ${VENDOR_DIR}

                ${VENDOR_DIR}/pugixml

                ${VENDOR_DIR}/miniz

        )

        target_compile_definitions(${test_name} PRIVATE OOXPRESS_INTERNAL_TEST=1)

        if(MSVC)

            target_compile_options(${test_name} PRIVATE /W4 /utf-8 ${OOXPRESS_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers -Wno-unused-function)

        endif()

        add_test(NAME ${test_name} COMMAND ${test_name})

    endforeach()



    # L-5: test_regressions_2 contains wall-clock performance-ratio checks (fill_1600 vs fill_800,
    # remove_16000 vs remove_8000) that are sensitive to CPU contention from tests running in
    # parallel or from concurrent builds — run it serially so the ratios stay stable
    set_tests_properties(test_regressions_2 PROPERTIES RUN_SERIAL TRUE)
    # test_regressions_8 also contains timing-sensitive template checks — keep it out of parallel
    # CTest runs as well
    set_tests_properties(test_regressions_8 PROPERTIES RUN_SERIAL TRUE)



# 3. Fuzzing targets (tests/fuzz/)

    set(OOXPRESS_FUZZ_TARGETS

            fuzz_open_from_memory

            fuzz_table_merges

            fuzz_template_engine

            fuzz_api_invariants

    )



    foreach(fuzz_name IN LISTS OOXPRESS_FUZZ_TARGETS)

        add_executable(${fuzz_name} tests/fuzz/${fuzz_name}.cpp)

        target_link_libraries(${fuzz_name} PRIVATE ooxpress)

        target_include_directories(${fuzz_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )



        if(OOXPRESS_ENABLE_LIBFUZZER AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")

            target_compile_definitions(${fuzz_name} PRIVATE OOXPRESS_LIBFUZZER_BUILD=1)

            target_compile_options(${fuzz_name} PRIVATE -fsanitize=fuzzer,address -g -O1)

            target_link_options(${fuzz_name} PRIVATE -fsanitize=fuzzer,address)

        else()

            add_test(NAME ${fuzz_name}_smoke COMMAND ${fuzz_name})

        endif()

    endforeach()

endif()



# ============================================================================

# Usage Examples (examples/) - Strict Public Interface

# ============================================================================

if(OOXPRESS_BUILD_EXAMPLES)

    set(OOXPRESS_EXAMPLE_TARGETS

            01_basic_report

            02_tables_and_charts

            03_mail_merge_invoice

            04_multisection_styles_and_review

            05_in_memory_pipeline_and_charts

    )



    foreach(example_name IN LISTS OOXPRESS_EXAMPLE_TARGETS)

        add_executable(${example_name} examples/${example_name}.cpp)

        target_link_libraries(${example_name} PRIVATE ooxpress)

        target_include_directories(${example_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )

        if(MSVC)

            target_compile_options(${example_name} PRIVATE /W4 /utf-8 ${OOXPRESS_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${example_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

        endif()

    endforeach()

endif()
# ============================================================================
# Performance Benchmarks (benchmarks/) - manual performance measurements, not part of ctest
# ============================================================================
if(OOXPRESS_BUILD_BENCHMARKS)

    add_executable(benchmark_ooxpress benchmarks/benchmark_ooxpress.cpp)

    target_link_libraries(benchmark_ooxpress PRIVATE ooxpress)

    target_include_directories(benchmark_ooxpress PRIVATE

            ${CMAKE_CURRENT_SOURCE_DIR}/include

    )

    if(MSVC)

        target_compile_options(benchmark_ooxpress PRIVATE /W4 /utf-8 ${OOXPRESS_CLANGCL_SUPPRESS_OPTIONS})

    else()

        target_compile_options(benchmark_ooxpress PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

    endif()

endif()
