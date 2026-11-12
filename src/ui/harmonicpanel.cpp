#include "ui/harmonicpanel.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/theme.h"
#include "ui/plotstyle.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QTableWidget>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QSplitter>
#include <QTimer>
#include <QSignalBlocker>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QJsonArray>
#include <cmath>
#include <limits>

namespace {
QColor harmonicColor(int order)
{
    const QColor base = Theme::color("accent");
    return QColor::fromHsvF(std::fmod(qMax(0.0, double(base.hsvHueF())) + order * 0.13, 1.0), base.hsvSaturationF(), base.valueF());
}
}
class HarmonicPlot : public QWidget
{
public:
    using QWidget::QWidget;
    HarmonicDecomposition::Result data;
    QVector<double> sum;
    QSet<int> selected;
    bool components = true, residual = false;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this); painter.fillRect(rect(), PlotStyle::background());
        const QRectF area = QRectF(rect()).adjusted(0, 0, -1, -24);
        if (area.width() < 10 || area.height() < 10) return;
        painter.setPen(PlotStyle::axisText());
        if (!data.error.isEmpty() || data.original.isEmpty()) {
            painter.drawText(area.adjusted(8, 4, -8, -4), Qt::AlignCenter | Qt::TextWordWrap,
                             data.error.isEmpty() ? tr("等待谐波分析数据") : data.error); return;
        }
        double low = 0, high = 0;
        auto range = [&](const QVector<double> &values) { for (double value : values) if (std::isfinite(value)) { low = qMin(low, value); high = qMax(high, value); } };
        range(data.original); range(sum);
        if (components) for (const auto &component : data.components) if (selected.contains(component.order)) {
            low = qMin(low, component.order == 0 ? component.cosine : -component.amplitude());
            high = qMax(high, component.order == 0 ? component.cosine : component.amplitude());
        }
        QVector<double> errors;
        if (residual) {
            errors.resize(sum.size());
            for (int i = 0; i < sum.size(); ++i) errors[i] = data.original[i] - sum[i];
            range(errors);
        }
        const double pad = qMax(1e-9, (high - low) * 0.08); low -= pad; high += pad;
        if (high - low < 1e-8) { low -= 1; high += 1; }
        const double duration = (data.original.size() - 1) / data.sampleRate;
        auto x = [&](int i) { return area.left() + double(i) / (data.original.size() - 1) * area.width(); };
        auto y = [&](double value) { return area.bottom() - (value - low) / (high - low) * area.height(); };
        QFont font = painter.font(); font.setPixelSize(10); painter.setFont(font);
        for (int i = 0; i <= 4; ++i) {
            const double xx = area.left() + area.width() * i / 4;
            const double yy = area.top() + area.height() * i / 4;
            painter.setPen(PlotStyle::grid());
            painter.drawLine(QPointF(xx, area.top()), QPointF(xx, area.bottom()));
            painter.drawLine(QPointF(area.left(), yy), QPointF(area.right(), yy));
            painter.setPen(PlotStyle::axisText());
            painter.drawText(QRectF(qBound(area.left(), xx - 25, qMax(area.left(), area.right() - 50)), area.bottom() + 2, 50, 18), Qt::AlignCenter,
                             QString::number(duration * i / 4, 'g', 3));
            painter.drawText(QPointF(3, qBound(area.top() + 12, yy - 2, area.bottom())), QString::number(high - (high - low) * i / 4, 'g', 3));
        }
        painter.save(); painter.setClipRect(area); painter.setRenderHint(QPainter::Antialiasing);
        auto draw = [&](const QVector<double> &values, QColor color, double width, Qt::PenStyle style) {
            QPainterPath path; bool started = false;
            for (int i = 0; i < values.size(); ++i) {
                if (!std::isfinite(values[i])) { started = false; continue; }
                if (started) path.lineTo(x(i), y(values[i])); else path.moveTo(x(i), y(values[i]));
                started = true;
            }
            painter.setPen(QPen(color, width, style)); painter.drawPath(path);
        };
        if (components) for (const auto &component : data.components) {
            if (!selected.contains(component.order)) continue;
            QVector<double> wave(data.original.size());
            for (int i = 0; i < wave.size(); ++i) wave[i] = component.value(i / data.sampleRate);
            QColor color = harmonicColor(component.order); color.setAlphaF(0.55);
            draw(wave, color, 1, Qt::SolidLine);
        }
        QColor original = Theme::color("text"); original.setAlphaF(0.65);
        draw(data.original, original, 1.2, Qt::DashLine);
        draw(sum, Theme::color("accent"), 2, Qt::SolidLine);
        if (residual) draw(errors, Theme::color("warning"), 1, Qt::DotLine);
        painter.restore(); painter.setPen(PlotStyle::legendText());
        painter.drawText(QRectF(80, 4, qMax(0.0, area.width() - 86), 18), Qt::AlignRight, tr("原始：虚线 · 重构：粗线 · 时间 s"));
    }
};

HarmonicPanel::HarmonicPanel(ChannelStore *store, TimeWindow *window, std::function<QList<int>()> channels,
                           std::function<double()> rate, QWidget *parent)
    : QWidget(parent), m_store(store), m_window(window), m_channels(std::move(channels)), m_rate(std::move(rate))
{
    setObjectName("harmonicPanel");
    for (int i = 0; i <= 16; ++i) m_selected.insert(i);
    auto *layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(2);
    auto *tools = new QHBoxLayout;
    m_source = new QComboBox(this); m_source->setObjectName("decompositionChannel");
    m_fundamental = new QDoubleSpinBox(this); m_fundamental->setObjectName("decompositionFundamental");
    m_fundamental->setRange(0, 1e9); m_fundamental->setDecimals(6); m_fundamental->setSpecialValueText(tr("自动基频")); m_fundamental->setSuffix(" Hz");
    m_fundamental->setToolTip(tr("自动取 FFT 最高峰；若高次谐波更强，请手动填基频。相位采用 A·cos(2πft+φ)，参考分析段首样本。"));
    m_order = new QSpinBox(this); m_order->setObjectName("decompositionOrder"); m_order->setRange(1, 16); m_order->setValue(9); m_order->setSuffix(tr(" 次"));
    auto *expand = new QPushButton(tr("显示 4 周期"), this);
    expand->setToolTip(tr("把共用时间窗口设为约 4 个周期；需等待足够历史数据。"));
    tools->addWidget(m_source, 1); tools->addWidget(m_fundamental); tools->addWidget(m_order); tools->addWidget(expand);
    layout->addLayout(tools);
    auto *options = new QHBoxLayout;
    m_components = new QCheckBox(tr("显示各分量"), this); m_components->setChecked(true); m_components->setObjectName("decompositionComponents");
    m_residual = new QCheckBox(tr("显示误差"), this);
    m_status = new QLabel(this); m_status->setProperty("role", "hint"); m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *baseOnly = new QPushButton(tr("仅留基波"), this);
    baseOnly->setToolTip(tr("保留直流和基波，再勾选 3、5、7 次等分量观察叠加过程。"));
    options->addWidget(m_components); options->addWidget(m_residual); options->addWidget(baseOnly); options->addWidget(m_status, 1); layout->addLayout(options);
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter = splitter;
    m_plot = new HarmonicPlot(splitter);
    m_table = new QTableWidget(splitter); m_table->setObjectName("decompositionTable");
    m_table->setColumnCount(4); m_table->setHorizontalHeaderLabels({tr("分量"), tr("Hz"), tr("幅值"), tr("相位 °")});
    m_table->horizontalHeaderItem(2)->setToolTip(tr("交流分量显示峰值；直流显示带符号的平均项，单位与原通道相同。"));
    m_table->horizontalHeaderItem(3)->setToolTip(tr("相位参考分析段首样本，采用 A·cos(2πft+φ)；直流及近零幅值的相位不显示。"));
    m_table->verticalHeader()->hide(); m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    splitter->addWidget(m_plot); splitter->addWidget(m_table); splitter->setChildrenCollapsible(false); splitter->setSizes({650, 300});
    layout->addWidget(splitter, 1);
    connect(baseOnly, &QPushButton::clicked, this, [this] {
        m_selected = {0, 1};
        const QSignalBlocker blocked(m_table);
        for (int row = 0; row < m_table->rowCount(); ++row)
            m_table->item(row, 0)->setCheckState(m_selected.contains(m_table->item(row, 0)->data(Qt::UserRole).toInt()) ? Qt::Checked : Qt::Unchecked);
        redraw();
    });
    connect(m_source, &QComboBox::currentIndexChanged, this, [this] { m_channel = m_source->currentData().toInt(); refresh(true); });
    connect(m_fundamental, &QDoubleSpinBox::valueChanged, this, [this] { refresh(true); });
    connect(m_order, &QSpinBox::valueChanged, this, [this] { refresh(true); });
    connect(m_components, &QCheckBox::toggled, this, [this] { redraw(); });
    connect(m_residual, &QCheckBox::toggled, this, [this] { redraw(); });
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item->column() != 0) return;
        const int order = item->data(Qt::UserRole).toInt();
        if (item->checkState() == Qt::Checked) m_selected.insert(order); else m_selected.remove(order);
        redraw();
    });
    connect(expand, &QPushButton::clicked, this, [this] {
        const double f = m_fundamental->value() > 0 ? m_fundamental->value() : m_result.fundamentalHz;
        if (f > 0 && m_rate() > 0) m_window->setSize(qMin<qsizetype>(m_store->capacity(), qsizetype(qMin(double(m_store->capacity()), std::ceil(4 * m_rate() / f)))));
        refresh(true);
    });
    auto *timer = new QTimer(this); timer->setInterval(1000);
    connect(timer, &QTimer::timeout, this, [this] { if (isVisible()) refresh(); }); timer->start();
}
void HarmonicPanel::refresh(bool force)
{
    const auto channels = m_channels();
    {
        const QSignalBlocker blocked(m_source); m_source->clear();
        for (int channel : channels) if (channel >= 0 && channel < m_store->count()) m_source->addItem(m_store->channel(channel).name, channel);
        int index = m_source->findData(m_channel);
        if (index < 0 && m_channel >= m_store->count() && m_channel >= 0) {
            m_source->addItem(tr("CH%1（等待数据）").arg(m_channel), m_channel);
            index = m_source->count() - 1;
        }
        if (index < 0 && m_source->count()) index = 0;
        m_source->setCurrentIndex(index);
        if (index >= 0) m_channel = m_source->currentData().toInt();
    }
    const int active = m_channel >= 0 && m_channel < m_store->count() && channels.contains(m_channel) ? m_channel : -1;
    const auto range = m_window->currentRange(); const double rate = m_rate();
    const QString unit = active >= 0 ? m_store->channel(active).unit : QString();
    m_table->horizontalHeaderItem(2)->setText(unit.isEmpty() ? tr("幅值") : tr("幅值 (%1)").arg(unit));
    if (!force && range.firstFrameNumber == m_lastFirst && range.count == m_lastCount && m_lastChannel == active
        && std::abs(rate - m_lastRate) < qMax(1e-9, rate * 1e-4)) return;
    m_lastFirst = range.firstFrameNumber; m_lastCount = range.count; m_lastChannel = active; m_lastRate = rate;
    m_result = {};
    if (active < 0) m_result.error = m_channel >= m_store->count() && m_channel >= 0
        ? tr("等待 CH%1 的数据。").arg(m_channel) : tr("请先在这个波形控件中选择通道。");
    else {
        const qsizetype used = qMin<qsizetype>(8192, range.count);
        std::vector<float> samples;
        m_store->channel(m_channel).samples.forEach(range.first + range.count - used, used, [&](float value) { samples.push_back(value); });
        m_result = HarmonicDecomposition::analyze(samples, rate, m_fundamental->value(), m_order->value());
    }
    double maximumAmplitude = 0;
    for (const auto &c : m_result.components) maximumAmplitude = qMax(maximumAmplitude, c.amplitude());
    {
        const QSignalBlocker blocked(m_table); m_table->setRowCount(m_result.components.size());
        for (int row = 0; row < m_result.components.size(); ++row) {
            const auto &c = m_result.components[row];
            auto *check = new QTableWidgetItem(c.order == 0 ? tr("直流") : tr("%1 次").arg(c.order));
            check->setData(Qt::UserRole, c.order); check->setCheckState(m_selected.contains(c.order) ? Qt::Checked : Qt::Unchecked);
            check->setForeground(harmonicColor(c.order)); m_table->setItem(row, 0, check);
            m_table->setItem(row, 1, new QTableWidgetItem(QString::number(c.hz, 'g', 6)));
            m_table->setItem(row, 2, new QTableWidgetItem(QString::number(c.order == 0 ? c.cosine : c.amplitude(), 'g', 6)));
            m_table->setItem(row, 3, new QTableWidgetItem(c.order == 0 || c.amplitude() <= maximumAmplitude * 1e-8 ? QStringLiteral("—") : QString::number(c.phaseDeg(), 'f', 2)));
        }
    }
    redraw();
}
void HarmonicPanel::redraw()
{
    m_plot->data = m_result; m_plot->selected = m_selected; m_plot->sum = m_result.reconstruct(m_selected);
    m_plot->components = m_components->isChecked(); m_plot->residual = m_residual->isChecked(); m_plot->update();
    const QString status = m_result.error.isEmpty()
        ? tr("基频 %1 Hz · 分析最新 %2 点 · RMS 误差 %3").arg(m_result.fundamentalHz, 0, 'g', 6).arg(m_result.original.size()).arg(m_result.rmsError(m_selected), 0, 'g', 4)
        : m_result.error;
    m_status->setText(status); m_status->setToolTip(status);
}
QJsonObject HarmonicPanel::saveSettings() const
{
    QJsonArray selected; for (int i = 0; i <= 16; ++i) if (m_selected.contains(i)) selected.append(i);
    const auto sizes = m_splitter->sizes();
    const double share = sizes.size() == 2 && sizes[0] + sizes[1] > 0 ? double(sizes[1]) / (sizes[0] + sizes[1]) : 0.32;
    return {{"tableShare", share}, {"channel", m_channel}, {"fundamentalHz", m_fundamental->value()}, {"order", m_order->value()},
            {"components", m_components->isChecked()}, {"residual", m_residual->isChecked()}, {"selected", selected}};
}
void HarmonicPanel::loadSettings(const QJsonObject &json)
{
    const QSignalBlocker b(m_fundamental), c(m_order);
    m_channel = json.value("channel").toInt(-1); m_fundamental->setValue(json.value("fundamentalHz").toDouble()); m_order->setValue(json.value("order").toInt(9));
    m_components->setChecked(json.value("components").toBool(true)); m_residual->setChecked(json.value("residual").toBool(false));
    if (json.contains("selected")) { m_selected.clear(); for (const auto &entry : json.value("selected").toArray()) if (entry.toInt(-1) >= 0 && entry.toInt() <= 16) m_selected.insert(entry.toInt()); }
    const int table = qRound(1000 * qBound(0.15, json.value("tableShare").toDouble(0.32), 0.65));
    m_splitter->setSizes({1000 - table, table});
    m_lastFirst = -1;
    if (isVisible()) refresh(true);
}
void HarmonicPanel::channelRemoved(int index) { m_channel = m_channel == index ? -1 : m_channel > index ? m_channel - 1 : m_channel; m_lastFirst = -1; }
void HarmonicPanel::channelInserted(int index) { if (m_channel >= index) ++m_channel; m_lastFirst = -1; }
