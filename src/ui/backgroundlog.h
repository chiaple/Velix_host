#pragma once

#include <QDateTime>
#include <QObject>
#include <QTimer>

#include <deque>

class QPainter;
class QRect;

// 背景日志(「设置」→「外观」→「背景日志」)：主窗口最底下一层淡淡滚动的收发记录，
// 在背景图 / 毛玻璃上面、所有控件和面板下面，从缝隙和半透明的地方透出来，不挡任何东西。
// 跟命令行看的是同一份记录(ConsolePanel::logLine)。
//   简化：只要设备发来的、自动化、提示，只写内容
//   详细：四类都要(发出的也写)，前面带时间和 ← → ⚙ • 标记
// 记录来得再快，最多每 100 ms 让主窗口重画一次
class BackgroundLog : public QObject
{
    Q_OBJECT

public:
    explicit BackgroundLog(QObject *parent = nullptr);

    void append(const QString &marker, const QString &text);
    void clear();
    // 在 area 里从下往上画最近的几行。opacityPercent：最新那行的不透明度，往上越旧越淡
    void paint(QPainter &painter, const QRect &area, bool detailed, int opacityPercent) const;

signals:
    void changed();

private:
    struct Line
    {
        QDateTime time;
        QString marker;
        QString text;
    };
    std::deque<Line> m_lines;
    QTimer m_throttle;
};
