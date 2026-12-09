#pragma once

#include <QPointer>

#include "ui/tile.h"

#include "data/framelog.h"

class ChannelStore;
class QComboBox;
class QHBoxLayout;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTimer;

// 协议帧控件：调协议时看「设备到底发了什么、按什么解析出了什么」。
// 上面一张表列出最近收到的每条消息：时间、按什么协议解析的、多少字节、内容(十六进制或文字)、解析出的值；
// 校验不对、帧尾不对被丢掉的，和谁都认不出的字节也列出来，后面写原因。点一行，下面显示它的完整十六进制和每个通道的值。
//
// 数据从 FrameLog 来(解码器记的)，每 200 ms 取一次新的。「暂停」后表不动，方便细看
class FrameInspectorTile : public Tile
{
    Q_OBJECT

public:
    FrameInspectorTile(const QString &title, FrameLog *log, ChannelStore *store, QWidget *parent = nullptr);
    ~FrameInspectorTile() override;

    QString typeName() const override { return QStringLiteral("frames"); }
    QSize defaultGridSize() const override { return {150, 70}; }
    QSize minimumGridSize() const override { return {80, 40}; }

    enum class Filter { All = 0, Frames = 1, Problems = 2 };
    static constexpr int kMaxRows = FrameLog::kCapacity;

    void refresh();  // 取新的记录加到表里(定时器调；测试直接调)

signals:
    // 表格右键「计算校验」：这一帧的原始字节(十六进制，空格分隔)交给校验计算器
    void checksumDataRequested(const QString &text);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void titleSizeChanged(const QSize &size) override;

private:
    bool accepts(const FrameLog::Record &record) const;
    void addRow(const FrameLog::Record &record);
    void rebuild();        // 换了过滤方式：按留着的记录重新列
    void showDetails();    // 下面显示选中那一行的详细内容
    void showTableMenu(const QPoint &pos);
    const FrameLog::Record *recordForRow(int row) const;
    QString valuesText(const FrameLog::Record &record, bool multiline) const;

    QPointer<FrameLog> m_log;  // 程序退出时它可能比这个控件先删掉
    ChannelStore *m_store;
    QHBoxLayout *m_toolbar = nullptr;
    QComboBox *m_filter;
    QPushButton *m_pause;
    QTableWidget *m_table;
    QPlainTextEdit *m_details;
    QTimer *m_timer;
    QList<FrameLog::Record> m_records;  // 表里列着的(过滤之前的也留着，换过滤方式时重新列)
    qint64 m_lastSequence = 0;
};
