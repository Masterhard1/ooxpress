#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <cstring>
#include <format>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view expr, int line) noexcept {
    if (!condition) {
        std::string msg = std::format("[FAIL] Line {}: {}\n", line, expr);
        std::fwrite(msg.data(), 1, msg.size(), stderr);
        ++g_failures;
    }
}

#define TEST_CHECK(cond) check((cond), #cond, __LINE__)

} // namespace

int main() {
    docxlite::Document doc;
    doc.create_empty();

    auto eq = doc.add_equation(docxlite::Alignment::Center);
    eq.add_text("E = ")
      .add_fraction("mc^2", "1 - v^2/c^2")
      .add_text(" + ")
      .add_radical("x + 1", "3")
      .add_text(" + ")
      .add_integral("0", "T", "P(t)dt")
      .add_text(" + ")
      .add_summation("k=1", "N", "a_k")
      .add_text(" + ")
      .add_sub_superscript("X", "i", "2")
      .add_parentheses("alpha + beta")
      .add_matrix(2, 2, {"1", "0", "0", "1"});

    // Guard against generating an empty matrix <m:m/>
    eq.add_matrix(0, 2, {});
    TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

    TEST_CHECK(eq.is_valid());
    const std::string xml = eq.raw_xml();
    TEST_CHECK(xml.find("<m:f>") != std::string::npos);
    TEST_CHECK(xml.find("<m:rad>") != std::string::npos);
    TEST_CHECK(xml.find("<m:nary>") != std::string::npos);
    TEST_CHECK(xml.find("<m:sSubSup>") != std::string::npos);
    TEST_CHECK(xml.find("<m:m>") != std::string::npos);

    const std::string math_text = eq.to_text();
    TEST_CHECK(math_text.find("mc^2") != std::string::npos);
    TEST_CHECK(math_text.find("alpha + beta") != std::string::npos);

    // Check a TextBox with a nested table and the mandatory trailing <w:p> per ECMA-376 (CT_TxbxContent)
    auto tb = doc.add_text_box({
        .width_pt = 260.0,
        .height_pt = 100.0,
        .fill_color_hex = "F2F4F8",
        .border_color_hex = "1F4E79",
        .border_size_pt = 1.0,
        .rounded_corners = true
    });
    TEST_CHECK(tb.is_valid());
    tb.add_paragraph("Block passport", {.bold = true});

    // Guard against a zero table inside a TextBox
    auto invalid_inner = tb.add_table(0, 1);
    TEST_CHECK(!invalid_inner.is_valid());
    TEST_CHECK(doc.last_error_code() == docxlite::ErrorCode::InvalidArgument);

    auto inner_tbl = tb.add_table(2, 2);
    TEST_CHECK(inner_tbl.is_valid());
    inner_tbl.cell(0, 0).set_text("Code");
    inner_tbl.cell(0, 1).set_text("OMML-01");

    // 1 content paragraph "Block passport" + 1 mandatory trailing empty <w:p> after the table
    TEST_CHECK(tb.paragraphs().size() == 2);
    TEST_CHECK(tb.paragraphs()[0].text() == "Block passport");
    TEST_CHECK(tb.paragraphs()[1].text().empty());
    TEST_CHECK(tb.tables().size() == 1);
    TEST_CHECK(tb.text().find("Block passport") != std::string::npos);
    TEST_CHECK(tb.text().find("OMML-01") != std::string::npos);

    if (g_failures == 0) {
        const char* ok = "[PASS] test_omml passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}