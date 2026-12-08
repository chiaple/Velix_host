#include "ui/particletile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QImage>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include <functional>

#include "data/channelstore.h"
#include "ui/screenstyle.h"

namespace {
constexpr double kPi = 3.14159265358979323846;
}

class ParticleView : public QWidget
{
public:
    std::function<bool()> frozen;  // 示波器暂停时粒子也停，控件设
    ParticleView(ChannelStore *store, QWidget *parent)
        : QWidget(parent)
        , m_store(store)
    {
        setAttribute(Qt::WA_OpaquePaintEvent);  // 整块自己画，Qt 不用先擦底
        m_timer = new QTimer(this);
        m_timer->setInterval(16);
        connect(m_timer, &QTimer::timeout, this, [this] {
            if (isVisible())
                step();
        });
        m_clock.start();
    }

    int channelX = 0;
    int channelY = 1;  // -1 = 不用，只按 X 往右流
    int count = 1800;
    int trail = 6;       // 拖尾长短 1 ~ 10：越大旧的轨迹褪得越慢
    int turbulence = 35; // 湍流 0 ~ 100 %

protected:
    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        if (m_timer && !m_timer->isActive())
            m_timer->start();
    }
    void hideEvent(QHideEvent *event) override
    {
        if (m_timer)
            m_timer->stop();
        QWidget::hideEvent(event);
    }
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { m_image = QImage(); }

private:
    static constexpr int kLevels = 4;
    static constexpr int kLutSize = 1024;

    struct Particle
    {
        float x, y;
        float life;    // 剩多少帧，到 0 重新撒
        float bright;  // 每个粒子亮度不一样，看起来有层次
        bool spark;    // 少数几个用强调色
    };

    void step();
    void respawn(Particle &p, bool anywhere, double dirX, double dirY);
    double uniform()
    {
        quint32 x = m_rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_rng = x;
        return double(x) * (1.0 / 4294967296.0);
    }
    static double fastSin(double rad)
    {
        static const double *const lut = [] {
            static double table[kLutSize + 1];
            for (int i = 0; i <= kLutSize; ++i)
                table[i] = std::sin(2.0 * kPi * double(i) / double(kLutSize));
            return table;
        }();
        double turn = rad * (1.0 / (2.0 * kPi));
        turn -= std::floor(turn);
        const double scaled = turn * double(kLutSize);
        const int idx = int(scaled) & (kLutSize - 1);
        const double frac = scaled - int(scaled);
        return lut[idx] + (lut[idx + 1] - lut[idx]) * frac;
    }
    static double fastCos(double rad) { return fastSin(rad + kPi * 0.5); }

    ChannelStore *m_store;
    QTimer *m_timer = nullptr;
    quint32 m_rng = 20261111u;
    std::vector<Particle> m_particles;
    std::vector<QLineF> m_groups[2][kLevels];
    QImage m_image;  // 轨迹画在这上面，每帧盖一层半透明底色，旧的轨迹慢慢褪掉，就成了拖尾
    QElapsedTimer m_clock;
    double m_scale = 0.0;  // 自动量程：最近见过的最大矢量长度(慢慢回落)
    double m_magnitude = 0.0;  // 现在的矢量：0 ~ 1(除以量程以后)、角度(弧度，屏幕上向右为 0、向上为正)
    double m_angle = 0.0;
    double m_rawLength = 0.0;
    bool m_hasData = false;
};

void ParticleView::respawn(Particle &p, bool anywhere, double dirX, double dirY)
{
    const double w = width(), h = height();
    if (anywhere || (std::abs(dirX) < 1e-3 && std::abs(dirY) < 1e-3)) {
        p.x = float(uniform() * w);
        p.y = float(uniform() * h);
    } else if (uniform() < std::abs(dirX) / (std::abs(dirX) + std::abs(dirY))) {
        // 从上游那条边进来：往右流就从左边撒
        p.x = float(dirX > 0 ? uniform() * w * 0.1 : w - uniform() * w * 0.1);
        p.y = float(uniform() * h);
    } else {
        p.x = float(uniform() * w);
        p.y = float(dirY > 0 ? uniform() * h * 0.1 : h - uniform() * h * 0.1);
    }
    p.life = float(60 + uniform() * 180);
    p.bright = float(0.25 + 0.75 * uniform() * uniform());
    p.spark = uniform() < 0.06;
}

void ParticleView::step()
{
    if (width() < 4 || height() < 4)
        return;
    if (frozen && frozen())
        return;  // 暂停：粒子停在那一刻，跟示波器一起停
    const ScreenStyle::Palette pal = ScreenStyle::palette(this);
    if (m_image.size() != size() * devicePixelRatioF()) {
        m_image = QImage(size() * devicePixelRatioF(), QImage::Format_ARGB32_Premultiplied);
        m_image.setDevicePixelRatio(devicePixelRatioF());
        m_image.fill(pal.background);
    }

    // ---- 读矢量 ----
    const bool hasX = channelX >= 0 && channelX < m_store->count();
    const bool hasY = channelY >= 0 && channelY < m_store->count();
    const float vx = hasX ? m_store->latestValue(channelX) : NAN;
    const float vy = hasY ? m_store->latestValue(channelY) : (channelY < 0 ? 0.0f : NAN);
    m_hasData = std::isfinite(vx) && std::isfinite(vy);
    double dirX = 1.0, dirY = 0.0;
    if (m_hasData) {
        m_rawLength = std::hypot(double(vx), double(vy));
        m_scale = std::max(m_scale * 0.997, m_rawLength);
        m_magnitude = m_scale > 1e-12 ? m_rawLength / m_scale : 0.0;
        // 只有 X：一直往右流，大小看 |X|
        m_angle = channelY < 0 ? 0.0 : std::atan2(double(vy), double(vx));
        dirX = std::cos(m_angle);
        dirY = -std::sin(m_angle);  // 屏幕的 y 往下，矢量的 y 往上
    } else {
        m_magnitude = 0.0;
    }

    const int wanted = std::clamp(count, 100, 6000);
    if (int(m_particles.size()) != wanted) {
        m_particles.resize(size_t(wanted));
        for (Particle &p : m_particles)
            respawn(p, true, dirX, dirY);
    }

    // ---- 旧轨迹褪一层 ----
    QPainter painter(&m_image);
    QColor veil = pal.background;
    veil.setAlphaF(float(std::clamp(0.30 - trail * 0.027, 0.03, 0.3)));
    painter.fillRect(QRectF(0, 0, width(), height()), veil);

    // ---- 粒子往前走一步，画这一小段 ----
    const double t = m_clock.elapsed() / 1000.0;
    const double unit = std::max(width(), height()) / 700.0;  // 控件越大走得越快，看起来一样
    const double speed = (m_hasData ? 0.6 + m_magnitude * 7.0 : 0.35) * unit;
    const double swirl = turbulence / 100.0 * (kPi * 0.55);
    const double baseHeading = std::atan2(dirY, dirX) + (m_hasData ? 0.0 : t * 0.1);
    const double t06 = t * 0.6;
    const double t045 = t * 0.45;
    const double t03 = t * 0.3;
    const double swirlOver3 = swirl / 3.0;
    painter.setRenderHint(QPainter::Antialiasing, false);
    for (int k = 0; k < 2; ++k) {
        for (int l = 0; l < kLevels; ++l)
            m_groups[k][l].clear();
    }
    const double w = width(), h = height();
    for (Particle &p : m_particles) {
        // 湍流：正弦查找表叠三层波形噪声
        const double nSum = fastSin(p.x * 0.011 + t06) + fastSin(p.y * 0.017 - t045)
                            + fastSin((p.x + p.y) * 0.006 + t03);
        const double heading = baseHeading + nSum * swirlOver3;
        const double v = speed * (0.55 + 0.9 * p.bright);
        const float nx = float(p.x + fastCos(heading) * v);
        const float ny = float(p.y + fastSin(heading) * v);
        const int level = std::min(kLevels - 1, int(p.bright * kLevels));
        m_groups[p.spark ? 1 : 0][level].emplace_back(p.x, p.y, nx, ny);
        p.x = nx;
        p.y = ny;
        p.life -= 1.0f;
        if (p.life <= 0 || p.x < -4 || p.y < -4 || p.x > w + 4 || p.y > h + 4)
            respawn(p, p.life <= 0, dirX, dirY);
    }
    const double energy = m_hasData ? 0.35 + 0.65 * m_magnitude : 0.25;
    for (int kind = 0; kind < 2; ++kind) {
        for (int level = 0; level < kLevels; ++level) {
            const std::vector<QLineF> &lines = m_groups[kind][level];
            if (lines.empty())
                continue;
            QColor c = kind ? pal.accent : pal.text;
            const double bright = (level + 0.5) / kLevels;
            c.setAlphaF(float(std::clamp((0.12 + 0.75 * energy) * bright, 0.04, 1.0)));
            painter.setPen(QPen(c, kind ? 1.4 : 1.0));
            painter.drawLines(lines.data(), int(lines.size()));
        }
    }
    painter.end();
    update();
}

void ParticleView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const ScreenStyle::Palette pal = ScreenStyle::palette(this);
    if (m_image.isNull())
        painter.fillRect(rect(), pal.background);
    else
        painter.drawImage(0, 0, m_image);
    painter.setRenderHint(QPainter::Antialiasing);

    // 右上角小罗盘：一圈细线，指针朝矢量方向、长短是大小；下面写大小和角度
    const double r = std::clamp(std::min(width(), height()) * 0.09, 14.0, 34.0);
    const QPointF c(width() - r - 14, r + 14);
    // 先垫一块底色，罗盘压在粒子上也看得清
    QColor plate = pal.background;
    plate.setAlphaF(0.85f);
    painter.setPen(Qt::NoPen);
    painter.setBrush(plate);
    painter.drawEllipse(c, r + 3, r + 3);
    painter.setPen(QPen(pal.dim, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(c, r, r);
    for (int i = 0; i < 4; ++i) {
        const double a = i * kPi / 2;
        painter.drawLine(c + QPointF(std::cos(a), std::sin(a)) * (r - 3), c + QPointF(std::cos(a), std::sin(a)) * r);
    }
    const QFont small = ScreenStyle::font(10, true);
    painter.setFont(small);
    if (m_hasData) {
        const QPointF tip = c + QPointF(std::cos(m_angle), -std::sin(m_angle)) * (r - 4) * std::max(0.15, m_magnitude);
        painter.setPen(QPen(pal.accent, 2.0));
        painter.drawLine(c, tip);
        const double degrees = std::fmod(m_angle * 180.0 / kPi + 360.0, 360.0);
        const QString text = channelY < 0 ? QStringLiteral("|v| %1").arg(m_rawLength, 0, 'g', 4)
                                          : QStringLiteral("|v| %1  ∠%2°").arg(m_rawLength, 0, 'g', 4).arg(degrees, 0, 'f', 0);
        // 右边跟罗盘对齐，底下垫一条底色
        const QFontMetricsF metrics(small);
        const QRectF label(width() - 14 - metrics.horizontalAdvance(text) - 8, c.y() + r + 6,
                           metrics.horizontalAdvance(text) + 8, metrics.height() + 2);
        painter.fillRect(label, plate);
        painter.setPen(pal.text);
        painter.drawText(label, Qt::AlignCenter, text);
    } else {
        painter.setPen(pal.dim);
        painter.drawText(QRectF(10, height() - 22, width() - 20, 16), Qt::AlignLeft | Qt::AlignVCenter,
                         tr("等数据… 右键「设置…」选 X / Y 通道"));
    }
}

// ---------- 控件 ----------

ParticleTile::ParticleTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new ParticleView(store, this))
{
    m_view->frozen = [this] { return isTimeFrozen(); };
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("粒子顺着 (X, Y) 矢量流动：方向是流向，大小是流速和亮度。可右键「设置…」选择通道"));
}

void ParticleTile::channelRemoved(int index)
{
    m_view->channelX = afterRemoval(m_view->channelX, index, m_view->channelX);
    if (m_view->channelY >= 0)
        m_view->channelY = afterRemoval(m_view->channelY, index, -1);
}

void ParticleTile::channelInserted(int index)
{
    m_view->channelX = afterInsertion(m_view->channelX, index);
    if (m_view->channelY >= 0)
        m_view->channelY = afterInsertion(m_view->channelY, index);
}

void ParticleTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("粒子流设置"));
    auto channelBox = [&](int current, bool allowNone) {
        auto *box = new QComboBox(&dialog);
        if (allowNone)
            box->addItem(tr("不使用(仅沿 X 轴流动)"), -1);
        const int n = qMax(m_store->count(), current + 1);
        for (int i = 0; i < n; ++i)
            box->addItem(i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i), i);
        box->setCurrentIndex(qMax(0, box->findData(current)));
        return box;
    };
    QComboBox *xBox = channelBox(m_view->channelX, false);
    QComboBox *yBox = channelBox(m_view->channelY, true);
    auto *count = new QSpinBox(&dialog);
    count->setRange(100, 6000);
    count->setSingleStep(100);
    count->setValue(m_view->count);
    auto *trail = new QSpinBox(&dialog);
    trail->setRange(1, 10);
    trail->setValue(m_view->trail);
    trail->setToolTip(tr("越大拖尾越长"));
    auto *turbulence = new QSpinBox(&dialog);
    turbulence->setRange(0, 100);
    turbulence->setSuffix(QStringLiteral(" %"));
    turbulence->setValue(m_view->turbulence);
    turbulence->setToolTip(tr("流线弯曲的程度，0 是笔直的"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(tr("粒子数量"), count);
    form->addRow(tr("拖尾"), trail);
    form->addRow(tr("湍流"), turbulence);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    m_view->channelX = xBox->currentData().toInt();
    m_view->channelY = yBox->currentData().toInt();
    m_view->count = count->value();
    m_view->trail = trail->value();
    m_view->turbulence = turbulence->value();
}

// 保存：{"x": 0, "y": 1, "count": 1800, "trail": 6, "turbulence": 35}，y 是 -1 表示不用
QJsonObject ParticleTile::saveSettings() const
{
    return {{"x", m_view->channelX},       {"y", m_view->channelY},       {"count", m_view->count},
            {"trail", m_view->trail},      {"turbulence", m_view->turbulence}};
}

void ParticleTile::loadSettings(const QJsonObject &settings)
{
    m_view->channelX = qMax(0, settings.value("x").toInt(0));
    m_view->channelY = qMax(-1, settings.value("y").toInt(1));
    m_view->count = qBound(100, settings.value("count").toInt(1800), 6000);
    m_view->trail = qBound(1, settings.value("trail").toInt(6), 10);
    m_view->turbulence = qBound(0, settings.value("turbulence").toInt(35), 100);
}
