// 插件例子：一盏灯，选的通道大于阈值就亮。演示插件接口的每一部分：
// 读通道(按名字找)、取主题颜色、设置存进布局、发命令(双击灯发一条)、
// 标准设置表单(第 2 版：只列设置项，窗口由上位机生成)、
// 数据通知(第 2 版：来了新数据、清空、通道变了、连接断开时重画，不用自己开定时器)、
// 外观(第 2 版：名称默认不显示、最小尺寸、主题切换时重画)
#include <QPainter>

#include <cmath>

#include "velix/velixplugin.h"

class LedWidget : public VelixTileWidget
{
public:
    LedWidget(VelixHost *host, QWidget *parent)
        : VelixTileWidget(parent), m_host(host)
    {
    }

    QString channel = QStringLiteral("CH0");
    double threshold = 0.5;
    QString command;  // 双击灯发的命令，空 = 不发

    bool lit() const
    {
        const int index = m_host->findChannel(channel);
        const double value = index >= 0 ? m_host->latestValue(index) : NAN;
        return std::isfinite(value) && value > threshold;
    }

    // 只在亮灭变了时重画：数据每秒上万帧也不白画
    void framesAppended(qint64, qint64) override { refresh(); }
    void dataCleared() override { refresh(); }
    void channelsChanged() override { refresh(); }
    void connectionChanged(bool) override { refresh(); }
    void themeChanged() override { update(); }

    QJsonObject saveSettings() const override
    {
        return {{"channel", channel}, {"threshold", threshold}, {"command", command}};
    }
    void loadSettings(const QJsonObject &settings) override
    {
        channel = settings.value("channel").toString(channel);
        threshold = settings.value("threshold").toDouble(threshold);
        command = settings.value("command").toString();
        update();
    }
    // 设置窗口：只列设置项，上位机按统一样式生成，保存后调 loadSettings
    QJsonArray settingsForm() const override
    {
        return {
            VelixForm::channel(QStringLiteral("channel"), QStringLiteral("通道")),
            VelixForm::withHint(VelixForm::number(QStringLiteral("threshold"), QStringLiteral("阈值"), -1e9, 1e9, 4),
                                QStringLiteral("通道的值大于阈值时灯亮")),
            VelixForm::withHint(VelixForm::text(QStringLiteral("command"), QStringLiteral("双击发送"), QStringLiteral("不填则不发送")),
                                QStringLiteral("双击灯时发给设备的指令，行尾自动加换行")),
        };
    }
    QString checkSettings(const QJsonObject &settings) const override
    {
        if (settings.value(QStringLiteral("channel")).toString().trimmed().isEmpty())
            return QStringLiteral("请选择通道");
        return {};
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const double side = std::min(width(), height()) * 0.7;
        const QRectF circle(width() / 2.0 - side / 2, height() / 2.0 - side / 2, side, side);
        const bool on = m_shownLit = lit();
        painter.setPen(QPen(m_host->themeColor(QStringLiteral("strongBorder")), 2));
        painter.setBrush(on ? m_host->themeColor(QStringLiteral("success")) : m_host->themeColor(QStringLiteral("surfaceBg")));
        painter.drawEllipse(circle);
    }
    void mouseDoubleClickEvent(QMouseEvent *) override
    {
        if (!command.isEmpty())
            m_host->sendCommand(command.toUtf8() + "\r\n");
    }

private:
    void refresh()
    {
        const bool on = lit();
        if (on != m_shownLit) {
            m_shownLit = on;
            update();
        }
    }

    VelixHost *m_host;
    bool m_shownLit = false;
};

class LedPlugin : public QObject, public VelixTilePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID VelixTilePlugin_iid)
    Q_INTERFACES(VelixTilePlugin)

public:
    QString type() const override { return QStringLiteral("example-led"); }
    QString name() const override { return QStringLiteral("LED(插件例子)"); }
    QString description() const override { return QStringLiteral("选的通道大于阈值就亮；双击可以发一条命令。插件 SDK 的例子"); }
    QSize defaultGridSize() const override { return {30, 30}; }
    QSize minimumGridSize() const override { return {10, 10}; }
    // 一盏灯看得出是什么，名称平时不显示(用户可以在右键「显示」里打开)
    VelixTitleDisplay defaultTitleDisplay() const override { return VelixTitleDisplay::Never; }
    VelixTileWidget *createWidget(VelixHost *host, QWidget *parent) override { return new LedWidget(host, parent); }
};

#include "ledplugin.moc"
