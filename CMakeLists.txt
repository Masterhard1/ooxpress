cmake_minimum_required(VERSION 3.20)



project(DocxLite LANGUAGES CXX C)



set(CMAKE_CXX_STANDARD 20)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)



set(CMAKE_C_STANDARD 11)

set(CMAKE_C_STANDARD_REQUIRED ON)



# 1. Собираем ядро как статическую библиотеку

add_library(DocxLite STATIC

        src/DocxLite.cpp

        src/DocxLite.hpp

        vendor/pugixml/pugixml.cpp

        vendor/miniz/miniz.c

)



# Пробрасываем пути к заголовочным файлам ядра и зависимостей

target_include_directories(DocxLite PUBLIC

        ${CMAKE_CURRENT_SOURCE_DIR}/src

        ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pugixml

        ${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniz

)



# Настройки компиляции и переносимости

if(MSVC)

    target_compile_definitions(DocxLite PRIVATE _CRT_SECURE_NO_WARNINGS)

    target_compile_options(DocxLite PRIVATE /W4 /permissive-)

else()

    target_compile_options(DocxLite PRIVATE

            -Wall

            -Wextra

            -Wpedantic

            -Wno-missing-field-initializers

            -Wno-unused-function

    )

endif()



# Подавляем предупреждения компилятора для сторонних исходников

if(MSVC)

    set_source_files_properties(

            vendor/pugixml/pugixml.cpp

            vendor/miniz/miniz.c

            PROPERTIES COMPILE_OPTIONS "/w"

    )

else()

    set_source_files_properties(

            vendor/pugixml/pugixml.cpp

            vendor/miniz/miniz.c

            PROPERTIES COMPILE_OPTIONS "-w"

    )

endif()



# 2. Создаем исполняемый файл интеграционных тестов

add_executable(docx_test main.cpp)



# 3. Линкуем библиотеку с тестовым файлом

target_link_libraries(docx_test PRIVATE DocxLite)



if(MSVC)

    target_compile_definitions(docx_test PRIVATE _CRT_SECURE_NO_WARNINGS)

else()

    target_compile_options(docx_test PRIVATE

            -Wall

            -Wextra

            -Wno-missing-field-initializers

    )

endif()



# 4. Включаем CTest для автоматического прогона тестов в CI/CD

enable_testing()

add_test(NAME DocxLiteIntegrationTest COMMAND docx_test)