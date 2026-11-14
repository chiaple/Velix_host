#pragma once
#include <QImage>
#include <QPicture>
#include <QJsonObject>
#include <QSize>
#include <functional>
class QWidget;
namespace PlotExport {
struct Image { QImage pixels; QPicture picture; QSize size; };
Image capture(QWidget *widget, bool vector);
bool saveImage(const Image &image, const QString &path, QString *error);
bool savePdf(const QString &html, const QString &path, QString *error);
QByteArray measurementCsv(const QJsonObject &report);
QString measurementHtml(const QJsonObject &report);
// 工作函数只捕获快照；文件编码、排版和写盘不占界面线程。
void run(QWidget *owner, std::function<QString()> work);
void chooseImage(QWidget *widget, const QString &title, const QString &format);
}
