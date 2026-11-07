#include <docxlite/docxlite.hpp>

#include <cstdio>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

int main() {
    docxlite::Document doc;
    doc.create_empty();

    // 1. Формируем документ-шаблон (в реальном сценарии его можно загрузить через doc.open("template.docx"))
    auto hdr = doc.header(docxlite::HeaderFooterType::Default);
    hdr.add_paragraph("Счет-фактура № {{invoice_no}} от {{invoice_date}}", {.bold = false, .italic = true, .color_hex = "595959"});

    doc.set_watermark("{{doc_status}}");

    auto title = doc.add_paragraph("СЧЕТ НА ОПЛАТУ № {{invoice_no}}");
    title.set_heading_level(1);

    // Демонстрация устойчивости к разбиению плейсхолдера на несколько <w:r>
    auto p_client = doc.add_paragraph();
    p_client.add_run("Заказчик: ", {.bold = true});
    p_client.add_run("{{cust", {.color_hex = "1F4E79"});
    p_client.add_run("omer_");
    p_client.add_run("name}}");

    doc.add_paragraph("Реквизиты и адрес доставки:\n{{customer_address}}");

    // Таблица позиций с блочными тегами итерации {{#items}} ... {{/items}}
    auto tbl = doc.add_table(2, 4);
    tbl.set_column_widths({40.0, 220.0, 80.0, 120.0});
    tbl.cell(0, 0).set_text("№", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 1).set_text("Наименование работ / лицензий", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 2).set_text("Кол-во", {.bold = true, .color_hex = "FFFFFF"});
    tbl.cell(0, 3).set_text("Стоимость", {.bold = true, .color_hex = "FFFFFF"});

    tbl.cell(1, 0).set_text("{{#items}}{{idx}}");
    tbl.cell(1, 1).set_text("{{name}}");
    tbl.cell(1, 2).set_text("{{qty}}");
    tbl.cell(1, 3).set_text("{{total}}{{/items}}");

    auto tb = doc.add_text_box({.width_pt = 420.0, .height_pt = 65.0, .rounded_corners = true});
    tb.add_paragraph("Итого к оплате: {{grand_total}}\nКомментарий: {{payment_terms}}", {.bold = true});

    // 2. Заполняем шаблон данными за один вызов render_template()
    std::unordered_map<std::string, std::string> fields = {
        {"{{invoice_no}}", "DL-2026/1107"},
        {"{{invoice_date}}", "07 ноября 2026 г."},
        {"{{doc_status}}", "ОРИГИНАЛ"},
        {"{{customer_name}}", "АО «ТехноПромСистемы»"},
        {"{{customer_address}}", "119021, г. Москва\nОболенский пер., д. 10, стр. 2\nИНН 7700123456"},
        {"{{grand_total}}", "490 000,00 ₽"},
        {"{{payment_terms}}", "НДС не облагается. Срок оплаты — 10 рабочих дней."}
    };

    std::vector<docxlite::TemplateRowData> items = {
        {{"idx", "1"}, {"name", "Лицензия DocxLite Enterprise Server"}, {"qty", "2 шт."}, {"total", "300 000,00 ₽"}},
        {{"idx", "2"}, {"name", "Модуль генерации отчетов Tables Pro\n(включая техническую поддержку 12 мес.)"}, {"qty", "1 компл."}, {"total", "140 000,00 ₽"}},
        {{"idx", "3"}, {"name", "Консультационные услуги по интеграции"}, {"qty", "10 ч."}, {"total", "50 000,00 ₽"}}
    };

    doc.render_template(fields, {{"items", items}});

    if (!doc.save("03_mail_merge_invoice.docx")) {
        std::string err = std::format("Ошибка сохранения: {}\n", doc.last_error());
        std::fwrite(err.data(), 1, err.size(), stderr);
        return 1;
    }

    const std::string msg = "Файл 03_mail_merge_invoice.docx успешно сформирован по шаблону.\n";
    std::fwrite(msg.data(), 1, msg.size(), stdout);
    return 0;
}