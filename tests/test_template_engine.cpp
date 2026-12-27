#include "ooxpress/ooxpress.hpp"
#include "pugixml.hpp"

#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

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
    ooxpress::Document doc;
    doc.create_empty();

    // 1. Simulate a placeholder {{client_name}} broken up in desktop Word
    // with spell-check markers <w:proofErr/> and revision attributes w:rsidR
    auto p_split = doc.add_paragraph();
    pugi::xml_node raw_p = p_split.raw_node();
    raw_p.append_attribute("w:rsidR") = "00A1B2C3";

    auto r1 = p_split.add_run("Contract with {{", {.bold = true, .color_hex = "1F4E79"});
    r1.raw_node().append_attribute("w:rsidR") = "00A1B2C3";

    pugi::xml_node proof_start = raw_p.append_child("w:proofErr");
    proof_start.append_attribute("w:type") = "spellStart";

    auto r2 = p_split.add_run("client_", {.italic = true});
    r2.raw_node().child("w:rPr").append_child("w:lang").append_attribute("w:val") = "en-US";

    auto r3 = p_split.add_run("name", {.underline = true});
    (void)r3;

    pugi::xml_node proof_end = raw_p.append_child("w:proofErr");
    proof_end.append_attribute("w:type") = "spellEnd";

    p_split.add_run("}} dated {{contract_date}}.");

    // 2. Placeholder with a multi-line value ('\n' -> <w:br/>)
    auto p_addr = doc.add_paragraph("Shipping address: {{shipping_address}}");

    // 3. Global scope: headers/footers, TextBox, and VML watermark
    auto hdr = doc.header(ooxpress::HeaderFooterType::Default);
    hdr.add_paragraph("Invoice # {{invoice_id}} | Client: {{client_name}}");

    auto ftr = doc.footer(ooxpress::HeaderFooterType::Default);
    ftr.add_paragraph("Signatory: {{signer_name}}");

    auto tb = doc.add_text_box();
    tb.add_paragraph("Text box note: {{box_note}}");

    doc.set_watermark("{{watermark_status}}");

    // 4. Table Mail Merge ({{#items}} ... {{/items}}) with a nested table inside the cloned row
    // (regression test against Heap Use-After-Free and Second-Order Template Injection)
    auto tbl = doc.add_table(2, 3);
    tbl.set_column_widths({200.0, 80.0, 120.0});
    tbl.cell(0, 0).set_text("Item", {.bold = true});
    tbl.cell(0, 1).set_text("Qty", {.bold = true});
    tbl.cell(0, 2).set_text("Total", {.bold = true});

    auto cell_item = tbl.cell(1, 0);
    auto p_item = cell_item.paragraphs()[0];
    p_item.add_run("{{#");
    p_item.add_run("items}}{{title}}");

    // Nest a child table inside a cell of the template row
    auto inner_tbl = cell_item.add_table(1, 1);
    inner_tbl.cell(0, 0).set_text("Spec: {{spec_code}}");

    tbl.cell(1, 1).set_text("{{qty}}");
    tbl.cell(1, 2).set_text("{{price}}{{/items}}");

    std::unordered_map<std::string, std::string> globals = {
        {"{{client_name}}", "Vector Plus LLC"},
        {"{{contract_date}}", "07.11.2026"},
        {"{{shipping_address}}", "Moscow\nBuilders St. 15\noffice 404"},
        {"{{invoice_id}}", "INV-2026-99"},
        {"{{signer_name}}", "I. Ivanov"},
        {"{{box_note}}", "Payment within 5 business days"},
        {"{{watermark_status}}", "PAID"},
        {"{{injected_secret}}", "DO_NOT_LEAK_GLOBAL_SECRET"}
    };

    std::vector<ooxpress::TemplateRowData> items_rows = {
        {{"title", "Server communication node"}, {"spec_code", "SRV-01"}, {"qty", "2"}, {"price", "240,000 RUB"}},
        // The second row contains the string "{{injected_secret}}", which must NOT be replaced by the global dictionary
        {{"title", "Injection test {{injected_secret}}"}, {"spec_code", "SEC-02"}, {"qty", "8"}, {"price", "32,000 RUB"}},
        {{"title", "Mounting kit\n(42U rack)"}, {"spec_code", "RACK-42"}, {"qty", "1"}, {"price", "45,000 RUB"}}
    };

    const std::size_t ops = doc.render_template(globals, {{"items", items_rows}});
    TEST_CHECK(ops > 0);

    // Check the joined split placeholder and that the first run's style is preserved
    TEST_CHECK(p_split.text() == "Contract with Vector Plus LLC dated 07.11.2026.");
    TEST_CHECK(!raw_p.child("w:proofErr"));
    TEST_CHECK(p_split.runs().front().is_bold());
    TEST_CHECK(p_split.runs().front().color() == "1F4E79");

    // Check '\n' -> <w:br/> conversion in the multi-line replacement
    TEST_CHECK(p_addr.text() == "Shipping address: Moscow\nBuilders St. 15\noffice 404");
    int br_count = 0;
    for (const auto& xp : p_addr.raw_node().select_nodes(".//w:br")) {
        (void)xp;
        ++br_count;
    }
    TEST_CHECK(br_count == 2);

    // Check replacement in headers/footers and TextBox
    TEST_CHECK(hdr.text().find("INV-2026-99") != std::string::npos);
    TEST_CHECK(hdr.text().find("Vector Plus LLC") != std::string::npos);
    TEST_CHECK(ftr.text().find("I. Ivanov") != std::string::npos);
    TEST_CHECK(tb.text().find("Payment within 5 business days") != std::string::npos);

    // Check cloning of table rows, the nested table, and Second-Order Template Injection protection
    TEST_CHECK(tbl.row_count() == 4);
    TEST_CHECK(tbl.cell(1, 0).text().find("Server communication node") != std::string::npos);
    TEST_CHECK(tbl.cell(1, 0).text().find("Spec: SRV-01") != std::string::npos);
    TEST_CHECK(tbl.cell(2, 0).text().find("Injection test {{injected_secret}}") != std::string::npos);
    TEST_CHECK(tbl.cell(2, 0).text().find("DO_NOT_LEAK_GLOBAL_SECRET") == std::string::npos);
    TEST_CHECK(tbl.cell(2, 1).text() == "8\n");
    TEST_CHECK(tbl.cell(3, 0).text().find("Mounting kit\n(42U rack)") != std::string::npos);
    TEST_CHECK(tbl.cell(3, 2).text() == "45,000 RUB\n");

    if (g_failures == 0) {
        const char* ok = "[PASS] test_template_engine passed successfully.\n";
        std::fwrite(ok, 1, std::strlen(ok), stdout);
        return 0;
    }
    return 1;
}