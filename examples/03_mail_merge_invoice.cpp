#include <ooxpress/ooxpress.hpp>

#include <cstdio>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

int main() {
    ooxpress::Document doc;
    doc.create_empty();

    // 1. Build the template document (in a real scenario it can be loaded via doc.open("template.docx"))
    auto hdr = doc.header(ooxpress::HeaderFooterType::Default);
    hdr.add_paragraph("Invoice # {{invoice_no}} dated {{invoice_date}}", {.bold = false, .italic = true, .color_hex = "595959"});

    doc.set_watermark("{{doc_status}}");

    auto title = doc.add_paragraph("INVOICE # {{invoice_no}}");
    title.set_heading_level(1);

    // Demonstration of resilience to a placeholder split across several <w:r>
    auto p_client = doc.add_paragraph();
    p_client.add_run("Customer: ", {.bold = true});
    p_client.add_run("{{cust", {.color_hex = "1F4E79"});
    p_client.add_run("omer_");
    p_client.add_run("name}}");

    doc.add_paragraph("Details and shipping address:\n{{customer_address}}");

    // Line-item table with block iteration tags {{#items}} ... {{/items}}
    auto tbl = doc.add_table(2, 4);
    tbl.set_column_widths({40.0, 220.0, 80.0, 120.0});
    tbl.cell(0, 0).set_text("№", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 1).set_text("Work / license item", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 2).set_text("Qty", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 3).set_text("Price", {.bold = true, .color_hex = "FFFFFF"});

    tbl.cell(1, 0).set_text("{{#items}}{{idx}}");
    tbl.cell(1, 1).set_text("{{name}}");
    tbl.cell(1, 2).set_text("{{qty}}");
    tbl.cell(1, 3).set_text("{{total}}{{/items}}");

    auto tb = doc.add_text_box({.width_pt = 420.0, .height_pt = 65.0, .rounded_corners = true});
    tb.add_paragraph("Total due: {{grand_total}}\nComment: {{payment_terms}}", {.bold = true});

    // 2. Fill the template with data in a single render_template() call
    std::unordered_map<std::string, std::string> fields = {
        {"{{invoice_no}}", "DL-2026/1107"},
        {"{{invoice_date}}", "November 7, 2026"},
        {"{{doc_status}}", "ORIGINAL"},
        {"{{customer_name}}", "TechPromSystems JSC"},
        {"{{customer_address}}", "119021, Moscow\nObolensky Lane 10, bldg. 2\nINN 7700123456"},
        {"{{grand_total}}", "490 000,00 ₽"},
        {"{{payment_terms}}", "VAT is not applicable. Payment term — 10 business days."}
    };

    std::vector<ooxpress::TemplateRowData> items = {
        {{"idx", "1"}, {"name", "ooxpress Enterprise Server license"}, {"qty", "2 pcs"}, {"total", "300,000.00 RUB"}},
        {{"idx", "2"}, {"name", "Tables Pro report generation module\n(includes 12 months of technical support)"}, {"qty", "1 set"}, {"total", "140,000.00 RUB"}},
        {{"idx", "3"}, {"name", "Consulting services for integration"}, {"qty", "10 h"}, {"total", "50,000.00 RUB"}}
    };

    doc.render_template(fields, {{"items", items}});

    if (!doc.save("03_mail_merge_invoice.docx")) {
        std::string err = std::format("Save error: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "File 03_mail_merge_invoice.docx generated from template successfully.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}