#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QStringList>

#include "data/channelstore.h"
#include "ui/tile.h"

class ChannelStore;
class QMenu;
class QLabel;
class QLineEdit;
class QTableWidget;
class QTimer;

// 参数表：一张表，每行一个通道，显示当前值；旁边填新值、点「写」(或回车)，把它按命令模板发给设备。
// 命令模板默认 "W ${name} ${value}"，Modbus 连接直接认(写保持寄存器 / 线圈)；
// 别的设备改成自己的写法，比如 "SET ${name}=${value}"。${name} 是设备给的通道名(#CH 里的，不是用户改的别名)。
//
// 「备注」一列双击就能写(40001 是电机转速这种)，按设备给的名字记，存进布局；写命令不受它影响。
//
// 右键「导出当前值…」把表里的参数存成文件，「从文件写入…」把文件里的一组参数一条条发给设备：
// 调好的参数存一份，换板子、恢复出厂后一次写回去
class ParameterTile : public Tile
{
    Q_OBJECT

public:
    ParameterTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("params"); }
    QSize defaultGridSize() const override { return {100, 60}; }
    QSize minimumGridSize() const override { return {60, 30}; }

    // 表里列哪些通道(按数据中心里的编号)。showAll：全部通道，以后新出现的也列
    QList<int> rows() const;
    // 按模板填好要发的命令(不带行尾)
    QString commandFor(const QString &name, const QString &value) const;
    QString note(const QString &name) const { return m_notes.value(name); }
    // 参数文件：{"velixParams": 1, "params": [{"name": "Kp", "value": 1.5}, ...]}
    QJsonObject exportValues() const;
    // 文件里的每个参数要发的命令(带行尾)。文件格式不对返回空，原因写进 error
    QList<QByteArray> commandsFromFile(const QJsonObject &file, QString *error) const;
    // 当前值怎么显示：十进制，或者十六进制 / 二进制(整数才这样显示，Modscan 看寄存器位的习惯)
    enum class Format { Decimal = 0, Hex = 1, Binary = 2 };
    static QString formatValue(double value, Format format, int decimals);
    void refresh();  // 按现在的通道重新列表 / 刷新当前值(定时器调；测试直接调)

    // 右键表头弹出的菜单里放哪些项(现在是「恢复默认列宽」)。单独拿出来，测试不用真的弹菜单
    // (macOS 上是系统原生菜单，测试里拿不到)
    void fillHeaderMenu(QMenu *menu);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    void titleSizeChanged(const QSize &size) override;

private:
    void rebuild();               // 通道变了：整张表重新列
    void writeRow(int row);       // 把这一行填的新值发出去
    QString deviceName(int channel) const;
    QString nameText(const ChannelStore::Channel &channel) const;  // 「参数」那一格：还没起名的写「未命名」
    void exportToFile();
    void writeFromFile();

    ChannelStore *m_store;
    QTableWidget *m_table;
    QLabel *m_status;
    // 「写其他参数」那一行：不在表里的参数(Modbus 是没加进读取列表的地址)也能写，跟表里的「写」用同一个模板。
    // 一直都在(设置里可以藏起来)，提示文字跟着连接方式变
    QWidget *m_direct = nullptr;
    QLineEdit *m_directAddress = nullptr;
    QLineEdit *m_directValue = nullptr;
    void writeDirect();
    QTimer *m_timer;
    QWidget *m_content = nullptr;

    bool m_showAll = true;
    QList<int> m_channels;  // 不是 showAll 时列哪些
    QString m_template = QStringLiteral("W ${name} ${value}");
    QByteArray m_lineEnding = "\r\n";
    int m_decimals = 3;
    bool m_showOther = true;  // 「写其他参数」那一行
    // 列宽：用户拖过就记下来(存进布局)；没拖过时「备注」那一列占剩下的地方，跟着控件变宽变窄
    QList<int> m_columnWidths;
    bool m_applyingWidths = false;
    void applyColumnWidths();
    bool eventFilter(QObject *watched, QEvent *event) override;  // 表格变宽变窄：没拖过列宽时「备注」跟着变
    void refreshOtherRow();   // 按有没有地址换提示文字
    Format m_format = Format::Decimal;
    QHash<QString, QString> m_notes;  // 设备给的名字 → 备注
    QList<int> m_listed;
    QStringList m_listedNames;  // 列的时候每行设备给的名字：设备后来改了名(#CH 晚到)，备注要按新名字重新取  // 表里现在列着的(每行对应的通道)，没变就只刷新值
};
