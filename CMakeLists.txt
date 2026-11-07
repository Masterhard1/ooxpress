cmake_minimum_required(VERSION 3.20)

project(DocxLite VERSION 1.0.0 LANGUAGES C CXX)



set(CMAKE_CXX_STANDARD 20)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_C_STANDARD 11)

set(CMAKE_C_STANDARD_REQUIRED ON)



# Собираем модульное ядро DocxLite как статическую библиотеку

add_library(DocxLite STATIC

        include/docxlite/types.hpp

        include/docxlite/text_run.hpp

        include/docxlite/objects.hpp

        include/docxlite/paragraph.hpp

        include/docxlite/table.hpp

        include/docxlite/header_footer.hpp

        include/docxlite/document.hpp

        include/docxlite/docxlite.hpp

        src/DocxLite.hpp

        src/detail/zip_archive.hpp

        src/detail/xml_utils.hpp

        src/detail/xml_utils.cpp

        src/text_run.cpp

        src/objects.cpp

        src/paragraph.cpp

        src/table.cpp

        src/header_footer.cpp

        src/document.cpp

        vendor/pugixml/pugixml.cpp

        vendor/miniz/miniz.c

)



target_include_directories(DocxLite

        PUBLIC

        ${CMAKE_CURRENT_SOURCE_DIR}/include

        ${CMAKE_CURRENT_SOURCE_DIR}/src

        ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pugixml

        PRIVATE

        ${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniz

)



# Тестовый исполняемый файл

add_executable(docx_test main.cpp)

target_link_libraries(docx_test PRIVATE DocxLite)



enable_testing()

add_test(NAME RoundTripIntegrationTest COMMAND docx_test)