// 插件模板：大号显示一个通道的最新值。用到的接口：
// - 读通道(findChannel / latestValue / channelUnit)，有新数据时收到 framesAppended，不用自己开定时器
// - 设置存进布局(saveSettings / loadSettings)，设置窗口只列设置项(settingsForm)，由 Velix 生成
// - 通道拖放(第 3 版)：从侧边栏「通道」把通道拖到控件上，收到 channelDropped
// - 外观：不铺底色(卡片由 Velix 画)，文字颜色用 themeColor 取，主题切换时 themeChanged 重画
#include <QPainter>

#include <cmath>

#include "velix/velixplugin.h"

class ValueWidget : public VelixTileWidget
{
public:
    ValueWidget(VelixHost *host, QWidget *parent)
        : VelixTileWidget(parent), m_host(host)
    {
    }

    void framesAppended(qint64, qint64) override { refresh(); }
    void dataCleared() override { refresh(); }
    void channelsChanged() override { refresh(); }
    void themeChanged() override { update(); }

    bool acceptsChannelDrop() const override { return true; }
    void channelDropped(int channel) override
    {
        m_channel = m_host->channelName(channel);
        m_host->setTitle(m_channel);  // 名称跟着换成通道名
        refresh();
    }

    QJsonObject saveSettings() const override { return {{"channel", m_channel}, {"decimals", m_decimals}}; }
    void loadSettings(const QJsonObject &settings) override
    {
        m_channel = settings.value("channel").toString(m_channel);
        m_decimals = settings.value("decimals").toInt(m_decimals);
        refresh();
    }
    QJsonArray settingsForm() const override
    {
        return {
            VelixForm::channel(QStringLiteral("channel"), QStringLiteral("通道")),
            VelixForm::integer(QStringLiteral("decimals"), QStringLiteral("小数位数"), 0, 6),
        };
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::TextAntialiasing);
        QFont font = painter.font();
        font.setPixelSize(std::max(12, height() / 3));
        painter.setFont(font);
        painter.setPen(m_host->themeColor(QStringLiteral("text")));
        painter.drawText(rect(), Qt::AlignCenter, m_shown);
    }

private:
    QString text() const
    {
        const int index = m_host->findChannel(m_channel);
        const double value = index >= 0 ? m_host->latestValue(index) : NAN;
        if (!std::isfinite(value))
            return QStringLiteral("—");
        const QString unit = m_host->channelUnit(index);
        return QString::number(value, 'f', m_decimals) + (unit.isEmpty() ? QString() : QLatin1Char(' ') + unit);
    }
    // 显示的文字变了才重画：数据每秒上万帧也不白画
    void refresh()
    {
        const QString shown = text();
        if (shown != m_shown) {
            m_shown = shown;
            update();
        }
    }

    VelixHost *m_host;
    QString m_channel = QStringLiteral("CH0");
    int m_decimals = 2;
    QString m_shown;
};

class ValuePlugin : public QObject, public VelixTilePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID VelixTilePlugin_iid)
    Q_INTERFACES(VelixTilePlugin)

public:
    QString type() const override { return QStringLiteral("my-value"); }  // 改成自己的，全局唯一
    QString name() const override { return QStringLiteral("数值显示(模板)"); }
    QString description() const override { return QStringLiteral("大号显示一个通道的最新值"); }
    QSize defaultGridSize() const override { return {40, 24}; }
    VelixTileWidget *createWidget(VelixHost *host, QWidget *parent) override { return new ValueWidget(host, parent); }
};

#include "valuetile.moc"
