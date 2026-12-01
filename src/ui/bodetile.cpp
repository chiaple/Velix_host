#include "ui/bodetile.h"
#include "ui/plotexport.h"
#include "ui/latestcomputation.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "data/frameratemeter.h"
#include "data/csvexport.h"
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QTabWidget>
#include <QScrollArea>
#include "ui/helptext.h"
#include "ui/theme.h"
#include "ui/plotstyle.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QToolTip>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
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
    if (std::isinf(value) && value < 0)
        return QStringLiteral("−∞");
    return std::isfinite(value) ? QString::number(value, 'g', 6) : QObject::tr("未定义");
}
QString coefficientsText(const QList<double> &values)
{
    QStringList text;
    for (double c : values)
        text.append(QString::number(c, 'g', 16));
    return text.join(QStringLiteral(", "));
}
} // namespace
class BodePlot : public QWidget
{
public:
    BodePlot(bool phase, QWidget *parent)
        : QWidget(parent)
        , m_phase(phase)
    {
        setMouseTracking(true);
    }
    FrequencyResponse::Result response, overlay;
    QVector<double> coherence;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), PlotStyle::background());
        const auto area = plotRect();
        painter.setPen(PlotStyle::axisText());
        if (area.isEmpty())
            return;
        if ((response.points.isEmpty() || !response.error.isEmpty()) && overlay.points.isEmpty()) {
            painter.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, response.error);
            return;
        }
        const auto bounds = frequencyBounds();
        const double left = std::log10(bounds.first), right = std::log10(bounds.second);
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (const auto *curve : {&response, &overlay})
            for (const auto &point : curve->points) {
                const double value = m_phase ? point.phaseDeg : point.magnitudeDb;
                if (std::isfinite(value)) {
                    low = qMin(low, value);
                    high = qMax(high, value);
                }
            }
        const bool noFinite = !std::isfinite(low);
        if (noFinite) {
            low = m_phase ? -180 : -120;
            high = 0;
        }
        const double pad = qMax(m_phase ? 5.0 : 3.0, (high - low) * 0.06);
        low -= pad;
        high += pad;
        auto x = [&](double frequency) {
            return area.left() + (std::log10(frequency) - left) / (right - left) * area.width();
        };
        auto y = [&](double value) { return area.bottom() - (value - low) / (high - low) * area.height(); };
        QFont font = painter.font();
        font.setPixelSize(10);
        painter.setFont(font);
        for (int decade = int(std::floor(left)); decade <= int(std::ceil(right)); ++decade) {
            for (int multiple : {1, 2, 5}) {
                const double frequency = std::pow(10.0, decade) * multiple;
                if (frequency < bounds.first * (1 - 1e-12) || frequency > bounds.second * (1 + 1e-12))
                    continue;
                painter.setPen(PlotStyle::grid());
                painter.drawLine(QPointF(x(frequency), area.top()), QPointF(x(frequency), area.bottom()));
                if (multiple == 1 && x(frequency) > area.left() + 45 && x(frequency) < area.right() - 45) {
                    painter.setPen(PlotStyle::axisText());
                    painter.drawText(QRectF(x(frequency) - 35, area.bottom() + 2, 70, 18), Qt::AlignCenter,
                        QString::number(frequency, 'g', 4));
                }
            }
        }
        painter.setPen(PlotStyle::axisText());
        painter.drawText(
            QRectF(area.left(), area.bottom() + 2, 80, 18), Qt::AlignLeft, QString::number(bounds.first, 'g', 4));
        painter.drawText(QRectF(area.right() - 80, area.bottom() + 2, 80, 18), Qt::AlignRight,
            QString::number(bounds.second, 'g', 4));
        const double step = PlotStyle::niceStep(high - low, 5);
        for (double value = std::ceil(low / step) * step; value <= high; value += step) {
            painter.setPen(PlotStyle::grid());
            painter.drawLine(QPointF(area.left(), y(value)), QPointF(area.right(), y(value)));
            painter.setPen(PlotStyle::axisText());
            painter.drawText(
                QRectF(area.left() + 3, y(value) - 15, 65, 15), Qt::AlignLeft, QString::number(value, 'g', 4));
        }
        painter.save();
        painter.setClipRect(area);
        painter.setRenderHint(QPainter::Antialiasing);
        auto draw = [&](const FrequencyResponse::Result &curve, bool model) {
            QPainterPath path;
            bool started = false;
            QVector<QPointF> finite;
            for (const auto &point : curve.points) {
                double value = m_phase ? point.phaseDeg : point.magnitudeDb;
                if (std::isinf(value) && value < 0)
                    value = low;
                if (!std::isfinite(value)) {
                    started = false;
                    continue;
                }
                const QPointF position(x(point.hz), y(value));
                finite.append(position);
                if (started)
                    path.lineTo(position);
                else
                    path.moveTo(position);
                started = true;
            }
            const auto color = Theme::color(model ? "mutedText" : (m_phase ? "warning" : "accent"));
            painter.setPen(QPen(color, 1.8, model ? Qt::DashLine : Qt::SolidLine));
            painter.drawPath(path);
            if (finite.size() <= 8) {
                QPen pen(color, 4);
                pen.setCapStyle(Qt::RoundCap);
                painter.setPen(pen);
                painter.drawPoints(finite);
            }
        };
        draw(overlay, true);
        draw(response, false);
        painter.restore();
        painter.setPen(PlotStyle::legendText());
        QString legend = m_phase ? tr("相频 · ° · 频率 Hz") : tr("幅频 · dB · 频率 Hz");
        if (!overlay.points.isEmpty())
            legend += tr(" · 实测实线 / 模型虚线");
        painter.drawText(QRectF(area.left() + 65, area.top() + 4, area.width() - 72, 18), Qt::AlignRight, legend);
        if (noFinite) {
            const bool zero = std::any_of(response.points.begin(), response.points.end(),
                [](const auto &point) { return std::isinf(point.magnitudeDb) && point.magnitudeDb < 0; });
            painter.drawText(area, Qt::AlignCenter,
                m_phase    ? tr("相位未定义")
                    : zero ? tr("零增益 · −∞ dB")
                           : tr("频率响应未定义"));
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!plotRect().contains(event->position()))
            return;
        const auto &points = response.points.isEmpty() ? overlay.points : response.points;
        if (points.isEmpty())
            return;
        const auto bounds = frequencyBounds();
        const double ratio = (event->position().x() - plotRect().left()) / plotRect().width();
        const double target = std::exp(std::log(bounds.first) + ratio * std::log(bounds.second / bounds.first));
        auto found = std::lower_bound(
            points.begin(), points.end(), target, [](const auto &point, double hz) { return point.hz < hz; });
        int index = found == points.end() ? int(points.size()) - 1 : int(found - points.begin());
        if (index > 0 &&
            std::abs(std::log(points[index - 1].hz / target)) < std::abs(std::log(points[index].hz / target)))
            --index;
        const auto &point = points[index];
        QString text = tr("频率 %1 Hz\n增益 %2 dB\n相位 %3°")
                           .arg(valueText(point.hz), valueText(point.magnitudeDb), valueText(point.phaseDeg));
        if (index < coherence.size())
            text += tr("\n相干度 γ² = %1").arg(coherence[index], 0, 'f', 4);
        if (!coherence.isEmpty() && !std::isfinite(point.magnitudeDb))
            text += tr("\n该频点未通过激励 / 相干度门限");
        QToolTip::showText(event->globalPosition().toPoint(), text, this);
    }

private:
    QPair<double, double> frequencyBounds() const
    {
        double low = std::numeric_limits<double>::infinity(), high = 0;
        for (const auto *curve : {&response, &overlay})
            if (!curve->points.isEmpty()) {
                low = std::min(low, curve->points.first().hz);
                high = std::max(high, curve->points.last().hz);
            }
        if (!(high > low)) {
            low /= 1.1;
            high *= 1.1;
        }
        return {low, high};
    }
    QRectF plotRect() const { return QRectF(rect()).adjusted(0, 0, -1, -22); }
    bool m_phase;
};

BodeTile::BodeTile(const QString &title, QWidget *parent)
    : Tile(title, parent)
{
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    m_summary = new QLabel(content);
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *splitter = new QSplitter(Qt::Vertical, content);
    m_magnitude = new BodePlot(false, splitter);
    m_phase = new BodePlot(true, splitter);
    splitter->addWidget(m_magnitude);
    splitter->addWidget(m_phase);
    splitter->setChildrenCollapsible(false);
    m_summaryRow = new QHBoxLayout;
    m_summaryRow->addWidget(m_summary);
    layout->addLayout(m_summaryRow);
    layout->addWidget(splitter, 1);
    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    m_timer->setObjectName("bodeMeasurementRefresh");
    connect(m_timer, &QTimer::timeout, this, [this] { refreshMeasured(); });
    m_analysis = new LatestComputation<Analysis>(this, [this](Analysis analysis) {
        if (m_mode == "model" || !isVisible() || !m_store || !m_window)
            return;
        const auto range = m_window->currentRange();
        const auto used = std::min<qsizetype>(range.count, 262144);
        if (m_window->isPaused() &&
            (analysis.key.first != range.firstFrameNumber + range.count - used || analysis.key.count != used)) {
            m_lastRequested.reset();
            return;
        }
        m_applied = analysis.key;
        m_measured = std::move(analysis.result);
        updatePlots();
        emit measurementReady();
    });
    enableSettings();
    setContent(content);
    titleSizeChanged(titleSize());
    recalculate();
}
void BodeTile::setDataContext(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter)
{
    if (m_store)
        disconnect(m_store, nullptr, this, nullptr);
    m_store = store;
    m_window = window;
    m_meter = meter;
    if (store)
        connect(store, &ChannelStore::channelsChanged, this, [this] {
            invalidateMeasured();
            if (m_mode != "model")
                refreshMeasured(true);
        });
    invalidateMeasured();
    recalculate();
}
void BodeTile::titleSizeChanged(const QSize &size)
{
    m_summaryRow->setContentsMargins(size.width() + 12, 2, 24, 2);
}
void BodeTile::invalidateMeasured()
{
    m_analysis->invalidate();
    m_lastRequested.reset();
    m_applied.reset();
    m_measured = {};
}
void BodeTile::recalculate()
{
    m_modelResponse = FrequencyResponse::calculate(m_model);
    updatePlots();
    if (isVisible() && m_mode != "model") {
        m_timer->start();
        refreshMeasured(true);
    } else
        m_timer->stop();
}
double BodeTile::sampleRate() const
{
    if (m_manualRate > 0)
        return m_manualRate;
    if (m_window && m_window->hasFrameInterval())
        return 1e6 / m_window->frameIntervalUs();
    return m_meter ? m_meter->rate() : 0;
}
void BodeTile::refreshMeasured(bool force)
{
    if (m_mode == "model" || !isVisible())
        return;
    if (force) {
        m_analysis->invalidate();
        m_lastRequested.reset();
    }
    auto hint = [this](const QString &error) {
        if (m_measured.error != error) {
            m_measured = {};
            m_measured.error = error;
            updatePlots();
        }
    };
    if (!m_store || !m_window || m_input >= m_store->count() || m_output >= m_store->count()) {
        hint(tr("等待输入 / 输出通道；右键「实测设置」选择通道。"));
        return;
    }
    if (m_input == m_output) {
        hint(tr("输入和输出请选择不同通道。"));
        return;
    }
    const double rate = sampleRate();
    if (!(rate > 0)) {
        hint(tr("正在测量采样率；也可在实测设置中填写采样率，或设置工作台 Δt。"));
        return;
    }
    const auto range = m_window->currentRange();
    const auto used = std::min<qsizetype>(range.count, 262144);
    const auto from = range.first + range.count - used;
    Key key{range.firstFrameNumber + range.count - used, used, rate,
        m_store->channel(m_input).samples.rangeRevision(from, used),
        m_store->channel(m_output).samples.rangeRevision(from, used)};
    if (m_lastRequested && key == *m_lastRequested)
        return;
    m_lastRequested = key;
    std::vector<float> input, output;
    input.reserve(size_t(used));
    output.reserve(size_t(used));
    m_store->channel(m_input).samples.forEach(from, used, [&](float value) { input.push_back(value); });
    m_store->channel(m_output).samples.forEach(from, used, [&](float value) { output.push_back(value); });
    auto options = m_options;
    options.minimumHz = m_model.minimumHz;
    options.maximumHz = m_model.maximumHz;
    m_analysis->submit([input = std::move(input), output = std::move(output), key, options] {
        return Analysis{key, MeasuredResponse::calculate(input, output, key.rate, options)};
    });
}
void BodeTile::updatePlots()
{
    FrequencyResponse::Result measured;
    measured.error = m_measured.error;
    if (m_measured.points.isEmpty() && measured.error.isEmpty())
        measured.error = tr("等待实测数据…");
    QVector<double> coherence;
    double average = 0;
    for (const auto &point : m_measured.points) {
        measured.points.append({point.hz, point.magnitudeDb, point.phaseDeg});
        coherence.append(point.coherence);
        if (point.accepted)
            average += point.coherence;
    }
    m_response = m_mode == "model" ? m_modelResponse : measured;
    const auto overlay = m_mode == "compare" ? m_modelResponse : FrequencyResponse::Result();
    for (auto *plot : {m_magnitude, m_phase}) {
        plot->response = m_response;
        plot->overlay = overlay;
        plot->coherence = m_mode == "model" ? QVector<double>() : coherence;
        plot->update();
    }
    QString summary;
    if (m_mode == "model")
        summary = m_modelResponse.error.isEmpty() ? FrequencyResponse::expression(m_model) : m_modelResponse.error;
    else {
        summary = m_measured.error.isEmpty() && m_applied
            ? tr("实测 CH%1 → CH%2 · Fs %3 Hz · %4 点 · %5 段 · %6 频点 · 平均相干度 %7")
                  .arg(m_input)
                  .arg(m_output)
                  .arg(m_applied->rate, 0, 'g', 6)
                  .arg(m_applied->count)
                  .arg(m_measured.segments)
                  .arg(m_measured.validPoints)
                  .arg(m_measured.validPoints ? average / m_measured.validPoints : 0, 0, 'f', 3)
            : measured.error;
        if (m_mode == "compare")
            summary += "\n" +
                tr("模型：%1")
                    .arg(m_modelResponse.error.isEmpty() ? FrequencyResponse::expression(m_model)
                                                         : m_modelResponse.error);
    }
    m_summary->setText(summary);
    m_summary->setToolTip(
        summary + tr("\n实测使用当前显示范围内最近最多 262144 点。仅连接通过门限的频点；悬停查看相干度。"));
}
QJsonObject BodeTile::saveSettings() const
{
    auto json = m_model.toJson();
    json.insert("viewMode", m_mode);
    json.insert("measurement",
        QJsonObject{{"input", m_input}, {"output", m_output}, {"sampleRate", m_manualRate},
            {"segmentSize", m_options.segmentSize}, {"coherence", m_options.minimumCoherence},
            {"inputFloorDb", m_options.minimumInputDb}});
    return json;
}
void BodeTile::loadSettings(const QJsonObject &json)
{
    m_model = FrequencyResponse::Model::fromJson(json);
    m_mode = json.value("viewMode").toString("model");
    if (m_mode != "model" && m_mode != "measured" && m_mode != "compare")
        m_mode = "model";
    const auto measured = json.value("measurement").toObject();
    m_input = qBound(0, measured.value("input").toInt(0), 4095);
    m_output = qBound(0, measured.value("output").toInt(1), 4095);
    m_manualRate = qBound(0.0, measured.value("sampleRate").toDouble(), 1e12);
    m_options.segmentSize = measured.value("segmentSize").toInt(1024);
    if (m_options.segmentSize < 32 || m_options.segmentSize > 16384 ||
        (m_options.segmentSize & (m_options.segmentSize - 1)))
        m_options.segmentSize = 1024;
    m_options.minimumCoherence = qBound(0.0, measured.value("coherence").toDouble(0.8), 1.0);
    m_options.minimumInputDb = qBound(-120.0, measured.value("inputFloorDb").toDouble(-40), -10.0);
    invalidateMeasured();
    recalculate();
}
void BodeTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    titleSizeChanged(titleSize());
    if (m_mode != "model") {
        m_timer->start();
        refreshMeasured(true);
    }
}
void BodeTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    m_analysis->invalidate();
    m_lastRequested.reset();
    Tile::hideEvent(event);
}
void BodeTile::channelRemoved(int index)
{
    m_input = afterRemoval(m_input, index, 0);
    m_output = afterRemoval(m_output, index, 1);
    invalidateMeasured();
    updatePlots();
}
void BodeTile::channelInserted(int index)
{
    m_input = afterInsertion(m_input, index);
    m_output = afterInsertion(m_output, index);
    invalidateMeasured();
    updatePlots();
}
void BodeTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("实测设置：分析已有输入 / 输出通道…"), this, [this] { editSettings(true); });
    menu->addAction(tr("刷新实测结果"), this, [this] { refreshMeasured(true); })->setEnabled(m_mode != "model");
    for (const auto &format : {QStringLiteral("png"), QStringLiteral("svg")})
        menu->addAction(tr("导出伯德图 %1…").arg(format.toUpper()), this,
            [this, format] { PlotExport::chooseImage(m_summary->parentWidget(), tr("导出伯德图"), format); });
    menu->addAction(tr("导出频率响应 CSV…"), this, &BodeTile::exportCsv)
        ->setEnabled(m_mode == "model" ? !m_modelResponse.points.isEmpty() : !m_measured.points.isEmpty());
    menu->addSeparator();
}
QByteArray BodeTile::responseCsv() const
{
    QByteArray bytes;
    auto number = [](double value) { return std::isfinite(value) ? QString::number(value, 'g', 17) : QString(); };
    if (m_mode == "model") {
        bytes += "Frequency (Hz),Magnitude (dB),Phase (deg)\r\n";
        for (const auto &point : m_modelResponse.points)
            bytes += (QString::number(point.hz, 'g', 16) + ',' + QString::number(point.magnitudeDb, 'g', 16) + ',' +
                QString::number(point.phaseDeg, 'g', 16) + "\r\n")
                         .toUtf8();
    } else {
        bytes +=
            "Frequency (Hz),Magnitude (dB),Phase (deg),Coherence,Input relative power (dB),Accepted,Input channel,Output channel,Sample rate (Hz)";
        if (m_mode == "compare")
            bytes += ",Model magnitude (dB),Model phase (deg)";
        bytes += "\r\n";
        for (const auto &point : m_measured.points) {
            QStringList cells{number(point.hz), number(point.magnitudeDb), number(point.phaseDeg),
                number(point.coherence), number(point.inputDb), point.accepted ? "1" : "0",
                QString("CH%1").arg(m_input), QString("CH%1").arg(m_output),
                number(m_applied ? m_applied->rate : sampleRate())};
            if (m_mode == "compare") {
                auto model = FrequencyResponse::evaluate(m_model, point.hz);
                const auto &points = m_modelResponse.points;
                if (!points.isEmpty() && std::isfinite(model.phaseDeg)) {
                    auto nearest = std::lower_bound(
                        points.begin(), points.end(), point.hz, [](const auto &p, double hz) { return p.hz < hz; });
                    if (nearest == points.end())
                        nearest = points.end() - 1;
                    if (std::isfinite(nearest->phaseDeg))
                        model.phaseDeg += 360 * std::round((nearest->phaseDeg - model.phaseDeg) / 360);
                }
                cells << number(model.magnitudeDb) << number(model.phaseDeg);
            }
            bytes += (cells.join(',') + "\r\n").toUtf8();
        }
    }
    return bytes;
}
void BodeTile::exportCsv()
{
    const auto path = QFileDialog::getSaveFileName(this, tr("导出频率响应"), {}, tr("CSV 文件 (*.csv)"));
    if (path.isEmpty())
        return;
    const auto bytes = responseCsv();
    PlotExport::run(this, [path, bytes] {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            return file.errorString();
        return QString();
    });
}
void BodeTile::openSettings()
{
    editSettings(false);
}
void BodeTile::editSettings(bool preferMeasured)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("伯德图设置"));
    dialog.setMinimumSize(540, 360);
    dialog.resize(720, 620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *common = new QFormLayout;
    layout->addLayout(common);
    auto *mode = new QComboBox(&dialog);
    mode->addItem(tr("传递函数（理论）"), "model");
    mode->addItem(tr("已有输入 / 输出通道（实测）"), "measured");
    mode->addItem(tr("实测与模型叠加比较"), "compare");
    mode->setCurrentIndex(mode->findData(preferMeasured ? "measured" : m_mode));
    common->addRow(tr("显示方式"), mode);
    auto frequency = [&](QFormLayout *form, QWidget *parent, const QString &label, double value,
                         bool automatic = false) {
        auto *box = new QDoubleSpinBox(parent);
        box->setDecimals(9);
        box->setRange(automatic ? 0 : 1e-9, 1e12);
        box->setValue(value);
        box->setSuffix(" Hz");
        if (automatic)
            box->setSpecialValueText(tr("自动：工作台 Δt / 实测帧率"));
        form->addRow(label, box);
        return box;
    };
    auto *minimum = frequency(common, &dialog, tr("起始频率"), m_model.minimumHz);
    auto *maximum = frequency(common, &dialog, tr("终止频率"), m_model.maximumHz);
    auto *tabs = new QTabWidget(&dialog);
    layout->addWidget(tabs, 1);
    auto addPage = [&](const QString &name) {
        auto *scroll = new QScrollArea(tabs);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *page = new QWidget(scroll);
        scroll->setWidget(page);
        tabs->addTab(scroll, name);
        return page;
    };
    auto *theory = addPage(tr("传递函数"));
    auto *form = new QFormLayout(theory);
    auto *preset = new QComboBox(theory);
    preset->addItems(
        {tr("自定义"), tr("s：一阶低通 10 Hz"), tr("s：二阶低通"), tr("z：一阶 IIR"), tr("z：二点移动平均")});
    form->addRow(tr("预设"), preset);
    auto *domain = new QComboBox(theory);
    domain->addItems({tr("s 域（连续系统）"), tr("z 域（离散系统）")});
    domain->setCurrentIndex(m_model.domain == FrequencyResponse::Domain::S ? 0 : 1);
    form->addRow(tr("类型"), domain);
    auto *b = new QLineEdit(coefficientsText(m_model.numerator), theory),
         *a = new QLineEdit(coefficientsText(m_model.denominator), theory);
    form->addRow(tr("分子系数 b"), b);
    form->addRow(tr("分母系数 a"), a);
    auto *rate = frequency(form, theory, tr("模型采样率 Fs"), m_model.sampleRate);
    auto *count = new QSpinBox(theory);
    count->setRange(64, 4096);
    count->setValue(m_model.points);
    form->addRow(tr("模型频点数"), count);
    auto *hint = new QLabel(theory);
    hint->setWordWrap(true);
    hint->setProperty("role", "hint");
    HelpText::attach(hint);
    form->addRow(hint);
    auto *preview = new QLabel(theory);
    preview->setTextFormat(Qt::PlainText);
    preview->setWordWrap(true);
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("表达式"), preview);
    auto read = [&](FrequencyResponse::Model *model, QString *error) {
        model->domain = domain->currentIndex() == 0 ? FrequencyResponse::Domain::S : FrequencyResponse::Domain::Z;
        model->sampleRate = rate->value();
        model->minimumHz = minimum->value();
        model->maximumHz = maximum->value();
        model->points = count->value();
        return FrequencyResponse::parseCoefficients(b->text(), &model->numerator, error) &&
            FrequencyResponse::parseCoefficients(a->text(), &model->denominator, error);
    };
    auto refresh = [&] {
        const bool discrete = domain->currentIndex() == 1;
        rate->setEnabled(discrete);
        hint->setText(discrete ? tr("系数按 z⁻¹ 升幂：b0 + b1·z⁻¹ + …；z=e^(j2πf/Fs)，终止频率 ≤ Fs/2。")
                               : tr("系数按 s 降幂，如 [1, 2, 3] 表示 s²+2s+3；s=j2πf。"));
        FrequencyResponse::Model model;
        QString error;
        preview->setText(read(&model, &error) ? FrequencyResponse::expression(model) : error);
    };
    connect(domain, &QComboBox::currentIndexChanged, &dialog, [&] {
        if (domain->currentIndex() == 1 && maximum->value() > rate->value() / 2)
            maximum->setValue(rate->value() / 2);
        refresh();
    });
    connect(b, &QLineEdit::textChanged, &dialog, refresh);
    connect(a, &QLineEdit::textChanged, &dialog, refresh);
    connect(rate, &QDoubleSpinBox::valueChanged, &dialog, refresh);
    connect(preset, &QComboBox::currentIndexChanged, &dialog, [&](int selected) {
        if (selected == 0)
            return;
        domain->setCurrentIndex(selected < 3 ? 0 : 1);
        rate->setValue(1000);
        minimum->setValue(0.1);
        maximum->setValue(selected < 3 ? 1000 : 500);
        if (selected == 1) {
            b->setText("62.83185307179586");
            a->setText("1, 62.83185307179586");
        }
        if (selected == 2) {
            b->setText("10000");
            a->setText("1, 140, 10000");
        }
        if (selected == 3) {
            b->setText("0.1");
            a->setText("1, -0.9");
        }
        if (selected == 4) {
            b->setText("0.5, 0.5");
            a->setText("1");
        }
        refresh();
    });
    auto *measured = addPage(tr("实测设置"));
    auto *measurementForm = new QFormLayout(measured);
    auto channelBox = [&](const QString &label, int selected) {
        auto *box = new QComboBox(measured);
        const int available = std::max({m_store ? m_store->count() : 0, m_input + 1, m_output + 1, 2});
        for (int c = 0; c < available; ++c) {
            QString text = QString("CH%1").arg(c);
            if (m_store && c < m_store->count()) {
                const auto &channel = m_store->channel(c);
                text += " · " + channel.name;
                if (!channel.unit.isEmpty())
                    text += " [" + channel.unit + "]";
            }
            box->addItem(text, c);
        }
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(20);
        box->setCurrentIndex(box->findData(selected));
        measurementForm->addRow(label, box);
        return box;
    };
    auto *input = channelBox(tr("输入通道"), m_input), *output = channelBox(tr("输出通道"), m_output);
    auto *measuredRate = frequency(measurementForm, measured, tr("实测采样率 Fs"), m_manualRate, true);
    auto *segments = new QComboBox(measured);
    for (int size : {32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384})
        segments->addItem(QString::number(size), size);
    segments->setCurrentIndex(segments->findData(m_options.segmentSize));
    measurementForm->addRow(tr("FFT 分段长度"), segments);
    auto *coherence = new QDoubleSpinBox(measured);
    coherence->setRange(0, 1);
    coherence->setDecimals(2);
    coherence->setSingleStep(0.05);
    coherence->setValue(m_options.minimumCoherence);
    measurementForm->addRow(tr("最低相干度 γ²"), coherence);
    auto *floor = new QDoubleSpinBox(measured);
    floor->setRange(-120, -10);
    floor->setDecimals(0);
    floor->setSingleStep(10);
    floor->setValue(m_options.minimumInputDb);
    floor->setSuffix(" dB");
    measurementForm->addRow(tr("输入激励门限"), floor);
    auto *explanation = new QLabel(
        tr("分析当前显示范围内最近最多 262144 个同步采样点，使用 Hann 窗、50% 重叠的 Welch H1 估计，至少需要 4 个有效分段。\n"
           "输入激励门限相对于输入频谱峰值。单频信号只能测量附近频段；低激励、低相干度的点留空，相位在连续可靠频段内展开。\n"
           "不向设备发送指令。测试数据可勾选「频响测试」，选择 CH0 输入、CH1 输出，验证一阶低通。"),
        measured);
    explanation->setWordWrap(true);
    explanation->setProperty("role", "hint");
    HelpText::attach(explanation);
    measurementForm->addRow(explanation);
    auto syncMode = [&] {
        tabs->setTabEnabled(0, mode->currentData().toString() != "measured");
        tabs->setTabEnabled(1, mode->currentData().toString() != "model");
        if (mode->currentData().toString() != "model")
            tabs->setCurrentIndex(1);
    };
    connect(mode, &QComboBox::currentIndexChanged, &dialog, syncMode);
    syncMode();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        FrequencyResponse::Model model;
        QString error;
        const auto selected = mode->currentData().toString();
        const bool parsed = read(&model, &error);
        if (selected == "measured") {
            if (!parsed)
                model = m_model;
            model.minimumHz = minimum->value();
            model.maximumHz = maximum->value();
            error.clear();
            if (!(model.maximumHz > model.minimumHz))
                error = tr("终止频率必须大于起始频率。");
        } else if (parsed)
            error = FrequencyResponse::validate(model);
        if (selected != "model" && input->currentData() == output->currentData())
            error = tr("输入和输出请选择不同通道。");
        if (!error.isEmpty()) {
            QMessageBox::warning(&dialog, tr("设置无效"), error);
            return;
        }
        m_model = model;
        m_mode = selected;
        m_input = input->currentData().toInt();
        m_output = output->currentData().toInt();
        m_manualRate = measuredRate->value();
        m_options.segmentSize = segments->currentData().toInt();
        m_options.minimumCoherence = coherence->value();
        m_options.minimumInputDb = floor->value();
        invalidateMeasured();
        dialog.accept();
    });
    refresh();
    if (dialog.exec() == QDialog::Accepted)
        recalculate();
}
