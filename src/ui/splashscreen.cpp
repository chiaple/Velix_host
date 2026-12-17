#include "ui/splashscreen.h"

#include <QConicalGradient>
#include <QCoreApplication>
#include <QEasingCurve>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QtMath>

#include "ui/theme.h"

namespace {

constexpr int kFieldWidth = 390;     // 一体化主视觉区域逻辑宽度
constexpr int kFieldHeight = 116;    // 一体化主视觉区域逻辑高度
constexpr int kWindowFadeInMs = 380; // 1. 主窗口柔和淡入（与原版一致的 InOutQuad 曲线；循环预览第 2 轮起为背景淡回）
constexpr int kWaveScanMs = 1000;    // 2. 激光扫描幕 + 核心示波器波形 + 融合频谱/总线/联动节点同步激活
constexpr int kBeamTextMs = 860;     // 3. 锁定冲击波 + 脉冲光束线 + 品牌高光扫光收束
constexpr int kHoldMs = 430;         // 4. 完整画面动态呼吸停留
constexpr int kFadeOutMs = 480;      // 5. 整体轻浮淡出露出工作台
constexpr int kSkipFadeOutMs = 160;  // 单击跳过快速淡出
constexpr int kTotalMs = kWindowFadeInMs + kWaveScanMs + kBeamTextMs + kHoldMs + kFadeOutMs;

qreal ease(QEasingCurve::Type type, qreal t)
{
    return QEasingCurve(type).valueForProgress(qBound(0.0, t, 1.0));
}

// 从主题主色动态推导邻近电光副色（深色下高亮冰青、浅色下深海青），适配任意主题色且无硬编码
QColor deriveCompanionAccent(const QColor &accent, bool isLight)
{
    float h = 0.0f, s = 0.0f, v = 0.0f;
    accent.getHsvF(&h, &s, &v);
    if (h < 0.0f)
        h = 0.54f;
    h = std::fmod(h - 0.085f + 1.0f, 1.0f);
    if (isLight) {
        s = qBound(0.70f, s * 1.08f, 0.96f);
        v = qBound(0.54f, v * 0.82f, 0.72f);
    } else {
        s = qBound(0.55f, s * 1.05f, 0.95f);
        v = qBound(0.78f, v * 1.08f, 1.0f);
    }
    return QColor::fromHsvF(h, s, v);
}

// 预生成带 Interleaved Gradient Noise 抖动的高斯柔光贴图，消除暗底下的 8-bit 同心圆环色带
QPixmap makeGlowSprite(const QColor &color, int size = 256)
{
    QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
    const double half = (size - 1) * 0.5;
    const double rBase = color.redF();
    const double gBase = color.greenF();
    const double bBase = color.blueF();

    for (int y = 0; y < size; ++y) {
        auto *row = reinterpret_cast<QRgb *>(img.scanLine(y));
        const double dy = (y - half) / half;
        for (int x = 0; x < size; ++x) {
            const double dx = (x - half) / half;
            const double r2 = dx * dx + dy * dy;
            if (r2 >= 1.0) {
                row[x] = 0;
                continue;
            }
            const double edge = 1.0 - r2;
            const double falloff = std::exp(-4.5 * r2) * edge * edge;
            const double noise = std::fmod(52.9829189 * std::fmod(0.06711056 * x + 0.00583715 * y, 1.0), 1.0) - 0.5;
            const auto toByte = [noise](double v) -> int {
                return qBound(0, int(std::floor(v * 255.0 + noise + 0.5)), 255);
            };
            const int a = toByte(falloff);
            const double pm = a / 255.0;
            row[x] = qRgba(toByte(rBase * pm), toByte(gBase * pm), toByte(bBase * pm), a);
        }
    }
    return QPixmap::fromImage(img);
}

void paintGlowSprite(QPainter &painter, const QPixmap &sprite, const QPointF &center, qreal radius, qreal alpha)
{
    if (alpha <= 0.001 || radius <= 1.0 || sprite.isNull())
        return;
    painter.save();
    painter.setOpacity(qBound(0.0, alpha, 1.0));
    painter.drawPixmap(QRectF(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0),
                       sprite, QRectF(sprite.rect()));
    painter.restore();
}

// 绘制精密光学十字星芒（深色用白热芯，浅色用高饱和芯色保证清晰度）
void paintStarFlare(QPainter &painter, const QPointF &center, qreal armH, qreal armV,
                    const QColor &tint, const QColor &coreColor, qreal alpha)
{
    if (alpha <= 0.01)
        return;
    painter.save();
    QColor edge = tint; edge.setAlphaF(0.0);
    QColor core = coreColor; core.setAlphaF(0.92 * qBound(0.0, alpha, 1.0));

    QLinearGradient gh(center.x() - armH, center.y(), center.x() + armH, center.y());
    gh.setColorAt(0.0, edge);
    gh.setColorAt(0.5, core);
    gh.setColorAt(1.0, edge);
    painter.setPen(QPen(QBrush(gh), 1.4, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(center.x() - armH, center.y()), QPointF(center.x() + armH, center.y()));

    QLinearGradient gv(center.x(), center.y() - armV, center.x(), center.y() + armV);
    gv.setColorAt(0.0, edge);
    gv.setColorAt(0.5, core);
    gv.setColorAt(1.0, edge);
    painter.setPen(QPen(QBrush(gv), 1.1, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(center.x(), center.y() - armV), QPointF(center.x(), center.y() + armV));
    painter.restore();
}

// 绘制极简四角 AI 星芒（凹曲线菱星，融入中心分析节点体现 AI 助手能力）
void paintAiSparkle(QPainter &painter, const QPointF &center, qreal radius,
                    const QColor &tint, const QColor &fillColor, bool isLight, qreal alpha)
{
    if (alpha <= 0.01 || radius <= 0.5)
        return;
    painter.save();
    QPainterPath star;
    const qreal cx = center.x();
    const qreal cy = center.y();
    const qreal inner = radius * 0.18;
    star.moveTo(cx, cy - radius);
    star.quadTo(cx + inner, cy - inner, cx + radius, cy);
    star.quadTo(cx + inner, cy + inner, cx, cy + radius);
    star.quadTo(cx - inner, cy + inner, cx - radius, cy);
    star.quadTo(cx - inner, cy - inner, cx, cy - radius);
    star.closeSubpath();

    const qreal clamped = qBound(0.0, alpha, 1.0);
    QColor glow = tint;
    glow.setAlphaF((isLight ? 0.55 : 0.45) * clamped);
    QColor fill = fillColor;
    fill.setAlphaF(0.94 * clamped);
    painter.setPen(QPen(glow, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(fill);
    painter.drawPath(star);
    if (isLight) {
        // 浅色下在星芒中心点一粒极小高光，保留晶体通透感
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255, 255, 255, qRound(200 * clamped)));
        painter.drawEllipse(center, radius * 0.17, radius * 0.17);
    }
    painter.restore();
}

// 合成两条贴近真实调试示波器的多通道波形（基波 + 谐波包络）
qreal primaryWaveY(qreal u, qreal phase)
{
    const qreal env = qSin(u * M_PI);
    const qreal envSmooth = 0.22 + 0.78 * env;
    return envSmooth * (0.62 * qSin(u * 4.4 * M_PI - phase) + 0.28 * qSin(u * 9.2 * M_PI - phase * 1.7));
}

qreal secondaryWaveY(qreal u, qreal phase)
{
    const qreal env = qSin(u * M_PI);
    const qreal envSmooth = 0.20 + 0.80 * env;
    return envSmooth * (0.46 * qCos(u * 3.8 * M_PI - phase * 0.85 + 0.9)
                        - 0.20 * qSin(u * 7.6 * M_PI - phase * 1.4));
}

QBrush edgeFadedStroke(const QColor &color, qreal x0, qreal width, qreal alpha)
{
    QLinearGradient grad(x0, 0.0, x0 + width, 0.0);
    QColor edge = color;
    edge.setAlphaF(0.0);
    QColor mid = color;
    mid.setAlphaF(qBound(0.0, alpha, 1.0));
    grad.setColorAt(0.0, edge);
    grad.setColorAt(0.14, mid);
    grad.setColorAt(0.86, mid);
    grad.setColorAt(1.0, edge);
    return QBrush(grad);
}

QPointF quadBezier(const QPointF &p0, const QPointF &p1, const QPointF &p2, qreal t)
{
    const qreal it = 1.0 - t;
    return p0 * (it * it) + p1 * (2.0 * it * t) + p2 * (t * t);
}

// 确定性微光粒子参数（零堆分配，60/120fps 稳定顺滑）
qreal hash01(int n)
{
    const double s = std::sin(n * 127.1 + 311.7) * 43758.5453;
    return s - std::floor(s);
}

} // namespace

SplashScreen::SplashScreen(QWidget *parent)
    : QWidget(parent)
    , m_timer(new QTimer(this))
{
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("单击跳过"));
    setAttribute(Qt::WA_NoSystemBackground);
    setMouseTracking(true);

    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(8); // ~120fps，配合高刷屏丝滑过渡
    connect(m_timer, &QTimer::timeout, this, &SplashScreen::tick);
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this]() {
        rebuildPaletteResources();
        update();
    });
}

void SplashScreen::rebuildPaletteResources()
{
    const QColor bg = Theme::color(QStringLiteral("windowBg"));
    const bool isLight = bg.lightnessF() > 0.5;
    const QColor accent = Theme::color(QStringLiteral("accent"));
    m_accent2 = deriveCompanionAccent(accent, isLight);
    m_glowSprite = makeGlowSprite(accent);
    m_glowSprite2 = makeGlowSprite(m_accent2);
}

void SplashScreen::setLoop(bool loop)
{
    m_loopPreview = loop;
    setToolTip(m_loopPreview ? tr("单击重播") : tr("单击跳过"));
}

void SplashScreen::play(QWidget *mainWindow)
{
    m_mainWindow = mainWindow;
    if (!m_mainWindow) {
        deleteLater();
        return;
    }

    setParent(m_mainWindow);
    m_mainWindow->installEventFilter(this);

    rebuildPaletteResources();

    const QByteArray envLoop = qgetenv("VELIX_SPLASH_LOOP");
    if (!envLoop.isEmpty())
        setLoop(envLoop != "0");
    m_loopCycle = 0;

    m_targetWindowOpacity = m_mainWindow->windowOpacity();
#ifndef __EMSCRIPTEN__
    m_mainWindow->setWindowOpacity(0.0);
#endif
    m_mainWindow->show();

    setGeometry(m_mainWindow->rect());
    show();
    raise();

    // 等主窗口首次创建与首帧布局在事件循环落定后再启动计时，
    // 避免系统初始化耗时吃掉前几百毫秒，确保主窗口完整呈现 0 -> 1 的柔和淡入
    m_clockStarted = false;
    QTimer::singleShot(0, this, [this]() {
        if (!m_finished)
            m_timer->start();
    });
}

void SplashScreen::resetCycleState()
{
    m_overlayOpacity = 0.0;
    m_waveOpacity = 0.0;
    m_waveReveal = 0.0;
    m_waveOffsetY = 12.0;
    m_spectrumOpacity = 0.0;
    m_busOpacity = 0.0;
    m_nodesOpacity = 0.0;
    m_beamProgress = 0.0;
    m_textOpacity = 0.0;
    m_textOffsetY = 8.0;
    m_clockStarted = true;
    m_clock.restart();
}

void SplashScreen::tick()
{
    if (m_finished)
        return;

    if (!m_clockStarted) {
        m_clockStarted = true;
        m_clock.start();
#ifndef __EMSCRIPTEN__
        if (m_mainWindow && m_loopCycle == 0)
            m_mainWindow->setWindowOpacity(0.0);
#endif
        update();
        return;
    }

    m_pointerSmooth += (m_pointerTarget - m_pointerSmooth) * 0.14;

    const qint64 elapsed = m_clock.elapsed();
    if (m_skipping) {
        const qreal t = qreal(elapsed - m_skipStartMs) / kSkipFadeOutMs;
        const qreal k = 1.0 - ease(QEasingCurve::OutQuad, t);
        m_overlayOpacity = m_skipStartOverlay * k;
        m_waveOpacity = m_skipStartWave * k;
        m_spectrumOpacity = m_skipStartWave * k;
        m_busOpacity = m_skipStartWave * k;
        m_nodesOpacity = m_skipStartWave * k;
        m_textOpacity = m_skipStartText * k;
        update();
        if (t >= 1.0)
            finish();
        return;
    }

    m_glowProgress = ease(QEasingCurve::InOutSine, qreal(elapsed) / kTotalMs);
    m_wavePhase = qreal(elapsed) * 0.0033;

    // 1. 首轮主窗口按原版 InOutQuad 曲线柔和淡入；循环预览后续轮次平滑淡回遮罩
    const qreal winT = ease(QEasingCurve::InOutQuad, qreal(elapsed) / kWindowFadeInMs);
    if (m_loopCycle == 0) {
#ifndef __EMSCRIPTEN__
        if (m_mainWindow)
            m_mainWindow->setWindowOpacity(m_targetWindowOpacity * winT);
#endif
    } else {
        m_overlayOpacity = winT;
    }

    // 2. 一体化主视觉入场：激光扫描幕推进核心波形，同时激活 FFT 频谱、通信总线脉冲与联动节点
    const qint64 tScanStart = kWindowFadeInMs;
    if (elapsed >= tScanStart) {
        const qint64 scanElapsed = elapsed - tScanStart;
        const qreal p = ease(QEasingCurve::OutCubic, qreal(scanElapsed) / kWaveScanMs);
        m_waveOpacity = ease(QEasingCurve::OutCubic, qreal(scanElapsed) / 360.0);
        m_waveReveal = p;
        m_waveOffsetY = 12.0 * (1.0 - p);
        m_spectrumOpacity = ease(QEasingCurve::OutCubic, qreal(scanElapsed - 100) / 500.0);
        m_busOpacity = ease(QEasingCurve::OutCubic, qreal(scanElapsed - 140) / 480.0);
        m_nodesOpacity = ease(QEasingCurve::OutCubic, qreal(scanElapsed - 240) / 520.0);
    }

    // 3. 脉冲光束线 + VELIX 品牌字样收束
    const qint64 tBeamStart = tScanStart + qRound(kWaveScanMs * 0.54);
    if (elapsed >= tBeamStart) {
        const qint64 beamElapsed = elapsed - tBeamStart;
        m_beamProgress = ease(QEasingCurve::OutCubic, qreal(beamElapsed) / 700.0);
        const qreal tp = ease(QEasingCurve::OutCubic, qreal(beamElapsed - 120) / 440.0);
        m_textOpacity = tp;
        m_textOffsetY = 8.0 * (1.0 - tp);
    }

    // 4. 停留后整体轻浮淡出露出工作台
    const qint64 tFadeStart = kWindowFadeInMs + kWaveScanMs + kBeamTextMs + kHoldMs;
    if (elapsed >= tFadeStart) {
        const qreal fp = ease(QEasingCurve::InOutQuad, qreal(elapsed - tFadeStart) / kFadeOutMs);
        const qreal fade = 1.0 - fp;
        m_overlayOpacity = fade;
        m_waveOpacity = fade;
        m_spectrumOpacity = fade;
        m_busOpacity = fade;
        m_nodesOpacity = fade;
        m_textOpacity = 1.0 - qMin(1.0, fp / 0.85);
        m_waveOffsetY = -8.0 * fp;
        if (elapsed >= kTotalMs) {
            if (m_loopPreview) {
                ++m_loopCycle;
                resetCycleState();
                update();
                return;
            }
            finish();
            return;
        }
    }

    update();
}

bool SplashScreen::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_mainWindow && event->type() == QEvent::Resize) {
        setGeometry(m_mainWindow->rect());
        raise();
    }
    return QWidget::eventFilter(watched, event);
}

void SplashScreen::mouseMoveEvent(QMouseEvent *event)
{
    const qreal hw = qMax(1.0, width() * 0.5);
    const qreal hh = qMax(1.0, height() * 0.5);
    m_pointerTarget = QPointF(qBound(-1.0, (event->position().x() - hw) / hw, 1.0),
                              qBound(-1.0, (event->position().y() - hh) / hh, 1.0));
}

void SplashScreen::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const qreal overlay = qBound(0.0, m_overlayOpacity, 1.0);
    const QColor windowBg = Theme::color(QStringLiteral("windowBg"));
    const bool isLight = windowBg.lightnessF() > 0.5;
    const QColor accent = Theme::color(QStringLiteral("accent"));
    const QColor accent2 = m_accent2.isValid() ? m_accent2 : accent;
    const QColor border = Theme::color(QStringLiteral("border"));
    const QColor strongBorder = Theme::color(QStringLiteral("strongBorder"));
    const QColor text = Theme::color(QStringLiteral("text"));
    const QColor muted = Theme::color(QStringLiteral("mutedText"));
    // 深色底用纯白作为高光芯；浅色底改用深邃饱和主题色作为锐利芯色，避免白底泛白看不清
    const QColor coreColor = isLight ? accent.darker(128) : QColor(255, 255, 255);
    const QColor dotBase = isLight ? strongBorder : border;
    const QColor axisBase = isLight ? strongBorder : border;

    const qreal cx = width() * 0.5;
    const qreal cy = height() * 0.5;
    const QPointF parallax(m_pointerSmooth.x() * 32.0, m_pointerSmooth.y() * 22.0);

    // 排版几何计算（先算出扫描前沿 X，供背景点阵能量响应使用）
    const QString version = QCoreApplication::applicationVersion().trimmed();
    const QString titleText = QStringLiteral("VELIX");
    const QString verText = version.isEmpty() ? QString() : QStringLiteral("v%1").arg(version);

    QFont titleFont = painter.font();
    titleFont.setPointSizeF(19.5);
    titleFont.setWeight(QFont::DemiBold);
    titleFont.setLetterSpacing(QFont::AbsoluteSpacing, 5.0);
    const int titleH = QFontMetrics(titleFont).height();

    QFont verFont = painter.font();
    verFont.setPointSizeF(10.5);
    verFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
    const int verH = verText.isEmpty() ? 0 : QFontMetrics(verFont).height();

    const int beamGap = 11;
    const int textGap = 10;
    const int verGap = 2;
    const int totalH = kFieldHeight + beamGap + 2 + textGap + titleH + (verH > 0 ? verGap + verH : 0);
    const qreal baseY = (height() - totalH) * 0.5;
    const qreal fieldW = qMin<qreal>(kFieldWidth, width() - 64.0);
    const qreal fieldX = (width() - fieldW) * 0.5;
    const qreal centerY = baseY + kFieldHeight * 0.5 + m_waveOffsetY;
    const qreal scanFrontX = fieldX + fieldW * m_waveReveal;
    const qreal waveAlpha = qBound(0.0, m_waveOpacity, 1.0);

    // ---- 底层氛围：双色高斯抖动星云光球 + 扫描能量响应坐标点阵 ----
    if (overlay > 0.0) {
        QColor bg = windowBg;
        bg.setAlphaF(bg.alphaF() * overlay);
        painter.fillRect(rect(), bg);

        const qreal minDim = qMin(width(), height());
        const qreal phase = m_glowProgress * M_PI;
        const QPointF orbA(cx - 88.0 + 96.0 * qCos(phase) + parallax.x(),
                           cy - 46.0 + 34.0 * qSin(phase * 1.3) + parallax.y());
        const QPointF orbB(cx + 88.0 - 86.0 * qCos(phase * 0.9) - parallax.x() * 0.65,
                           cy + 50.0 - 30.0 * qSin(phase * 1.1) - parallax.y() * 0.65);
        const qreal breathe = 0.82 + 0.18 * qSin(phase * 1.6);
        paintGlowSprite(painter, m_glowSprite, orbA, minDim * 0.44, (isLight ? 0.22 : 0.19) * overlay * breathe);
        paintGlowSprite(painter, m_glowSprite2, orbB, minDim * 0.37, (isLight ? 0.16 : 0.14) * overlay * breathe);

        // 精密坐标点阵：激光扫描前沿经过时点亮波纹余辉
        const qreal dotSpacing = 24.0;
        const qreal dotRadiusMax = minDim * 0.33;
        if (dotRadiusMax > 60.0) {
            painter.save();
            painter.setPen(Qt::NoPen);
            const int cols = int(dotRadiusMax / dotSpacing);
            const int rows = int(dotRadiusMax / dotSpacing);
            const bool scanActive = (waveAlpha > 0.02 && m_waveReveal > 0.01 && m_waveReveal < 0.995);
            for (int r = -rows; r <= rows; ++r) {
                for (int c = -cols; c <= cols; ++c) {
                    const qreal dx = c * dotSpacing;
                    const qreal dy = r * dotSpacing;
                    const qreal dist = std::hypot(dx, dy) / dotRadiusMax;
                    if (dist >= 1.0)
                        continue;
                    const qreal px = cx + dx + parallax.x() * 0.15;
                    const qreal py = cy + dy + parallax.y() * 0.15;
                    const qreal fade = (1.0 - dist) * (1.0 - dist);

                    qreal excite = 0.0;
                    if (scanActive) {
                        const qreal dScan = qAbs(px - scanFrontX);
                        if (dScan < 44.0)
                            excite = (1.0 - dScan / 44.0) * waveAlpha;
                    }
                    if (excite > 0.05) {
                        QColor dc = isLight ? accent : accent2;
                        dc.setAlphaF(qMin(1.0, ((isLight ? 0.28 : 0.20) + 0.55 * excite) * fade * overlay));
                        painter.setBrush(dc);
                        const qreal rad = 1.0 + 0.9 * excite;
                        painter.drawEllipse(QPointF(px, py), rad, rad);
                    } else {
                        QColor dc = dotBase;
                        dc.setAlphaF((isLight ? 0.42 : 0.24) * fade * overlay);
                        painter.setBrush(dc);
                        painter.drawEllipse(QPointF(px, py), 1.0, 1.0);
                    }
                }
            }
            painter.restore();
        }
    }

    if (waveAlpha <= 0.0 && m_textOpacity <= 0.0)
        return;

    // ---- 精密仪表刻度环 + 微倾 3D 姿态轨道（呼应工作台仪表控件与 3D 姿态/电机可视化） ----
    if (waveAlpha > 0.01) {
        painter.save();
        const QPointF hudCenter(cx + parallax.x() * 0.32, centerY + parallax.y() * 0.25);
        const qreal hudScale = 0.92 + 0.08 * ease(QEasingCurve::OutCubic, m_waveReveal);
        const qreal rxOuter = fieldW * 0.46 * hudScale;
        const qreal ryOuter = rxOuter * 0.56;
        const qreal rxInner = fieldW * 0.37 * hudScale;
        const qreal ryInner = rxInner * 0.52;
        const qreal rotA = m_wavePhase * 8.0;
        const qreal rotB = -m_wavePhase * 15.0;

        // 外环：精密仪表刻度弧（上下对称主弧 + 放射状微刻度 + 游动指针光点）
        QColor ringA = accent;
        ringA.setAlphaF((isLight ? 0.28 : 0.20) * waveAlpha);
        painter.setPen(QPen(ringA, 1.1, Qt::SolidLine, Qt::RoundCap));
        painter.setBrush(Qt::NoBrush);
        const QRectF rectOuter(hudCenter.x() - rxOuter, hudCenter.y() - ryOuter, rxOuter * 2.0, ryOuter * 2.0);
        painter.drawArc(rectOuter, qRound((42.0 + rotA) * 16.0), qRound(96.0 * 16.0));
        painter.drawArc(rectOuter, qRound((222.0 + rotA) * 16.0), qRound(96.0 * 16.0));

        // 沿上下仪表弧绘制细密精密刻度
        for (int arcIdx = 0; arcIdx < 2; ++arcIdx) {
            const qreal startDeg = (arcIdx == 0 ? 48.0 : 228.0) + rotA;
            constexpr int kTicks = 13;
            for (int t = 0; t < kTicks; ++t) {
                const qreal deg = startDeg + (84.0 * t) / (kTicks - 1);
                const qreal rad = qDegreesToRadians(deg);
                const bool major = (t % 4 == 0);
                const qreal len = major ? 5.5 : 3.0;
                const qreal c = qCos(rad);
                const qreal s = -qSin(rad); // Qt 角度逆时针为正，y 向下为正
                const QPointF p1(hudCenter.x() + rxOuter * c, hudCenter.y() + ryOuter * s);
                const QPointF p2(hudCenter.x() + (rxOuter + len) * c, hudCenter.y() + (ryOuter + len * 0.65) * s);
                QColor tc = major ? accent2 : accent;
                tc.setAlphaF((major ? (isLight ? 0.48 : 0.36) : (isLight ? 0.26 : 0.18)) * waveAlpha);
                painter.setPen(QPen(tc, major ? 1.1 : 0.9, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(p1, p2);
            }
        }

        // 上仪表弧轻微摆动的指针光点
        const qreal needleDeg = 90.0 + rotA + 28.0 * qSin(m_wavePhase * 0.9);
        const qreal needleRad = qDegreesToRadians(needleDeg);
        const QPointF needlePt(hudCenter.x() + rxOuter * qCos(needleRad),
                               hudCenter.y() - ryOuter * qSin(needleRad));
        paintGlowSprite(painter, m_glowSprite2, needlePt, 9.0, (isLight ? 0.42 : 0.55) * waveAlpha);
        painter.setPen(Qt::NoPen);
        QColor needleCore = coreColor;
        needleCore.setAlphaF(0.90 * waveAlpha);
        painter.setBrush(needleCore);
        painter.drawEllipse(needlePt, 1.6, 1.6);

        // 内环：微倾 3D 姿态空间轨道（轻微俯仰倾角 + 反向缓旋虚线弧，体现 3D 空间/转子姿态）
        painter.translate(hudCenter);
        painter.rotate(-8.5);
        QColor ringB = accent2;
        ringB.setAlphaF((isLight ? 0.26 : 0.18) * waveAlpha);
        QPen penB(ringB, 1.0, Qt::DashLine, Qt::RoundCap);
        penB.setDashPattern({3.0, 5.0});
        painter.setPen(penB);
        painter.setBrush(Qt::NoBrush);
        const QRectF rectInner(-rxInner, -ryInner, rxInner * 2.0, ryInner * 2.0);
        painter.drawArc(rectInner, qRound((18.0 + rotB) * 16.0), qRound(110.0 * 16.0));
        painter.drawArc(rectInner, qRound((198.0 + rotB) * 16.0), qRound(110.0 * 16.0));
        painter.restore();

        // 漂浮微光尘埃粒子（55% 视差，轻盈悬浮感）
        painter.save();
        painter.setPen(Qt::NoPen);
        constexpr int kParticles = 22;
        for (int i = 0; i < kParticles; ++i) {
            const qreal bx = (hash01(i * 3 + 1) - 0.5) * fieldW * 1.38;
            const qreal by = (hash01(i * 3 + 2) - 0.5) * kFieldHeight * 1.95;
            const qreal speed = 0.45 + 0.75 * hash01(i * 3 + 3);
            const qreal driftY = std::fmod(m_wavePhase * 11.0 * speed + i * 17.0, 42.0) - 21.0;
            const qreal driftX = qSin(m_wavePhase * 0.8 * speed + i) * 6.0;
            const qreal twinkle = 0.25 + 0.75 * qAbs(qSin(m_wavePhase * 1.4 * speed + i * 2.1));
            const QPointF pt(cx + bx + driftX + parallax.x() * 0.52,
                             centerY + by - driftY + parallax.y() * 0.42);
            const qreal pa = (isLight ? 0.46 : 0.42) * twinkle * waveAlpha * m_waveReveal;
            if (pa <= 0.01)
                continue;
            QColor pc = (i % 3 == 0) ? coreColor : ((i % 2 == 0) ? accent : accent2);
            pc.setAlphaF(pa);
            painter.setBrush(pc);
            const qreal pr = (i % 4 == 0) ? 1.55 : 1.05;
            painter.drawEllipse(pt, pr, pr);
        }
        painter.restore();
    }

    // ---- 一体化主视觉域：示波器（最核心） + FFT 频谱与峰值点 + 通信总线 + 自动化/AI 联动节点 + 激光扫描幕 ----
    if (waveAlpha > 0.0 && m_waveReveal > 0.005) {
        const qreal amp = kFieldHeight * 0.41;

        // 中心双色叠层主柔光
        paintGlowSprite(painter, m_glowSprite, QPointF(cx - 26.0, centerY), fieldW * 0.42, 0.16 * waveAlpha);
        paintGlowSprite(painter, m_glowSprite2, QPointF(cx + 34.0, centerY - 4.0), fieldW * 0.34, 0.11 * waveAlpha);

        // [融合层 1 · 信号分析 FFT 频谱 + 浮动峰值保持点]
        const qreal specAlpha = qBound(0.0, m_spectrumOpacity, 1.0) * waveAlpha;
        if (specAlpha > 0.01) {
            constexpr int kBars = 31;
            const qreal inset = fieldW * 0.065;
            const qreal usableW = fieldW - inset * 2.0;
            const qreal step = usableW / (kBars - 1);
            const qreal barW = 2.6;
            painter.save();
            painter.setPen(Qt::NoPen);
            for (int i = 0; i < kBars; ++i) {
                const qreal u = qreal(i) / (kBars - 1);
                if (u > m_waveReveal + 0.02)
                    continue;
                const qreal revealBar = qBound(0.0, (m_waveReveal - u + 0.06) / 0.10, 1.0);
                const qreal edgeEnv = qSin(u * M_PI);
                const qreal bell = edgeEnv * edgeEnv;
                const qreal energy = 0.34 + 0.66 * qAbs(qSin(m_wavePhase * (0.95 + (i % 5) * 0.17) + i * 0.64));
                const qreal upH = qMax(3.0, amp * 0.78 * bell * energy);
                const qreal downH = upH * 0.36;
                const qreal x = fieldX + inset + i * step - barW * 0.5;

                QLinearGradient upGrad(x, centerY, x, centerY - upH);
                QColor baseC = accent; baseC.setAlphaF((isLight ? 0.06 : 0.04) * specAlpha * revealBar);
                QColor peakC = (i % 3 == 0) ? accent2 : accent;
                peakC.setAlphaF(((isLight ? 0.24 : 0.18) + (isLight ? 0.18 : 0.15) * bell) * specAlpha * revealBar);
                upGrad.setColorAt(0.0, baseC);
                upGrad.setColorAt(1.0, peakC);
                painter.setBrush(upGrad);
                painter.drawRoundedRect(QRectF(x, centerY - upH, barW, upH), barW * 0.5, barW * 0.5);

                // 浮动峰值保持亮点（专业频谱仪特征细节）
                const qreal peakY = centerY - upH - 3.5 - 1.5 * qAbs(qSin(m_wavePhase * 0.7 + i));
                QColor capC = accent2;
                capC.setAlphaF(((isLight ? 0.48 : 0.35) + 0.40 * bell) * specAlpha * revealBar);
                painter.setBrush(capC);
                painter.drawRoundedRect(QRectF(x, peakY, barW, 1.8), 0.9, 0.9);

                // 轴线下微弱倒影
                QColor mirrorC = muted;
                mirrorC.setAlphaF((isLight ? 0.14 : 0.11) * bell * specAlpha * revealBar);
                painter.setBrush(mirrorC);
                painter.drawRoundedRect(QRectF(x, centerY + 1.5, barW, downH), barW * 0.5, barW * 0.5);
            }
            painter.restore();
        }

        // [基准轴与细刻度]
        painter.setPen(QPen(edgeFadedStroke(axisBase, fieldX, fieldW, (isLight ? 0.70 : 0.44) * waveAlpha), 1.0));
        painter.drawLine(QPointF(fieldX, centerY), QPointF(fieldX + fieldW, centerY));
        for (int i = 1; i < 10; ++i) {
            const qreal tx = fieldX + fieldW * (i / 10.0);
            const qreal edgeFade = qSin((i / 10.0) * M_PI);
            QColor tick = axisBase;
            tick.setAlphaF((isLight ? 0.48 : 0.28) * waveAlpha * edgeFade);
            painter.setPen(QPen(tick, 1.0));
            painter.drawLine(QPointF(tx, centerY - 3.5), QPointF(tx, centerY + 3.5));
        }

        // [融合层 2 · 多源通信双工高速帧流]：沿零位总线双向穿梭的尾迹数据包光弹
        const qreal busAlpha = qBound(0.0, m_busOpacity, 1.0) * waveAlpha;
        if (busAlpha > 0.01) {
            painter.save();
            painter.setPen(Qt::NoPen);
            constexpr int kPackets = 4;
            for (int k = 0; k < kPackets; ++k) {
                const qreal pTx = std::fmod(m_wavePhase * 0.22 + qreal(k) / kPackets, 1.0);
                if (pTx <= m_waveReveal) {
                    const qreal len = 20.0;
                    const qreal xTx = fieldX + pTx * (fieldW - len);
                    const qreal fade = qSin(pTx * M_PI);
                    QLinearGradient gTx(xTx, centerY, xTx + len, centerY);
                    QColor tail = accent; tail.setAlphaF(0.0);
                    QColor head = coreColor; head.setAlphaF(0.95 * busAlpha * fade);
                    QColor mid = accent; mid.setAlphaF(0.92 * busAlpha * fade);
                    gTx.setColorAt(0.0, tail);
                    gTx.setColorAt(0.72, mid);
                    gTx.setColorAt(1.0, head);
                    painter.setBrush(gTx);
                    painter.drawRoundedRect(QRectF(xTx, centerY - 3.2, len, 2.4), 1.2, 1.2);
                    painter.setBrush(head);
                    painter.drawEllipse(QPointF(xTx + len - 0.8, centerY - 2.0), 1.5, 1.5);
                }

                const qreal pRx = std::fmod(m_wavePhase * 0.17 + qreal(k) / kPackets + 0.13, 1.0);
                const qreal uRx = 1.0 - pRx;
                if (uRx <= m_waveReveal) {
                    const qreal len = 16.0;
                    const qreal xRx = fieldX + uRx * (fieldW - len);
                    const qreal fade = qSin(pRx * M_PI);
                    QLinearGradient gRx(xRx, centerY, xRx + len, centerY);
                    QColor head = isLight ? accent2.darker(120) : QColor(255, 255, 255);
                    head.setAlphaF(0.84 * busAlpha * fade);
                    QColor mid = accent2; mid.setAlphaF(0.86 * busAlpha * fade);
                    QColor tail = accent2; tail.setAlphaF(0.0);
                    gRx.setColorAt(0.0, head);
                    gRx.setColorAt(0.28, mid);
                    gRx.setColorAt(1.0, tail);
                    painter.setBrush(gRx);
                    painter.drawRoundedRect(QRectF(xRx, centerY + 1.4, len, 2.0), 1.0, 1.0);
                }
            }
            painter.restore();
        }

        // [触发电平微虚线]
        const qreal trigY = centerY - amp * 0.45;
        QPen trigPen(edgeFadedStroke(accent, fieldX, fieldW, 0.28 * waveAlpha), 1.0, Qt::DashLine);
        trigPen.setDashPattern({4.0, 5.0});
        painter.setPen(trigPen);
        painter.drawLine(QPointF(fieldX + 12.0, trigY), QPointF(fieldX + fieldW - 12.0, trigY));

        // [核心层 · 双色多通道实时示波器波形 + 主波半透明极光能量填充]
        const int steps = 150;
        const int maxStep = qMax(1, qRound(steps * m_waveReveal));
        QPainterPath pathMain;
        QPainterPath pathSub;
        QPainterPath fillMain;
        QPointF tipMain;
        constexpr qreal kNodeU[3] = {0.26, 0.54, 0.80};
        QPointF nodePts[3];
        bool nodeReady[3] = {false, false, false};

        for (int i = 0; i <= maxStep; ++i) {
            const qreal u = qreal(i) / steps;
            const qreal x = fieldX + u * fieldW;
            const qreal y1 = centerY - primaryWaveY(u, m_wavePhase) * amp;
            const qreal y2 = centerY - secondaryWaveY(u, m_wavePhase) * amp;
            if (i == 0) {
                pathMain.moveTo(x, y1);
                pathSub.moveTo(x, y2);
                fillMain.moveTo(x, centerY);
                fillMain.lineTo(x, y1);
            } else {
                pathMain.lineTo(x, y1);
                pathSub.lineTo(x, y2);
                fillMain.lineTo(x, y1);
            }
            tipMain = QPointF(x, y1);
        }
        fillMain.lineTo(tipMain.x(), centerY);
        fillMain.closeSubpath();

        for (int n = 0; n < 3; ++n) {
            if (m_waveReveal >= kNodeU[n]) {
                const qreal u = kNodeU[n];
                nodePts[n] = QPointF(fieldX + u * fieldW, centerY - primaryWaveY(u, m_wavePhase) * amp);
                nodeReady[n] = true;
            }
        }

        // 主通道极光渐变能量填充（由波形向零位基线柔和消隐）
        {
            QLinearGradient aurora(0.0, centerY - amp, 0.0, centerY + amp);
            QColor topC = accent; topC.setAlphaF(0.20 * waveAlpha);
            QColor zeroC = accent; zeroC.setAlphaF(0.0);
            QColor botC = accent2; botC.setAlphaF(0.14 * waveAlpha);
            aurora.setColorAt(0.0, topC);
            aurora.setColorAt(0.5, zeroC);
            aurora.setColorAt(1.0, botC);
            painter.setPen(Qt::NoPen);
            painter.setBrush(aurora);
            painter.drawPath(fillMain);
        }

        // 副通道波形（电光副色双层柔光，与主波交织）
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(edgeFadedStroke(accent2, fieldX, fieldW, (isLight ? 0.22 : 0.18) * waveAlpha),
                            4.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathSub);
        painter.setPen(QPen(edgeFadedStroke(accent2, fieldX, fieldW, (isLight ? 0.72 : 0.58) * waveAlpha),
                            1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathSub);

        // 主通道波形：四层光学霓虹（外宽晕 + 中辉光 + 锐利主色 + 高光/深邃芯）
        painter.setPen(QPen(edgeFadedStroke(accent, fieldX, fieldW, (isLight ? 0.14 : 0.16) * waveAlpha),
                            12.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathMain);
        painter.setPen(QPen(edgeFadedStroke(accent, fieldX, fieldW, (isLight ? 0.28 : 0.36) * waveAlpha),
                            6.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathMain);
        painter.setPen(QPen(edgeFadedStroke(accent, fieldX, fieldW, 1.0 * waveAlpha),
                            2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathMain);
        painter.setPen(QPen(edgeFadedStroke(isLight ? accent.lighter(155) : QColor(255, 255, 255),
                                            fieldX, fieldW, (isLight ? 0.55 : 0.62) * waveAlpha),
                            1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(pathMain);

        // [激光扫描幕 + 尾迹能量帘 + 十字星芒前沿]
        const qreal scanTailFade = m_waveReveal < 0.92 ? 1.0 : qMax(0.0, (1.0 - m_waveReveal) / 0.08);
        if (scanTailFade > 0.01) {
            const qreal curtainAlpha = waveAlpha * scanTailFade;
            const qreal wakeW = qMin(46.0, tipMain.x() - fieldX);
            if (wakeW > 2.0) {
                QLinearGradient wake(tipMain.x() - wakeW, centerY, tipMain.x(), centerY);
                QColor wZero = accent2; wZero.setAlphaF(0.0);
                QColor wPeak = accent2; wPeak.setAlphaF((isLight ? 0.16 : 0.20) * curtainAlpha);
                wake.setColorAt(0.0, wZero);
                wake.setColorAt(1.0, wPeak);
                painter.setPen(Qt::NoPen);
                painter.setBrush(wake);
                painter.drawRect(QRectF(tipMain.x() - wakeW, baseY + 6.0 + m_waveOffsetY,
                                        wakeW, kFieldHeight - 12.0));
            }
            // 垂直扫描细激光束
            QLinearGradient laser(tipMain.x(), baseY + m_waveOffsetY,
                                  tipMain.x(), baseY + kFieldHeight + m_waveOffsetY);
            QColor lEdge = accent2; lEdge.setAlphaF(0.0);
            QColor lMid = coreColor; lMid.setAlphaF((isLight ? 0.78 : 0.72) * curtainAlpha);
            laser.setColorAt(0.0, lEdge);
            laser.setColorAt(0.5, lMid);
            laser.setColorAt(1.0, lEdge);
            painter.setPen(QPen(QBrush(laser), 1.3));
            painter.drawLine(QPointF(tipMain.x(), baseY + 4.0 + m_waveOffsetY),
                             QPointF(tipMain.x(), baseY + kFieldHeight - 4.0 + m_waveOffsetY));
        }

        // [扫描完成瞬间：从视觉中心向外轻盈扩散的锁定光环冲击波]
        if (m_beamProgress > 0.02 && m_beamProgress < 0.92) {
            const qreal swT = ease(QEasingCurve::OutCubic, m_beamProgress / 0.92);
            const qreal swAlpha = (1.0 - swT) * (1.0 - swT) * 0.42 * waveAlpha;
            if (swAlpha > 0.008) {
                const qreal rx = 24.0 + swT * fieldW * 0.56;
                const qreal ry = 14.0 + swT * kFieldHeight * 0.85;
                QColor swC = accent2;
                swC.setAlphaF(swAlpha);
                painter.setPen(QPen(swC, 1.4 - 0.6 * swT));
                painter.setBrush(Qt::NoBrush);
                painter.drawEllipse(QPointF(cx, centerY), rx, ry);
            }
        }

        // [融合层 3 · 测量游标 + 自动化/AI 波形联动节点链路]
        const qreal nodesAlpha = qBound(0.0, m_nodesOpacity, 1.0) * waveAlpha;
        if (nodeReady[1]) {
            const qreal cAlpha = qBound(0.0, (m_waveReveal - kNodeU[1]) / 0.14, 1.0) * waveAlpha;
            if (cAlpha > 0.01) {
                QLinearGradient cursorGrad(nodePts[1].x(), baseY + m_waveOffsetY,
                                           nodePts[1].x(), baseY + kFieldHeight + m_waveOffsetY);
                QColor cEdge = accent; cEdge.setAlphaF(0.0);
                QColor cMid = accent; cMid.setAlphaF(0.34 * cAlpha);
                cursorGrad.setColorAt(0.0, cEdge);
                cursorGrad.setColorAt(0.5, cMid);
                cursorGrad.setColorAt(1.0, cEdge);
                QPen cPen(QBrush(cursorGrad), 1.0, Qt::DashLine);
                cPen.setDashPattern({3.0, 4.0});
                painter.setPen(cPen);
                painter.drawLine(QPointF(nodePts[1].x(), baseY + 6.0 + m_waveOffsetY),
                                 QPointF(nodePts[1].x(), baseY + kFieldHeight - 6.0 + m_waveOffsetY));
            }
        }

        if (nodesAlpha > 0.01) {
            const qreal flowPhase = std::fmod(m_wavePhase * 0.26, 1.0);

            for (int seg = 0; seg < 2; ++seg) {
                if (!nodeReady[seg] || !nodeReady[seg + 1])
                    continue;
                const qreal segAlpha = qBound(0.0, (m_waveReveal - kNodeU[seg + 1]) / 0.12, 1.0) * nodesAlpha;
                if (segAlpha <= 0.01)
                    continue;
                const QPointF &a = nodePts[seg];
                const QPointF &b = nodePts[seg + 1];
                const qreal arch = (seg == 0 ? -20.0 : 20.0);
                const QPointF ctrl((a.x() + b.x()) * 0.5, (a.y() + b.y()) * 0.5 + arch);

                QPainterPath arc;
                arc.moveTo(a);
                arc.quadTo(ctrl, b);
                QColor arcColor = accent2;
                arcColor.setAlphaF(0.32 * segAlpha);
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(arcColor, 1.1, Qt::SolidLine, Qt::RoundCap));
                painter.drawPath(arc);

                const qreal segStart = seg * 0.5;
                if (flowPhase >= segStart && flowPhase <= segStart + 0.5) {
                    const qreal localT = (flowPhase - segStart) * 2.0;
                    const QPointF sp = quadBezier(a, ctrl, b, localT);
                    const qreal spFade = qSin(localT * M_PI);
                    paintGlowSprite(painter, m_glowSprite2, sp, 14.0, (isLight ? 0.45 : 0.58) * segAlpha * spFade);
                    painter.setPen(Qt::NoPen);
                    QColor spC = coreColor;
                    spC.setAlphaF(0.90 * segAlpha * spFade);
                    painter.setBrush(spC);
                    painter.drawEllipse(sp, 1.8, 1.8);
                }
            }

            for (int n = 0; n < 3; ++n) {
                if (!nodeReady[n])
                    continue;
                const qreal nAlpha = qBound(0.0, (m_waveReveal - kNodeU[n]) / 0.12, 1.0) * nodesAlpha;
                if (nAlpha <= 0.01)
                    continue;
                const qreal nodePos = n * 0.5;
                const qreal dist = qAbs(flowPhase - nodePos);
                const qreal lit = qBound(0.0, 1.0 - dist / 0.22, 1.0);
                const qreal isCenter = (n == 1) ? 1.0 : 0.0;

                paintGlowSprite(painter, (n == 1 ? m_glowSprite : m_glowSprite2),
                                nodePts[n], 16.0 + 8.0 * lit + 3.0 * isCenter,
                                (isLight ? (0.28 + 0.30 * lit) : (0.34 + 0.38 * lit)) * nAlpha);

                if (lit > 0.05) {
                    const qreal ringR = 4.5 + (1.0 - lit) * 11.0;
                    QColor ringC = accent2;
                    ringC.setAlphaF((isLight ? 0.65 : 0.55) * lit * nAlpha);
                    painter.setPen(QPen(ringC, 1.1));
                    painter.setBrush(Qt::NoBrush);
                    painter.drawEllipse(nodePts[n], ringR, ringR);
                    if (isCenter > 0.5)
                        paintStarFlare(painter, nodePts[n], 12.0 * lit, 12.0 * lit, accent2, coreColor, 0.68 * lit * nAlpha);
                }

                if (n == 1) {
                    // 中心分析节点融入极简 AI 四角星芒，与测量游标、流程枢纽合为一体
                    const qreal aiR = 5.4 + 2.2 * lit;
                    paintAiSparkle(painter, nodePts[n], aiR, accent2, coreColor, isLight, (0.84 + 0.16 * lit) * nAlpha);
                } else {
                    QColor halo = accent2;
                    halo.setAlphaF((0.65 + 0.32 * lit) * nAlpha);
                    painter.setPen(QPen(halo, 1.2));
                    painter.setBrush(Qt::NoBrush);
                    const qreal outerR = 3.2 + 0.7 * lit;
                    painter.drawEllipse(nodePts[n], outerR, outerR);

                    painter.setPen(Qt::NoPen);
                    QColor dotC = coreColor;
                    dotC.setAlphaF((0.80 + 0.20 * lit) * nAlpha);
                    painter.setBrush(dotC);
                    painter.drawEllipse(nodePts[n], 1.8, 1.8);
                }
            }
        }

        // [扫描前沿荧光追踪光点 + 光学星芒]
        const qreal tipFade = m_waveReveal < 0.98 ? 1.0 : qMax(0.0, (1.0 - m_waveReveal) / 0.02);
        const qreal tipAlpha = waveAlpha * (0.22 + 0.78 * tipFade);
        if (tipAlpha > 0.01) {
            paintGlowSprite(painter, m_glowSprite2, tipMain, 42.0, (isLight ? 0.55 : 0.80) * tipAlpha);
            paintStarFlare(painter, tipMain, 20.0 * tipFade + 6.0, 14.0 * tipFade + 4.0,
                           accent2, coreColor, 0.88 * tipAlpha);
            painter.save();
            painter.setPen(Qt::NoPen);
            QColor tipCore = coreColor;
            tipCore.setAlphaF(0.96 * tipAlpha);
            painter.setBrush(tipCore);
            painter.drawEllipse(tipMain, 2.8, 2.8);
            if (isLight) {
                painter.setBrush(QColor(255, 255, 255, qRound(210 * tipAlpha)));
                painter.drawEllipse(tipMain, 1.1, 1.1);
            }
            painter.restore();
        }
    }

    // ---- 高能脉冲光束分隔线（中心光晕 + 双向奔涌火花） ----
    if (m_beamProgress > 0.01 && overlay > 0.01) {
        const qreal beamGrow = qSin(m_beamProgress * M_PI * 0.5);
        const qreal beamW = 220.0 * beamGrow;
        const qreal beamY = baseY + kFieldHeight + beamGap + m_waveOffsetY * 0.4;
        const qreal beamX0 = (width() - beamW) * 0.5;
        QLinearGradient beam(beamX0, beamY, beamX0 + beamW, beamY);
        QColor edge = accent; edge.setAlphaF(0.0);
        QColor mid = accent; mid.setAlphaF((isLight ? 0.65 : 0.75) * overlay);
        QColor mid2 = accent2; mid2.setAlphaF(0.85 * overlay);
        QColor core = coreColor; core.setAlphaF(0.94 * overlay);
        beam.setColorAt(0.0, edge);
        beam.setColorAt(0.22, mid);
        beam.setColorAt(0.42, mid2);
        beam.setColorAt(0.50, core);
        beam.setColorAt(0.58, mid2);
        beam.setColorAt(0.78, mid);
        beam.setColorAt(1.0, edge);
        painter.fillRect(QRectF(beamX0, beamY, beamW, 2.0), beam);

        // 中心光核柔光 + 随展开向两侧飞出的微小光珠
        paintGlowSprite(painter, m_glowSprite2, QPointF(cx, beamY + 1.0), 34.0 * beamGrow,
                        (isLight ? 0.28 : 0.36) * overlay);
        if (m_beamProgress < 0.96) {
            const qreal sparkFade = qSin(m_beamProgress * M_PI);
            const qreal dx = beamW * 0.46;
            painter.save();
            painter.setPen(Qt::NoPen);
            QColor spC = coreColor;
            spC.setAlphaF(0.86 * overlay * sparkFade);
            painter.setBrush(spC);
            painter.drawEllipse(QPointF(cx - dx, beamY + 1.0), 1.7, 1.7);
            painter.drawEllipse(QPointF(cx + dx, beamY + 1.0), 1.7, 1.7);
            painter.restore();
        }
    }

    // ---- 品牌字样（带金属流光扫过质感）与版本号 ----
    const qreal titleY = baseY + kFieldHeight + beamGap + 2 + textGap + m_textOffsetY;
    const qreal textAlpha = qBound(0.0, m_textOpacity, 1.0);
    if (textAlpha > 0.0) {
        painter.save();
        painter.setOpacity(textAlpha);
        painter.setFont(titleFont);

        // 扫过 VELIX 字母表面的高光流光渐变（深色下冰青亮光，浅色下鲜明主题电光蓝）
        const qreal titleSpan = 160.0;
        const qreal sheenPos = -0.35 + 1.70 * ease(QEasingCurve::InOutSine, m_beamProgress);
        const qreal sheenX = cx - titleSpan * 0.5 + sheenPos * titleSpan;
        QLinearGradient textGrad(sheenX - 38.0, titleY, sheenX + 38.0, titleY + titleH);
        QColor shine = isLight ? accent : accent2.lighter(155);
        textGrad.setColorAt(0.0, text);
        textGrad.setColorAt(0.45, text);
        textGrad.setColorAt(0.52, shine);
        textGrad.setColorAt(0.60, text);
        textGrad.setColorAt(1.0, text);
        painter.setPen(QPen(QBrush(textGrad), 1.0));
        painter.drawText(QRectF(0, titleY, width(), titleH), Qt::AlignCenter, titleText);

        if (!verText.isEmpty()) {
            painter.setFont(verFont);
            painter.setPen(muted);
            painter.drawText(QRectF(0, titleY + titleH + verGap, width(), verH), Qt::AlignCenter, verText);
        }
        painter.restore();
    }

    // ---- 窗口边缘流动光效（双色对向流光沿四边环绕游走，自带内向柔光晕染） ----
    const qreal edgeAlpha = overlay * qBound(0.0, 0.25 + 0.75 * waveAlpha, 1.0);
    if (edgeAlpha > 0.01 && width() > 40 && height() > 40) {
        painter.save();
        painter.setClipRect(rect());

        // 扫描锁定脉冲时边缘光轻微呼吸提亮，与画面中心形成呼应
        const qreal pulseBoost = (m_beamProgress > 0.02 && m_beamProgress < 0.95)
                                     ? 1.0 + 0.22 * qSin(m_beamProgress * M_PI)
                                     : 1.0;
        const qreal angleDeg = -m_wavePhase * 28.0;

        auto makeEdgeGradient = [&](qreal strength, bool includeCore) {
            const qreal a = qBound(0.0, strength * edgeAlpha * pulseBoost, 1.0);
            QConicalGradient g(cx, cy, angleDeg);
            QColor z1 = accent; z1.setAlphaF(0.0);
            QColor z2 = accent2; z2.setAlphaF(0.0);
            QColor t1 = accent; t1.setAlphaF(0.28 * a);
            QColor m1 = accent; m1.setAlphaF(0.92 * a);
            QColor h1 = includeCore ? coreColor : accent;
            h1.setAlphaF(a);
            QColor f1 = accent2; f1.setAlphaF(0.42 * a);

            QColor t2 = accent2; t2.setAlphaF(0.28 * a);
            QColor m2 = accent2; m2.setAlphaF(0.92 * a);
            QColor h2 = includeCore ? coreColor : accent2;
            h2.setAlphaF(a);
            QColor f2 = accent; f2.setAlphaF(0.42 * a);

            g.setColorAt(0.00, z1);
            g.setColorAt(0.10, t1);
            g.setColorAt(0.21, m1);
            g.setColorAt(0.25, h1);
            g.setColorAt(0.29, f1);
            g.setColorAt(0.38, z1);
            g.setColorAt(0.50, z2);
            g.setColorAt(0.60, t2);
            g.setColorAt(0.71, m2);
            g.setColorAt(0.75, h2);
            g.setColorAt(0.79, f2);
            g.setColorAt(0.88, z2);
            g.setColorAt(1.00, z1);
            return g;
        };

#ifdef Q_OS_MACOS
        constexpr qreal kCornerR = 10.0;
#else
        constexpr qreal kCornerR = 4.0;
#endif
        const QRectF frameRect = QRectF(rect()).adjusted(0.8, 0.8, -0.8, -0.8);
        QPainterPath framePath;
        framePath.addRoundedRect(frameRect, kCornerR, kCornerR);
        painter.setBrush(Qt::NoBrush);

        // 四层递进笔宽：柔和内向光晕 -> 霓虹边光 -> 锐利边缘灯丝
        const qreal auraScale = isLight ? 0.85 : 1.0;
        const struct { qreal width; qreal strength; bool core; } passes[] = {
            {22.0, 0.055 * auraScale, false},
            {12.0, 0.12  * auraScale, false},
            {5.5,  0.30  * auraScale, false},
            {1.8,  0.88,              true},
        };
        for (const auto &pass : passes) {
            painter.setPen(QPen(QBrush(makeEdgeGradient(pass.strength, pass.core)),
                                pass.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawPath(framePath);
        }
        painter.restore();
    }
}

void SplashScreen::mousePressEvent(QMouseEvent *)
{
    if (m_finished || m_skipping)
        return;
    if (m_loopPreview) {
        ++m_loopCycle;
        resetCycleState();
        m_overlayOpacity = 1.0;
        if (m_mainWindow)
            m_mainWindow->setWindowOpacity(m_targetWindowOpacity);
        update();
        return;
    }
    if (!m_clockStarted) {
        m_clockStarted = true;
        m_clock.start();
    }
    m_skipping = true;
    m_skipStartMs = m_clock.elapsed();
    m_skipStartOverlay = m_overlayOpacity;
    m_skipStartWave = m_waveOpacity;
    m_skipStartText = m_textOpacity;
    if (m_mainWindow)
        m_mainWindow->setWindowOpacity(m_targetWindowOpacity);
}

void SplashScreen::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    if (m_timer)
        m_timer->stop();
    if (m_mainWindow) {
        m_mainWindow->removeEventFilter(this);
        m_mainWindow->setWindowOpacity(m_targetWindowOpacity);
    }
    hide();
    deleteLater();
}
