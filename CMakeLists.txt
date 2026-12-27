cmake_minimum_required(VERSION 3.20)



project(DocxLite

        VERSION 0.9.0

        DESCRIPTION "High-performance, self-contained, Zero-External C++20 library for ECMA-376 (.docx) documents"

        LANGUAGES C CXX

)



include(GNUInstallDirs)

include(CMakePackageConfigHelpers)



# ============================================================================

# C++20 Standard & Global Compiler Flags

# ============================================================================

set(CMAKE_CXX_STANDARD 20)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# clang-cl при /W4 включает -Wmissing-designated-field-initializers: частичная инициализация
# designated-initializer'ами, когда остальные поля имеют default member initializers, — валидный
# C++20. Предупреждение подавляется по той же причине, что и -Wno-missing-field-initializers
# в GCC/Clang-ветке ниже
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(DOCXLITE_CLANGCL_SUPPRESS_OPTIONS /clang:-Wno-missing-designated-field-initializers)
else()
    set(DOCXLITE_CLANGCL_SUPPRESS_OPTIONS)
endif()



# PROJECT_IS_TOP_LEVEL вычисляется командой project() начиная с CMake 3.21;
# на CMake 3.20 считаем корневую сборку top-level (fallback для старых генераторов)
if(NOT DEFINED PROJECT_IS_TOP_LEVEL)
    set(PROJECT_IS_TOP_LEVEL ON)
endif()

# Тесты, примеры и бенчмарки собираются только в корневом проекте; потребители через
# add_subdirectory() получают чистую библиотеку без вспомогательных целей
option(BUILD_SHARED_LIBS "Build DocxLite as a shared library (DLL / .so / .dylib)" OFF)

option(DOCXLITE_BUILD_TESTS "Build modular test suites and fuzz targets" ${PROJECT_IS_TOP_LEVEL})

option(DOCXLITE_BUILD_EXAMPLES "Build usage examples" ${PROJECT_IS_TOP_LEVEL})

option(DOCXLITE_BUILD_BENCHMARKS "Build performance benchmarks (benchmark_docxlite)" ${PROJECT_IS_TOP_LEVEL})

option(DOCXLITE_STRICT_WARNINGS "Treat compiler warnings as errors (-Werror / /WX)" OFF)

option(DOCXLITE_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

option(DOCXLITE_ENABLE_LIBFUZZER "Build fuzz targets with LLVM libFuzzer (-fsanitize=fuzzer)" OFF)



# Библиотека использует std::shared_mutex / std::mutex: на Linux тулчейнах со старым glibc
# статическая линковка требует флаги потоков — Threads::Threads подключается PRIVATE (CORRECTIONS.md,
# пункт 11), поэтому find_package нужен всегда, а не только при сборке тестов
find_package(Threads REQUIRED)

if(DOCXLITE_BUILD_TESTS)

    enable_testing()

endif()



# ============================================================================

# Embedded Vendored Dependencies (pugixml & miniz) - PRIVATE OBJECT LIBRARY

# ============================================================================

set(VENDOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor)



add_library(DocxLiteVendor OBJECT

        ${VENDOR_DIR}/pugixml/pugixml.cpp

        ${VENDOR_DIR}/pugixml/pugixml.hpp

        ${VENDOR_DIR}/pugixml/pugiconfig.hpp

        ${VENDOR_DIR}/miniz/miniz.c

        ${VENDOR_DIR}/miniz/miniz.h

)



set_target_properties(DocxLiteVendor PROPERTIES

        POSITION_INDEPENDENT_CODE ON

        C_VISIBILITY_PRESET hidden

        CXX_VISIBILITY_PRESET hidden

        VISIBILITY_INLINES_HIDDEN ON

)



target_include_directories(DocxLiteVendor

        PUBLIC

        ${VENDOR_DIR}

        ${VENDOR_DIR}/pugixml

        ${VENDOR_DIR}/miniz

)



if(MSVC)

    target_compile_definitions(DocxLiteVendor PRIVATE _CRT_SECURE_NO_WARNINGS)

    target_compile_options(DocxLiteVendor PRIVATE /W3 /utf-8)

else()

    target_compile_options(DocxLiteVendor PRIVATE -Wall -Wextra -Wno-unused-parameter)

endif()



# ============================================================================

# Core Library: DocxLite (Supports both STATIC and SHARED via BUILD_SHARED_LIBS)

# ============================================================================

set(DOCXLITE_PUBLIC_HEADERS

        include/docxlite/export.hpp

        include/docxlite/docxlite.hpp

        include/docxlite/types.hpp

        include/docxlite/text_run.hpp

        include/docxlite/objects.hpp

        include/docxlite/paragraph.hpp

        include/docxlite/table.hpp

        include/docxlite/header_footer.hpp

        include/docxlite/document.hpp

)



set(DOCXLITE_SOURCES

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

        src/document_save.cpp

        src/detail/document_impl.hpp

        src/detail/xml_utils.cpp

        src/detail/xml_utils.hpp
        src/detail/table_cache.cpp
        src/detail/table_cache.hpp

        src/detail/zip_archive.hpp

        $<TARGET_OBJECTS:DocxLiteVendor>

)



add_library(DocxLite

        ${DOCXLITE_PUBLIC_HEADERS}

        ${DOCXLITE_SOURCES}

)

add_library(DocxLite::DocxLite ALIAS DocxLite)



set_target_properties(DocxLite PROPERTIES

        POSITION_INDEPENDENT_CODE ON

        CXX_VISIBILITY_PRESET hidden

        VISIBILITY_INLINES_HIDDEN ON

        VERSION ${PROJECT_VERSION}

        SOVERSION ${PROJECT_VERSION_MAJOR}

)



if(BUILD_SHARED_LIBS)

    target_compile_definitions(DocxLite

            PRIVATE DOCXLITE_EXPORTS

            INTERFACE DOCXLITE_SHARED_DEFINE

    )

    set(DOCXLITE_PC_CFLAGS "-DDOCXLITE_SHARED_DEFINE")

else()

    target_compile_definitions(DocxLite

            PUBLIC DOCXLITE_STATIC_DEFINE

    )

    set(DOCXLITE_PC_CFLAGS "-DDOCXLITE_STATIC_DEFINE")

endif()



# Изоляция заголовков: внешние потребители получают ТОЛЬКО include/

target_include_directories(DocxLite

        PUBLIC

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>

        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>

        PRIVATE

        ${CMAKE_CURRENT_SOURCE_DIR}/src

        ${VENDOR_DIR}

        ${VENDOR_DIR}/pugixml

        ${VENDOR_DIR}/miniz

)

target_link_libraries(DocxLite PRIVATE Threads::Threads)



if(MSVC)

    target_compile_definitions(DocxLite PRIVATE

            _CRT_SECURE_NO_WARNINGS

            _SILENCE_CXX20_OLD_SHARED_PTR_ATOMIC_SUPPORT_DEPRECATION_WARNING

    )

    target_compile_options(DocxLite PRIVATE

            /W4

            /utf-8

            /permissive-

            /Zc:__cplusplus

            ${DOCXLITE_CLANGCL_SUPPRESS_OPTIONS}

            $<$<BOOL:${DOCXLITE_STRICT_WARNINGS}>:/WX>

            $<$<CONFIG:Release>:/O2 /Ob2 /Oi /Ot>

    )

else()

    target_compile_options(DocxLite PRIVATE

            -Wall

            -Wextra

            -Wpedantic

            -Wconversion

            -Wsign-conversion

            -Wshadow

            -Wnon-virtual-dtor

            -Wno-missing-field-initializers

            $<$<BOOL:${DOCXLITE_STRICT_WARNINGS}>:-Werror>

            $<$<CONFIG:Release>:-O3>

    )

endif()



if(DOCXLITE_ENABLE_SANITIZERS AND NOT MSVC)

    target_compile_options(DocxLite PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -g)

    target_link_options(DocxLite PUBLIC -fsanitize=address,undefined)

endif()



# ============================================================================

# Installation & Package Configuration (CMake Config + pkg-config for vcpkg/Conan)

# ============================================================================

install(TARGETS DocxLite

        EXPORT DocxLiteTargets

        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}

        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}

        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}

        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

)



install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/docxlite

        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

)



write_basic_package_version_file(

        "${CMAKE_CURRENT_BINARY_DIR}/DocxLiteConfigVersion.cmake"

        VERSION ${PROJECT_VERSION}

        COMPATIBILITY SameMajorVersion

)



configure_package_config_file(

        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DocxLiteConfig.cmake.in"

        "${CMAKE_CURRENT_BINARY_DIR}/DocxLiteConfig.cmake"

        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DocxLite"

)



install(EXPORT DocxLiteTargets

        FILE DocxLiteTargets.cmake

        NAMESPACE DocxLite::

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DocxLite"

)



install(FILES

        "${CMAKE_CURRENT_BINARY_DIR}/DocxLiteConfig.cmake"

        "${CMAKE_CURRENT_BINARY_DIR}/DocxLiteConfigVersion.cmake"

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DocxLite"

)



configure_file(

        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/docxlite.pc.in"

        "${CMAKE_CURRENT_BINARY_DIR}/docxlite.pc"

        @ONLY

)



install(FILES "${CMAKE_CURRENT_BINARY_DIR}/docxlite.pc"

        DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"

)



# ============================================================================

# Modular Test Suites (tests/) & Fuzz Targets (tests/fuzz/)

# ============================================================================

if(DOCXLITE_BUILD_TESTS)

    # 1. Black-box тесты строго через публичный API (проверяют чистоту ABI, производительность и многопоточность)

    set(DOCXLITE_PUBLIC_TEST_TARGETS

            test_abi_isolation

            test_performance

            test_concurrency

            test_windows_header

    )



    foreach(test_name IN LISTS DOCXLITE_PUBLIC_TEST_TARGETS)

        add_executable(${test_name} tests/${test_name}.cpp)

        target_link_libraries(${test_name} PRIVATE DocxLite Threads::Threads)

        target_include_directories(${test_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )

        if(MSVC)

            target_compile_options(${test_name} PRIVATE /W4 /utf-8 ${DOCXLITE_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

        endif()

        add_test(NAME ${test_name} COMMAND ${test_name})

    endforeach()



    # 2. Внутренние white-box тесты ядра (используют DOCXLITE_INTERNAL_TEST для инспекции DOM).

    # Объектные файлы DocxLiteVendor подключаются к тестам только при BUILD_SHARED_LIBS=ON,

    # так как в статической сборке они уже встроены в архив libDocxLite.a / DocxLite.lib.

    set(DOCXLITE_WHITEBOX_TEST_TARGETS

            test_text_run

            test_paragraph

            test_table_pro

            test_omml

            test_template_engine

            test_roundtrip

            test_advanced_features

            test_ecma376_validation

            test_opc_isolation

            test_corrections

            test_corrections_round2

            test_corrections_round3

            test_corrections_round4

            test_corrections_round5

            test_audit_fixes

    )



    foreach(test_name IN LISTS DOCXLITE_WHITEBOX_TEST_TARGETS)

        add_executable(${test_name} tests/${test_name}.cpp)

        target_link_libraries(${test_name} PRIVATE

                DocxLite

                $<$<BOOL:${BUILD_SHARED_LIBS}>:$<TARGET_OBJECTS:DocxLiteVendor>>

        )

        target_include_directories(${test_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

                ${VENDOR_DIR}

                ${VENDOR_DIR}/pugixml

                ${VENDOR_DIR}/miniz

        )

        target_compile_definitions(${test_name} PRIVATE DOCXLITE_INTERNAL_TEST=1)

        if(MSVC)

            target_compile_options(${test_name} PRIVATE /W4 /utf-8 ${DOCXLITE_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

        endif()

        add_test(NAME ${test_name} COMMAND ${test_name})

    endforeach()



    # 3. Цели фаззинга (tests/fuzz/)

    set(DOCXLITE_FUZZ_TARGETS

            fuzz_open_from_memory

            fuzz_table_merges

            fuzz_template_engine

            fuzz_api_invariants

    )



    foreach(fuzz_name IN LISTS DOCXLITE_FUZZ_TARGETS)

        add_executable(${fuzz_name} tests/fuzz/${fuzz_name}.cpp)

        target_link_libraries(${fuzz_name} PRIVATE DocxLite)

        target_include_directories(${fuzz_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )



        if(DOCXLITE_ENABLE_LIBFUZZER AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")

            target_compile_definitions(${fuzz_name} PRIVATE DOCXLITE_LIBFUZZER_BUILD=1)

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

if(DOCXLITE_BUILD_EXAMPLES)

    set(DOCXLITE_EXAMPLE_TARGETS

            01_basic_report

            02_tables_and_charts

            03_mail_merge_invoice

            04_multisection_styles_and_review

            05_in_memory_pipeline_and_charts

    )



    foreach(example_name IN LISTS DOCXLITE_EXAMPLE_TARGETS)

        add_executable(${example_name} examples/${example_name}.cpp)

        target_link_libraries(${example_name} PRIVATE DocxLite)

        target_include_directories(${example_name} PRIVATE

                ${CMAKE_CURRENT_SOURCE_DIR}/include

        )

        if(MSVC)

            target_compile_options(${example_name} PRIVATE /W4 /utf-8 ${DOCXLITE_CLANGCL_SUPPRESS_OPTIONS})

        else()

            target_compile_options(${example_name} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

        endif()

    endforeach()

endif()
# ============================================================================
# Performance Benchmarks (benchmarks/) - manual performance measurements, not part of ctest
# ============================================================================
if(DOCXLITE_BUILD_BENCHMARKS)

    add_executable(benchmark_docxlite benchmarks/benchmark_docxlite.cpp)

    target_link_libraries(benchmark_docxlite PRIVATE DocxLite)

    target_include_directories(benchmark_docxlite PRIVATE

            ${CMAKE_CURRENT_SOURCE_DIR}/include

    )

    if(MSVC)

        target_compile_options(benchmark_docxlite PRIVATE /W4 /utf-8 ${DOCXLITE_CLANGCL_SUPPRESS_OPTIONS})

    else()

        target_compile_options(benchmark_docxlite PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)

    endif()

endif()
