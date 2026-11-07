cmake_minimum_required(VERSION 3.20)

project(DocxLite VERSION 1.2.0 LANGUAGES C CXX)



set(CMAKE_CXX_STANDARD 20)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)



option(DOCXLITE_BUILD_TESTS "Build DocxLite unit and round-trip tests" ON)

option(DOCXLITE_BUILD_EXAMPLES "Build DocxLite usage examples" ON)



add_library(DocxLite STATIC

        src/text_run.cpp

        src/paragraph.cpp

        src/objects.cpp

        src/table.cpp

        src/header_footer.cpp

        src/document.cpp

        src/detail/xml_utils.cpp

        vendor/pugixml/pugixml.cpp

        vendor/miniz/miniz.c

)



target_include_directories(DocxLite

        PUBLIC

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/pugixml>

        $<INSTALL_INTERFACE:include>

        PRIVATE

        ${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniz

)



if(MSVC)

    target_compile_options(DocxLite PRIVATE /W4 /utf-8)

else()

    target_compile_options(DocxLite PRIVATE -Wall -Wextra -Wpedantic)

endif()



if(DOCXLITE_BUILD_TESTS)

    enable_testing()



    set(DOCXLITE_TEST_TARGETS

            test_text_run

            test_paragraph

            test_table_pro

            test_omml

            test_template_engine

            test_roundtrip

    )



    foreach(test_name IN LISTS DOCXLITE_TEST_TARGETS)

        add_executable(${test_name} tests/${test_name}.cpp)

        target_link_libraries(${test_name} PRIVATE DocxLite)

        if(MSVC)

            target_compile_options(${test_name} PRIVATE /W4 /utf-8)

        else()

            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)

        endif()

        add_test(NAME ${test_name} COMMAND ${test_name})

    endforeach()

endif()



if(DOCXLITE_BUILD_EXAMPLES)

    set(DOCXLITE_EXAMPLE_TARGETS

            01_basic_report

            02_tables_and_charts

            03_mail_merge_invoice

    )



    foreach(example_name IN LISTS DOCXLITE_EXAMPLE_TARGETS)

        add_executable(${example_name} examples/${example_name}.cpp)

        target_link_libraries(${example_name} PRIVATE DocxLite)

        if(MSVC)

            target_compile_options(${example_name} PRIVATE /W4 /utf-8)

        else()

            target_compile_options(${example_name} PRIVATE -Wall -Wextra -Wpedantic)

        endif()

    endforeach()

endif()