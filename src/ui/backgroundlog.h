#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QImage>
#include <QRegion>
#include <QTimer>
#include <QSet>
#include <QStringList>

#include <deque>

class QPainter;
class QRect;

// 背景日志(「设置」→「外观」→「背景日志」)：主窗口最底下一层淡淡滚动的收发记录，
// 在背景图 / 毛玻璃上面、所有控件和面板下面，从缝隙和半透明的地方透出来，不挡任何东西。
// 默认跟命令行看同一份记录；「所有日志」还合并 AppLog 的运行记录，连接提示去重。
//   简化：只要设备发来的、自动化、提示
//   详细：四类都要(发出的也写)
// 两种风格：
//   普通：时间 + ← → ⚙ • + 内容，颜色跟命令行一样
//   黑客：磷光绿等宽字，「[  17.384] RX ▸ 内容」(从软件启动算的秒数)，新的一行像打字机一样一个字一个字出来，
//         末尾一个闪烁的 █；详细时右边再列一串这行的原始字节(十六进制)。只用真实记录，不编假内容
// 记录来得再快，最多每 100 ms 让主窗口重画一次；黑客风格打字时 40 ms 一次，平时只有光标半秒闪一次
class BackgroundLog : public QObject
{
    Q_OBJECT

public:
    explicit BackgroundLog(QObject *parent = nullptr);

    struct Record
    {
        QDateTime time;
        qint64 elapsedMs;  // 从软件启动(这个对象建好)算起，黑客风格的 [秒] 和打字机进度用
        QString marker;
        QString text;
        quint64 id;
    };
    QList<Record> records() const;
    void append(const QString &marker, const QString &text);
    void clear();
    void setAllLogs(bool on);
    void setSource(const QString &source);
    static bool sourceMatches(const QString &marker, const QString &source, bool detailed);
    static QString formatRecord(const Record &record, bool detailed, bool hacker);
    void appendRuntime(quint64 sequence, const QDateTime &time, const QString &text);
    QStringList visibleLines(bool detailed) const;
    // 黑客风格的动画(打字机、光标)要不要跑。主窗口按外观设置开关：没开背景日志或不是黑客风格时不跑，不费电
    void setAnimated(bool animated);
    // 在 area 里从下往上画最近的几行。opacityPercent：最新那行的不透明度，往上越旧越淡
    QRegion repaintRegion(const QRect &area, bool detailed, bool hacker, bool animationOnly = false) const;
    void paint(QPainter &painter, const QRect &area, bool detailed, int opacityPercent, bool hacker, bool focused = false) const;

signals:
    void changed();
    void animationChanged();

private:
    friend class TestTheme;
    using Line = Record;
    void paintPlain(QPainter &painter, const QRect &area, bool detailed, double strength, bool focused) const;
    void paintHacker(QPainter &painter, const QRect &area, bool detailed, double strength, bool focused) const;
    double typedRatio(const Line &line) const;  // 打字机：这一行打出来几成(0 ~ 1)

    bool accepts(const Line &line, bool detailed) const;
    QString m_source = QStringLiteral("traffic");
    QSet<quint64> m_runtimeSeen;
    std::deque<quint64> m_runtimeOrder;
    void appendAt(const QString &marker, const QString &text, const QDateTime &time);
    std::deque<Line> m_lines;
    quint64 m_nextId = 0;
    QTimer m_throttle;
    QTimer m_typing;  // 有行还没打完时 40 ms 一次
    QTimer m_blink;   // 光标半秒闪一次
    QElapsedTimer m_clock;
    quint64 m_contentRevision = 0;
    quint64 m_revision = 0;
    mutable QImage m_raster;
    mutable QRect m_rasterArea;
    mutable QRect m_rasterBounds;
    mutable QPointF m_rasterOrigin;
    mutable quint64 m_rasterRevision = 0;
    mutable quint64 m_rasterContentRevision = 0;
    mutable quint64 m_rasterBuilds = 0;
    mutable QRegion m_previousAnimation;
    mutable bool m_rasterDetailed = false;
    mutable bool m_rasterHacker = false;
    mutable bool m_rasterFocused = false;
    mutable int m_rasterOpacity = 0;
    bool m_animated = false;
    bool m_cursorOn = true;
};
