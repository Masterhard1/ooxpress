cmake_minimum_required(VERSION 3.20)
project(DocxLite LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 1. Собираем ядро как статическую библиотеку
add_library(DocxLite STATIC
        src/DocxLite.cpp
        src/DocxLite.hpp
        vendor/pugixml/pugixml.cpp
        vendor/miniz/miniz.c
)

# Указываем пути к сторонним заголовочным файлам.
# Ключевое слово PUBLIC пробрасывает эти пути всем, кто будет использовать библиотеку.
target_include_directories(DocxLite PUBLIC
        vendor/pugixml
        vendor/miniz
)

# ... existing code ...

# 2. Создаем исполняемый файл только из main.cpp

add_executable(docx_test main.cpp)



# 3. Линкуем (склеиваем) нашу готовую библиотеку с тестовым файлом

target_link_libraries(docx_test PRIVATE DocxLite)



# 4. Включаем CTest для автоматического прогона тестов в CI/CD

enable_testing()

add_test(NAME DocxLiteIntegrationTest COMMAND docx_test)