#pragma once
#include <string>
#include "pugixml.hpp"
#include <string_view>

class Document {
    pugi::xml_document m_doc;
    pugi::xml_node m_body;

public:
    Document() = default;

    bool open(std::string_view file_path);

    std::string get_text() const;
};
