#include "ui/halotile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/helptext.h"
#include "ui/theme.h"

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSqrt2 = 1.4142135623730951;
const char *const kPhaseNames[] = {"A", "B", "C"};

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(float(std::clamp(alpha, 0.0, 1.0)));
    return color;
}

// 发光的线：先画几道又宽又淡的，最后画一道实的，看起来像在发光
void glowLine(QPainter &painter, const QPointF &from, const QPointF &to, const QColor &color, double width,
              double strength)
{
    for (int layer = 3; layer >= 1; --layer) {
        painter.setPen(QPen(withAlpha(color, 0.10 * strength), width + layer * 5.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(from, to);
    }
    painter.setPen(QPen(withAlpha(color, strength), width, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(from, to);
}
} // namespace

// ---------- 画面 ----------

HaloView::HaloView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
    , m_meter(meter)
{
    setMinimumSize(160, 160);
    m_clock.start();
    m_staleClock.start();
    // 约 30 次 / 秒重画：矢量转、报警闪、没数据时变暗都要动起来
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            update();
    });
    timer->start(33);
}

double HaloView::sampleRate() const
{
    if (m_window->hasFrameInterval())
        return 1e6 / m_window->frameIntervalUs();
    return m_meter ? m_meter->rate() : 0.0;
}

ThreePhase::Result HaloView::analyze() const
{
    for (int channel : channels) {
        if (channel < 0 || channel >= m_store->count())
            return {};
    }
    // 跟波形同一个时间窗口：取它画面最右边往前 windowFrames 帧(暂停、往回翻时也是那一刻)
    const TimeWindow::Range range = m_window->currentRange();
    const qsizetype end = range.first + range.count;
    const qsizetype count = std::min<qsizetype>(end, windowFrames);
    if (count < 2)
        return {};
    std::vector<float> samples[3];
    for (int p = 0; p < 3; ++p) {
        samples[p].reserve(size_t(count));
        m_store->channel(channels[p]).samples.forEach(end - count, count, [&](float v) { samples[p].push_back(v); });
    }
    return ThreePhase::analyze(samples[0], samples[1], samples[2], sampleRate());
}

void HaloView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const QFontMetricsF metrics(painter.font());

    const ThreePhase::Result result = analyze();
    const QPointF centre(width() / 2.0, height() / 2.0 + metrics.height() * 0.5);
    const double radius = std::min(double(width()), height() - metrics.height() * 3.0) * 0.30;
    if (radius < 20)
        return;

    // 数据停了：1 秒后开始慢慢变暗，最暗到 35%(还看得出最后的样子)
    const qint64 total = m_store->totalFrames();
    if (total != m_lastTotal || m_window->isPaused()) {
        m_lastTotal = total;
        m_staleClock.restart();
    }
    const double fade = std::clamp(1.0 - (double(m_staleClock.elapsed()) - 1000.0) / 2000.0, 0.35, 1.0);

    const QColor muted = Theme::color(QStringLiteral("mutedText"));
    const QColor border = Theme::color(QStringLiteral("border"));
    const QColor accent = Theme::color(QStringLiteral("accent"));
    const QColor danger = Theme::color(QStringLiteral("danger"));
    const QColor text = Theme::color(QStringLiteral("text"));

    // 底下一圈细线和三条相轴，没数据时也看得出是个什么东西
    painter.setPen(QPen(withAlpha(border, 0.9), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(centre, radius, radius);
    painter.drawEllipse(centre, radius * 0.85, radius * 0.85);
    auto at = [&](double degrees, double r) {
        const double rad = degrees * kPi / 180.0;
        return QPointF(centre.x() + r * std::cos(rad), centre.y() - r * std::sin(rad));
    };
    for (int p = 0; p < 3; ++p) {
        painter.setPen(QPen(withAlpha(border, 0.6), 1.0, Qt::DashLine));
        painter.drawLine(centre, at(90.0 + p * 120.0, radius * 0.85));
    }

    if (result.count == 0) {
        painter.setPen(muted);
        painter.drawText(rect(), Qt::AlignCenter, tr("右键「设置…」选三相的通道"));
        return;
    }

    // 量程：手动的，或者往最近的峰值慢慢靠(自动)
    double peak = 0.0;
    for (const ThreePhase::Vector &v : result.trail)
        peak = std::max(peak, std::hypot(v.alpha, v.beta));
    for (double rms : result.rms)
        peak = std::max(peak, rms * kSqrt2);
    if (m_autoScale <= 0.0)
        m_autoScale = peak;
    else
        m_autoScale += (peak - m_autoScale) * 0.08;
    const double scale = fullScale > 0.0 ? fullScale : std::max(m_autoScale * 1.1, 1e-9);

    // 显示的角度：A 相朝上(电角度 + 90°)，B、C 逆时针各转 120°，跟 α、β 坐标对得上
    const double pulse = 0.6 + 0.4 * std::sin(double(m_clock.elapsed()) / 1000.0 * 2.0 * kPi * 2.0);
    for (int p = 0; p < 3; ++p) {
        const ChannelStore::Channel &channel = m_store->channel(channels[p]);
        const bool alarm = warnRms > 0.0 && result.rms[p] > warnRms;
        const QColor color = alarm ? danger : channel.color;
        const double strength = fade * (alarm ? pulse : 1.0);
        const double ratio = std::clamp(result.rms[p] * kSqrt2 / scale, 0.0, 1.2);
        const double centreAngle = 90.0 + p * 120.0;
        // 外圈这一相的一段：越亮越粗 = 有效值越大
        const double thickness = 2.0 + 9.0 * ratio;
        const QRectF arc(centre.x() - radius, centre.y() - radius, 2 * radius, 2 * radius);
        const int start = int((centreAngle - 55.0) * 16.0);
        const int span = int(110.0 * 16.0);
        for (int layer = 3; layer >= 1; --layer) {
            painter.setPen(QPen(withAlpha(color, 0.07 * strength * (0.4 + ratio)), thickness + layer * 7.0,
                                Qt::SolidLine, Qt::FlatCap));
            painter.drawArc(arc, start, span);
        }
        painter.setPen(QPen(withAlpha(color, strength * (0.35 + 0.65 * std::min(ratio, 1.0))), thickness,
                            Qt::SolidLine, Qt::FlatCap));
        painter.drawArc(arc, start, span);
        // 往外的光束：长短跟着这一相的瞬时值(最新一帧)
        const float latest = channel.samples.isEmpty() ? 0.0f : m_store->latestValue(channels[p]);
        const double reach = std::clamp(std::abs(double(latest)) / scale, 0.0, 1.2) * radius * 0.45;
        if (reach > 1.0)
            glowLine(painter, at(centreAngle, radius + thickness / 2.0 + 2.0),
                     at(centreAngle, radius + thickness / 2.0 + 2.0 + reach), color, 2.0, strength);
        // 相名字：在光束旁边
        painter.setPen(withAlpha(muted, fade));
        const QPointF label = at(centreAngle + 14.0, radius + 14.0 + metrics.height() * 0.6);
        painter.drawText(QRectF(label.x() - 20, label.y() - metrics.height() / 2, 40, metrics.height()),
                         Qt::AlignCenter, QString::fromLatin1(kPhaseNames[p]));
    }

    // 中间的余辉和矢量：三相平衡是正圆
    auto vectorPoint = [&](const ThreePhase::Vector &v) {
        const double r = radius * 0.85 / scale;
        // α 朝 A 相(上)，β 朝 B 相方向转 90°：先按数学方向算，再整体转 90°
        return QPointF(centre.x() - v.beta * r, centre.y() - v.alpha * r);
    };
    const size_t points = result.trail.size();
    if (points > 1) {
        for (size_t i = 1; i < points; ++i) {
            const double age = double(i) / double(points);  // 越新越亮
            painter.setPen(QPen(withAlpha(accent, fade * (0.05 + 0.75 * age * age)), 1.5 + 1.5 * age,
                                Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(vectorPoint(result.trail[i - 1]), vectorPoint(result.trail[i]));
        }
    }
    const QPointF tip = vectorPoint(result.latest);
    glowLine(painter, centre, tip, accent, 3.0, fade);
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(accent, 0.25 * fade));
    painter.drawEllipse(tip, 9.0, 9.0);
    painter.setBrush(withAlpha(text, fade));
    painter.drawEllipse(tip, 3.5, 3.5);
    painter.drawEllipse(centre, 2.5, 2.5);

    // 右上：各相有效值(左上是控件名字)；左下：不平衡度、频率、相序
    double y = 4.0;
    for (int p = 0; p < 3; ++p) {
        const ChannelStore::Channel &channel = m_store->channel(channels[p]);
        const bool alarm = warnRms > 0.0 && result.rms[p] > warnRms;
        QString line = QStringLiteral("%1  %2").arg(channel.name, QString::number(result.rms[p], 'f', 2));
        if (!channel.unit.isEmpty())
            line += QLatin1Char(' ') + channel.unit;
        const double textWidth = metrics.horizontalAdvance(line);
        const double left = width() - 8.0 - textWidth;
        painter.setPen(Qt::NoPen);
        painter.setBrush(alarm ? danger : channel.color);
        painter.drawRoundedRect(QRectF(left - 14, y + metrics.height() * 0.25, 8, 8), 2, 2);
        painter.setPen(alarm ? danger : text);
        painter.drawText(QPointF(left, y + metrics.ascent()), line);
        y += metrics.height() + 2;
    }
    QStringList info{tr("不平衡 %1 %").arg(result.imbalance * 100.0, 0, 'f', 1)};
    if (result.frequency != 0.0)
        info << tr("%1 Hz").arg(std::abs(result.frequency), 0, 'f', 1)
             << (result.frequency > 0 ? tr("正序") : tr("反序"));
    painter.setPen(result.imbalance > 0.1 ? danger : muted);  // 不平衡超过 10% 标红
    painter.drawText(QPointF(6, height() - metrics.descent() - 4), info.join(QStringLiteral(" · ")));
}

// ---------- 控件 ----------

HaloTile::HaloTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                   QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new HaloView(store, window, meter, this))
{
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("外圈三段是 A / B / C 相，越亮越粗电流越大；中间是三相合成的电流矢量，"
                          "平衡时余辉是正圆，不平衡变椭圆，缺相是一条线。右键「设置…」选通道、量程、报警"));
    // 刚放上来还没设置：通道出来时按名字猜一次
    connect(store, &ChannelStore::channelsChanged, this, [this] {
        if (!m_configured)
            guessChannels();
    });
    guessChannels();
}

void HaloTile::guessChannels()
{
    // A相 / Ia / Iu 这种名字，找得到就用；找不到用前三个通道
    const QStringList patterns[3] = {{QStringLiteral("A相"), QStringLiteral("Ia"), QStringLiteral("Iu")},
                                     {QStringLiteral("B相"), QStringLiteral("Ib"), QStringLiteral("Iv")},
                                     {QStringLiteral("C相"), QStringLiteral("Ic"), QStringLiteral("Iw")}};
    int found[3] = {-1, -1, -1};
    for (int p = 0; p < 3; ++p) {
        for (int i = 0; i < m_store->count() && found[p] < 0; ++i) {
            for (const QString &pattern : patterns[p]) {
                if (m_store->channel(i).name.compare(pattern, Qt::CaseInsensitive) == 0
                    || m_store->channel(i).name.startsWith(pattern, Qt::CaseInsensitive)) {
                    found[p] = i;
                    break;
                }
            }
        }
    }
    const bool all = found[0] >= 0 && found[1] >= 0 && found[2] >= 0;
    for (int p = 0; p < 3; ++p)
        m_view->channels[p] = all ? found[p] : p;
}

void HaloTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("光环设置"));
    auto channelBox = [&](int current) {
        auto *box = new QComboBox(&dialog);
        const int count = qMax(m_store->count(), current + 1);
        for (int i = 0; i < count; ++i) {
            const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
            box->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
        }
        box->setCurrentIndex(qMax(0, box->findData(current)));
        return box;
    };
    QComboBox *boxes[3] = {channelBox(m_view->channels[0]), channelBox(m_view->channels[1]),
                           channelBox(m_view->channels[2])};
    auto *window = new QSpinBox(&dialog);
    window->setRange(20, 20000);
    window->setSuffix(tr(" 帧"));
    window->setValue(m_view->windowFrames);
    window->setToolTip(tr("算有效值、画余辉用最近多少帧。至少包含几个电周期，比如 50 Hz、1 kHz 采样时 200 帧是 10 个周期"));
    auto *scale = new QDoubleSpinBox(&dialog);
    scale->setRange(0.0, 1e9);
    scale->setDecimals(3);
    scale->setSpecialValueText(tr("自动"));
    scale->setValue(m_view->fullScale);
    scale->setToolTip(tr("满量程(电流峰值)：外圈最粗、矢量碰到外圈时是多少。自动 = 跟着最近的峰值"));
    auto *warn = new QDoubleSpinBox(&dialog);
    warn->setRange(0.0, 1e9);
    warn->setDecimals(3);
    warn->setSpecialValueText(tr("不报警"));
    warn->setValue(m_view->warnRms);
    warn->setToolTip(tr("哪一相的有效值超过它，那一段变红、一闪一闪"));
    auto *note = new QLabel(tr("外圈三段是 A / B / C 相(越亮越粗电流越大)，中间是三相合成的电流矢量：平衡时余辉是正圆，"
                               "哪一相大了小了变椭圆，缺相是一条线。角落是有效值、不平衡度、频率和相序"),
                            &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("A 相"), boxes[0]);
    form->addRow(tr("B 相"), boxes[1]);
    form->addRow(tr("C 相"), boxes[2]);
    form->addRow(tr("统计窗口"), window);
    form->addRow(tr("满量程"), scale);
    form->addRow(tr("报警(有效值)"), warn);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    for (int p = 0; p < 3; ++p)
        m_view->channels[p] = boxes[p]->currentData().toInt();
    m_view->windowFrames = window->value();
    m_view->fullScale = scale->value();
    m_view->warnRms = warn->value();
    m_configured = true;
}

// 保存：{"channels": [10, 11, 12], "window": 200, "fullScale": 0, "warnRms": 0}
QJsonObject HaloTile::saveSettings() const
{
    QJsonObject settings{{"window", m_view->windowFrames},
                         {"fullScale", m_view->fullScale},
                         {"warnRms", m_view->warnRms}};
    if (m_configured)
        settings.insert("channels", QJsonArray{m_view->channels[0], m_view->channels[1], m_view->channels[2]});
    return settings;
}

void HaloTile::loadSettings(const QJsonObject &settings)
{
    const QJsonArray channels = settings.value("channels").toArray();
    m_configured = channels.size() == 3;
    if (m_configured) {
        for (int p = 0; p < 3; ++p)
            m_view->channels[p] = qMax(0, channels.at(p).toInt());
    } else {
        guessChannels();
    }
    m_view->windowFrames = qBound(20, settings.value("window").toInt(200), 20000);
    m_view->fullScale = qMax(0.0, settings.value("fullScale").toDouble(0.0));
    m_view->warnRms = qMax(0.0, settings.value("warnRms").toDouble(0.0));
}

void HaloTile::channelRemoved(int index)
{
    for (int &channel : m_view->channels)
        channel = afterRemoval(channel, index, 0);
}

void HaloTile::channelInserted(int index)
{
    for (int &channel : m_view->channels)
        channel = afterInsertion(channel, index);
}
