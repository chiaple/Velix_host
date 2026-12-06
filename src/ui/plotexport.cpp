#include "ui/plotexport.h"
#include "ui/latestcomputation.h"
#include "data/csvexport.h"
#include <QWidget>
#include <QPainter>
#include <QSvgGenerator>
#include <QPdfWriter>
#include <QPageSize>
#include <QPageLayout>
#include <QTextDocument>
#include <QSaveFile>
#include <QBuffer>
#include <QFileInfo>
#include <QFileDialog>
#include <QMessageBox>
#include <QRhiWidget>
#include <QJsonArray>

namespace PlotExport {
Image capture(QWidget *widget, bool vector)
{
    Image result;
    result.size = widget->size();
    // 示波器的显卡绘制层截不进矢量图：导出时让控件自己用 QPainter 画(velixExporting)，显卡层先藏起来
    widget->setProperty("velixExporting", true);
    QList<QWidget *> hidden;
    for (QRhiWidget *layer : widget->findChildren<QRhiWidget *>()) {
        if (layer->isVisible()) {
            layer->hide();
            hidden.append(layer);
        }
    }
    if (vector) {
        QPainter painter(&result.picture);
        widget->render(&painter);
    } else
        result.pixels = widget->grab().toImage();
    for (QWidget *layer : hidden)
        layer->show();
    widget->setProperty("velixExporting", QVariant());
    return result;
}
bool saveImage(const Image &image, const QString &path, QString *error)
{
    const auto format = QFileInfo(path).suffix().toLower();
    if ((format != "png" && format != "svg") || image.size.isEmpty()) {
        *error = QObject::tr("请选择 PNG 或 SVG 文件并确认图形非空");
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = file.errorString();
        return false;
    }
    bool ok = false;
    if (format == "png")
        ok = !image.pixels.isNull() && image.pixels.save(&file, "PNG");
    else if (!image.picture.isNull()) {
        QByteArray xml;
        QBuffer buffer(&xml);
        buffer.open(QIODevice::WriteOnly);
        {
            QSvgGenerator generator;
            generator.setOutputDevice(&buffer);
            generator.setSize(image.size);
            generator.setResolution(image.picture.logicalDpiX());
            generator.setViewBox(QRect(QPoint(), image.size));
            generator.setTitle(QObject::tr("Velix 图形导出"));
            QPainter painter(&generator);
            ok = painter.isActive();
            if (ok) {
                painter.drawPicture(0, 0, image.picture);
                ok = painter.end();
            }
        }
        // 用明确的像素尺寸，避免不同 SVG 阅读器按 90 / 96 DPI 换算毫米后尺寸不一致。
        const auto start = xml.indexOf("<svg");
        const auto end = xml.indexOf('>', start);
        if (start < 0 || end < start)
            ok = false;
        else {
            auto root = xml.mid(start, end - start + 1);
            for (const auto &attribute : {QByteArray("width"), QByteArray("height")}) {
                const auto at = root.indexOf(attribute + "=\"");
                if (at < 0) {
                    ok = false;
                    break;
                }
                const auto first = at + attribute.size() + 2;
                const auto last = root.indexOf('"', first);
                root.replace(first, last - first,
                    QByteArray::number(attribute == "width" ? image.size.width() : image.size.height()) + "px");
            }
            xml.replace(start, end - start + 1, root);
            if (ok)
                ok = file.write(xml) == xml.size();
        }
    }
    if (!ok || !file.commit()) {
        *error = file.errorString().isEmpty() ? QObject::tr("图形编码失败") : file.errorString();
        return false;
    }
    return true;
}
bool savePdf(const QString &html, const QString &path, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = file.errorString();
        return false;
    }
    {
        QPdfWriter writer(&file);
        writer.setResolution(144);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageOrientation(QPageLayout::Landscape);
        writer.setTitle(QObject::tr("Velix 测量报告"));
        QTextDocument document;
        document.setHtml(html);
        document.print(&writer);
    }
    if (!file.commit()) {
        *error = file.errorString();
        return false;
    }
    return true;
}
QByteArray measurementCsv(const QJsonObject &report)
{
    const auto fields = report.value("fields").toArray();
    const auto labels = report.value("labels").toObject();
    QStringList header{QObject::tr("通道"), QObject::tr("名称"), QObject::tr("导出时间"), QObject::tr("测量首帧"),
        QObject::tr("测量末帧"), QObject::tr("采样间隔(us)"), QObject::tr("纵轴下限"), QObject::tr("纵轴上限"),
        QObject::tr("有效采样数")};
    for (const auto &field : fields) {
        const auto label = labels.value(field.toString()).toString(field.toString());
        header << label << label + QObject::tr("单位");
    }
    auto line = [](QStringList cells) {
        for (auto &cell : cells)
            cell = CsvExport::escape(cell);
        return (cells.join(',') + "\r\n").toUtf8();
    };
    QByteArray bytes("\xEF\xBB\xBF");
    bytes += line(header);
    auto number = [](const QJsonValue &value) {
        return value.isDouble() ? QString::number(value.toDouble(), 'g', 17) : QString();
    };
    for (const auto &item : report.value("channels").toArray()) {
        const auto channel = item.toObject();
        const auto values = channel.value("values").toObject(), units = channel.value("units").toObject();
        QStringList cells{QString("CH%1").arg(channel.value("index").toInt()), channel.value("name").toString(),
            report.value("exportedAt").toString(), report.value("fromFrame").toVariant().toString(),
            report.value("toFrame").toVariant().toString(), number(report.value("frameIntervalUs")),
            number(report.value("yMin")), number(report.value("yMax")), number(channel.value("validSamples"))};
        for (const auto &field : fields)
            cells << number(values.value(field.toString())) << units.value(field.toString()).toString();
        bytes += line(cells);
    }
    return bytes;
}
QString measurementHtml(const QJsonObject &report)
{
    QString html = QStringLiteral(
        "<html><head><meta charset='utf-8'><style>body{font-family:sans-serif;font-size:9pt}table{border-collapse:collapse}th,td{padding:6px}</style></head><body>");
    html += "<h1>" + QObject::tr("示波器测量报告").toHtmlEscaped() + "</h1><p>" +
        report.value("exportedAt").toString().toHtmlEscaped() + "</p>";
    html += "<p>" +
        QObject::tr("测量帧范围：%1 ～ %2；纵轴：%3 ～ %4；采样间隔：%5 μs。范围外采样不参与测量，积分不跨越缺口。")
            .arg(report.value("fromFrame").toVariant().toString(), report.value("toFrame").toVariant().toString(),
                QString::number(report.value("yMin").toDouble(), 'g', 8),
                QString::number(report.value("yMax").toDouble(), 'g', 8),
                QString::number(report.value("frameIntervalUs").toDouble(), 'g', 8))
            .toHtmlEscaped() +
        "</p><table border='1' cellspacing='0' cellpadding='6'><tr><th>" + QObject::tr("通道 / 名称") + "</th><th>" +
        QObject::tr("有效采样") + "</th>";
    const auto fields = report.value("fields").toArray();
    const auto labels = report.value("labels").toObject();
    for (const auto &field : fields)
        html += "<th>" + labels.value(field.toString()).toString().toHtmlEscaped() + "</th>";
    html += "</tr>";
    for (const auto &item : report.value("channels").toArray()) {
        const auto channel = item.toObject();
        const auto values = channel.value("values").toObject(), units = channel.value("units").toObject();
        html += "<tr><td>" + QString("CH%1 ").arg(channel.value("index").toInt()) +
            channel.value("name").toString().toHtmlEscaped() + "</td><td>" +
            QString::number(channel.value("validSamples").toInt()) + "</td>";
        for (const auto &field : fields) {
            const auto value = values.value(field.toString());
            html += "<td>" + (value.isDouble() ? QString::number(value.toDouble(), 'g', 8) : QStringLiteral("—")) +
                " " + units.value(field.toString()).toString().toHtmlEscaped() + "</td>";
        }
        html += "</tr>";
    }
    return html + "</table></body></html>";
}
void run(QWidget *owner, std::function<QString()> work)
{
    auto *context = new QObject(owner);
    auto *task = new LatestComputation<QString>(context, [owner, context](QString error) {
        if (!error.isEmpty())
            QMessageBox::warning(owner, QObject::tr("导出失败"), error);
        context->deleteLater();
    });
    task->submit(std::move(work));
}
void chooseImage(QWidget *widget, const QString &title, const QString &format)
{
    QString path = QFileDialog::getSaveFileName(widget, title, {}, format.toUpper() + " (*." + format + ")");
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += '.' + format;
    auto image = capture(widget, format == "svg");
    run(widget, [image = std::move(image), path] {
        QString error;
        saveImage(image, path, &error);
        return error;
    });
}
} // namespace PlotExport
