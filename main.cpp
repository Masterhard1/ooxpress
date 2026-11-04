#include <iostream>
#include "src/DocxLite.hpp"

int main() {
    Document doc;

    // Передаем имя файла обычной строкой
    if (doc.open("test.docx")) {
        std::cout << "Файл успешно открыт!\n";

        // Выводим извлеченный текст
        std::cout << doc.get_text() << "\n";
    } else {
        std::cerr << "Не удалось открыть или прочитать файл test.docx\n";
        return 1;
    }

    return 0;
}