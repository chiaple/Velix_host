#include "ui/bodetile.h"
#include "ui/plotexport.h"
#include "ui/theme.h"
#include "ui/plotstyle.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QToolTip>
#include <QLabel>
#include <QVBoxLayout>
#include <QSplitter>
#include <QDialog>
#include <QFormLayout>
#include <QLineEdit>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QMessageBox>
#include <QMenu>
#include <QFileDialog>
#include <QSaveFile>
#include <cmath>
#include <limits>
#include <algorithm>

namespace {
QString valueText(double value)
{
    if (std::isinf(value) && value < 0) return QStringLiteral("−∞");
    return std::isfinite(value) ? QString::number(value, 'g', 6) : QObject::tr("未定义");
}
QString coefficientsText(const QList<double> &values)
{
    QStringList text; for (double c : values) text.append(QString::number(c, 'g', 16));
    return text.join(QStringLiteral(", "));
}
}
class BodePlot : public QWidget
{
public:
    BodePlot(bool phase, QWidget *parent) : QWidget(parent), m_phase(phase) { setMouseTracking(true); }
    FrequencyResponse::Result response;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), PlotStyle::background());
        const QRectF area = plotRect();
        painter.setPen(PlotStyle::axisText());
        if (area.isEmpty()) return;
        if (response.points.isEmpty()) { painter.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, response.error); return; }
        const auto &points = response.points;
        const double left = std::log10(points.first().hz), right = std::log10(points.last().hz);
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (const auto &p : points) {
            const double value = m_phase ? p.phaseDeg : p.magnitudeDb;
            if (std::isfinite(value)) { low = qMin(low, value); high = qMax(high, value); }
        }
        const bool noFinite = !std::isfinite(low);
        if (noFinite) { low = m_phase ? -180 : -120; high = 0; }
        const double pad = qMax(m_phase ? 5.0 : 3.0, (high - low) * 0.06);
        low -= pad; high += pad;
        auto x = [&](double f) { return area.left() + (std::log10(f) - left) / (right - left) * area.width(); };
        auto y = [&](double v) { return area.bottom() - (v - low) / (high - low) * area.height(); };
        QFont font = painter.font(); font.setPixelSize(10); painter.setFont(font);
        for (int decade = int(std::floor(left)); decade <= int(std::ceil(right)); ++decade) {
            for (int multiple : {1, 2, 5}) {
                const double f = std::pow(10.0, decade) * multiple;
                if (f < points.first().hz * (1 - 1e-12) || f > points.last().hz * (1 + 1e-12)) continue;
                painter.setPen(PlotStyle::grid());
                painter.drawLine(QPointF(x(f), area.top()), QPointF(x(f), area.bottom()));
                if (multiple == 1 && x(f) > area.left() + 45 && x(f) < area.right() - 45) {
                    painter.setPen(PlotStyle::axisText());
                    painter.drawText(QRectF(qBound(area.left(), x(f) - 35, qMax(area.left(), area.right() - 70)), area.bottom() + 2, 70, 18), Qt::AlignCenter, QString::number(f, 'g', 4));
                }
            }
        }
        painter.setPen(PlotStyle::axisText());
        painter.drawText(QRectF(area.left(), area.bottom() + 2, 80, 18), Qt::AlignLeft,
                         QString::number(points.first().hz, 'g', 4));
        painter.drawText(QRectF(area.right() - 80, area.bottom() + 2, 80, 18), Qt::AlignRight,
                         QString::number(points.last().hz, 'g', 4));
        const double step = PlotStyle::niceStep(high - low, 5);
        for (double v = std::ceil(low / step) * step; v <= high; v += step) {
            painter.setPen(PlotStyle::grid());
            painter.drawLine(QPointF(area.left(), y(v)), QPointF(area.right(), y(v)));
            painter.setPen(PlotStyle::axisText());
            painter.drawText(QRectF(area.left() + 3, y(v) - 15, 65, 15), Qt::AlignLeft, QString::number(v, 'g', 4));
        }
        painter.save(); painter.setClipRect(area);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath path;
        bool started = false;
        for (const auto &p : points) {
            double v = m_phase ? p.phaseDeg : p.magnitudeDb;
            if (std::isinf(v) && v < 0) v = low;
            if (!std::isfinite(v)) { started = false; continue; }
            const QPointF point(x(p.hz), y(v));
            if (started) path.lineTo(point); else path.moveTo(point);
            started = true;
        }
        painter.setPen(QPen(Theme::color(m_phase ? "warning" : "accent"), 1.8));
        painter.drawPath(path);
        painter.restore();
        painter.setPen(PlotStyle::legendText());
        painter.drawText(QRectF(area.left() + 65, area.top() + 4, area.width() - 72, 18), Qt::AlignRight,
                         m_phase ? tr("相频 · ° · 频率 Hz") : tr("幅频 · dB · 频率 Hz"));
        if (noFinite) {
            const bool zero = std::any_of(points.begin(), points.end(), [](const auto &p) { return std::isinf(p.magnitudeDb) && p.magnitudeDb < 0; });
            painter.drawText(area, Qt::AlignCenter, m_phase ? tr("相位未定义") : zero ? tr("零增益 · −∞ dB") : tr("频率响应未定义"));
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (response.points.isEmpty() || !plotRect().contains(event->position())) return;
        const auto &points = response.points;
        const double ratio = (event->position().x() - plotRect().left()) / plotRect().width();
        const int index = qBound(0, qRound(ratio * (points.size() - 1)), int(points.size()) - 1);
        const auto &p = points[index];
        QToolTip::showText(event->globalPosition().toPoint(), tr("频率 %1 Hz\n增益 %2 dB\n相位 %3°")
            .arg(valueText(p.hz), valueText(p.magnitudeDb), valueText(p.phaseDeg)), this);
    }
private:
    QRectF plotRect() const { return QRectF(rect()).adjusted(0, 0, -1, -22); }
    bool m_phase;
};

BodeTile::BodeTile(const QString &title, QWidget *parent) : Tile(title, parent)
{
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(2);
    m_summary = new QLabel(content);
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *splitter = new QSplitter(Qt::Vertical, content);
    m_magnitude = new BodePlot(false, splitter); m_phase = new BodePlot(true, splitter);
    splitter->addWidget(m_magnitude); splitter->addWidget(m_phase); splitter->setChildrenCollapsible(false);
    layout->addWidget(m_summary); layout->addWidget(splitter, 1);
    enableSettings(); setContent(content); titleSizeChanged(titleSize()); recalculate();
}
void BodeTile::titleSizeChanged(const QSize &size) { m_summary->setContentsMargins(size.width() + 12, 2, 24, 2); }
void BodeTile::recalculate()
{
    m_response = FrequencyResponse::calculate(m_model);
    const QString formula = m_response.error.isEmpty() ? FrequencyResponse::expression(m_model) : m_response.error;
    m_summary->setText(formula); m_summary->setToolTip(formula);
    m_magnitude->response = m_response; m_phase->response = m_response;
    m_magnitude->update(); m_phase->update();
}
QJsonObject BodeTile::saveSettings() const { return m_model.toJson(); }
void BodeTile::loadSettings(const QJsonObject &json) { m_model = FrequencyResponse::Model::fromJson(json); recalculate(); }
void BodeTile::fillContextMenu(QMenu *menu)
{
    for (const auto &format : {QStringLiteral("png"), QStringLiteral("svg")})
        menu->addAction(tr("导出伯德图 %1…").arg(format.toUpper()), this, [this, format] {
            PlotExport::chooseImage(m_summary->parentWidget(), tr("导出伯德图"), format);
        });
    auto *action = menu->addAction(tr("导出频率响应 CSV…"), this, &BodeTile::exportCsv);
    action->setEnabled(m_response.error.isEmpty()); menu->addSeparator();
}
void BodeTile::exportCsv()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("导出频率响应"), {}, tr("CSV 文件 (*.csv)"));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    bool ok = file.open(QIODevice::WriteOnly);
    if (ok) {
        QByteArray bytes("Frequency (Hz),Magnitude (dB),Phase (deg)\n");
        for (const auto &p : m_response.points)
            bytes += (QString::number(p.hz, 'g', 16) + ',' + QString::number(p.magnitudeDb, 'g', 16) + ',' + QString::number(p.phaseDeg, 'g', 16) + '\n').toUtf8();
        ok = file.write(bytes) == bytes.size() && file.commit();
    }
    if (!ok) QMessageBox::warning(this, tr("导出失败"), file.errorString());
}
void BodeTile::openSettings()
{
    QDialog dialog(this); dialog.setWindowTitle(tr("s / z 域传递函数"));
    auto *form = new QFormLayout(&dialog);
    auto *preset = new QComboBox(&dialog); preset->addItems({tr("自定义"), tr("s：一阶低通 10 Hz"), tr("s：二阶低通"), tr("z：一阶 IIR"), tr("z：二点移动平均")});
    form->addRow(tr("预设"), preset);
    auto *domain = new QComboBox(&dialog); domain->addItems({tr("s 域（连续系统）"), tr("z 域（离散系统）")});
    domain->setCurrentIndex(m_model.domain == FrequencyResponse::Domain::S ? 0 : 1); form->addRow(tr("类型"), domain);
    auto *b = new QLineEdit(coefficientsText(m_model.numerator), &dialog);
    auto *a = new QLineEdit(coefficientsText(m_model.denominator), &dialog);
    form->addRow(tr("分子系数 b"), b); form->addRow(tr("分母系数 a"), a);
    auto spin = [&](const QString &label, double value) {
        auto *box = new QDoubleSpinBox(&dialog); box->setDecimals(9); box->setRange(1e-9, 1e12); box->setValue(value); box->setSuffix(" Hz"); form->addRow(label, box); return box;
    };
    auto *rate = spin(tr("采样率 Fs"), m_model.sampleRate);
    auto *minimum = spin(tr("起始频率"), m_model.minimumHz);
    auto *maximum = spin(tr("终止频率"), m_model.maximumHz);
    auto *count = new QSpinBox(&dialog); count->setRange(64, 4096); count->setValue(m_model.points); form->addRow(tr("频点数"), count);
    auto *hint = new QLabel(&dialog); hint->setWordWrap(true); hint->setProperty("role", "hint"); form->addRow(hint);
    auto *preview = new QLabel(&dialog); preview->setTextFormat(Qt::PlainText); preview->setWordWrap(true); preview->setMaximumWidth(600); preview->setTextInteractionFlags(Qt::TextSelectableByMouse); form->addRow(tr("表达式"), preview);
    auto read = [&](FrequencyResponse::Model *model, QString *error) {
        model->domain = domain->currentIndex() == 0 ? FrequencyResponse::Domain::S : FrequencyResponse::Domain::Z;
        model->sampleRate = rate->value(); model->minimumHz = minimum->value(); model->maximumHz = maximum->value(); model->points = count->value();
        return FrequencyResponse::parseCoefficients(b->text(), &model->numerator, error)
            && FrequencyResponse::parseCoefficients(a->text(), &model->denominator, error);
    };
    auto refresh = [&] {
        const bool discrete = domain->currentIndex() == 1;
        rate->setEnabled(discrete);
        hint->setText(discrete ? tr("系数按 z⁻¹ 升幂：b0 + b1·z⁻¹ + b2·z⁻²…；z=e^(j2πf/Fs)。终止频率 ≤ Fs/2。")
                               : tr("系数按 s 降幂，如 [1, 2, 3] 表示 s²+2s+3；s=j2πf，频率使用 Hz。"));
        FrequencyResponse::Model model; QString error;
        preview->setText(read(&model, &error) ? FrequencyResponse::expression(model) : error);
    };
    connect(domain, &QComboBox::currentIndexChanged, &dialog, [&] {
        if (domain->currentIndex() == 1 && maximum->value() > rate->value() / 2) maximum->setValue(rate->value() / 2);
        refresh();
    });
    connect(b, &QLineEdit::textChanged, &dialog, refresh); connect(a, &QLineEdit::textChanged, &dialog, refresh);
    connect(rate, &QDoubleSpinBox::valueChanged, &dialog, refresh);
    connect(preset, &QComboBox::currentIndexChanged, &dialog, [&](int selected) {
        if (selected == 0) return;
        domain->setCurrentIndex(selected < 3 ? 0 : 1); rate->setValue(1000); minimum->setValue(0.1);
        maximum->setValue(selected < 3 ? 1000 : 500);
        if (selected == 1) { b->setText("62.83185307179586"); a->setText("1, 62.83185307179586"); }
        if (selected == 2) { b->setText("10000"); a->setText("1, 140, 10000"); }
        if (selected == 3) { b->setText("0.1"); a->setText("1, -0.9"); }
        if (selected == 4) { b->setText("0.5, 0.5"); a->setText("1"); }
        refresh();
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog); form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        FrequencyResponse::Model model; QString error;
        if (read(&model, &error)) error = FrequencyResponse::validate(model);
        if (!error.isEmpty()) { QMessageBox::warning(&dialog, tr("传递函数无效"), error); return; }
        m_model = model; dialog.accept();
    });
    refresh(); if (dialog.exec() == QDialog::Accepted) recalculate();
}
